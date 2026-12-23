// heapRay: microbenchmarks that time this machine (M5): the core clock, and how long a load
// takes when it hits L1, L2, L3, or goes to RAM.
//
// Latency is measured by pointer chasing: a buffer holds a random cycle through its cache
// lines, and each load gives the address of the next, so loads cannot overlap and the
// prefetchers cannot guess the next line. The buffer is sized to fit in the level being
// measured (half of it) but not in the level above; huge pages are requested so that TLB
// misses do not add to the time. The clock comes from a chain of dependent additions, one
// cycle each. Values are approximate (a few percent, more on a busy machine): enough to say
// "RAM is about 80 times slower than L1".
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "heapray/machine.hpp"

namespace heapray {

// Runs on the calling thread; pin it first for stable numbers.
bool pin_to_cpu(uint32_t cpu);
double measure_ghz(double seconds = 0.2);
// Nanoseconds per dependent load over a buffer of `bytes`, best of `rounds`.
double chase_ns(uint64_t bytes, double seconds = 0.15, int rounds = 3, bool* huge_pages = nullptr);

struct LatencyPoint {
    std::string what;       // "L1d", "L2", "L3", "RAM"
    uint64_t bytes = 0;     // buffer size used
    double ns = 0, cycles = 0;
    uint32_t component = kNoParent;   // the cache, or the Memory component
};

struct BenchResult {
    uint32_t cpu = 0;
    double ghz = 0;
    bool huge_pages = false;
    std::vector<LatencyPoint> points;
};

// Measures the data caches of the first core and RAM, and writes the results into `m` as
// Source::Measured. `quick` uses shorter runs (for tests).
BenchResult run_bench(Machine& m, bool quick = false);

}  // namespace heapray
