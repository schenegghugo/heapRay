// Tests for the cache simulator (M4), on small synthetic machines so the results do not depend
// on the machine running the tests. Addresses inside one page keep their set index, whatever
// physical frame the page gets: the caches here have at most 64 lines' worth of sets.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "heapray/cachesim.hpp"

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

static TlbInfo tlb(uint8_t level, CacheType type, uint32_t entries, uint32_t ways) {
    TlbInfo t;
    t.level = level;
    t.type = type;
    t.page_sizes = "4K";
    t.entries = Fact<uint32_t>::of(entries, Source::Decoded);
    t.ways = Fact<uint32_t>::of(ways, Source::Decoded);
    return t;
}

// L1d and L1i: 2 sets x 2 ways; L2: 4 x 2; L3 (shared): 8 x 4. L1 TLB 4 entries, L2 TLB 8.
static Machine tiny(const char* vendor, int cores = 1) {
    Machine m;
    m.hostname = "tiny";
    m.page_bytes = 4096;
    uint32_t sys = m.add(kNoParent, Kind::System, "system");
    PackageInfo p;
    p.vendor = vendor;
    p.brand = "tiny CPU";
    p.family = Fact<uint32_t>::of(0x19, Source::Decoded);
    uint32_t pkg = m.add(sys, Kind::Package, "package", p);
    std::vector<uint32_t> all;
    for (int i = 0; i < cores; ++i) all.push_back(uint32_t(i));
    for (int i = 0; i < cores; ++i) {
        uint32_t core = m.add(pkg, Kind::Core, "core " + std::to_string(i), CoreInfo{uint32_t(i), {}, {}, {}});
        m.add(core, Kind::Thread, "cpu", ThreadInfo{uint32_t(i)});
        m.add(core, Kind::Cache, "L1d", cache(1, CacheType::Data, 2, 2, {uint32_t(i)}));
        m.add(core, Kind::Cache, "L1i", cache(1, CacheType::Instruction, 2, 2, {uint32_t(i)}));
        m.add(core, Kind::Cache, "L2", cache(2, CacheType::Unified, 4, 2, {uint32_t(i)}));
        m.add(core, Kind::Tlb, "dTLB", tlb(1, CacheType::Data, 4, 0));
        m.add(core, Kind::Tlb, "iTLB", tlb(1, CacheType::Instruction, 4, 0));
        m.add(core, Kind::Tlb, "L2 TLB", tlb(2, CacheType::Unified, 8, 2));
    }
    m.add(pkg, Kind::Cache, "L3", cache(3, CacheType::Unified, 8, 4, all));
    return m;
}

static Ref rd(uint64_t a, uint32_t size = 8) { return Ref{a, size, RefKind::Read}; }
static Ref wr(uint64_t a, uint32_t size = 8) { return Ref{a, size, RefKind::Write}; }

constexpr uint64_t P = 0x10000000;   // a page-aligned base; line n of it is P + 64 n

static void test_basics() {
    Simulator s(tiny("AuthenticAMD"), {});
    Outcome o = s.access(1, rd(P));
    CHECK(o.level == Level::Ram && o.tlb == TlbResult::Walk && !o.split);
    o = s.access(1, rd(P + 8));
    CHECK(o.level == Level::L1 && o.tlb == TlbResult::L1);
    CHECK(s.access(1, rd(P + 60, 8)).split);   // bytes 60..67: two lines

    // LRU in the L1: lines 0, 2, 4 share L1 set 0 (2 ways), so line 0 leaves the L1; lines 0
    // and 4 share L2 set 0 (2 ways) with nothing else, so it is still in L2.
    Simulator t(tiny("AuthenticAMD"), {});
    t.access(1, rd(P));
    t.access(1, rd(P + 128));
    t.access(1, rd(P + 256));
    CHECK(t.access(1, rd(P)).level == Level::L2);
    CHECK(t.access(1, rd(P + 256)).level == Level::L1);
}

