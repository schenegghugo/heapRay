// Tests for the viewer's model: the replay (outcomes, names, seeking) and the map layout.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#include "heapray/map_layout.hpp"
#include "heapray/replay.hpp"

namespace fs = std::filesystem;
using namespace heapray;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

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

// Small caches, so that a small program evicts lines: L1 8 sets x 2, L2 16 x 4, L3 64 x 8.
static Machine small_machine(int cores) {
    Machine m;
    m.hostname = "small";
    uint32_t sys = m.add(kNoParent, Kind::System, "system");
    PackageInfo p;
    p.vendor = "AuthenticAMD";
    p.brand = "small CPU";
    p.family = Fact<uint32_t>::of(0x19, Source::Decoded);
    uint32_t pkg = m.add(sys, Kind::Package, "package", p);
    std::vector<uint32_t> all;
    for (int i = 0; i < cores; ++i) all.push_back(uint32_t(i));
    for (int i = 0; i < cores; ++i) {
        uint32_t core = m.add(pkg, Kind::Core, "core", CoreInfo{uint32_t(i), {}, {}, {}});
        m.add(core, Kind::Thread, "cpu", ThreadInfo{uint32_t(i)});
        m.add(core, Kind::Cache, "L1d", cache(1, CacheType::Data, 8, 2, {uint32_t(i)}));
        m.add(core, Kind::Cache, "L1i", cache(1, CacheType::Instruction, 8, 2, {uint32_t(i)}));
        m.add(core, Kind::Cache, "L2", cache(2, CacheType::Unified, 16, 4, {uint32_t(i)}));
    }
    m.add(pkg, Kind::Cache, "L3", cache(3, CacheType::Unified, 64, 8, all));
    MemoryInfo mi;
    mi.total_bytes = Fact<uint64_t>::of(8ull << 30, Source::Reported);
    m.add(sys, Kind::Memory, "RAM", mi);
    StorageInfo si;
    si.device = "nvme0n1";
    si.size_bytes = 1ull << 40;
    m.add(sys, Kind::Storage, "nvme0n1", si);
    return m;
}

static bool overlaps(const Rect& a, const Rect& b) {
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}
static bool inside(const Rect& in, const Rect& out) {
    return in.x >= out.x && in.y >= out.y && in.right() <= out.right() && in.bottom() <= out.bottom();
}

static void test_layout() {
    Machine m = small_machine(6);
    for (int core = 0; core < 6; ++core) {   // the one that runs is drawn large, the others are tiles
        MapLayout l = layout_machine(m, core);
        CHECK(l.ram_box() >= 0);
        int cores = 0, idle = 0;
        for (const auto& b : l.boxes) cores += b.kind == Kind::Core, idle += b.idle;
        CHECK(cores == 6 && idle == 5);
        const int c = l.core_box(core);
        CHECK(c >= 0 && !l.boxes[size_t(c)].idle);
        int l1d = l.cache_box(core, 1), l1i = l.cache_box(core, 1, true), l2 = l.cache_box(core, 2), l3 = l.cache_box(core, 3);
        CHECK(l1d >= 0 && l1i >= 0 && l2 >= 0 && l3 >= 0 && l1d != l1i);
        if (c < 0 || l1d < 0 || l1i < 0 || l2 < 0 || l3 < 0) continue;
        CHECK(inside(l.boxes[size_t(l1d)].rect, l.boxes[size_t(c)].rect));
        CHECK(inside(l.boxes[size_t(l2)].rect, l.boxes[size_t(c)].rect));
        CHECK(!overlaps(l.boxes[size_t(l1d)].rect, l.boxes[size_t(l1i)].rect));
        CHECK(!overlaps(l.boxes[size_t(l1d)].rect, l.boxes[size_t(l2)].rect));
        CHECK(l.boxes[size_t(l1d)].label == "L1 data" && l.boxes[size_t(l2)].more.find("4 ways") != std::string::npos);
        // An idle core has a place but no caches.
        const int other = (core + 1) % 6;
        CHECK(l.core_box(other) >= 0 && l.cache_box(other, 1) == -1);
        // Cores do not overlap each other, the L3 or RAM, and the gutter crosses none of them.
        for (size_t i = 0; i < l.boxes.size(); ++i) {
            const MapBox& a = l.boxes[i];
            if (a.kind == Kind::Core) CHECK(l.gutter_x <= a.rect.x || l.gutter_x >= a.rect.right());
            for (size_t j = i + 1; j < l.boxes.size(); ++j) {
                const MapBox& b = l.boxes[j];
                bool siblings = (a.kind == Kind::Core && b.kind == Kind::Core) || (a.kind == Kind::Core && int(j) == l3) ||
                                (a.kind == Kind::Package && b.kind == Kind::Memory) || (a.kind == Kind::Memory && b.kind == Kind::Storage);
                if (siblings) CHECK(!overlaps(a.rect, b.rect));
            }
        }
        for (const auto& b : l.boxes) CHECK(inside(b.rect, l.bounds));
        CHECK(!overlaps(l.nowhere, l.boxes[size_t(l.ram_box())].rect) && inside(l.nowhere, l.bounds));
        CHECK(l.box_of(9999) == -1);
    }
    // Two cores take part: both large, side by side.
    MapLayout two = layout_machine(m, 1, 4);
    CHECK(two.cache_box(1, 1) >= 0 && two.cache_box(4, 1) >= 0 && two.cache_box(0, 1) == -1);
    CHECK(!overlaps(two.boxes[size_t(two.core_box(1))].rect, two.boxes[size_t(two.core_box(4))].rect));
    CHECK(size_text(32 << 10) == "32 KiB" && size_text(96ull << 20) == "96 MiB");
}

