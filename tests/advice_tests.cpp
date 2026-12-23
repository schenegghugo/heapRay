// Tests for the helper: each flaw in a small program, on its line, and nothing at all once it is
// fixed. A wrong accusation is worse than a missed flaw, so the second half matters most.
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>

#include "heapray/advice.hpp"
#include "heapray/project.hpp"
#include "heapray/studio.hpp"

namespace fs = std::filesystem;
using namespace heapray;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

static const char* kind_name(Finding::Kind k) {
    static const char* const names[] = {"copy", "order", "leak", "sharing", "grows", "again", "endl"};
    return names[size_t(k)];
}

static CacheInfo cache(uint8_t level, CacheType type, uint32_t sets, uint32_t ways, std::vector<uint32_t> cpus) {
    CacheInfo c;
    c.level = level;
    c.type = type;
    c.line_bytes = Fact<uint32_t>::of(64, Source::Reported);
    c.sets = Fact<uint32_t>::of(sets, Source::Reported);
    c.ways = Fact<uint32_t>::of(ways, Source::Reported);
    c.size_bytes = Fact<uint64_t>::of(uint64_t(sets) * ways * 64, Source::Reported);
    c.shared_by_cpus = std::move(cpus);
    return c;
}

// 4 cores: L1 32 KiB, L2 512 KiB, L3 32 MiB.
static Machine test_machine() {
    Machine m;
    m.hostname = "test";
    uint32_t sys = m.add(kNoParent, Kind::System, "system");
    PackageInfo p;
    p.vendor = "AuthenticAMD";
    p.family = Fact<uint32_t>::of(0x19, Source::Decoded);
    uint32_t pkg = m.add(sys, Kind::Package, "package", p);
    for (uint32_t i = 0; i < 4; ++i) {
        uint32_t core = m.add(pkg, Kind::Core, "core", CoreInfo{i, {}, {}, {}});
        m.add(core, Kind::Thread, "cpu", ThreadInfo{i});
        m.add(core, Kind::Cache, "L1d", cache(1, CacheType::Data, 64, 8, {i}));
        m.add(core, Kind::Cache, "L1i", cache(1, CacheType::Instruction, 64, 8, {i}));
        m.add(core, Kind::Cache, "L2", cache(2, CacheType::Unified, 1024, 8, {i}));
    }
    m.add(pkg, Kind::Cache, "L3", cache(3, CacheType::Unified, 32768, 16, {0, 1, 2, 3}));
    MemoryInfo mi;
    mi.total_bytes = Fact<uint64_t>::of(8ull << 30, Source::Reported);
    m.add(sys, Kind::Memory, "RAM", mi);
    return m;
}

// ---- the reasons, on accesses with a known answer ----------------------------------------------

static void test_reasons() {
    {
        Reasons r(4, 8, false);   // L1 holds 4 lines, L2 8
        uint64_t i = 0;
        auto load = [&](uint64_t line, Level found) { r.access(i++, 0, line * 64, 8, false, found); };
        load(100, Level::Ram);                                      // 0: first use
        load(101, Level::Ram);                                      // 1: first use, next to it
        load(100, Level::L1);                                       // 2
        for (uint64_t l = 200; l < 210; l += 2) load(l, Level::Ram);   // 3..7: five others
        load(100, Level::L2);                                       // 8: more than L1 holds since
        load(100, Level::L1);
        load(200 + 8, Level::L2);                                   // 10: was recent: its place was taken
        auto m = r.finish();
        CHECK(m.size() == 9);
        if (m.size() == 9) {
            CHECK(m[0].ref == 0 && m[0].reason.why == Reason::Why::FirstUse && !m[0].reason.in_a_row);
            CHECK(m[0].reason.used == 8);
            CHECK(m[1].reason.why == Reason::Why::FirstUse && m[1].reason.in_a_row);
            CHECK(m[7].ref == 8 && m[7].reason.why == Reason::Why::MoreSince && m[7].reason.cache == 1);
            CHECK(m[7].reason.judgement() == Judgement::Depends);   // it used 8 bytes of 64
            CHECK(m[8].reason.why == Reason::Why::SamePlace && m[8].reason.judgement() == Judgement::Depends);
        }
    }
    {
        Reasons r(64, 128, true);
        r.access(0, 0, 0x1000, 4, true, Level::Ram);
        r.access(1, 1, 0x1004, 4, true, Level::OtherCore);   // its first use of the line
        r.access(2, 0, 0x1000, 4, true, Level::OtherCore);   // only the neighbour was changed
        r.access(3, 1, 0x1000, 4, false, Level::OtherCore);  // this very int was changed
        auto m = r.finish();
        CHECK(m.size() == 4);
        if (m.size() == 4) {
            CHECK(m[1].reason.why == Reason::Why::FirstUse);
            CHECK(m[2].reason.why == Reason::Why::SharedLine && m[2].reason.judgement() == Judgement::Avoidable);
            CHECK(m[3].reason.why == Reason::Why::Shared && m[3].reason.judgement() == Judgement::Normal);
        }
    }
}