static void test_tlb() {
    Simulator s(tiny("AuthenticAMD"), {});
    for (uint64_t page = 0; page < 5; ++page) CHECK(s.access(1, rd(P + page * 4096)).tlb == TlbResult::Walk);
    // The L1 TLB holds 4 pages: the first one fell out of it, not out of the L2 TLB.
    CHECK(s.access(1, rd(P)).tlb == TlbResult::L2);
    CHECK(s.access(1, rd(P)).tlb == TlbResult::L1);
    // A walk for a page in the same 2 MiB as an earlier one reads only the last level.
    CHECK(s.summary().walks == 5);
}

// Lines 0, 8, 16, 24, 32 of a page all fall in L3 set 0 (8 sets) and L1/L2 set 0.
static void push_line0_out(Simulator& s) {
    for (uint64_t n : {8, 16, 24, 32}) s.access(1, rd(P + n * 64));
}

static void test_inclusion() {
    // AMD Zen: the L3 is a victim cache. Line 0 left L2 into L3, so it comes back from L3.
    Simulator amd(tiny("AuthenticAMD"), {});
    amd.access(1, rd(P));
    push_line0_out(amd);
    CHECK(amd.access(1, rd(P)).level == Level::L3);
    bool victim = false;
    for (const auto& d : amd.caches()) victim |= !d.tlb && d.level == 3 && d.inclusion == Inclusion::Victim;
    CHECK(victim);

    // A hit in the victim L3 moves the line out of it, which frees a way. Lines 0..40 (step 8)
    // share every set: L2 keeps 32 and 40, the L3 gets 0, 8, 16, 24. Reading 0 takes it out of
    // L3 and L2 drops 32 into the free way, so 8 is still there. (If 0 stayed, 32 would push
    // out the least recent line, 8.)
    Simulator move(tiny("AuthenticAMD"), {});
    for (uint64_t n : {0, 8, 16, 24, 32, 40}) move.access(1, rd(P + n * 64));
    CHECK(move.access(1, rd(P)).level == Level::L3);
    CHECK(move.access(1, rd(P + 8 * 64)).level == Level::L3);

    // Intel: inclusive L3. Four newer lines push line 0 out of the 4-way L3 set, which also
    // removes it from L1 and L2: it comes from RAM again.
    Simulator intel(tiny("GenuineIntel"), {});
    intel.access(1, rd(P));
    push_line0_out(intel);
    CHECK(intel.access(1, rd(P)).level == Level::Ram);

    // A dirty line leaving the inclusive L3 is written to RAM.
    Simulator dirty(tiny("GenuineIntel"), {});
    dirty.access(1, wr(P));
    push_line0_out(dirty);
    CHECK(dirty.summary().ram_writes == 1);

    // The policy can be overridden.
    SimOptions o;
    o.l3 = Inclusion::Inclusive;
    Simulator forced(tiny("AuthenticAMD"), o);
    forced.access(1, rd(P));
    push_line0_out(forced);
    CHECK(forced.access(1, rd(P)).level == Level::Ram);
}

static void test_coherence() {
    Simulator s(tiny("AuthenticAMD", 2), {});
    s.access(1, rd(P));                                // thread 1 on core 0 reads the line
    CHECK(s.access(2, wr(P)).level == Level::OtherCore);   // thread 2, core 1: from core 0's cache
    // The store removed core 0's copy: thread 1 misses in its own L1 and L2.
    Level again = s.access(1, rd(P)).level;
    CHECK(again == Level::OtherCore || again == Level::L3);
    uint64_t invalidations = 0;
    for (const auto& c : s.summary().per_cache) invalidations += c.invalidations;
    CHECK(invalidations >= 1);
}

static void test_fallback() {
    Machine empty;
    empty.add(kNoParent, Kind::System, "system");
    Simulator s(empty, {});
    CHECK(s.access(1, rd(P)).level == Level::Ram);
    CHECK(s.access(1, rd(P)).level == Level::L1);
    CHECK(!s.warnings().empty());
}

struct Recorder : Simulator {
    using Simulator::Simulator;
    std::vector<uint8_t> seen;
    void on_outcome(uint32_t, const Ref&, Outcome o) override { seen.push_back(o.pack()); }
};

