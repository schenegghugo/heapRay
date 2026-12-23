// heapray-sim: replay a trace against a machine's caches, TLBs and page tables.
#include <sys/stat.h>

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "heapray/cachesim.hpp"
#include "heapray/probe.hpp"

using namespace heapray;

namespace {

void usage() {
    std::puts("usage: heapray-sim [options] run.hrt\n"
              "  -o FILE            write the events (one per instruction, load, store) to FILE (.hre)\n"
              "  --machine FILE     the machine model (.hrm) from heapray-probe; default: probe this machine\n"
              "  --core N           the core the first thread runs on (default 0)\n"
              "  --l3 POLICY        inclusive, victim or nine (default: inferred from the CPU vendor)\n"
              "  --no-ifetch        do not simulate instruction fetches\n"
              "  --seed N           placement of pages in physical memory (default 1)\n"
              "Says where each access was served from (L1, L2, L3, another core, RAM), what the TLBs\n"
              "did and how many page walks there were. Prefetchers and out-of-order execution are not\n"
              "modelled: on real hardware, streaming code misses much less.");
}

struct Counts {
    uint64_t by_level[8] = {};
    uint64_t total = 0;
};

struct Run : Simulator {
    using Simulator::Simulator;
    std::string trace_host;
    Counts fetch, load, store;
    uint64_t tlb[4] = {};
    void process(const TraceProcess& p) override { trace_host = p.hostname; }
    void on_outcome(uint32_t, const Ref& r, Outcome o) override {
        Counts& c = r.kind == RefKind::Instr ? fetch : r.kind == RefKind::Read ? load : store;
        ++c.by_level[uint8_t(o.level)];
        ++c.total;
        ++tlb[uint8_t(o.tlb)];
    }
};

std::string commas(uint64_t v) {
    std::string s = std::to_string(v);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}

std::string pct(uint64_t n, uint64_t total) {
    char b[16];
    std::snprintf(b, sizeof b, "%5.1f%%", total ? 100.0 * double(n) / double(total) : 0.0);
    return b;
}

}  // namespace

