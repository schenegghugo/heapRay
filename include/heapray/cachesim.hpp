// heapRay: cache, TLB and page-walk simulator (M4).
//
// Replays a trace (.hrt) against a machine model (.hrm): for every instruction fetch, load and
// store, which level served it (L1, L2, L3, another core's cache, RAM), whether the TLB had the
// translation or a page walk was needed, and which lines were evicted. Results go to a .hre
// file, aligned with the trace's refs (one outcome per ref).
//
// The model, and what it leaves out (the .hre records it, so the viewer can say so):
//   - Virtual pages get physical frames on first touch, from a deterministic pseudo-random
//     permutation (Linux places pages about randomly). Caches are indexed and tagged by these
//     physical addresses. 4 KiB pages only: transparent huge pages are not modelled.
//   - Caches: set-associative with the machine's line size, sets and ways; LRU replacement;
//     write-back, write-allocate. Inclusion follows the vendor (inferred, overridable): on AMD
//     Zen the L2 includes the L1 and the L3 is a victim cache of the L2 (filled by L2
//     evictions; a hit moves the line back to L2); elsewhere the L3 is inclusive.
//   - TLBs: the machine's L1 and L2 TLBs for 4 KiB pages, LRU. A miss walks the 4-level page
//     table: page-walk caches hold upper-level entries; the walker reads entries through L2.
//   - Threads run on distinct cores (the first on --core); a store invalidates other cores'
//     private copies of the line, and a miss can be served by another core's cache.
//   - Not modelled: hardware prefetchers, out-of-order and speculative execution, store
//     buffers, timing. Prefetchers matter: streaming code misses far less on real hardware.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "heapray/machine.hpp"
#include "heapray/trace.hpp"

namespace heapray {

// ---- outcomes -------------------------------------------------------------------------------

// Where an access was served from, worst line first when it spans two lines.
enum class Level : uint8_t { L1 = 0, L2 = 1, L3 = 2, OtherCore = 3, Ram = 4, None = 7 };
enum class TlbResult : uint8_t { L1 = 0, L2 = 1, Walk = 2, None = 3 };

// One byte per ref: bits 0-2 Level, bits 3-4 TlbResult, bit 5 split across two lines.
struct Outcome {
    Level level = Level::None;
    TlbResult tlb = TlbResult::None;
    bool split = false;

