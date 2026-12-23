// heapray-trace-dump: summarise a .hrt trace, and optionally list its first records.
#include <algorithm>
#include <cinttypes>
#include <filesystem>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "heapray/trace.hpp"

using namespace heapray;

namespace {

void usage() {
    std::puts("usage: heapray-trace-dump [--refs N] run.hrt\n"
              "  --refs N   also list the first N instruction/load/store records");
}

std::string short_path(const std::string& p) { return p.substr(p.find_last_of('/') + 1); }

std::string printable(const std::vector<uint8_t>& d) {
    std::string s;
    for (uint8_t c : d) {
        if (c == '\n') s += "\\n";
        else if (c == '\t') s += "\\t";
        else if (c == '"' || c == '\\') { s += '\\'; s += char(c); }
        else if (c >= 0x20 && c < 0x7f) s += char(c);
        else { char b[8]; std::snprintf(b, sizeof b, "\\x%02x", c); s += b; }
    }
    return s;
}

struct Counts {
    uint64_t instrs = 0, reads = 0, writes = 0, read_bytes = 0, write_bytes = 0;
};

std::string prot_str(uint32_t p) {
    std::string s = "---";
    if (p & hrt::kProtRead) s[0] = 'r';
    if (p & hrt::kProtWrite) s[1] = 'w';
    if (p & hrt::kProtExec) s[2] = 'x';
    return s;
}

// What a data address is, in the words the viewer will use.
const char* category(const MemoryRegion* r, const TraceModule* m) {
    if (!r) return m ? "image, unmapped?" : "unknown";
    switch (r->kind) {
    case RegionKind::Stack: return "stack";
    case RegionKind::Heap: return "heap (brk)";
    case RegionKind::Kernel: return "kernel (vdso, vvar)";
    case RegionKind::File:
    case RegionKind::Anon:
        if (m) {   // a segment of the executable or a library, .bss included
            if (r->prot & hrt::kProtExec) return "image code";
            if (r->prot & hrt::kProtWrite) return "image data, bss";
            return "image read-only data";
        }
        return r->kind == RegionKind::File ? "other mapped file" : "anonymous mmap";
    }
    return "?";
}

struct Summary : TraceVisitor {
    uint64_t list_refs = 0;   // how many records to print
    uint64_t seen_refs = 0;

    TraceProcess proc;
    std::vector<TraceModule> modules;
    std::map<uint32_t, Counts> per_thread;
    std::map<std::string, uint64_t> instrs_per_module;   // by module path, "?" when outside any
    std::vector<SyscallEnter> calls;
    std::vector<std::pair<size_t, int64_t>> results;    // index into calls, result
    std::map<uint32_t, size_t> open_call;                // tid -> index of its unanswered call
    Counts total;

    MemoryMap memory;
    size_t startup_regions = 0, memory_changes = 0;
    bool has_regions = false;

    // Loads and stores per region, as each region was at the time. They are put in categories
    // only at the end: DynamoRIO reports a library after the loader has already read and
    // relocated it, so whether a region is part of a module is known only later.
    struct RegionCount {
        MemoryRegion region;
        uint64_t loads = 0, stores = 0;
    };
    std::vector<RegionCount> region_counts;
    std::map<std::tuple<uint64_t, uint64_t, uint32_t, RegionKind>, size_t> region_index;
    const MemoryRegion* last_region = nullptr;   // reset whenever the map changes
    size_t last_index = 0;
    uint64_t unmapped_loads = 0, unmapped_stores = 0;

    // Cache of the module holding the last pc, since consecutive pcs are usually in the same one.
    const TraceModule* last = nullptr;

    const TraceModule* module_of(uint64_t a) {
        if (last && last->contains(a)) return last;
        for (auto it = modules.rbegin(); it != modules.rend(); ++it)
            if (it->contains(a)) return last = &*it;
        return nullptr;
    }

