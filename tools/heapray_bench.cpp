// heapray-bench: time this machine's caches and RAM, and save the results in its model.
#include <cinttypes>
#include <cstdio>
#include <string>

#include "heapray/bench.hpp"
#include "heapray/probe.hpp"

using namespace heapray;

static std::string size_text(uint64_t b) {
    char s[32];
    if (b >= (1ull << 20)) std::snprintf(s, sizeof s, "%" PRIu64 " MiB", b >> 20);
    else std::snprintf(s, sizeof s, "%" PRIu64 " KiB", b >> 10);
    return s;
}

int main(int argc, char** argv) {
    std::string in, out;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-o" && i + 1 < argc) out = argv[++i];
        else if (a == "--machine" && i + 1 < argc) in = argv[++i];
        else {
            std::puts("usage: heapray-bench [--machine me.hrm] [-o me.hrm]\n"
                      "Measures how long a load takes from each cache level and from RAM, and the core\n"
                      "clock, then saves them in the machine model (tagged 'measured') for heapray-sim\n"
                      "and the viewer. Takes a few seconds; close busy programs for steadier numbers.");
            return a == "-h" || a == "--help" ? 0 : 2;
        }
    }
    Machine m;
    if (!in.empty()) {
        if (!load(m, in)) { std::fprintf(stderr, "heapray-bench: cannot read %s\n", in.c_str()); return 1; }
    } else {
        m = probe().machine;
    }
    BenchResult r = run_bench(m);
    std::printf("CPU %u, busy clock %.2f GHz (one cycle = %.2f ns)%s\n\n", r.cpu, r.ghz, 1 / r.ghz,
                r.huge_pages ? "" : "; huge pages unavailable, TLB misses inflate the larger sizes");
    std::printf("%-6s %10s %10s %8s   %s\n", "", "tested on", "ns", "cycles", "compared with L1");
    double l1 = r.points.empty() ? 1 : r.points.front().cycles;
    for (const auto& p : r.points)
        std::printf("%-6s %10s %10.1f %8.0f   ×%.0f\n", p.what.c_str(), size_text(p.bytes).c_str(), p.ns, p.cycles,
                    l1 > 0 ? p.cycles / l1 : 0);
    std::puts("\nEach number is one load that must wait for the previous one (pointer chasing).");
    if (!out.empty()) {
        if (!save(m, out)) { std::fprintf(stderr, "heapray-bench: cannot write %s\n", out.c_str()); return 1; }
        std::printf("saved in %s\n", out.c_str());
    }
    return 0;
}