static void test_events_file(const fs::path& dir) {
    Recorder s(tiny("AuthenticAMD"), {});
    SimInfo info;
    info.trace = "made-up.hrt";
    info.machine = "tiny";
    info.not_modelled = "prefetchers";
    CHECK(s.open_output(dir / "run.hre", info));
    std::vector<Ref> refs;
    for (int round = 0; round < 3; ++round)
        for (uint64_t n = 0; n < 40; ++n) {
            refs.push_back(Ref{0x401000 + n * 4, 4, RefKind::Instr});
            refs.push_back(n % 3 ? rd(P + n * 64) : wr(P + n * 64));
        }
    std::vector<Walk> walks;
    s.set_walk_hook([&](const Walk& w) { walks.push_back(w); });
    CHECK(!s.frame_of(P));
    s.refs(1, refs);
    CHECK(s.finish());
    // Frames: one per page, the same on another run; no two pages share one.
    Simulator again(tiny("AuthenticAMD"), {});   // the order of first touches decides
    for (const Ref& r : refs) again.access(1, r);
    CHECK(s.frame_of(P).has_value() && s.frame_of(P) == s.frame_of(P + 4095));
    CHECK(s.frame_of(0x401000) && s.frame_of(0x401000) != s.frame_of(P));
    CHECK(again.frame_of(P) == s.frame_of(P));

    Events e;
    std::string err;
    CHECK(load(e, dir / "run.hre", &err));
    CHECK(err.empty());
    CHECK(e.info.trace == "made-up.hrt" && e.info.not_modelled == "prefetchers");
    CHECK(e.outcomes == s.seen);
    CHECK(e.outcomes.size() == refs.size());
    CHECK(e.caches.size() == s.caches().size());
    CHECK(!e.caches.empty() && e.caches[0].label == s.caches()[0].label);
    CHECK(!e.evictions.empty() && !e.walks.empty());
    CHECK(walks.size() == e.walks.size());   // the hook saw what the file says
    for (size_t i = 0; i < std::min(walks.size(), e.walks.size()); ++i)
        CHECK(walks[i].ref_index == e.walks[i].ref_index && walks[i].vpage == e.walks[i].vpage && walks[i].entry == e.walks[i].entry);
    bool dirty = false, sorted = true;
    for (size_t i = 0; i < e.evictions.size(); ++i) {
        dirty |= (e.evictions[i].flags & Eviction::kDirty) != 0;
        if (i && e.evictions[i].ref_index < e.evictions[i - 1].ref_index) sorted = false;
        CHECK(e.evictions[i].cache < e.caches.size());
    }
    CHECK(dirty && sorted);
    CHECK(e.summary.refs == refs.size() && e.summary.ram_reads == s.summary().ram_reads);

    // Truncated files are refused.
    auto bytes = fs::file_size(dir / "run.hre");
    fs::resize_file(dir / "run.hre", bytes - 3);
    CHECK(!load(e, dir / "run.hre", &err));
}

#ifdef HEAPRAY_TRACE_TOOL
// The stream fixture on a Zen-like machine: 32 KiB L1d, 512 KiB L2, 8 MiB victim L3.
static Machine zen_like() {
    Machine m = tiny("AuthenticAMD");
    for (auto& c : m.components) {
        auto* ci = std::get_if<CacheInfo>(&c.info);
        if (!ci) continue;
        uint32_t sets = ci->level == 1 ? 64 : ci->level == 2 ? 1024 : 8192, ways = ci->level == 3 ? 16 : 8;
        *ci = cache(ci->level, ci->type, sets, ways, ci->shared_by_cpus);
    }
    return m;
}

struct StreamCheck : Simulator {
    using Simulator::Simulator;
    uint64_t big = 0;
    // Accesses to the 4 MiB array, in order, by kind and level.
    std::vector<std::pair<RefKind, Level>> seen;
    std::vector<uint64_t> addr;
    void syscall_enter(const SyscallEnter& s) override {
        if (s.number != 1) return;
        std::string text(s.data.begin(), s.data.end());
        auto at = text.find("big=");
        if (at != std::string::npos) big = std::strtoull(text.c_str() + at + 4, nullptr, 16);
    }
    void on_outcome(uint32_t, const Ref& r, Outcome o) override {
        if (r.kind == RefKind::Instr) return;
        seen.emplace_back(r.kind, o.level);
        addr.push_back(r.addr);
    }
};