    void process(const TraceProcess& p) override { proc = p; }
    TraceFilter filt;
    std::optional<TraceStart> started;
    void filter(const TraceFilter& f) override { filt = f; }
    void start(uint32_t tid, uint64_t pc, uint64_t sp) override { started = TraceStart{tid, pc, sp}; }
    uint64_t allocs = 0, frees = 0, alloc_bytes = 0, call_instrs = 0, return_instrs = 0;
    void alloc(const HeapAlloc& a) override { ++allocs; alloc_bytes += a.size; }
    void free(const HeapFree&) override { ++frees; }
    void module(const TraceModule& m) override { modules.push_back(m); last = nullptr; }
    void refs(uint32_t tid, std::span<const Ref> rs) override {
        auto& c = per_thread[tid];
        for (const auto& r : rs) {
            const TraceModule* m = nullptr;
            switch (r.kind) {
            case RefKind::Instr:
                ++c.instrs;
                call_instrs += r.is_call();
                return_instrs += r.is_return();
                m = module_of(r.addr);
                ++instrs_per_module[m ? m->path : "?"];
                break;
            case RefKind::Read: ++c.reads; c.read_bytes += r.size; classify(r); break;
            case RefKind::Write: ++c.writes; c.write_bytes += r.size; classify(r); break;
            }
            if (seen_refs++ < list_refs) print_ref(tid, r);
        }
    }
    void classify(const Ref& r) {
        if (!has_regions) return;
        const MemoryRegion* g = memory.find(r.addr);
        if (!g) {
            ++(r.kind == RefKind::Read ? unmapped_loads : unmapped_stores);
            return;
        }
        if (g != last_region) {
            auto [it, added] = region_index.try_emplace({g->base, g->size, g->prot, g->kind}, region_counts.size());
            if (added) region_counts.push_back(RegionCount{*g});
            last_region = g;
            last_index = it->second;
        }
        auto& c = region_counts[last_index];
        ++(r.kind == RefKind::Read ? c.loads : c.stores);
    }
    void changed() {
        has_regions = true;
        last_region = nullptr;
    }
    void map(uint32_t tid, const MemoryRegion& r) override {
        changed();
        ++(tid == 0 ? startup_regions : memory_changes);
        memory.map(r);
    }
    void unmap(uint32_t, uint64_t base, uint64_t size) override {
        changed();
        ++memory_changes;
        memory.unmap(base, size);
    }
    void protect(uint32_t, uint64_t base, uint64_t size, uint32_t prot) override {
        changed();
        ++memory_changes;
        memory.protect(base, size, prot);
    }
    void print_ref(uint32_t tid, const Ref& r) {
        if (r.kind == RefKind::Instr) {
            const TraceModule* m = module_of(r.addr);
            if (m) std::printf("  [%u] instr  0x%016" PRIx64 "  %s+0x%" PRIx64 "  (%u bytes)\n", tid, r.addr,
                               short_path(m->path).c_str(), r.addr - m->base, r.size);
            else std::printf("  [%u] instr  0x%016" PRIx64 "  (%u bytes)\n", tid, r.addr, r.size);
        } else {
            std::printf("  [%u]   %s  0x%016" PRIx64 "  %u bytes\n", tid, r.kind == RefKind::Read ? "load " : "store",
                        r.addr, r.size);
        }
    }
    void syscall_enter(const SyscallEnter& s) override {
        open_call[s.tid] = calls.size();
        calls.push_back(s);
    }
    void syscall_exit(const SyscallExit& s) override {
        auto it = open_call.find(s.tid);
        if (it == open_call.end()) return;
        results.emplace_back(it->second, s.result);
        open_call.erase(it);
    }
};

}  // namespace

