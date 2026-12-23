// heapRay microbenchmarks. See heapray/bench.hpp.
#include "heapray/bench.hpp"

#include <sched.h>
#include <sys/mman.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>

namespace heapray {

namespace {

using Clock = std::chrono::steady_clock;

double since(Clock::time_point t0) { return std::chrono::duration<double>(Clock::now() - t0).count(); }

}  // namespace

bool pin_to_cpu(uint32_t cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    return sched_setaffinity(0, sizeof set, &set) == 0;
}

double measure_ghz(double seconds) {
    // 64 dependent additions per iteration: one cycle each on every x86-64 core of the last
    // twenty years. The loop counter runs in parallel with them.
    auto run = [](uint64_t iters) {
        uint64_t x = 0;
        asm volatile(
            "1:\n\t"
            ".rept 64\n\t"
            "add $1, %0\n\t"
            ".endr\n\t"
            "dec %1\n\t"
            "jnz 1b\n\t"
            : "+r"(x), "+r"(iters)
            :
            : "cc");
        return x;
    };
    // Warm up, so the core reaches its busy clock, then take the best of a few runs.
    auto t0 = Clock::now();
    while (since(t0) < seconds / 2) run(100000);
    double best = 0;
    for (int r = 0; r < 5; ++r) {
        uint64_t iters = 1, adds;
        double t;
        do {
            iters *= 2;
            auto t1 = Clock::now();
            run(iters);
            t = since(t1);
        } while (t < seconds / 10);
        adds = iters * 64;
        best = std::max(best, double(adds) / t / 1e9);
    }
    return best;
}

double chase_ns(uint64_t bytes, double seconds, int rounds, bool* huge_pages) {
    constexpr uint64_t kLine = 64, kHuge = 2 << 20;
    uint64_t lines = std::max<uint64_t>(bytes / kLine, 2);
    uint64_t size = (lines * kLine + kHuge - 1) / kHuge * kHuge;
    void* mem = mmap(nullptr, size + kHuge, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return 0;
    auto base = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(mem) + kHuge - 1) & ~(kHuge - 1));
    bool huge = madvise(base, size, MADV_HUGEPAGE) == 0;
    if (huge_pages) *huge_pages = huge;

    // A random cycle through all lines (Sattolo's algorithm): one pointer per line.
    std::vector<uint32_t> order(lines);
    for (uint64_t i = 0; i < lines; ++i) order[i] = uint32_t(i);
    std::mt19937_64 rng(42);
    for (uint64_t i = lines - 1; i > 0; --i) std::swap(order[i], order[std::uniform_int_distribution<uint64_t>(0, i - 1)(rng)]);
    for (uint64_t i = 0; i < lines; ++i)
        *reinterpret_cast<void**>(base + order[i] * kLine) = base + order[(i + 1) % lines] * kLine;

    void* p = base + order[0] * kLine;
    auto chase = [&](uint64_t steps) {
        void* q = p;
        for (uint64_t i = 0; i < steps; i += 8) {   // unrolled; each load still waits for the last
            q = *static_cast<void**>(q); q = *static_cast<void**>(q); q = *static_cast<void**>(q); q = *static_cast<void**>(q);
            q = *static_cast<void**>(q); q = *static_cast<void**>(q); q = *static_cast<void**>(q); q = *static_cast<void**>(q);
        }
        p = q;
    };
    chase(std::min<uint64_t>(lines * 2, 1 << 24));   // bring the buffer in, as far as it fits
    double best = 0;
    for (int r = 0; r < rounds; ++r) {
        uint64_t steps = 1 << 12;
        double t;
        for (;;) {
            auto t0 = Clock::now();
            chase(steps);
            t = since(t0);
            if (t >= seconds / 4 || steps > (uint64_t(1) << 34)) break;
            steps *= 2;
        }
        double ns = t * 1e9 / double(steps);
        best = r == 0 ? ns : std::min(best, ns);
    }
    asm volatile("" : : "r"(p) : "memory");   // keep the chase
    munmap(mem, size + kHuge);
    return best;
}

BenchResult run_bench(Machine& m, bool quick) {
    BenchResult res;
    // The first core and its first logical CPU.
    Component* core = nullptr;
    for (auto& c : m.components)
        if (c.kind == Kind::Core) { core = &c; break; }
    if (core)
        for (uint32_t ch : core->children)
            if (auto* t = std::get_if<ThreadInfo>(&m.components[ch].info)) { res.cpu = t->cpu; break; }
    pin_to_cpu(res.cpu);

    double t = quick ? 0.03 : 0.15;
    res.ghz = measure_ghz(quick ? 0.05 : 0.3);
    if (core) std::get<CoreInfo>(core->info).measured_ghz = Fact<double>::of(res.ghz, Source::Measured);

    // The data caches this CPU uses, smallest level first.
    std::vector<Component*> caches;
    for (auto& c : m.components)
        if (auto* ci = std::get_if<CacheInfo>(&c.info);
            ci && ci->type != CacheType::Instruction && ci->size_bytes.value &&
            std::find(ci->shared_by_cpus.begin(), ci->shared_by_cpus.end(), res.cpu) != ci->shared_by_cpus.end())
            caches.push_back(&c);
    std::sort(caches.begin(), caches.end(),
              [](Component* a, Component* b) { return std::get<CacheInfo>(a->info).level < std::get<CacheInfo>(b->info).level; });

    uint64_t largest = 0;
    for (Component* c : caches) {
        auto& ci = std::get<CacheInfo>(c->info);
        uint64_t bytes = ci.size_bytes.value / 2;
        std::string name = "L" + std::to_string(ci.level) + (ci.type == CacheType::Data ? "d" : "");
        LatencyPoint lp{name, bytes, 0, 0, c->id};
        bool huge = false;
        lp.ns = chase_ns(bytes, t, quick ? 2 : 3, &huge);
        res.huge_pages |= huge;
        lp.cycles = lp.ns * res.ghz;
        ci.latency_ns = Fact<double>::of(lp.ns, Source::Measured);
        ci.latency_cycles = Fact<double>::of(lp.cycles, Source::Measured);
        res.points.push_back(lp);
        largest = std::max(largest, ci.size_bytes.value);
    }
    // RAM: well beyond the last cache.
    uint64_t ram_bytes = std::max<uint64_t>(largest * 4, quick ? 64ull << 20 : 256ull << 20);
    LatencyPoint lp{"RAM", ram_bytes, 0, 0, kNoParent};
    lp.ns = chase_ns(ram_bytes, t * 2, quick ? 1 : 3);
    lp.cycles = lp.ns * res.ghz;
    for (auto& c : m.components)
        if (auto* mi = std::get_if<MemoryInfo>(&c.info)) {
            mi->latency_ns = Fact<double>::of(lp.ns, Source::Measured);
            mi->latency_cycles = Fact<double>::of(lp.cycles, Source::Measured);
            lp.component = c.id;
            break;
        }
    res.points.push_back(lp);
    return res;
}

}  // namespace heapray