static void test_read_only() {
    const std::string text =
        "long a(std::vector<int> v, int n) { return v[0] + n; }\n"
        "long b(const std::string s) { return s.size(); }\n"
        "void c(std::vector<int> v) { std::sort(v.begin(), v.end()); }\n"
        "void d(const std::vector<int>& v, int* p, double x) { *p = v[0] * x; }\n"
        "void e(std::map<int, int> m) { for (auto p : m) { use(p.first); } }\n"
        "int f(std::string s) { s += 'x'; return s[0]; }\n"
        "int g(Thing t) { std::cin >> t.n; return t.n; }\n"
        "int h(std::vector<int> v); // v = 3\n"
        "bool i(std::string s) { return s[0] == 'x' && s[1] <= 'y'; }\n";
    auto found = find_read_only_copies(text);
    std::string got;
    for (const auto& c : found) got += c.function + (c.loop ? ":" : "") + std::to_string(c.line) + (c.sure ? "! " : "? ");
    CHECK(got == "a1! b2! c3? e5! e:5? i9! ");
    if (got != "a1! b2! c3? e5! e:5? i9! ") std::fprintf(stderr, "  got %s\n", got.c_str());
    CHECK(find_read_only_copies("int a(").empty() && find_read_only_copies("int a(X x) { for (auto").size() <= 1 && find_read_only_copies("").empty());
}

static void test_edits() {
    const std::string yaml =
        "---\n"
        "MainSourceFile:  '/p/a.cpp'\n"
        "Diagnostics:\n"
        "  - DiagnosticName:  performance-unnecessary-value-param\n"
        "    DiagnosticMessage:\n"
        "      Message:         'the parameter ''v'' of type ''X'' is copied'\n"
        "      FilePath:        '/p/a.cpp'\n"
        "      FileOffset:      6\n"
        "      Replacements:\n"
        "        - FilePath:        '/p/a.cpp'\n"
        "          Offset:          7\n"
        "          Length:          0\n"
        "          ReplacementText: 'const '\n"
        "        - FilePath:        '/p/a.cpp'\n"
        "          Offset:          8\n"
        "          Length:          0\n"
        "          ReplacementText: '&'\n"
        "    Level:           Warning\n"
        "  - DiagnosticName:  something-else\n"
        "    DiagnosticMessage:\n"
        "      Message:         'no'\n"
        "      FilePath:        '/p/a.cpp'\n"
        "      FileOffset:      1\n"
        "      Replacements:    []\n"
        "  - DiagnosticName:  performance-inefficient-vector-operation\n"
        "    DiagnosticMessage:\n"
        "      Message:         \"'push_back' is called\"\n"
        "      FilePath:        '/p/a.cpp'\n"
        "      FileOffset:      20\n"
        "      Replacements:\n"
        "        - FilePath:        '/p/a.cpp'\n"
        "          Offset:          18\n"
        "          Length:          0\n"
        "          ReplacementText: \"v.reserve(9);\\n\"\n"
        "...\n";
    auto n = parse_tidy(yaml);
    CHECK(n.size() == 2);
    if (n.size() != 2) return;
    CHECK(n[0].what == TidyNote::What::Parameter && n[0].name == "v" && n[0].offset == 6 && n[0].edits.size() == 2);
    CHECK(n[1].what == TidyNote::What::Reserve && n[1].edits.size() == 1 && n[1].edits[0].text == "v.reserve(9);\n");
    std::string text = "int f(X v) {\n    for (;;) v;\n}\n";
    std::string t = text;
    CHECK(apply_edits(t, "/p/a.cpp", {{"/p/a.cpp", 6, 0, "const "}, {"/p/a.cpp", 8, 0, "&"}, {"/other", 900, 0, "no"}}));
    CHECK(t == "int f(const X &v) {\n    for (;;) v;\n}\n");
    t = text;
    CHECK(apply_edits(t, "/p/a.cpp", {{"/p/a.cpp", 17, 0, "v.reserve(9);\n"}}));
    CHECK(t == "int f(X v) {\n    v.reserve(9);\n    for (;;) v;\n}\n");
    t = text;
    const std::vector<Edit> outside = {{"/p/a.cpp", 900, 0, "x"}}, across = {{"/p/a.cpp", 4, 4, "x"}, {"/p/a.cpp", 6, 0, "y"}};
    CHECK(!apply_edits(t, "/p/a.cpp", outside) && t == text);
    CHECK(!apply_edits(t, "/p/a.cpp", across) && t == text);
    CHECK(parse_tidy("").empty() && parse_tidy("- FilePath: x\nOffset: 3\n:::\n").empty());
    CHECK(bytes_text(1) == "1 byte" && bytes_text(40000) == "40,000 bytes" && bytes_text(2500000) == "2.5 MB");
}