int main(int argc, char** argv) {
    Summary sum;
    std::string path;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--refs" && i + 1 < argc) sum.list_refs = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (path.empty() && a[0] != '-') path = a;
        else { usage(); return 2; }
    }
    if (path.empty()) { usage(); return 2; }

    if (sum.list_refs) std::printf("First %" PRIu64 " records\n", sum.list_refs);
    std::string error;
    bool ok = read_trace(path, sum, &error);
    if (sum.list_refs) std::puts("");

    std::printf("%s  pid %u  host %s\n", sum.proc.exe.c_str(), sum.proc.pid, sum.proc.hostname.c_str());
    if (!sum.filt.empty()) {
        std::string mods;
        for (const auto& m : sum.filt.modules) mods += (mods.empty() ? "" : ", ") + m;
        std::printf("Filters: from %s; modules %s\n", sum.filt.start.empty() ? "the start" : sum.filt.start.c_str(),
                    mods.empty() ? "all" : mods.c_str());
        if (sum.started) {
            const TraceModule* m = sum.module_of(sum.started->pc);
            std::printf("Recording started in thread %u at 0x%" PRIx64 " (%s+0x%" PRIx64 ")\n", sum.started->tid,
                        sum.started->pc, m ? short_path(m->path).c_str() : "?", m ? sum.started->pc - m->base : 0);
        } else if (!sum.filt.start.empty()) {
            std::printf("Recording never started: %s did not run\n", sum.filt.start.c_str());
        }
    }

    Counts& t = sum.total;
    for (const auto& [tid, c] : sum.per_thread) {
        t.instrs += c.instrs; t.reads += c.reads; t.writes += c.writes;
        t.read_bytes += c.read_bytes; t.write_bytes += c.write_bytes;
    }
    std::printf("\n%" PRIu64 " instructions, %" PRIu64 " loads (%" PRIu64 " bytes), %" PRIu64
                " stores (%" PRIu64 " bytes), %zu thread(s)\n",
                t.instrs, t.reads, t.read_bytes, t.writes, t.write_bytes, sum.per_thread.size());
    if (sum.call_instrs || sum.allocs || sum.frees)
        std::printf("%" PRIu64 " calls, %" PRIu64 " returns; %" PRIu64 " heap allocations (%" PRIu64
                    " bytes), %" PRIu64 " frees\n",
                    sum.call_instrs, sum.return_instrs, sum.allocs, sum.alloc_bytes, sum.frees);
    std::error_code ec;
    uint64_t file_bytes = std::filesystem::file_size(path, ec);
    uint64_t refs = t.instrs + t.reads + t.writes;
    if (!ec && refs)
        std::printf("File: %" PRIu64 " bytes, %.2f bytes per record (%.1f times smaller than unpacked)\n", file_bytes,
                    double(file_bytes) / double(refs), double(refs * sizeof(hrt::RawRef)) / double(file_bytes));

    std::printf("\nInstructions per module\n");
    std::vector<std::pair<uint64_t, std::string>> by_count;
    for (const auto& [m, n] : sum.instrs_per_module) by_count.emplace_back(n, m);
    std::sort(by_count.rbegin(), by_count.rend());
    for (const auto& [n, m] : by_count)
        std::printf("  %10" PRIu64 "  %5.1f%%  %s\n", n, t.instrs ? 100.0 * double(n) / double(t.instrs) : 0.0,
                    m.c_str());

    std::printf("\nModules (%zu)\n", sum.modules.size());
    for (const auto& m : sum.modules)
        std::printf("  0x%016" PRIx64 "  %8" PRIu64 " KiB  %s\n", m.base, m.size / 1024, m.path.c_str());

    if (sum.has_regions) {
        std::printf("\nLoads and stores by region\n");
        uint64_t all = t.reads + t.writes;
        std::map<std::string, std::pair<uint64_t, uint64_t>> by_category;   // loads, stores
        for (const auto& c : sum.region_counts) {
            auto& n = by_category[category(&c.region, sum.module_of(c.region.base))];
            n.first += c.loads;
            n.second += c.stores;
        }
        if (sum.unmapped_loads + sum.unmapped_stores)
            by_category[category(nullptr, nullptr)] = {sum.unmapped_loads, sum.unmapped_stores};
        std::vector<std::pair<uint64_t, std::string>> cats;
        for (const auto& [c, n] : by_category) cats.emplace_back(n.first + n.second, c);
        std::sort(cats.rbegin(), cats.rend());
        for (const auto& [n, c] : cats) {
            auto [loads, stores] = by_category[c];
            std::printf("  %-22s %10" PRIu64 " loads  %10" PRIu64 " stores  %5.1f%%\n", c.c_str(), loads, stores,
                        all ? 100.0 * double(n) / double(all) : 0.0);
        }

        auto regions = sum.memory.regions();
        std::printf("\nMemory at exit (%zu regions; %zu at start-up, then %zu changes)\n", regions.size(),
                    sum.startup_regions, sum.memory_changes);
        for (const auto& r : regions) {
            std::string name = r.path;
            if (const TraceModule* m = sum.module_of(r.base); m && name.empty()) name = short_path(m->path) + " (bss)";
            std::printf("  0x%016" PRIx64 "-0x%016" PRIx64 "  %s  %-6s %8" PRIu64 " KiB  %s\n", r.base, r.end(),
                        prot_str(r.prot).c_str(), region_kind_name(r.kind), r.size / 1024, name.c_str());
        }
    } else {
        std::printf("\nNo memory regions (a version 1 trace)\n");
    }

    std::vector<std::optional<int64_t>> result(sum.calls.size());
    for (const auto& [i, r] : sum.results) result[i] = r;
    std::printf("\nSystem calls (%zu)\n", sum.calls.size());
    for (size_t i = 0; i < sum.calls.size(); ++i) {
        const auto& s = sum.calls[i];
        const char* name = syscall_name(s.number);
        std::printf("  [%u] %s", s.tid, *name ? name : ("#" + std::to_string(s.number)).c_str());
        if (s.number == 1)
            std::printf("(%" PRIu64 ", \"%s\", %" PRIu64 ")", s.args[0], printable(s.data).c_str(), s.args[2]);
        bool address = s.number == 9 || s.number == 12 || s.number == 25;   // mmap, brk, mremap
        if (result[i] && address && *result[i] >= 0) std::printf(" = 0x%" PRIx64 "\n", uint64_t(*result[i]));
        else if (result[i]) std::printf(" = %" PRId64 "\n", *result[i]);
        else std::printf("  (did not return)\n");
    }

    if (!ok) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    return 0;
}