static void test_stream(const fs::path& dir) {
    auto out = dir / "stream.hrt";
    std::string fixture = HEAPRAY_STREAM_FIXTURE;
    std::string cmd = std::string("\"") + HEAPRAY_TRACE_TOOL + "\" -o \"" + out.string() + "\" --from main --modules " +
                      fs::path(fixture).filename().string() + " -- \"" + fixture + "\" > /dev/null 2>&1";
    CHECK(std::system(cmd.c_str()) == 0);
    StreamCheck s(zen_like(), {});
    std::string err;
    CHECK(read_trace(out, s, &err));
    CHECK(s.big != 0);
    constexpr uint64_t kBig = 4 << 20, kLines = kBig / 64, kSmallLines = (16 << 10) / 64;
    std::vector<Level> on_big;
    std::vector<RefKind> kinds;
    for (size_t i = 0; i < s.seen.size(); ++i)
        if (s.addr[i] >= s.big && s.addr[i] < s.big + kBig) {
            on_big.push_back(s.seen[i].second);
            kinds.push_back(s.seen[i].first);
        }
    CHECK(on_big.size() == 3 * kLines + 2 * kSmallLines);
    if (on_big.size() != 3 * kLines + 2 * kSmallLines) return;
    auto count = [&](size_t from, size_t n, Level l) {
        size_t c = 0;
        for (size_t i = from; i < from + n; ++i) c += on_big[i] == l;
        return c;
    };
    // Pass 1 writes lines never seen: RAM. Passes 2 and 3 read 4 MiB, more than the L2 but
    // less than the L3, which got each line when the L2 evicted it: L3. The 16 KiB passes: L3
    // (it left L2 long ago), then L1.
    CHECK(kinds[0] == RefKind::Write && kinds[kLines] == RefKind::Read);
    CHECK(count(0, kLines, Level::Ram) == kLines);
    // Pages land on random physical frames, so a few page colours get more pages than the L3
    // has ways and lose lines (as on real hardware): allow 2%.
    CHECK(count(kLines, 2 * kLines, Level::L3) >= 2 * kLines * 98 / 100);
    CHECK(count(kLines, 2 * kLines, Level::L3) + count(kLines, 2 * kLines, Level::Ram) == 2 * kLines);
    CHECK(count(3 * kLines, kSmallLines, Level::L3) == kSmallLines);
    CHECK(count(3 * kLines + kSmallLines, kSmallLines, Level::L1) == kSmallLines);
    // The dirty lines of pass 1 nearly all stay in the 8 MiB L3: few are written to RAM.
    CHECK(s.summary().ram_writes <= kLines * 2 / 100);
    CHECK(s.summary().walks >= 1024);   // 4 MiB of 4 KiB pages

    // Same run with an inclusive L3: filled at the first touch.
    SimOptions inc;
    inc.l3 = Inclusion::Inclusive;
    StreamCheck s2(zen_like(), inc);
    CHECK(read_trace(out, s2, &err));
    size_t l3 = 0;
    for (size_t i = 0; i < s2.seen.size(); ++i)
        if (s2.addr[i] >= s2.big && s2.addr[i] < s2.big + kBig && s2.seen[i].second == Level::L3) ++l3;
    // An inclusive L3 also holds copies of what is in L2, so it keeps less of the array than
    // the victim L3 of the first run, but most of it.
    CHECK(l3 >= 2 * kLines * 9 / 10);
    CHECK(l3 < count(kLines, 2 * kLines, Level::L3));
}
#endif

int main() {
    auto dir = fs::temp_directory_path() / ("heapray_sim_tests_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    test_basics();
    test_tlb();
    test_inclusion();
    test_coherence();
    test_fallback();
    test_events_file(dir);
#ifdef HEAPRAY_TRACE_TOOL
    test_stream(dir);
#endif
    fs::remove_all(dir);
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::puts("all simulator tests passed");
    return 0;
}