static Machine detailed_machine(int sticks, bool tlbs) {
    Machine m = small_machine(2);
    uint32_t ram_id = 0;
    std::vector<uint32_t> cores;
    for (const auto& c : m.components) {
        if (c.kind == Kind::Memory) ram_id = c.id;
        if (c.kind == Kind::Core) cores.push_back(c.id);
    }
    for (int i = 0; i < sticks; ++i) {
        DimmInfo d;
        d.slot = "DIMM_" + std::string(1, char('A' + i % 2)) + std::to_string(i / 2 + 1);
        d.size_bytes = 8ull << 30;
        d.ddr = "DDR4";
        d.configured_mts = 3200;
        d.channel = Fact<char>::of(char('A' + i % 2), Source::Inferred);
        m.add(ram_id, Kind::Dimm, d.slot, d);
    }
    if (tlbs)
        for (uint32_t core : cores)
            for (int k = 0; k < 4; ++k) {
                TlbInfo t;
                t.level = uint8_t(1 + k / 2);
                t.type = k % 2 ? CacheType::Instruction : CacheType::Data;
                t.page_sizes = "4K";
                t.entries = Fact<uint32_t>::of(64, Source::Decoded);
                m.add(core, Kind::Tlb, "TLB", t);
                t.page_sizes = "2M/4M";   // not drawn
                m.add(core, Kind::Tlb, "TLB", t);
            }
    return m;
}

// Sticks and TLBs: inside their box, apart from each other.
static void test_layout_details(int sticks, bool tlbs) {
    MapLayout l = layout_machine(detailed_machine(sticks, tlbs), 1);
    const Rect ram = l.boxes[size_t(l.ram_box())].rect;
    std::vector<size_t> inner;
    for (size_t i = 0; i < l.boxes.size(); ++i) {
        const MapBox& b = l.boxes[i];
        if (b.kind == Kind::Dimm) CHECK(inside(b.rect, ram));
        if (b.kind == Kind::Tlb)
            for (const auto& c : l.boxes)
                if (c.kind == Kind::Core && c.core == b.core) CHECK(inside(b.rect, c.rect));
        if (b.kind == Kind::Dimm || b.kind == Kind::Tlb || b.kind == Kind::Cache) inner.push_back(i);
    }
    for (size_t i = 0; i < inner.size(); ++i)
        for (size_t j = i + 1; j < inner.size(); ++j) CHECK(!overlaps(l.boxes[inner[i]].rect, l.boxes[inner[j]].rect));
    CHECK(l.dimm_boxes().size() == size_t(sticks));
    CHECK((l.illustrated_dimm(0x12345678) >= 0) == (sticks > 0));
    if (sticks == 4) {   // every stick gets a turn, and neighbours go to different channels
        std::vector<bool> used(l.boxes.size());
        for (uint64_t a = 0; a < 1 << 16; a += 256) used[size_t(l.illustrated_dimm(a))] = true;
        for (int i : l.dimm_boxes()) CHECK(used[size_t(i)]);
        CHECK(l.boxes[size_t(l.illustrated_dimm(0))].channel != l.boxes[size_t(l.illustrated_dimm(256))].channel);
    }
    CHECK((l.tlb_box(1, 1, false) >= 0) == tlbs);
    if (tlbs) CHECK(l.tlb_box(1, 2, true) >= 0 && l.tlb_box(1, 2, true) != l.tlb_box(1, 2, false));
}

#ifdef HEAPRAY_TRACE_TOOL
static int marker_line(const std::string& name) {
    std::ifstream f(HEAPRAY_VARS_SOURCE);
    std::string line;
    for (int n = 1; std::getline(f, line); ++n)
        if (line.find("// @" + name) != std::string::npos) return n;
    return -1;
}

