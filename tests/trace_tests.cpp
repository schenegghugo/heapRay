// Tests for the .hrt format and, when DynamoRIO is available, for the tracer itself.
// No framework: each CHECK prints the failing line and the run exits non-zero.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "heapray/trace.hpp"
#include "heapray/trace_pack.hpp"

namespace fs = std::filesystem;
using namespace heapray;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

static fs::path scratch_dir() {
    auto d = fs::temp_directory_path() / ("heapray_trace_tests_" + std::to_string(::getpid()));
    fs::create_directories(d);
    return d;
}

// ---- format round trip --------------------------------------------------------------------

static void write_sample(const fs::path& p) {
    TraceWriter w;
    CHECK(w.open(p));
    w.process(TraceProcess{4242, 1'700'000'000'000'000, "/tmp/hello", "box"});
    w.filter(TraceFilter{"main", {"hello", "libc"}});
    w.module(TraceModule{0, 0x400000, 0x2000, "/tmp/hello"});
    w.module(TraceModule{1, 0x7f0000000000, 0x200000, "/usr/lib64/libc.so.6"});
    MemoryRegion stack;
    stack.base = 0x7ffd00000000;
    stack.size = 0x21000;
    stack.prot = hrt::kProtRead | hrt::kProtWrite;
    stack.flags = hrt::kMapGrowsDown;
    stack.kind = RegionKind::Stack;
    stack.path = "[stack]";
    w.map(0, stack);
    w.thread_start(7);
    w.start(7, 0x401000, 0x7ffd0001fff8);
    std::vector<Ref> refs = {{0x401000, 3, RefKind::Instr},
                             {0x7ffd0000, 8, RefKind::Read},
                             {0x401003, 4, RefKind::Instr},
                             {0x404040, 4, RefKind::Write}};
    w.refs(7, refs);
    w.alloc(HeapAlloc{7, AllocKind::Calloc, 0x405010, 96, 0x401010});
    w.free(HeapFree{7, 0x405010, 0x401020});
    MemoryRegion heap;
    heap.base = 0x405000;
    heap.size = 0x21000;
    heap.prot = hrt::kProtRead | hrt::kProtWrite;
    heap.kind = RegionKind::Heap;
    w.map(7, heap);
    w.protect(7, 0x405000, 0x1000, hrt::kProtRead);
    w.unmap(7, 0x425000, 0x1000);
    SyscallEnter s;
    s.tid = 7;
    s.number = 1;
    s.args = {1, 0x404000, 13, 0, 0, 0};
    const char* text = "Hello World!\n";
    s.data.assign(text, text + 13);
    w.syscall_enter(s);
    w.syscall_exit(SyscallExit{7, 1, 13});
    w.module_unload(1);
    SyscallEnter ex;
    ex.tid = 7;
    ex.number = 231;   // exit_group never returns
    w.syscall_enter(ex);
    w.thread_end(7);
    CHECK(w.close());
}

static void test_round_trip(const fs::path& dir) {
    auto p = dir / "sample.hrt";
    write_sample(p);

    Trace t;
    std::string err;
    CHECK(load(t, p, &err));
    CHECK(err.empty());
    CHECK(t.process.pid == 4242);
    CHECK(t.process.exe == "/tmp/hello");
    CHECK(t.process.hostname == "box");
    CHECK(t.filter.start == "main" && t.filter.modules == (std::vector<std::string>{"hello", "libc"}));
    CHECK(t.start && t.start->tid == 7 && t.start->pc == 0x401000 && t.start->sp == 0x7ffd0001fff8);
    CHECK(t.heap.size() == 2);
    CHECK(t.heap.size() == 2 && !t.heap[0].is_free && t.heap[0].alloc.kind == AllocKind::Calloc &&
          t.heap[0].alloc.size == 96 && t.heap[0].alloc.caller == 0x401010 && t.heap[0].ref_index == 4);
    CHECK(t.heap.size() == 2 && t.heap[1].is_free && t.heap[1].alloc.addr == 0x405010);
    CHECK(t.modules.size() == 2);
    CHECK(t.threads == std::vector<uint32_t>{7});
    CHECK(t.refs.size() == 4);
    CHECK(t.refs[1].kind == RefKind::Read && t.refs[1].addr == 0x7ffd0000 && t.refs[1].size == 8);
    CHECK(t.refs[3].kind == RefKind::Write && t.refs[3].tid == 7);
    CHECK(t.module_of(0x401003) && t.module_of(0x401003)->id == 0);
    CHECK(t.module_of(0x7f0000001000) && t.module_of(0x7f0000001000)->path == "/usr/lib64/libc.so.6");
    CHECK(t.module_of(0x10) == nullptr);

    CHECK(t.syscalls.size() == 2);
    CHECK(t.syscalls[0].enter.number == 1);
    CHECK(std::string(t.syscalls[0].enter.data.begin(), t.syscalls[0].enter.data.end()) == "Hello World!\n");
    CHECK(t.syscalls[0].result && *t.syscalls[0].result == 13);
    CHECK(t.syscalls[0].ref_index == 4);
    CHECK(!t.syscalls[1].result);
    CHECK(std::string(syscall_name(231)) == "exit_group");

    CHECK(t.memory.size() == 4);
    CHECK(t.memory[0].tid == 0 && t.memory[0].ref_index == 0);
    CHECK(t.memory[0].region.path == "[stack]" && t.memory[0].region.flags == hrt::kMapGrowsDown);
    CHECK(t.memory[1].type == TraceMemoryEvent::Type::Map && t.memory[1].region.kind == RegionKind::Heap);
    CHECK(t.memory[1].ref_index == 4);
    CHECK(t.memory[2].type == TraceMemoryEvent::Type::Protect && t.memory[2].region.prot == hrt::kProtRead);
    CHECK(t.memory[3].type == TraceMemoryEvent::Type::Unmap);

    CHECK(t.memory_at(0).regions().size() == 1);   // the heap appears after the refs
    auto end = t.memory_at(t.refs.size()).regions();
    CHECK(end.size() == 3);   // read-only heap page, the rest of the heap, the stack
    CHECK(end.size() == 3 && end[0].prot == hrt::kProtRead && end[1].base == 0x406000 &&
          end[1].end() == 0x425000 && end[2].kind == RegionKind::Stack);
}

static void test_memory_map() {
    using hrt::kProtRead;
    using hrt::kProtWrite;
    MemoryMap m;
    MemoryRegion lib;
    lib.base = 0x10000;
    lib.size = 0x5000;
    lib.prot = kProtRead;
    lib.kind = RegionKind::File;
    lib.path = "/lib/libx.so";
    m.map(lib);

    // A protect in the middle splits the region in three; offsets follow the file.
    m.protect(0x11000, 0x1000, kProtRead | kProtWrite);
    auto r = m.regions();
    CHECK(r.size() == 3);
    CHECK(r.size() == 3 && r[1].base == 0x11000 && r[1].size == 0x1000 && r[1].offset == 0x1000 &&
          r[1].prot == (kProtRead | kProtWrite) && r[1].path == "/lib/libx.so");
    CHECK(r.size() == 3 && r[2].base == 0x12000 && r[2].offset == 0x2000 && r[2].prot == kProtRead);

    // An unmap that covers parts of two regions.
    m.unmap(0x11800, 0x1000);
    r = m.regions();
    CHECK(r.size() == 3 && r[1].end() == 0x11800 && r[2].base == 0x12800 && r[2].offset == 0x2800);
    CHECK(m.find(0x11fff) == nullptr);
    CHECK(m.find(0x12800) && m.find(0x12800)->offset == 0x2800);

    // A map replaces what it covers (MAP_FIXED).
    MemoryRegion anon;
    anon.base = 0x10800;
    anon.size = 0x3000;
    anon.prot = kProtRead | kProtWrite;
    m.map(anon);
    r = m.regions();
    CHECK(r.size() == 3 && r[0].end() == 0x10800 && r[1].base == 0x10800 && r[1].kind == RegionKind::Anon &&
          r[2].base == 0x13800 && r[2].offset == 0x3800);
    CHECK(m.find(0x14fff) && m.find(0x15000) == nullptr);

    // The main stack grows down: addresses just below it belong to it, but not far below.
    MemoryRegion stack;
    stack.base = 0x7ffd00000000;
    stack.size = 0x21000;
    stack.flags = hrt::kMapGrowsDown;
    stack.kind = RegionKind::Stack;
    m.map(stack);
    CHECK(m.find(stack.base - 0x3000) && m.find(stack.base - 0x3000)->kind == RegionKind::Stack);
    CHECK(m.find(stack.base - MemoryMap::kStackGrowth - 1) == nullptr);
    CHECK(m.find(stack.end()) == nullptr);
}

static bool same(const hrt::RawRef& a, const hrt::RawRef& b) {
    return a.addr == b.addr && a.size == b.size && a.kind == b.kind;
}

static bool round_trips(const std::vector<hrt::RawRef>& in, size_t* packed_bytes = nullptr) {
    std::vector<uint8_t> buf(in.size() * hrt::kMaxPackedRefBytes);
    size_t n = hrt::pack_refs(in.data(), uint32_t(in.size()), buf.data());
    if (packed_bytes) *packed_bytes = n;
    if (n > in.size() * sizeof(hrt::RawRef)) return false;   // never larger than raw
    std::vector<hrt::RawRef> out(in.size());
    if (!hrt::unpack_refs(buf.data(), buf.data() + n, uint32_t(in.size()), out.data())) return false;
    for (size_t i = 0; i < in.size(); ++i)
        if (!same(in[i], out[i])) return false;
    return true;
}

static void test_packing() {
    using namespace hrt;
    // Edge cases: sequential and backward pcs, the largest jumps and addresses, sizes that do
    // not fit in the header (0, 64, 512, 2^32-1), the same pc repeated (an expanded rep movs).
    std::vector<RawRef> edge = {
        {0x401000, 3, kInstr},           {0x401003, 4, kInstr},        {0x7ffd0010, 8, kRead},
        {0x7ffd0008, 8, kWrite},         {0x401007, 15, kInstr},       {0x400000, 1, kInstr},
        {0xffffffffffffffff, 1, kInstr}, {0, 2, kInstr},               {0xffffffffffffff00, 64, kRead},
        {0, 0, kWrite},                  {0x10, 512, kWrite},          {0x401000, 0, kInstr},
        {0x401000, 40, kInstr},          {0x7f0000000000, 0xffffffff, kRead},
        {0x402000, 2, kInstr},           {0x402000, 2, kInstr},        {0x402000, 2, kInstr},
        // Calls and returns (version 5), including lengths that need a varint.
        {0x402002, 5, kInstr | kRefCall},  {0x7ffd0000, 8, kWrite},      {0x403000, 1, kInstr | kRefReturn},
        {0x402007, 15, kInstr | kRefCall}, {0x402016, 16, kInstr | kRefReturn}, {0x500000, 0, kInstr | kRefCall},
    };
    CHECK(round_trips(edge));
    CHECK(round_trips({}));

    // Something like real code: mostly straight-line instructions with nearby stack accesses.
    std::vector<RawRef> code;
    uint64_t pc = 0x401000, sp = 0x7ffd1234f000, x = 12345;
    for (int i = 0; i < 4096; ++i) {
        x = x * 6364136223846793005ull + 1442695040888963407ull;
        uint32_t len = 1 + uint32_t((x >> 33) % 7);
        if ((x >> 40) % 10 == 0) pc += ((x >> 20) % 400) - 200;   // a branch
        code.push_back({pc, len, kInstr});
        pc += len;
        if ((x >> 45) % 3 == 0) code.push_back({sp - ((x >> 50) % 256), 8, uint32_t(kRead + (x >> 61) % 2)});
    }
    size_t bytes = 0;
    CHECK(round_trips(code, &bytes));
    CHECK(bytes * 4 < code.size() * sizeof(RawRef));   // at least 4 times smaller

    // Random everything, including kinds and sizes.
    std::vector<RawRef> noise;
    for (int i = 0; i < 20000; ++i) {
        x = x * 6364136223846793005ull + 1442695040888963407ull;
        uint32_t kind = uint32_t((x >> 3) % 3);
        if (kind == kInstr && (x >> 9) % 4 == 1) kind |= kRefCall;
        if (kind == kInstr && (x >> 9) % 4 == 2) kind |= kRefReturn;
        noise.push_back({x, uint32_t(x >> 7) >> (x % 32), kind});
    }
    CHECK(round_trips(noise));

    // Malformed input: every truncation, an extra byte, a bad kind, an overlong varint.
    std::vector<uint8_t> buf(edge.size() * kMaxPackedRefBytes + 1);
    size_t n = pack_refs(edge.data(), uint32_t(edge.size()), buf.data());
    std::vector<RawRef> out(edge.size());
    bool all_rejected = true;
    for (size_t cut = 0; cut < n; ++cut)
        if (unpack_refs(buf.data(), buf.data() + cut, uint32_t(edge.size()), out.data())) all_rejected = false;
    CHECK(all_rejected);
    buf[n] = 0x04;
    CHECK(!unpack_refs(buf.data(), buf.data() + n + 1, uint32_t(edge.size()), out.data()));
    uint8_t bad_kind[] = {0x03};
    CHECK(!unpack_refs(bad_kind, bad_kind + 1, 1, out.data()));
    uint8_t overlong[] = {0x01, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01};
    CHECK(!unpack_refs(overlong, overlong + sizeof overlong, 1, out.data()));
}

static void test_module_names() {
    CHECK(module_name_matches("libc", "/usr/lib64/libc.so.6"));
    CHECK(module_name_matches("libc.so.6", "/usr/lib64/libc.so.6"));
    CHECK(module_name_matches("hello", "/tmp/hello"));
    CHECK(!module_name_matches("lib", "/usr/lib64/libc.so.6"));
    CHECK(!module_name_matches("libc", "/usr/lib64/libcrypt.so.2"));
    CHECK(!module_name_matches("hell", "/tmp/hello"));
    CHECK(!module_name_matches("", "/tmp/hello"));
}

static void test_reads_version_1(const fs::path& dir) {
    // Version 1 traces have no region records; the reader still accepts them.
    TraceWriter w;
    CHECK(w.open(dir / "v1.hrt"));
    w.process(TraceProcess{1, 0, "/tmp/a", "box"});
    w.thread_start(1);
    CHECK(w.close());
    std::fstream f(dir / "v1.hrt", std::ios::in | std::ios::out | std::ios::binary);
    f.seekp(8);
    uint32_t one = 1;
    f.write(reinterpret_cast<const char*>(&one), 4);
    f.close();
    Trace t;
    std::string err;
    CHECK(load(t, dir / "v1.hrt", &err));
    CHECK(t.memory.empty() && t.threads.size() == 1);
}

static void test_rejects_bad_files(const fs::path& dir) {
    auto good = dir / "sample.hrt";
    std::ifstream in(good, std::ios::binary);
    std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    Trace t;
    std::string err;

    // Every truncation inside a record must fail; cutting exactly between records is valid.
    int rejected = 0;
    for (size_t n = 12; n < bytes.size(); ++n) {
        std::ofstream(dir / "cut.hrt", std::ios::binary).write(bytes.data(), std::streamsize(n));
        if (!load(t, dir / "cut.hrt", &err)) ++rejected;
    }
    CHECK(rejected > 0);
    CHECK(rejected < int(bytes.size() - 12));

    std::string bad = bytes;
    bad[0] = 'X';
    std::ofstream(dir / "magic.hrt", std::ios::binary) << bad;
    CHECK(!load(t, dir / "magic.hrt", &err));
    CHECK(err.find("not a heapRay trace") != std::string::npos);

    bad = bytes;
    bad[8] = 99;   // version
    std::ofstream(dir / "version.hrt", std::ios::binary) << bad;
    CHECK(!load(t, dir / "version.hrt", &err));

    bad = bytes;
    bad[12] = 77;   // type of the first record
    std::ofstream(dir / "type.hrt", std::ios::binary) << bad;
    CHECK(!load(t, dir / "type.hrt", &err));

    CHECK(!load(t, dir / "missing.hrt", &err));
}

// ---- the real tracer ----------------------------------------------------------------------

#ifdef HEAPRAY_TRACE_TOOL
static const std::string kFixtureName = fs::path(HEAPRAY_FIXTURE).filename().string();

// Runs the fixture under heapray-trace with `options`; returns the exit code and the output.
static int run_tracer(const fs::path& out, const std::string& options, std::string* log) {
    auto log_path = out.string() + ".log";
    std::string cmd = std::string("\"") + HEAPRAY_TRACE_TOOL + "\" -o \"" + out.string() + "\" " + options + " -- \"" +
                      HEAPRAY_FIXTURE + "\" > \"" + log_path + "\" 2>&1";
    int rc = std::system(cmd.c_str());
    std::ifstream in(log_path);
    *log = std::string{std::istreambuf_iterator<char>(in), {}};
    return rc;
}

static bool trace_fixture(const fs::path& out, const std::string& options, Trace& t) {
    std::string log, err;
    int rc = run_tracer(out, options, &log);
    CHECK(rc == 0);
    if (rc != 0) { std::fprintf(stderr, "%s\n", log.c_str()); return false; }
    bool ok = load(t, out, &err);
    CHECK(ok);
    if (!ok) std::fprintf(stderr, "%s\n", err.c_str());
    return ok;
}

// The fixture's write(), whose data says where its stores went.
static const TraceSyscall* fixture_write(const Trace& t) {
    const TraceSyscall* wr = nullptr;
    for (const auto& s : t.syscalls)
        if (s.enter.number == 1 && s.enter.args[0] == 1) wr = &s;
    return wr;
}

static uint64_t address_after(const TraceSyscall& wr, const char* key) {
    std::string text(wr.enter.data.begin(), wr.enter.data.end());
    auto at = text.find(key);
    return at == std::string::npos ? 0 : std::strtoull(text.c_str() + at + std::strlen(key), nullptr, 16);
}

static size_t stores_to(const Trace& t, uint64_t addr, uint64_t bytes) {
    size_t n = 0;
    for (const auto& r : t.refs) n += r.kind == RefKind::Write && r.addr >= addr && r.addr < addr + bytes;
    return n;
}

static size_t test_tracer(const fs::path& dir) {
    auto out = dir / "stores.hrt";
    Trace t;
    if (!trace_fixture(out, "", t)) return 0;
    CHECK(t.filter.empty() && !t.start);

    CHECK(fs::path(t.process.exe).filename() == fs::path(HEAPRAY_FIXTURE).filename());
    CHECK(!t.threads.empty());
    CHECK(t.refs.size() > 10'000);   // the loader and libc start-up alone run far more than this
    CHECK(fs::file_size(out) * 4 < t.refs.size() * sizeof(hrt::RawRef));   // packed

    // Calls and returns are marked; the fixture's two malloc blocks are recorded with their
    // sizes, from the fixture's own code, and freed.
    size_t calls = 0, returns = 0;
    for (const auto& r : t.refs) calls += r.is_call(), returns += r.is_return();
    CHECK(calls > 1000 && returns > 1000);
    const TraceModule* exe = nullptr;
    for (const auto& m : t.modules)
        if (fs::path(m.path).filename() == kFixtureName) exe = &m;
    size_t fixture_allocs = 0, fixture_frees = 0;
    for (const auto& h : t.heap) {
        bool from_fixture = exe && exe->contains(h.alloc.caller);
        if (!h.is_free && from_fixture && (h.alloc.size == 64 || h.alloc.size == 1 << 20)) ++fixture_allocs;
        if (h.is_free && from_fixture) ++fixture_frees;
    }
    CHECK(fixture_allocs == 2);
    CHECK(fixture_frees == 2);

    const TraceSyscall* wr = fixture_write(t);
    CHECK(wr != nullptr);
    if (!wr) return 0;
    std::string text(wr->enter.data.begin(), wr->enter.data.end());
    CHECK(text.rfind("g_array=0x", 0) == 0);
    CHECK(wr->result && *wr->result == int64_t(text.size()));
    uint64_t array = address_after(*wr, "g_array=");
    uint64_t local = address_after(*wr, "stack="), small = address_after(*wr, "heap="), big = address_after(*wr, "mmap=");
    CHECK(array != 0 && local != 0 && small != 0 && big != 0);

    // Exactly 64 four-byte stores to g_array, in order, all made by the fixture's own code.
    std::vector<uint64_t> stores;
    uint64_t last_pc = 0;
    bool from_fixture = true;
    for (const auto& r : t.refs) {
        if (r.kind == RefKind::Instr) { last_pc = r.addr; continue; }
        if (r.kind != RefKind::Write || r.addr < array || r.addr >= array + 64 * 4) continue;
        stores.push_back(r.addr);
        CHECK(r.size == 4);
        const TraceModule* m = t.module_of(last_pc);
        if (!m || fs::path(m->path).filename() != kFixtureName) from_fixture = false;
    }
    CHECK(stores.size() == 64);
    for (size_t i = 0; i < stores.size(); ++i) CHECK(stores[i] == array + 4 * i);
    CHECK(from_fixture);

    // The stores come before the write; the process ends with exit_group, which never returns.
    CHECK(!t.syscalls.empty() && t.syscalls.back().enter.number == 231 && !t.syscalls.back().result);
    CHECK(wr->ref_index > 0);

    // Memory regions: a start-up snapshot with the program and its stack, none of DynamoRIO's
    // own memory, and each store target in the kind of region it should be, at the moment of
    // the store.
    bool snapshot_stack = false, snapshot_exe = false, dr_visible = false;
    for (const auto& e : t.memory) {
        if (e.tid == 0 && e.region.kind == RegionKind::Stack && (e.region.flags & hrt::kMapGrowsDown))
            snapshot_stack = true;
        if (e.tid == 0 && fs::path(e.region.path).filename() == fs::path(HEAPRAY_FIXTURE).filename())
            snapshot_exe = true;
        if (e.region.path.find("dynamorio") != std::string::npos ||
            e.region.path.find("heapray_client") != std::string::npos)
            dr_visible = true;
    }
    CHECK(snapshot_stack);
    CHECK(snapshot_exe);
    CHECK(!dr_visible);

    struct Target {
        const char* name;
        uint64_t addr;
        size_t stores = 0;
        bool right_kind = true;
    } targets[] = {{"g_array", array}, {"stack", local}, {"heap", small}, {"mmap", big}};
    MemoryMap mem;
    size_t next_event = 0;
    for (size_t i = 0; i < t.refs.size(); ++i) {
        while (next_event < t.memory.size() && t.memory[next_event].ref_index <= i) t.memory[next_event++].apply(mem);
        const auto& r = t.refs[i];
        if (r.kind != RefKind::Write) continue;
        for (auto& tg : targets) {
            if (r.addr < tg.addr || r.addr >= tg.addr + 16 * 4) continue;
            ++tg.stores;
            const MemoryRegion* g = mem.find(r.addr);
            const TraceModule* m = t.module_of(r.addr);
            bool ok = false;
            if (!g) ok = false;
            else if (tg.addr == array)
                ok = (g->prot & hrt::kProtWrite) && m && fs::path(m->path).filename() == fs::path(HEAPRAY_FIXTURE).filename();
            else if (tg.addr == local) ok = g->kind == RegionKind::Stack;
            else if (tg.addr == small) ok = g->kind == RegionKind::Heap;
            else ok = g->kind == RegionKind::Anon && !m;
            if (!ok) tg.right_kind = false;
        }
    }
    for (const auto& tg : targets) {
        if (tg.stores >= 16 && tg.right_kind) continue;
        std::fprintf(stderr, "region check failed for %s at 0x%llx: %zu stores\n", tg.name,
                     static_cast<unsigned long long>(tg.addr), tg.stores);
        CHECK(false);
    }

    // Every instruction lies inside a known module (or a vdso/JIT page we may not know).
    size_t in_module = 0, instrs = 0;
    for (const auto& r : t.refs)
        if (r.kind == RefKind::Instr) { ++instrs; if (t.module_of(r.addr)) ++in_module; }
    CHECK(in_module * 100 >= instrs * 99);
    return t.refs.size();
}

static void test_filters(const fs::path& dir, size_t unfiltered_refs) {
    // --from main: the trace starts at main's first instruction, with none of the loader's
    // work, but the address space is still complete.
    {
        Trace t;
        // Stops at the return of main: nothing of exit() after it.
        Trace whole, cut;
        if (trace_fixture(dir / "whole.hrt", "--from main", whole) && trace_fixture(dir / "cut.hrt", "--from main --until-return", cut)) {
            CHECK(!cut.refs.empty() && cut.refs.size() < whole.refs.size());
            // The end: main's ret, its load of the return address, and the one instruction there.
            size_t n = cut.refs.size();
            CHECK(n > 3 && cut.refs[n - 3].is_return() && cut.refs[n - 2].kind == RefKind::Read &&
                  cut.refs[n - 1].kind == RefKind::Instr);
        }
        if (trace_fixture(dir / "from_main.hrt", "--from main", t)) {
            CHECK(t.filter.start == "main" && t.filter.modules.empty());
            CHECK(t.start.has_value());
            const TraceModule* m = t.start ? t.module_of(t.start->pc) : nullptr;
            CHECK(m && fs::path(m->path).filename() == kFixtureName);
            CHECK(!t.refs.empty() && t.refs[0].kind == RefKind::Instr && t.start && t.refs[0].addr == t.start->pc);
            CHECK(t.refs.size() * 10 < unfiltered_refs);
            for (const auto& s : t.syscalls) CHECK(s.enter.number != 158);   // arch_prctl: loader only
            const TraceSyscall* wr = fixture_write(t);
            CHECK(wr && stores_to(t, address_after(*wr, "g_array="), 64 * 4) == 64);
            bool snapshot = false, heap = false;
            for (const auto& e : t.memory) {
                snapshot |= e.tid == 0;
                heap |= e.region.kind == RegionKind::Heap;
            }
            CHECK(snapshot && heap);
        }
    }

    // --modules: only the fixture's own instructions, but every syscall, libc's write included.
    {
        Trace t;
        if (trace_fixture(dir / "only_fixture.hrt", "--modules " + kFixtureName, t)) {
            CHECK(t.filter.modules == std::vector<std::string>{kFixtureName} && !t.start);
            bool all_in_fixture = true;
            for (const auto& r : t.refs) {
                if (r.kind != RefKind::Instr) continue;
                const TraceModule* m = t.module_of(r.addr);
                if (!m || fs::path(m->path).filename() != kFixtureName) all_in_fixture = false;
            }
            CHECK(all_in_fixture);
            CHECK(!t.refs.empty());
            const TraceSyscall* wr = fixture_write(t);
            CHECK(wr && stores_to(t, address_after(*wr, "g_array="), 64 * 4) == 64);
        }
    }

    // An unknown start symbol is an error, not an empty trace.
    {
        std::string log;
        CHECK(run_tracer(dir / "bad.hrt", "--from no_such_symbol_xyz", &log) != 0);
        CHECK(log.find("no symbol no_such_symbol_xyz") != std::string::npos);
    }

    // An IFUNC's address is its resolver, which the loader runs early: refused. glibc's strlen
    // is an IFUNC on x86-64.
    {
        std::string log;
        CHECK(run_tracer(dir / "ifunc.hrt", "--from libc!strlen", &log) != 0);
        CHECK(log.find("IFUNC") != std::string::npos);
    }
}
#endif

int main() {
    auto dir = scratch_dir();
    test_round_trip(dir);
    test_rejects_bad_files(dir);
    test_memory_map();
    test_reads_version_1(dir);
    test_module_names();
    test_packing();
#ifdef HEAPRAY_TRACE_TOOL
    test_filters(dir, test_tracer(dir));
#else
    std::puts("DynamoRIO not found: tracer test skipped");
#endif
    fs::remove_all(dir);
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::puts("all trace tests passed");
    return 0;
}
