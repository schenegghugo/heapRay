// heapRay: a trace, ready to be stepped through (the viewer's model, M6). No GUI here.
//
// Opening a trace makes one pass over it with the explainer (names, source lines) and the
// cache simulator (where each access was served from), and keeps, per ref:
//   - the outcome (L1, L2, L3, other core, RAM; TLB),
//   - the source line and function of the instruction,
//   - for loads and stores, what they touched ("x in main", "heap block #2 + 16") and which
//     variable or heap block that is, to follow it.
// Seeking rebuilds the cache contents at any step: from the nearest snapshot (taken every few
// thousand refs, small because they hold only the valid lines), then forward.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "heapray/advice.hpp"
#include "heapray/cachesim.hpp"
#include "heapray/machine.hpp"
#include "heapray/symbols.hpp"
#include "heapray/trace.hpp"

namespace heapray {

inline constexpr uint32_t kNone = UINT32_MAX;

// Something that can be followed: a variable (global or local of one function) or a heap block.
struct Followed {
    std::string name;      // "x", "g_points", "heap block #2"
    std::string type;      // "int", "Point[4]", "800000 bytes"
    std::string scope;     // "main", "global", "allocated at sortv.cpp:6"
    std::vector<uint64_t> refs;   // the ref indices of its loads and stores
    uint64_t addr = 0;     // where it was first seen (the start of the variable or block)
    uint64_t size = 0;
};

// A 4 KiB page the program used.
struct TouchedPage {
    uint64_t vpage = 0;       // its virtual address
    uint64_t first_ref = 0;   // the ref that touched it first
};

struct LineInfo {
    std::string file;      // as the compiler recorded it
    int line = 0;
    uint64_t count = 0;    // instructions executed on this line
    uint64_t times = 0;    // how often the line ran: as often as its busiest instruction
};

struct ReplayOptions {
    SimOptions sim;
    uint64_t max_refs = 50'000'000;     // refuse bigger traces (memory); trace less with --from
    uint64_t snapshot_every = 4096;     // refs between snapshots, grown if they take too much
    size_t snapshot_budget = 512u << 20;
};

class Replay {
public:
    Replay();
    ~Replay();

    bool open(const std::string& trace_path, const Machine& machine, const ReplayOptions& opts = {},
              std::string* error = nullptr);

    const Trace& trace() const;
    const Machine& machine() const;
    uint64_t size() const;   // number of refs

    // ---- per ref
    Outcome outcome(uint64_t i) const;
    uint64_t pc(uint64_t i) const;              // the instruction (for a load or store, the one that made it)
    uint32_t line_id(uint64_t i) const;         // into lines(), kNone if unknown
    const std::string& function(uint64_t i) const;   // "" if unknown
    const std::string& what(uint64_t i) const;  // loads and stores: what they touched; else ""
    uint32_t followed_id(uint64_t i) const;     // into followed(), kNone if none
    // Evictions caused by ref i (lines pushed out of a cache to make room).
    std::vector<Eviction> evictions_at(uint64_t i) const;

    // Page walks made for ref i: none, one, or two when it straddles two pages.
    std::vector<Walk> walks_at(uint64_t i) const;
    // The pages touched by refs [0, end), in the order they were first touched.
    std::span<const TouchedPage> pages_before(uint64_t end) const;

    // Why the very last load or store could not be done, in plain words: no memory there, or not
    // allowed. That is what ended a program that crashed. "" otherwise.
    const std::string& refused() const;

    // ---- for the helper (advice.hpp)
    Reason reason(uint64_t i) const;                   // why it was not in L1
    const std::vector<Miss>& misses() const;           // every load and store that was not, by ref
    const std::vector<LoopOrder>& loops() const;       // against memory order, the costliest first
    const std::vector<Allocation>& allocations() const;   // in order

    const std::vector<LineInfo>& lines() const;
    const std::vector<Followed>& followed() const;
    const std::vector<std::string>& files() const;   // distinct source files, for the editor view

    // ---- the caches at a step: as they are just before ref `position()` runs
    void seek(uint64_t position);
    uint64_t position() const;
    const Simulator& sim() const;

    // Data refs served by each Level, for refs [0, end).
    std::array<uint64_t, 5> served_before(uint64_t end) const;

    // ---- navigation: the next (or previous) ref after `from` that ...
    enum class Find { Access, Miss, Slow, Ram, NextLine, Syscall, Walk };   // Slow: left the core (L3, RAM, ...)
    std::optional<uint64_t> find(uint64_t from, Find what, bool forward = true) const;
    std::optional<uint64_t> find_followed(uint64_t from, uint32_t followed, bool forward = true) const;
    std::optional<uint64_t> first_of_line(uint32_t line) const;   // first ref on a source line

    // Total time of loads and stores so far, in cycles, with the levels' latencies.
    std::array<double, 5> latencies() const;   // cycles per Level (measured or typical)

    struct Impl;   // public only so that the pass in replay.cpp can fill it

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace heapray