#ifdef HEAPRAY_TRACE_TOOL

struct Result {
    std::vector<Finding> findings;
    std::string output, error;
    std::unique_ptr<Replay> replay;
};

static Result run(const fs::path& dir, const std::vector<std::pair<std::string, std::string>>& files, const std::string& compiler, const std::string& input = "", Record record = Record::FromMain) {
    Result r;
    fs::remove_all(dir);
    fs::create_directories(dir / "tidy");
    Program p;
    for (const auto& [name, text] : files) {
        std::ofstream(dir / name) << text;
        if (is_source_file(name)) p.sources.push_back((dir / name).string());
    }
    p.folder = dir.string();
    p.name = "program";
    RunSettings s;
    s.compiler = compiler;
    s.flags += " -pthread";
    s.input = input;
    s.record = record;
    SessionOptions so;
    so.trace_tool = HEAPRAY_TRACE_TOOL;
    Session session(test_machine(), so);
    Tidy tidy;
    if (!session.start(p, s, true, &r.error)) return r;
    tidy.start(p.sources, s.flags, p.folder, (dir / "tidy").string());
    while (session.busy() || tidy.state() == Tidy::State::Busy) {
        session.update();
        tidy.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    r.output = session.program_output();
    r.replay = session.take_replay();
    if (!r.replay) {
        r.error = session.message() + "\n" + session.compiler_output();
        return r;
    }
    CHECK(tidy.state() == Tidy::State::Done);
    AdviceOptions o;
    o.to_its_end = !session.crashed();
    o.text = [](const std::string& f) {
        std::ifstream in(f);
        std::stringstream t;
        t << in.rdbuf();
        return t.str();
    };
    r.findings = find_flaws(*r.replay, tidy.notes(), o);
    return r;
}

// The flaws of a program are written in it: "// FLAW copy" on the line.
static std::set<std::string> expected(const std::vector<std::pair<std::string, std::string>>& files) {
    std::set<std::string> out;
    for (const auto& [name, text] : files) {
        std::stringstream in(text);
        int n = 0;
        for (std::string line; std::getline(in, line);) {
            ++n;
            for (size_t at = line.find("// FLAW "); at != std::string::npos; at = line.find(' ', at + 1)) {
                if (line.compare(at, 8, "// FLAW ") == 0) at += 7;
                size_t end = line.find(' ', at + 1);
                out.insert(name + ":" + std::to_string(n) + " " + line.substr(at + 1, end == std::string::npos ? end : end - at - 1));
                if (end == std::string::npos) break;
                at = end - 1;
            }
        }
    }
    return out;
}

static std::set<std::string> found(const Result& r) {
    std::set<std::string> out;
    for (const auto& f : r.findings) out.insert(fs::path(f.file).filename().string() + ":" + std::to_string(f.line) + " " + kind_name(f.kind));
    return out;
}

static bool agree(const std::string& what, const std::set<std::string>& want, const Result& r) {
    const auto got = found(r);
    if (got == want && r.error.empty()) return true;
    ++failures;
    std::fprintf(stderr, "%s: %s\n", what.c_str(), r.error.c_str());
    for (const auto& w : want) if (!got.count(w)) std::fprintf(stderr, "  missed: %s\n", w.c_str());
    for (const auto& f : r.findings) std::fprintf(stderr, "  said %s:%d %s: %s | %s\n", fs::path(f.file).filename().c_str(), f.line, kind_name(f.kind), f.headline.c_str(), f.cost.c_str());
    return false;
}

struct Case {
    const char* name;
    const char* text;
};

static const Case kCases[] = {
    {"parameter", R"(#include <cstdio>
#include <vector>
long total(std::vector<int> v) {   // FLAW copy
    long sum = 0;
    for (int x : v) sum += x;
    return sum;
}
int main() {
    std::vector<int> v(1000, 1);
    long all = 0;
    for (int i = 0; i < 5; ++i) all += total(v);
    std::printf("%ld\n", all);
}
)"},
    {"parameter, by reference", R"(#include <cstdio>
#include <vector>
long total(const std::vector<int>& v) {
    long sum = 0;
    for (int x : v) sum += x;
    return sum;
}
int main() {
    std::vector<int> v(1000, 1);
    long all = 0;
    for (int i = 0; i < 5; ++i) all += total(v);
    std::printf("%ld\n", all);
}
)"},
    {"parameter it needs to change", R"(#include <algorithm>
#include <cstdio>
#include <vector>
int middle(std::vector<int> v) {   // its own copy, on purpose: the caller's stays as it is
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
int main() {
    std::vector<int> v = {5, 3, 9, 1, 7, 2, 8};
    std::printf("%d %d\n", middle(v), v[0]);
}
)"},
    {"parameter, with an index", R"(#include <cstdio>
#include <string>
#include <vector>
long total(std::vector<int> v) {   // FLAW copy
    long sum = 0;
    for (size_t i = 0; i < v.size(); ++i) sum += v[i];
    return sum;
}
int main() {
    std::vector<int> v(1000, 1);
    std::printf("%ld\n", total(v));
}
)"},
    {"two parameters", R"(#include <cstdio>
#include <vector>
long dot(std::vector<int> a, std::vector<int> b) {   // FLAW copy
    long sum = 0;
    for (size_t i = 0; i < a.size(); ++i) sum += a[i] * b[i];
    return sum;
}
int main() {
    std::vector<int> a(100, 1), b(100, 2);
    std::printf("%ld\n", dot(a, b));
}
)"},
    {"parameters it changes, each in its way", R"(#include <cstdio>
#include <vector>
int set(std::vector<int> v) { v[0] = 1; return v[0]; }
int add(std::vector<int> v) { v.push_back(1); return int(v.size()); }
int by_name(std::vector<int> v) { for (int& x : v) x = 7; return v[1]; }
int maybe(std::vector<int> v, bool now) { if (now) v[2]++; return v[2]; }   // not in this run, but it could
std::vector<int> more(std::vector<int> v) { return v; }
int into(std::vector<int> v) { int& first = v[0]; first = 3; return v[0]; }
int main() {
    std::vector<int> v(100, 5);
    std::printf("%d %d %d %d %zu %d\n", set(v), add(v), by_name(v), maybe(v, false), more(v).size(), into(v));
}
)"},
    {"recursion with a copy", R"(#include <cstdio>
#include <vector>
int sum_from(std::vector<int> v, size_t i) {   // FLAW copy
    return i == v.size() ? 0 : v[i] + sum_from(v, i + 1);
}
int main() {
    std::vector<int> v(20, 2);
    std::printf("%d\n", sum_from(v, 0));
}
)"},
    {"loop variable", R"(#include <cstdio>
#include <string>
#include <vector>
int main() {
    std::vector<std::string> words(10, "a word too long to be kept inside the string");
    size_t n = 0;
    for (auto w : words) n += w.size();   // FLAW copy
    std::printf("%zu\n", n);
}
)"},
    {"loop variable, by reference", R"(#include <cstdio>
#include <string>
#include <vector>
int main() {
    std::vector<std::string> words(10, "a word too long to be kept inside the string");
    size_t n = 0;
    for (const auto& w : words) n += w.size();
    for (auto w : words) { w += "!"; n += w.size(); }   // changed: the copy is needed
    std::printf("%zu\n", n);
}
)"},
    {"local copy", R"(#include <cstdio>
#include <vector>
int first(const std::vector<int>& v) {
    const std::vector<int> mine = v;   // FLAW copy
    return mine[0];
}
int main() {
    std::vector<int> v(500, 3);
    std::printf("%d\n", first(v));
}
)"},
    {"leak", R"(#include <cstdio>
int main() {
    int* a = new int[100];   // FLAW leak
    a[0] = 1;
    int* b = new int(2);
    std::printf("%d\n", a[0] + *b);
    delete b;
}
)"},
    {"no leak", R"(#include <cstdio>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>
std::vector<int> everywhere(50, 1);       // freed after main
static std::map<std::string, int> table;
int main() {
    int* a = new int[100];
    a[0] = 1;
    delete[] a;
    auto b = std::make_unique<int>(2);
    auto c = std::make_shared<std::string>("long enough to be on the heap, surely");
    table["one"] = 1;
    std::cout << a << *b << *c << table.size() << everywhere.size() << "\n";
    std::printf("%d\n", *b);
    std::puts("printf and puts keep a buffer until the end");
}
)"},
    {"columns", R"(#include <cstdio>
const int N = 128;
int grid[N][N];
int main() {
    long sum = 0;
    for (int col = 0; col < N; ++col)
        for (int row = 0; row < N; ++row)
            sum += grid[row][col];   // FLAW order
    std::printf("%ld\n", sum);
}
)"},
    {"rows", R"(#include <cstdio>
const int N = 128;
int grid[N][N];
int main() {
    long sum = 0;
    for (int row = 0; row < N; ++row)
        for (int col = 0; col < N; ++col)
            sum += grid[row][col];
    for (int again = 0; again < 3; ++again)
        for (int i = 0; i < N * N; i += 16)   // one int of each line: far apart, but in order
            sum += grid[0][i];
    std::printf("%ld\n", sum);
}
)"},
    {"a small grid by columns", R"(#include <cstdio>
int main() {   // all of it stays in L1: the order costs nothing
    int grid[32][32] = {};
    long sum = 0;
    for (int col = 0; col < 32; ++col)
        for (int row = 0; row < 32; ++row)
            sum += grid[row][col];
    std::printf("%ld\n", sum);
}
)"},
    {"vectors of vectors by columns", R"(#include <cstdio>
#include <vector>
int main() {
    const int rows = 600, columns = 40;
    std::vector<std::vector<int>> m(rows, std::vector<int>(columns, 1));
    long sum = 0;
    for (int col = 0; col < columns; ++col)
        for (int row = 0; row < rows; ++row)
            sum += m[row][col];   // FLAW order
    std::printf("%ld\n", sum);
}
)"},
    {"growing", R"(#include <cstdio>
#include <vector>
int main() {
    std::vector<int> v;
    for (int i = 0; i < 1000; ++i) v.push_back(i);   // FLAW grows
    std::printf("%zu\n", v.size());
}
)"},
    {"growing, announced", R"(#include <cstdio>
#include <vector>
int main() {
    std::vector<int> v;
    v.reserve(1000);
    for (int i = 0; i < 1000; ++i) v.push_back(i);
    std::printf("%zu\n", v.size());
}
)"},
    {"again and again", R"(#include <cstdio>
#include <vector>
int main() {
    long sum = 0;
    for (int i = 0; i < 300; ++i) {
        std::vector<int> part(50, i);   // FLAW again
        sum += part[7];
    }
    std::printf("%ld\n", sum);
}
)"},
    {"once, and reused", R"(#include <cstdio>
#include <vector>
int main() {
    long sum = 0;
    std::vector<int> part;
    for (int i = 0; i < 300; ++i) {
        part.assign(50, i);
        sum += part[7];
    }
    std::printf("%ld\n", sum);
}
)"},
    {"endl", R"(#include <iostream>
int main() {
    for (int i = 0; i < 30; ++i)
        std::cout << i << std::endl;   // FLAW endl
    std::cout << "the end" << std::endl;   // once: fine
}
)"},
    {"false sharing", R"(#include <atomic>
#include <cstdio>
#include <thread>
struct Both {
    std::atomic<int> a{0};
    std::atomic<int> b{0};
};
alignas(64) Both both;
int main() {
    std::thread t([] { for (int i = 0; i < 20000; ++i) ++both.a; }); for (int i = 0; i < 20000; ++i) ++both.b;   // FLAW sharing
    t.join();
    std::printf("%d\n", both.a + both.b);
}
)"},
    {"threads kept apart", R"(#include <atomic>
#include <cstdio>
#include <thread>
struct Both {
    alignas(64) std::atomic<int> a{0};
    alignas(64) std::atomic<int> b{0};
};
Both both;
int main() {
    std::thread t([] { for (int i = 0; i < 20000; ++i) ++both.a; });
    for (int i = 0; i < 20000; ++i) ++both.b;
    t.join();
    std::printf("%d\n", both.a + both.b);
}
)"},
    {"a hash table and a list", R"(#include <cstdio>
#include <list>
#include <unordered_map>
int main() {   // scattered by nature: nothing to accuse
    std::unordered_map<int, int> m;
    std::list<int> l;
    for (int i = 0; i < 2000; ++i) { m[i * 7919] = i; l.push_back(i); }
    long sum = 0;
    for (int i = 0; i < 2000; ++i) sum += m[i * 7919];
    for (int x : l) sum += x;
    std::printf("%ld\n", sum);
}
)"},
    {"a class of one's own, copied", R"(#include <cstdio>
#include <vector>
struct Picture {
    std::vector<int> dots = std::vector<int>(400, 1);
    int width = 20;
};
int dots_of(Picture p) { return int(p.dots.size()) + p.width; }   // FLAW copy
int main() {
    Picture p;
    std::printf("%d\n", dots_of(p) + dots_of(p));
}
)"},
};

static void test_cases(const fs::path& dir, const std::string& compiler) {
    for (const Case& c : kCases) {
        const std::vector<std::pair<std::string, std::string>> files = {{"main.cpp", c.text}};
        Result r = run(dir / "case", files, compiler);
        if (!agree(std::string(c.name) + " (" + compiler + ")", expected(files), r)) continue;
        for (const Finding& f : r.findings) {
            CHECK(!f.headline.empty() && !f.why.empty() && !f.advice.empty() && f.judgement != Judgement::Normal);
            CHECK(f.has_step() && f.show < r.replay->size());
        }
        // What can be fixed by itself: it still compiles, prints the same, and is not a flaw any more.
        if (r.findings.size() != 1 || r.findings[0].edits.empty()) continue;
        std::string text = c.text;
        CHECK(apply_edits(text, (dir / "case" / "main.cpp").string(), r.findings[0].edits) && text != c.text);
        Result fixed = run(dir / "case", {{"main.cpp", text}}, compiler);
        agree(std::string(c.name) + ", fixed (" + compiler + ")", {}, fixed);
        CHECK(fixed.output == r.output);
    }
}

static void test_judgements(const fs::path& dir, const std::string& compiler) {
    const Example* grid = nullptr;
    for (const auto& e : examples())
        if (std::string(e.folder) == "grid") grid = &e;
    if (!grid) return;
    Result r = run(dir / "grid", {{"grid.cpp", grid->files[0].text}}, compiler);
    if (!r.replay) return;
    std::array<uint64_t, 3> rows{}, columns{};
    for (const Miss& m : r.replay->misses()) {
        if (r.replay->what(m.ref).rfind("grid[", 0) != 0) continue;
        const std::string& fn = r.replay->function(m.ref);
        if (fn.find("rows") != std::string::npos) ++rows[size_t(m.reason.judgement())];
        if (fn.find("columns") != std::string::npos) ++columns[size_t(m.reason.judgement())];
    }
    CHECK(rows[0] >= 1000 && rows[1] + rows[2] < 30);      // one per line, and all of the line is used
    CHECK(columns[2] >= 15000 && columns[0] + columns[1] < 1100);
    CHECK(r.replay->loops().size() == 1);
    if (r.replay->loops().size() == 1) {
        const LoopOrder& l = r.replay->loops()[0];
        CHECK(l.jump == 512 && l.accesses == 16384 && l.slow > 15000 && l.slow_in_order <= 1030);
    }
}

static void test_examples(const fs::path& dir, const std::string& compiler) {
    const std::map<std::string, std::set<std::string>> want = {
        {"grid", {"grid.cpp:20 order"}},
        {"growing", {"growing.cpp:7 grows"}},
        {"copying", {"copying.cpp:5 copy"}},
    };
    for (const auto& e : examples()) {
        std::vector<std::pair<std::string, std::string>> files;
        for (const auto& f : e.files) files.push_back({f.name, f.text});
        auto it = want.find(e.folder);
        agree(std::string("example ") + e.folder + " (" + compiler + ")", it == want.end() ? std::set<std::string>{} : it->second, run(dir / e.folder, files, compiler, e.input));
    }
}

static void test_other_runs(const fs::path& dir, const std::string& compiler) {
    // After a crash, what is left on the heap says nothing.
    Result r = run(dir / "crash", {{"main.cpp", "int main() {\n    int* a = new int[9];\n    a[0] = 1;\n    int* p = nullptr;\n    *p = a[0];\n}\n"}}, compiler);
    agree("a crash", {}, r);
    // Only the program's own code was recorded: no library call is known, nothing may be made up.
    r = run(dir / "mine", {{"main.cpp", kCases[1].text}}, compiler, "", Record::OnlyMine);
    agree("only mine", {}, r);
    // A flaw in a second file, and its declaration in a header.
    r = run(dir / "two",
            {{"main.cpp", "#include \"sum.h\"\nint main() {\n    std::vector<int> v(300, 1);\n    return total(v) == 300 ? 0 : 1;\n}\n"},
             {"sum.cpp", "#include \"sum.h\"\nint total(std::vector<int> v) {   // FLAW copy\n    int s = 0;\n    for (int x : v) s += x;\n    return s;\n}\n"},
             {"sum.h", "#pragma once\n#include <vector>\nint total(std::vector<int> v);\n"}}, compiler);
    if (agree("two files", {"sum.cpp:2 copy"}, r)) {
        std::set<std::string> touched;
        for (const auto& e : r.findings[0].edits) touched.insert(fs::path(e.file).filename());
        CHECK((touched == std::set<std::string>{"sum.cpp", "sum.h"}));
        CHECK(r.findings[0].bytes == 1200 && r.findings[0].times == 1);
    }
}
#endif

int main() {
    test_reasons();
    test_read_only();
    test_edits();
#ifdef HEAPRAY_TRACE_TOOL
    if (std::system("clang-tidy --version > /dev/null 2>&1") != 0) {
        std::puts("clang-tidy is not installed: the flaws are not tested");
        return failures ? 1 : 77;
    }
    fs::path dir = fs::temp_directory_path() / ("heapray-advice-" + std::to_string(::getpid()));
    for (const std::string compiler : {"g++", "clang++"}) {
        test_cases(dir, compiler);
        test_judgements(dir, compiler);
        test_examples(dir, compiler);
        test_other_runs(dir, compiler);
    }
    fs::remove_all(dir);
#endif
    if (failures) return std::fprintf(stderr, "%d failures\n", failures), 1;
    std::puts("all advice tests passed");
}
