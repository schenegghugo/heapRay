// Tests for the microbenchmarks, on the machine running them. Only loose, robust checks: a
// busy machine shifts the numbers, not their order of magnitude.
#include <cstdio>

#include "heapray/bench.hpp"
#include "heapray/probe.hpp"

using namespace heapray;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

int main() {
    double ghz = measure_ghz(0.05);
    CHECK(ghz > 0.3 && ghz < 8);

    double small = chase_ns(8 << 10, 0.02, 2), big = chase_ns(256 << 20, 0.05, 1);
    std::printf("clock %.2f GHz, 8 KiB chase %.2f ns, 256 MiB chase %.1f ns\n", ghz, small, big);
    CHECK(small > 0.1 && small < 10);
    CHECK(big > 2 * small);

    Machine m = probe().machine;
    BenchResult r = run_bench(m, true);
    CHECK(r.ghz > 0.3);
    CHECK(r.points.size() >= 2);
    CHECK(!r.points.empty() && r.points.back().what == "RAM");
    bool cache_measured = false, ram_measured = false;
    for (const auto& c : m.components) {
        if (auto* ci = std::get_if<CacheInfo>(&c.info); ci && ci->latency_ns.source == Source::Measured) {
            cache_measured = true;
            CHECK(ci->latency_cycles.value > 0);
        }
        if (auto* mi = std::get_if<MemoryInfo>(&c.info); mi && mi->latency_ns.source == Source::Measured) ram_measured = true;
    }
    CHECK(cache_measured && ram_measured);
    if (r.points.size() >= 2) CHECK(r.points.front().ns < r.points.back().ns);

    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::puts("all bench tests passed");
    return 0;
}