int main(int argc, char** argv) {
    std::string trace, out, machine_path;
    SimOptions opts;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-o" && i + 1 < argc) out = argv[++i];
        else if (a == "--machine" && i + 1 < argc) machine_path = argv[++i];
        else if (a == "--core" && i + 1 < argc) opts.core = uint32_t(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--seed" && i + 1 < argc) opts.seed = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--no-ifetch") opts.ifetch = false;
        else if (a == "--l3" && i + 1 < argc) {
            std::string p = argv[++i];
            if (p == "inclusive") opts.l3 = Inclusion::Inclusive;
            else if (p == "victim") opts.l3 = Inclusion::Victim;
            else if (p == "nine") opts.l3 = Inclusion::Nine;
            else { usage(); return 2; }
        } else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (trace.empty() && a[0] != '-') trace = a;
        else { usage(); return 2; }
    }
    if (trace.empty()) { usage(); return 2; }

    Machine machine;
    if (!machine_path.empty()) {
        if (!load(machine, machine_path)) {
            std::fprintf(stderr, "heapray-sim: cannot read the machine model %s\n", machine_path.c_str());
            return 1;
        }
    } else {
        machine = probe().machine;
    }

    std::string cpu;
    for (const auto& c : machine.components)
        if (auto* p = std::get_if<PackageInfo>(&c.info)) { cpu = p->brand; break; }

    Run run(machine, opts);
    if (!out.empty()) {
        SimInfo info;
        info.trace = trace;
        struct stat st {};
        if (::stat(trace.c_str(), &st) == 0) info.trace_bytes = uint64_t(st.st_size);
        info.machine = machine.hostname;
        info.cpu = cpu;
        info.options = "core " + std::to_string(opts.core) + (opts.ifetch ? "" : ", no instruction fetches") +
                       ", seed " + std::to_string(opts.seed);
        info.not_modelled = "hardware prefetchers, out-of-order and speculative execution, store buffers, "
                            "timing, transparent huge pages";
        if (!run.open_output(out, info)) {
            std::fprintf(stderr, "heapray-sim: cannot write %s\n", out.c_str());
            return 1;
        }
    }
    std::string error;
    bool ok = read_trace(trace, run, &error);
    if (!run.finish()) std::fprintf(stderr, "heapray-sim: some events could not be written\n");

    const auto& caches = run.caches();
    const auto& sum = run.summary();
    std::printf("%s on %s (%s)\n", trace.c_str(), cpu.empty() ? "?" : cpu.c_str(), machine.hostname.c_str());
    if (!run.trace_host.empty() && run.trace_host != machine.hostname)
        std::printf("note: the trace was recorded on %s, the machine model is of %s\n", run.trace_host.c_str(),
                    machine.hostname.c_str());
    for (const auto& w : run.warnings()) std::printf("note: %s\n", w.c_str());
    for (const auto& d : caches)
        if (!d.tlb && d.level >= 2)
            std::printf("%s: %s of the level above (inferred)\n", d.label.c_str(), inclusion_name(d.inclusion));

    std::printf("\nServed from        %14s %14s %14s\n", "fetches", "loads", "stores");
    for (Level l : {Level::L1, Level::L2, Level::L3, Level::OtherCore, Level::Ram}) {
        uint64_t f = run.fetch.by_level[uint8_t(l)], ld = run.load.by_level[uint8_t(l)], s = run.store.by_level[uint8_t(l)];
        if (!f && !ld && !s && l == Level::OtherCore) continue;
        std::printf("  %-12s %10" PRIu64 " %s %8" PRIu64 " %s %8" PRIu64 " %s\n", level_name(l), f,
                    pct(f, run.fetch.total).c_str(), ld, pct(ld, run.load.total).c_str(), s, pct(s, run.store.total).c_str());
    }
    uint64_t translated = run.tlb[0] + run.tlb[1] + run.tlb[2];
    std::printf("\nTranslations: %" PRIu64 " L1 TLB hits (%s), %" PRIu64 " L2 TLB hits, %" PRIu64 " page walks; %" PRIu64
                " pages touched\n",
                run.tlb[0], pct(run.tlb[0], translated).c_str(), run.tlb[1], run.tlb[2], sum.pages);
    std::printf("RAM: %" PRIu64 " line reads, %" PRIu64 " line writes\n", sum.ram_reads, sum.ram_writes);

    std::printf("\n%-58s %12s %12s %8s %10s %10s\n", "Cache", "accesses", "hits", "misses", "evictions", "writebacks");
    for (const auto& d : caches) {
        const CacheStats& c = sum.per_cache[d.id];
        if (!c.accesses) continue;
        std::printf("%-58s %12" PRIu64 " %12" PRIu64 " %8s %10" PRIu64 " %10" PRIu64 "\n", d.label.c_str(), c.accesses, c.hits,
                    pct(c.accesses - c.hits, c.accesses).c_str(), c.evictions, c.writebacks);
    }
    // Where the waiting went: each load and store waits the latency of the level that served
    // it. Measured by heapray-bench when the model has it, else typical values.
    {
        double cycles[5] = {4, 14, 50, 70, 300};
        bool measured[5] = {};
        const Component* mem = nullptr;
        for (const auto& c : machine.components)
            if (std::holds_alternative<MemoryInfo>(c.info)) { mem = &c; break; }
        for (const auto& d : caches) {
            if (d.tlb || d.type == CacheType::Instruction || d.level < 1 || d.level > 3 || d.component == kNoParent) continue;
            if (d.core > 0) continue;   // the first core's caches
            const auto& ci = std::get<CacheInfo>(machine.components[d.component].info);
            if (ci.latency_cycles.known()) { cycles[d.level - 1] = ci.latency_cycles.value; measured[d.level - 1] = true; }
        }
        cycles[3] = cycles[2] * 1.4;   // another core's cache: about an L3 hit and a bit
        measured[3] = measured[2];
        if (mem) {
            const auto& mi = std::get<MemoryInfo>(mem->info);
            if (mi.latency_cycles.known()) { cycles[4] = mi.latency_cycles.value; measured[4] = true; }
        }
        double ghz = 0;
        for (const auto& c : machine.components)
            if (auto* ci = std::get_if<CoreInfo>(&c.info); ci && ci->measured_ghz.known()) { ghz = ci->measured_ghz.value; break; }

        double total = 0, part[5] = {};
        uint64_t data = run.load.total + run.store.total, count[5] = {};
        for (int l = 0; l < 5; ++l) {
            count[l] = run.load.by_level[l] + run.store.by_level[l];
            part[l] = double(count[l]) * cycles[l];
            total += part[l];
        }
        if (data && total > 0) {
            bool all_measured = measured[0] && measured[1] && measured[4];
            std::printf("\nWhere the loads and stores waited (estimate: each waits the full latency of the level\n"
                        "that served it, none overlap; %s)\n",
                        all_measured ? "latencies measured by heapray-bench" : "typical latencies: run heapray-bench for yours");
            for (int l = 0; l < 5; ++l) {
                if (!count[l]) continue;
                std::printf("  %-11s %12s × %4.0f cycles = %14s cycles  %s of the accesses, %s of the waiting\n",
                            level_name(Level(l)), commas(count[l]).c_str(), cycles[l], commas(uint64_t(part[l])).c_str(),
                            pct(count[l], data).c_str(),
                            pct(uint64_t(part[l]), uint64_t(total)).c_str());
            }
            if (ghz > 0) std::printf("  total about %.3g million cycles, %.3g ms at %.2f GHz\n", total / 1e6, total / ghz / 1e6, ghz);
            else std::printf("  total about %.3g million cycles\n", total / 1e6);
            if (count[4] && part[4] > 0.2 * total)
                std::printf("  RAM served %s of the accesses but %s of the waiting: that is where to look.\n",
                            pct(count[4], data).c_str(), pct(uint64_t(part[4]), uint64_t(total)).c_str());
        }
    }
    std::puts("\nNot modelled: hardware prefetchers, out-of-order execution (real code overlaps much of\n"
              "this waiting), instruction fetch time.");
    if (!ok) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    return 0;
}