// `a` (the replay) may have caches that `b` (fresh) has not built yet, as caches are built at a
// thread's first access: those must be empty.
static bool same_lines(const Simulator& a, const Simulator& b) {
    if (a.caches().size() < b.caches().size()) return false;
    for (size_t c = b.caches().size(); c < a.caches().size(); ++c)
        for (const auto& l : a.lines(uint8_t(c)))
            if (l.valid) return false;
    for (size_t c = 0; c < b.caches().size(); ++c) {
        auto x = a.lines(uint8_t(c)), y = b.lines(uint8_t(c));
        if (x.size() != y.size()) return false;
        for (size_t i = 0; i < x.size(); ++i)
            if (x[i].valid != y[i].valid || (x[i].valid && (x[i].tag != y[i].tag || x[i].dirty != y[i].dirty || x[i].stamp != y[i].stamp)))
                return false;
    }
    return true;
}

static void test_replay(const fs::path& dir) {
    auto trace = dir / "vars.hrt";
    std::string fixture = HEAPRAY_VARS_FIXTURE;
    std::string cmd = std::string("\"") + HEAPRAY_TRACE_TOOL + "\" -o \"" + trace.string() + "\" --from main -- \"" + fixture +
                      "\" > /dev/null 2>&1";
    CHECK(std::system(cmd.c_str()) == 0);

    Machine m = small_machine(2);
    ReplayOptions opts;
    opts.snapshot_every = 256;   // many snapshots, to test going back through them
    Replay r;
    std::string err;
    CHECK(r.open(trace.string(), m, opts, &err));
    if (!err.empty()) std::fprintf(stderr, "  %s\n", err.c_str());
    CHECK(r.size() > 1000);
    CHECK(r.position() == 0);

    // Names and lines: the store to x, on its line, in main.
    int store_x = marker_line("store_x");
    uint32_t x_id = kNone;
    for (uint32_t i = 0; i < r.followed().size(); ++i)
        if (r.followed()[i].name == "x" && r.followed()[i].scope == "main") x_id = i;
    CHECK(x_id != kNone);
    if (x_id != kNone) {
        const Followed& x = r.followed()[x_id];
        CHECK(!x.refs.empty() && x.type == "int");
        uint64_t first = x.refs.front();
        CHECK(r.trace().refs[first].kind == RefKind::Write);
        CHECK(r.function(first) == "main");
        CHECK(r.line_id(first) != kNone && r.lines()[r.line_id(first)].line == store_x);
        CHECK(r.what(first).find('x') != std::string::npos);
        CHECK(r.followed_id(first) == x_id);
        CHECK(r.find_followed(0, x_id) == first);
        if (x.refs.size() > 1) {
            CHECK(r.find_followed(first, x_id) == x.refs[1]);
            CHECK(r.find_followed(x.refs[1], x_id, false) == first);
        }
        CHECK(!r.find_followed(x.refs.back(), x_id));
        CHECK(r.first_of_line(r.line_id(first)).has_value());
    }
    // The heap block from malloc is followable.
    bool block = false;
    for (const auto& f : r.followed()) block |= f.name.rfind("heap block", 0) == 0 && f.type == "32 bytes";
    CHECK(block);
    // Source files include the fixture's.
    bool source = false;
    for (const auto& f : r.files()) source |= f.find("vars.cpp") != std::string::npos;
    CHECK(source);
    bool counted = false;
    for (const auto& l : r.lines()) counted |= l.line == store_x && l.count > 0 && l.times == 1;   // several instructions, run once
    CHECK(counted);

    // Navigation.
    auto miss = r.find(0, Replay::Find::Miss);
    CHECK(miss && r.outcome(*miss).level != Level::L1 && r.trace().refs[*miss].kind != RefKind::Instr);
    auto slow = r.find(0, Replay::Find::Slow);
    CHECK(slow && r.outcome(*slow).level != Level::L1 && r.outcome(*slow).level != Level::L2);
    for (uint64_t i = 1; slow && i < *slow; ++i)
        CHECK(r.trace().refs[i].kind == RefKind::Instr || r.outcome(i).level == Level::L1 || r.outcome(i).level == Level::L2);
    auto access = r.find(0, Replay::Find::Access);
    CHECK(access && r.trace().refs[*access].kind != RefKind::Instr);
    auto next_line = r.find(0, Replay::Find::NextLine);
    CHECK(next_line && r.line_id(*next_line) != r.line_id(0));
    if (next_line) CHECK(r.find(*next_line, Replay::Find::NextLine, false).has_value());
    CHECK(r.find(0, Replay::Find::Syscall).has_value());   // write()

    // Counts.
    std::array<uint64_t, 5> total{};
    for (uint64_t i = 0; i < r.size(); ++i)
        if (r.trace().refs[i].kind != RefKind::Instr) ++total[uint8_t(r.outcome(i).level)];
    CHECK(r.served_before(r.size()) == total);
    std::array<uint64_t, 5> half{};
    for (uint64_t i = 0; i < r.size() / 2; ++i)
        if (r.trace().refs[i].kind != RefKind::Instr) ++half[uint8_t(r.outcome(i).level)];
    CHECK(r.served_before(r.size() / 2) == half);

    // Evictions: the small caches evict, and evictions_at finds them by ref.
    uint64_t found = 0;
    for (uint64_t i = 0; i < r.size(); ++i) found += r.evictions_at(i).size();
    CHECK(found > 0);

    // Page walks: exactly on the refs whose outcome says so, and stepping finds them.
    uint64_t walked = 0;
    for (uint64_t i = 0; i < r.size(); ++i) {
        auto w = r.walks_at(i);
        CHECK(w.empty() == (r.outcome(i).tlb != TlbResult::Walk));
        walked += !w.empty();
    }
    uint64_t stepped = r.outcome(0).tlb == TlbResult::Walk;
    for (auto i = r.find(0, Replay::Find::Walk); i; i = r.find(*i, Replay::Find::Walk)) ++stepped;
    CHECK(walked > 0 && stepped == walked);
    // Pages: those that have a frame, however the step was reached.
    CHECK(r.pages_before(0).empty());
    for (uint64_t t : {r.size(), r.size() / 3, uint64_t(1), r.size() / 2}) {
        r.seek(t);
        auto pages = r.pages_before(t);
        CHECK(!pages.empty() && pages.size() == r.sim().summary().pages);
        for (const auto& p : pages) CHECK(p.first_ref < t && r.sim().frame_of(p.vpage).has_value());
    }

    // Seeking anywhere, in any order, gives the same caches as simulating from the start.
    std::mt19937 rng(7);
    std::vector<uint64_t> targets = {r.size(), 0, r.size() / 2, r.size() / 2 + 1, r.size() / 2 - 1, 255, 256, 257, 1};
    for (int k = 0; k < 6; ++k) targets.push_back(rng() % (r.size() + 1));
    for (uint64_t t : targets) {
        r.seek(t);
        CHECK(r.position() == t);
        Simulator fresh(m, opts.sim);
        for (uint64_t i = 0; i < t; ++i) fresh.access(r.trace().refs[i].tid, r.trace().refs[i]);
        bool same = same_lines(r.sim(), fresh);
        if (!same) std::fprintf(stderr, "  seek %llu differs\n", (unsigned long long)t);
        CHECK(same);
        // And the next outcome is the recorded one.
        if (t < r.size()) CHECK(fresh.access(r.trace().refs[t].tid, r.trace().refs[t]).pack() == r.outcome(t).pack());
    }
    // holds() and set_of() see the line of x after its store.
    if (x_id != kNone) {
        uint64_t first = r.followed()[x_id].refs.front();
        r.seek(first + 1);
        uint64_t addr = r.trace().refs[first].addr;
        uint8_t l1d = 0;
        for (const auto& d : r.sim().caches())
            if (!d.tlb && d.level == 1 && d.type == CacheType::Data && d.core == 0) l1d = d.id;
        CHECK(r.sim().holds(l1d, addr));
        CHECK(r.sim().set_of(l1d, addr).has_value());
        CHECK(!r.sim().set_of(l1d, 0x10).has_value());   // a page never touched
    }

    // Too big a trace is refused with a hint.
    ReplayOptions tiny;
    tiny.max_refs = 10;
    Replay refused;
    CHECK(!refused.open(trace.string(), m, tiny, &err));
    CHECK(err.find("--from") != std::string::npos);
}
#endif

int main(int argc, char** argv) {
    // For the screenshot test: a machine with sticks and TLBs, which probing needs root for.
    if (argc == 3 && std::string(argv[1]) == "--save-machine") return save(detailed_machine(4, true), argv[2]) ? 0 : 1;
    test_layout();
    for (int sticks : {0, 1, 2, 4, 6})
        for (bool tlbs : {false, true}) test_layout_details(sticks, tlbs);
#ifdef HEAPRAY_TRACE_TOOL
    auto dir = fs::temp_directory_path() / ("heapray_view_tests_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    test_replay(dir);
    fs::remove_all(dir);
#endif
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::puts("all view tests passed");
    return 0;
}
