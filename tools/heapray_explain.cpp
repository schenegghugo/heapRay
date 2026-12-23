// heapray-explain: say what every load and store of a trace touched, in source terms.
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>

#include "heapray/explain.hpp"

using namespace heapray;

namespace {

void usage() {
    std::puts("usage: heapray-explain [options] run.hrt\n"
              "  --var NAME       only accesses to this variable (or heap block: \"heap #3\")\n"
              "  --function NAME  only accesses made by code in this function\n"
              "  --limit N        list at most N accesses (default 200; 0 for none, -1 for all)\n"
              "  --all            include accesses made by every module's code (the loader,\n"
              "                   libc...); by default only the program's own code is listed\n"
              "Lists each load and store with the function and source line that made it and what\n"
              "it touched: a global, a local of some frame, a heap block, a return address...\n"
              "Then sums up accesses per variable and lists the heap blocks.");
}

std::string base_name(const std::string& p) { return p.substr(p.find_last_of('/') + 1); }

struct Count {
    uint64_t loads = 0, stores = 0;
};

struct Explain : Explainer {
    std::string var, function;
    long long limit = 200;
    bool all = false;
    long long listed = 0;
    uint64_t matched = 0, skipped_other_code = 0;

    std::unordered_map<uint64_t, std::string> where_cache, function_cache;
    std::unordered_map<uint64_t, bool> own_cache;
    std::string exe;
    std::vector<TraceModule> exe_modules;   // the program's own module(s)
    // (what, name, owner) -> counts
    std::map<std::tuple<std::string, std::string, std::string>, Count> per_variable;
    std::map<uint64_t, Count> per_block;
    std::map<uint64_t, HeapBlock> blocks;   // every block ever, by id

    const std::string& fn_at(uint64_t pc) {
        auto [it, added] = function_cache.try_emplace(pc);
        if (added) it->second = symbols().function_name(pc);
        return it->second;
    }
    const std::string& where(uint64_t pc) {
        auto [it, added] = where_cache.try_emplace(pc);
        if (added) {
            auto l = symbols().user_line(pc);   // your line, also inside inlined STL code
            it->second = l ? base_name(l->file) + ":" + std::to_string(l->line) : "";
        }
        return it->second;
    }
    void process(const TraceProcess& p) override { exe = p.exe; }
    void module(const TraceModule& m) override {
        Explainer::module(m);
        if (m.path == exe) exe_modules.push_back(m);
        own_cache.clear();
    }
    bool own_code(uint64_t pc) {
        auto [it, added] = own_cache.try_emplace(pc);
        if (added)
            it->second = std::any_of(exe_modules.begin(), exe_modules.end(), [&](auto& m) { return m.contains(pc); });
        return it->second;
    }

    void alloc(const HeapAlloc& h) override {
        Explainer::alloc(h);
        auto it = live_blocks().find(h.addr);
        if (it != live_blocks().end()) blocks[it->second.id] = it->second;
    }

    void access(const Access& a) override {
        if (!all && !own_code(a.pc)) {
            ++skipped_other_code;
            return;
        }
        if (!function.empty() && fn_at(a.pc) != function) return;
        std::string name = a.describe();
        if (!var.empty()) {
            std::string whole = a.what == Access::What::Heap ? "heap #" + std::to_string(a.block->id)
                                : a.var                      ? a.var->name
                                                             : name;
            if (whole != var) return;
        }
        ++matched;
        bool load = a.ref.kind == RefKind::Read;

        if (a.what == Access::What::Global || a.what == Access::What::Local) {
            auto& c = per_variable[{what_name(a.what), a.var->name, a.var->function}];
            ++(load ? c.loads : c.stores);
        } else if (a.what == Access::What::Heap) {
            auto& c = per_block[a.block->id];
            ++(load ? c.loads : c.stores);
        }

        if (limit >= 0 && listed >= limit) return;
        ++listed;
        std::string kind = what_name(a.what);
        if (a.what == Access::What::Local) {
            kind += " of " + a.frame_function;
            if (a.frame_depth > 0) kind += " (" + std::to_string(a.frame_depth) + " frame" + (a.frame_depth > 1 ? "s" : "") + " up)";
        } else if (a.what == Access::What::Global && !a.frame_function.empty()) {
            kind = "static in " + a.frame_function;
        } else if (a.what == Access::What::Heap) {
            kind += ", " + std::to_string(a.block->size) + " bytes from " +
                    (a.block->site_line ? base_name(a.block->site_line->file) + ":" + std::to_string(a.block->site_line->line)
                                        : a.block->site_function);
        }
        std::printf("%10" PRIu64 "  %-16s %-18s %s %2u  0x%012" PRIx64 "  %-24s %s\n", a.index, fn_at(a.pc).c_str(),
                    where(a.pc).c_str(), load ? "load " : "store", a.ref.size, a.ref.addr, name.c_str(), kind.c_str());
    }
};

}  // namespace