    uint8_t pack() const { return uint8_t(uint8_t(level) | uint8_t(tlb) << 3 | uint8_t(split) << 5); }
    static Outcome unpack(uint8_t b) { return Outcome{Level(b & 7), TlbResult((b >> 3) & 3), bool(b & 32)}; }
};

const char* level_name(Level l);   // "L1", "L2", "L3", "other core", "RAM", "-"

// ---- configuration --------------------------------------------------------------------------

enum class Inclusion : uint8_t {
    Inclusive,   // holds every line of the levels above; evicting one removes it above too
    Victim,      // exclusive: filled by evictions from the level above; a hit moves the line up
    Nine,        // neither: filled on misses, evicts on its own
};
const char* inclusion_name(Inclusion i);

struct CacheDesc {
    uint8_t id = 0;               // index in Events::caches, used by Eviction::cache
    bool tlb = false;
    uint8_t level = 0;
    CacheType type = CacheType::Unified;
    uint32_t sets = 0, ways = 0, line = 0;   // for a TLB: line is the page size
    uint64_t size = 0;
    Inclusion inclusion = Inclusion::Nine;   // relative to the level above
    uint32_t component = kNoParent;          // the cache or TLB in the .hrm, for the viewer
    int32_t core = -1;                       // the core index it is private to; -1 if shared
    std::string label;                       // "core 0 L1d", "L3"
};

struct SimOptions {
    uint32_t core = 0;                      // core index (in .hrm order) of the first thread
    bool ifetch = true;                     // simulate instruction fetches
    std::optional<Inclusion> l3;            // override the inferred L3 policy
    uint64_t seed = 1;                      // physical frame placement
};

// ---- the .hre file -----------------------------------------------------------------------

struct Eviction {
    uint64_t ref_index = 0;   // the ref whose access caused it
    uint64_t vline = 0;       // virtual address of the line (the page, for a TLB)
    uint8_t cache = 0;        // CacheDesc::id
    uint8_t flags = 0;        // kDirty, kToNext, kBackInvalidate, kCoherence
    enum : uint8_t { kDirty = 1, kToNext = 2, kBackInvalidate = 4, kCoherence = 8 };
};

// A page walk: where each of its 4 entry reads was found, PML4 first.
struct Walk {
    uint64_t ref_index = 0;
    uint64_t vpage = 0;            // virtual address of the page
    std::array<Level, 4> entry{};   // Level::None: hit in the page-walk cache
};

struct CacheStats {
    uint64_t accesses = 0, hits = 0, evictions = 0, writebacks = 0, invalidations = 0;
};

struct SimSummary {
    std::vector<CacheStats> per_cache;   // by CacheDesc::id
    uint64_t refs = 0, simulated = 0, walks = 0, ram_reads = 0, ram_writes = 0, pages = 0;
    uint64_t level_count[8] = {};        // outcomes by Level
};

struct SimInfo {
    std::string trace;          // the .hrt it was made from
    uint64_t trace_bytes = 0;
    std::string machine;        // hostname of the .hrm
    std::string cpu;            // brand string
    std::string options;        // the options, as text
    std::string not_modelled;   // what the model leaves out, for the viewer to show
};

struct EventVisitor {
    virtual ~EventVisitor() = default;
    virtual void info(const SimInfo&) {}
    virtual void caches(const std::vector<CacheDesc>&) {}
    virtual void outcomes(uint64_t /*first_ref*/, std::span<const uint8_t>) {}
    virtual void evictions(std::span<const Eviction>) {}
    virtual void walks(std::span<const Walk>) {}
    virtual void summary(const SimSummary&) {}
};

bool read_events(const std::string& path, EventVisitor& v, std::string* error = nullptr);

struct Events {
    SimInfo info;
    std::vector<CacheDesc> caches;
    std::vector<uint8_t> outcomes;   // by ref index
    std::vector<Eviction> evictions;
    std::vector<Walk> walks;
    SimSummary summary;
    Outcome outcome(uint64_t ref) const { return Outcome::unpack(ref < outcomes.size() ? outcomes[ref] : 0xff); }
};

bool load(Events& e, const std::string& path, std::string* error = nullptr);

// ---- the simulator -------------------------------------------------------------------------

// One way of one set, as the viewer draws it.
struct CacheLine {
    uint64_t tag = 0;     // physical line number (virtual page number for a TLB)
    uint64_t vline = 0;   // virtual address of the line (of the page, for a TLB)
    uint64_t stamp = 0;   // last use, for LRU: larger is more recent
    bool valid = false, dirty = false;
};

struct SimSnapshot;   // the whole state of a Simulator at one point, to go back to it

// Feeds on a trace (as a TraceVisitor) and writes a .hre file as it goes.
class Simulator : public TraceVisitor {
public:
    Simulator(const Machine& m, SimOptions opts);
    ~Simulator() override;

    // Writes events to `path` (call before reading the trace); without it, only the summary is
    // kept. False if the file cannot be created.
    bool open_output(const std::string& path, const SimInfo& info);
    bool finish();   // flushes and writes the summary; false if any write failed

    const std::vector<CacheDesc>& caches() const;
    const SimSummary& summary() const;
    std::vector<std::string> warnings() const;   // e.g. cache values the .hrm did not have

    // One access, outside a trace (tests): returns its outcome.
    Outcome access(uint32_t tid, const Ref& r);

    // ---- looking inside (the viewer)
    std::span<const CacheLine> lines(uint8_t cache) const;   // sets * ways, set by set
    // The set `vaddr` maps to in this cache; nullopt if its page was never touched (no frame).
    std::optional<uint32_t> set_of(uint8_t cache, uint64_t vaddr) const;
    bool holds(uint8_t cache, uint64_t vaddr) const;
    int core_of(uint32_t tid) const;   // core index, -1 if the thread has not run yet
    void set_eviction_hook(std::function<void(const Eviction&)> hook);
    void set_walk_hook(std::function<void(const Walk&)> hook);
    // The physical frame of the page of `vaddr` (simulated, as explained above); nullopt if
    // that page was never touched.
    std::optional<uint64_t> frame_of(uint64_t vaddr) const;

    // Snapshots hold only the valid lines, so they are small for small programs.
    std::shared_ptr<const SimSnapshot> snapshot() const;
    void restore(const SimSnapshot& s);
    static size_t snapshot_bytes(const SimSnapshot& s);

    void refs(uint32_t tid, std::span<const Ref> refs) override;

protected:
    // Called after each ref of the trace is simulated.
    virtual void on_outcome(uint32_t /*tid*/, const Ref&, Outcome) {}

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace heapray
