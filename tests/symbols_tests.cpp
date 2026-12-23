// Tests for the symbolizer and the explainer (M3): trace a -g -O0 fixture and check that each
// load and store is named as the source says. Lines are found by marker comments in the
// fixture's source ("// @store_x"), not hard-coded.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "heapray/explain.hpp"

namespace fs = std::filesystem;
using namespace heapray;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

static void test_demangle() {
    CHECK(demangle("_ZN3foo3barEi") == "foo::bar(int)");
    CHECK(demangle("main") == "main");
    CHECK(demangle("_Znot_valid") == "_Znot_valid");
}

#ifdef HEAPRAY_TRACE_TOOL

// Line numbers of the "// @marker" comments in a fixture's source.
static std::map<std::string, int> markers(const char* source = HEAPRAY_VARS_SOURCE) {
    std::map<std::string, int> m;
    std::ifstream in(source);
    std::string line;
    for (int n = 1; std::getline(in, line); ++n) {
        auto at = line.find("// @");
        if (at != std::string::npos) m[line.substr(at + 4)] = n;
    }
    return m;
}

struct Seen {
    Access a;
    std::string var;        // variable name, if any
    std::string function;   // of the instruction
    int line = 0;           // of the instruction
    std::string type;
    uint64_t block_size = 0;
    int block_line = 0;
    bool parameter = false;
};

struct Collect : Explainer {
    std::vector<Seen> seen;
    std::string start_function;
    int start_line = 0;
    void start(uint32_t tid, uint64_t pc, uint64_t sp) override {
        Explainer::start(tid, pc, sp);
        start_function = symbols().function_name(pc);
        if (auto l = symbols().line(pc)) start_line = l->line;
    }
    void access(const Access& a) override {
        Seen s;
        s.a = a;
        if (a.var) {
            s.var = a.var->name;
            s.type = a.var->type;
            s.parameter = a.var->parameter;
        }
        if (a.block) {
            s.block_size = a.block->size;
            if (a.block->site_line) s.block_line = a.block->site_line->line;
        }
        s.function = symbols().function_name(a.pc);
        if (auto l = symbols().line(a.pc)) s.line = l->line;
        s.a.var = nullptr;   // not valid after the callback
        s.a.block = nullptr;
        seen.push_back(std::move(s));
    }
};

static bool trace(const fs::path& out, const std::string& options, Collect& c,
                  const char* fixture = HEAPRAY_VARS_FIXTURE) {
    std::string cmd = std::string("\"") + HEAPRAY_TRACE_TOOL + "\" -o \"" + out.string() + "\" " + options + " -- \"" +
                      fixture + "\" > \"" + out.string() + ".log\" 2>&1";
    int rc = std::system(cmd.c_str());
    CHECK(rc == 0);
    if (rc != 0) return false;
    std::string err;
    bool ok = read_trace(out, c, &err);
    CHECK(ok);
    if (!ok) std::fprintf(stderr, "%s\n", err.c_str());
    return ok;
}

static std::vector<const Seen*> at_line(const Collect& c, int line, const char* function) {
    std::vector<const Seen*> out;
    for (const auto& s : c.seen)
        if (s.line == line && s.function == function) out.push_back(&s);
    return out;
}