int main(int argc, char** argv) {
    Explain e;
    std::string path;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--var" && i + 1 < argc) e.var = argv[++i];
        else if (a == "--function" && i + 1 < argc) e.function = argv[++i];
        else if (a == "--limit" && i + 1 < argc) e.limit = std::strtoll(argv[++i], nullptr, 10);
        else if (a == "--all") e.all = true;
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (path.empty() && a[0] != '-') path = a;
        else { usage(); return 2; }
    }
    if (path.empty()) { usage(); return 2; }

    std::printf("%10s  %-16s %-18s %-8s  %-14s  %-24s %s\n", "#", "function", "line", "access", "address", "what",
                "kind");
    std::string error;
    bool ok = read_trace(path, e, &error);

    if (e.limit >= 0 && e.listed >= e.limit && uint64_t(e.listed) < e.matched)
        std::printf("... %" PRIu64 " more (--limit)\n", e.matched - uint64_t(e.listed));
    if (e.skipped_other_code && !e.all)
        std::printf("\n%" PRIu64 " accesses by other modules' code (loader, libraries) not shown (--all shows them)\n",
                    e.skipped_other_code);
    for (const auto& m : e.unreadable_modules()) std::printf("warning: cannot read %s: no names for it\n", m.c_str());

    if (!e.per_variable.empty()) {
        std::puts("\nVariables");
        std::vector<std::pair<uint64_t, std::tuple<std::string, std::string, std::string>>> order;
        for (const auto& [k, c] : e.per_variable) order.emplace_back(c.loads + c.stores, k);
        std::sort(order.rbegin(), order.rend());
        for (const auto& [n, k] : order) {
            const auto& [what, name, owner] = k;
            const Count& c = e.per_variable[k];
            std::string label = what == "local" ? "local of " + owner : owner.empty() ? "global" : "static in " + owner;
            std::printf("  %-24s %-24s %8" PRIu64 " loads %8" PRIu64 " stores\n", name.c_str(), label.c_str(), c.loads,
                        c.stores);
        }
    }
    if (!e.blocks.empty() && (e.var.empty() || e.var.rfind("heap #", 0) == 0)) {
        std::puts("\nHeap blocks");
        for (const auto& [id, b] : e.blocks) {
            Count c = e.per_block.count(id) ? e.per_block[id] : Count{};
            std::string site = b.site_line ? base_name(b.site_line->file) + ":" + std::to_string(b.site_line->line) : "?";
            std::printf("  #%-4" PRIu64 " %10" PRIu64 " bytes  %-7s in %-20s at %-18s %8" PRIu64 " loads %8" PRIu64
                        " stores\n",
                        id, b.size, b.kind == AllocKind::Malloc ? "malloc" : b.kind == AllocKind::Calloc ? "calloc" : "realloc",
                        b.site_function.empty() ? "?" : b.site_function.c_str(), site.c_str(), c.loads, c.stores);
        }
    }
    if (!ok) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    return 0;
}