// The checks that hold whatever the filters, as long as main's frame is known.
static void check_fixture(const Collect& c, const char* label) {
    auto m = markers();
    std::fprintf(stderr, "[%s] %zu accesses\n", label, c.seen.size());
    using W = Access::What;

    // int x = 5;  a store to x, main's own local.
    bool x_stored = false;
    for (auto* s : at_line(c, m["store_x"], "main"))
        if (s->a.ref.kind == RefKind::Write && s->var == "x" && s->a.what == W::Local && s->a.frame_depth == 0 &&
            s->a.frame_function == "main" && s->type == "int")
            x_stored = true;
    CHECK(x_stored);

    // g_points[i].y = i;  four stores, to each element's y.
    std::vector<std::string> points;
    for (auto* s : at_line(c, m["store_points"], "main"))
        if (s->a.ref.kind == RefKind::Write && s->a.what == W::Global && s->var == "g_points")
            points.push_back(s->var + s->a.member);
    CHECK((points == std::vector<std::string>{"g_points[0].y", "g_points[1].y", "g_points[2].y", "g_points[3].y"}));

    // bump reads and writes main's x through its pointer: one frame up.
    bool read_up = false, write_up = false, before = false, param = false;
    for (auto* s : at_line(c, m["read_through_pointer"], "bump")) {
        if (s->a.ref.kind == RefKind::Read && s->var == "x" && s->a.frame_depth == 1 && s->a.frame_function == "main")
            read_up = true;
        if (s->a.ref.kind == RefKind::Write && s->var == "before" && s->a.frame_depth == 0 && s->a.frame_function == "bump")
            before = true;
        if (s->a.ref.kind == RefKind::Read && s->var == "p" && s->parameter && s->type == "int*") param = true;
    }
    for (auto* s : at_line(c, m["write_through_pointer"], "bump"))
        if (s->a.ref.kind == RefKind::Write && s->var == "x" && s->a.frame_depth == 1) write_up = true;
    CHECK(read_up);
    CHECK(write_up);
    CHECK(before);
    CHECK(param);

    // block[3] = 7;  12 bytes into a 32-byte heap block allocated on the malloc line.
    bool heap = false;
    for (auto* s : at_line(c, m["store_block"], "main"))
        if (s->a.ref.kind == RefKind::Write && s->a.what == W::Heap && s->a.member == "+12" && s->block_size == 32 &&
            s->block_line == m["malloc"])
            heap = true;
    CHECK(heap);

    // counter += x;  the file-static global.
    bool counter = false;
    for (auto* s : at_line(c, m["update_counter"], "main"))
        if (s->a.ref.kind == RefKind::Write && s->a.what == W::Global && s->var == "counter") counter = true;
    CHECK(counter);

    // Calls: the return address pushed by "call bump", named after the callee; and the PLT.
    bool ret_bump = false, plt = false;
    for (const auto& s : c.seen) {
        if (s.a.what == W::ReturnAddress && s.a.frame_function == "bump" && s.line == m["call_bump"]) ret_bump = true;
        if (s.a.what == W::ReturnAddress && s.a.frame_function == "malloc@plt") plt = true;
    }
    CHECK(ret_bump);
    CHECK(plt);

    // Every access by main's and bump's own code is named: none is just "some region".
    size_t unnamed = 0;
    for (const auto& s : c.seen)
        if ((s.function == "main" || s.function == "bump") && (s.a.what == W::Region || s.a.what == W::Unknown)) ++unnamed;
    CHECK(unnamed == 0);
}

static void test_explain(const fs::path& dir) {
    {
        Collect c;   // the whole run: main's frame comes from the call in libc's start-up code
        if (trace(dir / "full.hrt", "", c)) check_fixture(c, "full");
    }
    {
        Collect c;   // from main: its frame comes from the Start record's stack pointer
        if (trace(dir / "from_main.hrt", "--from main", c)) {
            check_fixture(c, "from main");
            CHECK(c.start_function == "main");
            CHECK(c.start_line > 0);
        }
    }
    {
        Collect c;   // only the program's code: libc's calls are not seen, the program's are
        std::string name = fs::path(HEAPRAY_VARS_FIXTURE).filename().string();
        if (trace(dir / "own.hrt", "--from main --modules " + name, c)) check_fixture(c, "from main, own module");
    }
    {
        // -O2: std::vector's allocation is inlined from <bits/allocator.h> and friends; the block
        // is attributed to the line in main that built the vector, and read and written there.
        Collect c;
        if (trace(dir / "inlined.hrt", "--from main", c, HEAPRAY_INLINED_FIXTURE)) {
            auto m = markers(HEAPRAY_INLINED_SOURCE);
            bool attributed = false;
            size_t stored = 0;   // bytes: -O2 vectorizes the loop into 16-byte stores
            for (const auto& s : c.seen) {
                if (s.a.what != Access::What::Heap || s.block_size != 4000) continue;
                if (s.block_line == m["vector"]) attributed = true;
                if (s.a.ref.kind == RefKind::Write && s.function == "main") stored += s.a.ref.size;
            }
            CHECK(attributed);
            CHECK(stored >= 4000);   // every v[i] = ...; the zeroing is libc's memset
        }
    }
}
#endif

int main() {
    test_demangle();
#ifdef HEAPRAY_TRACE_TOOL
    auto dir = fs::temp_directory_path() / ("heapray_symbols_tests_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    test_explain(dir);
    fs::remove_all(dir);
#else
    std::puts("DynamoRIO not found: explainer test skipped");
#endif
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::puts("all symbols tests passed");
    return 0;
}
