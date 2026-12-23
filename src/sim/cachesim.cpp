// heapRay cache, TLB and page-walk simulator. The model is described in heapray/cachesim.hpp.
#include "heapray/cachesim.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <unordered_map>

#include "heapray/trace_pack.hpp"
#include "sim/events_format.hpp"

namespace heapray {

const char* level_name(Level l) {
    switch (l) {
    case Level::L1: return "L1";
    case Level::L2: return "L2";
    case Level::L3: return "L3";
    case Level::OtherCore: return "other core";
    case Level::Ram: return "RAM";
    case Level::None: return "-";
    }
    return "?";
}

const char* inclusion_name(Inclusion i) {
    switch (i) {
    case Inclusion::Inclusive: return "inclusive";
    case Inclusion::Victim: return "victim (exclusive)";
    case Inclusion::Nine: return "non-inclusive";
    }
    return "?";
}

namespace {

constexpr uint64_t kPage = 4096;
constexpr int kPageShift = 12;

// ---- one set-associative cache (or TLB, or page-walk cache) ---------------------------------

using Line = CacheLine;

struct Cache {
    CacheDesc d;
    std::vector<Line> lines;   // sets * ways
    uint64_t clock = 0;
    CacheStats* stats = nullptr;

    void init() { lines.assign(size_t(d.sets) * d.ways, Line{}); }
    Line* set_of(uint64_t tag) { return &lines[size_t(tag % d.sets) * d.ways]; }

    // Looks up and counts the access; touches the line on a hit.
    Line* lookup(uint64_t tag) {
        ++stats->accesses;
        Line* l = find(tag);
        if (l) {
            ++stats->hits;
            l->stamp = ++clock;
        }
        return l;
    }
    Line* find(uint64_t tag) {
        Line* s = set_of(tag);
        for (uint32_t w = 0; w < d.ways; ++w)
            if (s[w].valid && s[w].tag == tag) return &s[w];
        return nullptr;
    }
    // Inserts a line that is not present; returns the line it replaced, if any.
    std::optional<Line> insert(uint64_t tag, uint64_t vline, bool dirty) {
        Line* s = set_of(tag);
        Line* victim = &s[0];
        for (uint32_t w = 0; w < d.ways; ++w) {
            if (!s[w].valid) { victim = &s[w]; break; }
            if (s[w].stamp < victim->stamp) victim = &s[w];
        }
        std::optional<Line> out;
        if (victim->valid) {
            out = *victim;
            ++stats->evictions;
        }
        *victim = Line{tag, vline, ++clock, true, dirty};
        return out;
    }
    std::optional<Line> remove(uint64_t tag) {
        Line* l = find(tag);
        if (!l) return std::nullopt;
        Line out = *l;
        l->valid = false;
        return out;
    }
};

uint32_t log2_of(uint64_t v) {
    uint32_t n = 0;
    while ((uint64_t(1) << (n + 1)) <= v) ++n;
    return n;
}

}  // namespace

// ---- the simulator ----------------------------------------------------------------------------

struct Simulator::Impl {
    Machine machine;   // a copy: callers may pass a temporary
    SimOptions opts;
    SimSummary summary;
    std::vector<CacheDesc> descs;
    std::vector<std::unique_ptr<Cache>> caches;   // by desc id
    std::vector<std::string> warnings;

    struct Core {
        int index = -1;
        Cache *l1d = nullptr, *l1i = nullptr, *l2 = nullptr, *l3 = nullptr;
        Cache *dtlb1 = nullptr, *itlb1 = nullptr, *dtlb2 = nullptr, *itlb2 = nullptr;
        Cache* pwc[3] = {};   // PML4E, PDPTE, PDE
    };
    std::map<int, Core> cores;                  // by core index
    std::map<uint32_t, Cache*> shared_caches;   // by .hrm component
    std::unordered_map<uint32_t, int> thread_core;
    int next_core = -1;

    Inclusion l2_policy = Inclusion::Nine, l3_policy = Inclusion::Nine;
    uint32_t line_shift = 6;

    // Physical memory: frames on first touch, through a bijection of [0, 2^frame_bits).
    uint32_t frame_bits = 22;   // 16 GiB of 4 KiB frames
    uint64_t next_frame = 0;
    std::unordered_map<uint64_t, uint64_t> page_frame;    // virtual page -> frame
    std::unordered_map<uint64_t, uint64_t> table_frame;   // (level, prefix) -> frame

    uint64_t ref_index = 0;   // of the ref being simulated
    std::function<void(const Eviction&)> eviction_hook;
    std::function<void(const Walk&)> walk_hook;

    // Output (see Simulator::open_output).
    std::FILE* out = nullptr;
    bool write_ok = true;
    std::vector<uint8_t> outcome_buf;
    uint64_t outcome_first = 0;
    std::vector<Eviction> eviction_buf;
    std::vector<Walk> walk_buf;
    size_t descs_written = 0;

    Impl(const Machine& m, SimOptions o) : machine(m), opts(o) {}

    // ---- configuration from the machine model

    std::vector<const Component*> core_components() const {
        std::vector<const Component*> v;
        for (const auto& c : machine.components)
            if (c.kind == Kind::Core) v.push_back(&c);
        return v;
    }

    const PackageInfo* package_of(const Component& c) const {
        for (uint32_t p = c.parent; p != kNoParent; p = machine.components[p].parent)
            if (auto* pi = std::get_if<PackageInfo>(&machine.components[p].info)) return pi;
        return nullptr;
    }

    void infer_policies(const PackageInfo* pkg) {
        if (pkg && pkg->vendor == "AuthenticAMD" && pkg->family.value >= 0x17) {
            l2_policy = Inclusion::Inclusive;   // Zen: L2 includes L1
            l3_policy = Inclusion::Victim;      // Zen: L3 is filled by L2 evictions
        } else if (pkg && pkg->vendor == "GenuineIntel") {
            l2_policy = Inclusion::Nine;
            l3_policy = Inclusion::Inclusive;
        }
        if (opts.l3) l3_policy = *opts.l3;
    }

    Cache* add_cache(CacheDesc d) {
        d.id = uint8_t(descs.size());
        if (d.ways == 0) d.ways = 1;
        if (d.sets == 0) d.sets = 1;
        auto c = std::make_unique<Cache>();
        c->d = d;
        c->init();
        descs.push_back(d);
        summary.per_cache.emplace_back();
        caches.push_back(std::move(c));
        // per_cache may have reallocated: rebind every cache's stats.
        for (size_t i = 0; i < caches.size(); ++i) caches[i]->stats = &summary.per_cache[i];
        return caches.back().get();
    }

    CacheDesc cache_desc(const Component& comp, const CacheInfo& ci, int core) {
        CacheDesc d;
        d.level = ci.level;
        d.type = ci.type;
        d.line = ci.line_bytes.known() && ci.line_bytes.value ? ci.line_bytes.value : 64;
        d.size = ci.size_bytes.value;
        bool fully = ci.ways.known() && ci.ways.value == 0;
        d.ways = fully ? uint32_t(d.size / d.line) : (ci.ways.known() ? ci.ways.value : 8);
        d.sets = fully ? 1 : (ci.sets.known() && ci.sets.value ? ci.sets.value : uint32_t(d.size / (uint64_t(d.line) * d.ways)));
        if (!ci.ways.known()) warnings.push_back(comp.label + ": ways unknown, assuming 8");
        d.component = comp.id;
        d.core = core;
        d.inclusion = ci.level == 2 ? l2_policy : ci.level >= 3 ? l3_policy : Inclusion::Nine;
        const char* t = ci.type == CacheType::Data ? "d" : ci.type == CacheType::Instruction ? "i" : "";
        d.label = (core >= 0 ? "core " + std::to_string(core) + " " : std::string()) + "L" + std::to_string(ci.level) + t;
        return d;
    }

    Core& core_for(uint32_t tid) {
        auto it = thread_core.find(tid);
        if (it != thread_core.end()) return cores[it->second];
        auto comps = core_components();
        int n = std::max<int>(1, int(comps.size()));
        int idx = next_core < 0 ? int(opts.core % uint32_t(n)) : next_core;
        next_core = (idx + 1) % n;
        thread_core[tid] = idx;
        if (!cores.count(idx)) build_core(idx, comps.empty() ? nullptr : comps[size_t(idx)]);
        return cores[idx];
    }

    void build_core(int idx, const Component* comp) {
        Core& core = cores[idx];
        core.index = idx;
        if (cores.size() == 1) infer_policies(comp ? package_of(*comp) : nullptr);

        uint32_t cpu = UINT32_MAX;
        if (comp)
            for (uint32_t ch : comp->children)
                if (auto* t = std::get_if<ThreadInfo>(&machine.components[ch].info)) { cpu = t->cpu; break; }

        for (const auto& c : machine.components) {
            if (auto* ci = std::get_if<CacheInfo>(&c.info)) {
                bool mine = std::find(ci->shared_by_cpus.begin(), ci->shared_by_cpus.end(), cpu) != ci->shared_by_cpus.end() ||
                            (ci->shared_by_cpus.empty() && comp && c.parent == comp->id);
                if (!mine) continue;
                bool shared = ci->level >= 3 || (comp && c.parent != comp->id);
                Cache* cache = nullptr;
                if (shared) {
                    auto [it, added] = shared_caches.try_emplace(c.id, nullptr);
                    if (added) it->second = add_cache(cache_desc(c, *ci, -1));
                    cache = it->second;
                } else {
                    cache = add_cache(cache_desc(c, *ci, idx));
                }
                if (ci->level == 1 && ci->type == CacheType::Instruction) core.l1i = cache;
                else if (ci->level == 1) core.l1d = cache;
                else if (ci->level == 2) core.l2 = cache;
                else if (ci->level == 3) core.l3 = cache;
            } else if (auto* ti = std::get_if<TlbInfo>(&c.info)) {
                if (!comp || c.parent != comp->id || ti->page_sizes.find("4K") == std::string::npos) continue;
                CacheDesc d;
                d.tlb = true;
                d.level = ti->level;
                d.type = ti->type;
                d.line = uint32_t(kPage);
                uint32_t entries = ti->entries.value ? ti->entries.value : 64;
                bool fully = !ti->ways.known() || ti->ways.value == 0 || ti->ways.value >= entries;
                d.ways = fully ? entries : ti->ways.value;
                d.sets = fully ? 1 : entries / d.ways;
                d.size = entries;
                d.component = c.id;
                d.core = idx;
                d.label = "core " + std::to_string(idx) + " L" + std::to_string(ti->level) +
                          (ti->type == CacheType::Instruction ? " iTLB" : ti->type == CacheType::Data ? " dTLB" : " TLB");
                Cache* t = add_cache(d);
                bool inst = ti->type == CacheType::Instruction, data = ti->type == CacheType::Data;
                if (ti->level == 1) {
                    if (!data && !core.itlb1) core.itlb1 = t;
                    if (!inst && !core.dtlb1) core.dtlb1 = t;
                } else {
                    if (!data && !core.itlb2) core.itlb2 = t;
                    if (!inst && !core.dtlb2) core.dtlb2 = t;
                }
            }
        }

        // Defaults where the machine model has nothing (a model from elsewhere, a VM).
        auto fallback = [&](Cache*& slot, uint8_t level, CacheType type, uint64_t size, uint32_t ways, const char* what) {
            if (slot) return;
            CacheDesc d;
            d.level = level;
            d.type = type;
            d.line = 64;
            d.size = size;
            d.ways = ways;
            d.sets = uint32_t(size / (64ull * ways));
            d.core = level < 3 ? idx : -1;
            d.inclusion = level == 2 ? l2_policy : level >= 3 ? l3_policy : Inclusion::Nine;
            d.label = (level < 3 ? "core " + std::to_string(idx) + " " : std::string()) + what + " (assumed)";
            slot = add_cache(d);
            warnings.push_back(std::string("no ") + what + " in the machine model: assuming " + std::to_string(size / 1024) +
                               " KiB, " + std::to_string(ways) + "-way");
        };
        fallback(core.l1d, 1, CacheType::Data, 32 << 10, 8, "L1d");
        fallback(core.l1i, 1, CacheType::Instruction, 32 << 10, 8, "L1i");
        fallback(core.l2, 2, CacheType::Unified, 512 << 10, 8, "L2");
        auto tlb_fallback = [&](Cache*& slot, uint8_t level, uint32_t entries, uint32_t ways, const char* what) {
            if (slot) return;
            CacheDesc d;
            d.tlb = true;
            d.level = level;
            d.line = uint32_t(kPage);
            d.size = entries;
            d.ways = ways;
            d.sets = entries / ways;
            d.core = idx;
            d.label = "core " + std::to_string(idx) + " " + what + " (assumed)";
            slot = add_cache(d);
        };
        tlb_fallback(core.dtlb1, 1, 64, 64, "L1 dTLB");
        tlb_fallback(core.itlb1, 1, 64, 64, "L1 iTLB");
        tlb_fallback(core.dtlb2, 2, 2048, 8, "L2 dTLB");
        if (!core.itlb2) core.itlb2 = core.dtlb2;

        // Page-walk caches: sizes are not published; inferred.
        const char* pwc_names[3] = {"PML4E", "PDPTE", "PDE"};
        for (int i = 0; i < 3; ++i) {
            CacheDesc d;
            d.tlb = true;
            d.level = 0;
            d.line = 0;
            d.size = 32;
            d.ways = 32;
            d.sets = 1;
            d.core = idx;
            d.label = "core " + std::to_string(idx) + " page-walk cache " + pwc_names[i] + " (assumed 32 entries)";
            core.pwc[i] = add_cache(d);
        }
        line_shift = log2_of(core.l1d->d.line);

        for (const auto& c : machine.components)
            if (auto* mi = std::get_if<MemoryInfo>(&c.info); mi && mi->total_bytes.value)
                frame_bits = std::max<uint32_t>(16, log2_of(mi->total_bytes.value / kPage - 1) + 1);
        write_new_descs();
    }

    // ---- physical memory

    uint64_t scramble(uint64_t x) const {
        uint64_t mask = (uint64_t(1) << frame_bits) - 1;
        x = (x ^ opts.seed) & mask;
        for (int round = 0; round < 3; ++round) {   // odd multiply and xorshift: bijections mod 2^k
            x = (x * 0x9E3779B97F4A7C15ull) & mask;
            x ^= x >> (frame_bits / 2 + 1);
        }
        return x;
    }
    uint64_t new_frame() { return scramble(next_frame++); }

    uint64_t phys(uint64_t vaddr) {
        auto [it, added] = page_frame.try_emplace(vaddr >> kPageShift, 0);
        if (added) {
            it->second = new_frame();
            ++summary.pages;
        }
        return it->second << kPageShift | (vaddr & (kPage - 1));
    }

    // ---- events

    void evicted(Cache* c, const Line& l, uint8_t flags) {
        if (l.dirty) ++c->stats->writebacks;   // dirty data leaves this level
        if (eviction_hook && !c->d.tlb)
            eviction_hook(Eviction{ref_index, l.vline, c->d.id, uint8_t(flags | (l.dirty ? Eviction::kDirty : 0))});
        if (!out || c->d.tlb) return;
        eviction_buf.push_back(Eviction{ref_index, l.vline, c->d.id, uint8_t(flags | (l.dirty ? Eviction::kDirty : 0))});
        if (eviction_buf.size() >= 4096) flush_evictions();
    }

    // ---- the hierarchy

    void ram_write() { ++summary.ram_writes; }

    // Puts a line into the L3 (or memory, without one) after it left the L2.
    void to_l3(Core& core, const Line& l) {
        Cache* l3 = core.l3;
        if (!l3) {
            if (l.dirty) ram_write();
            return;
        }
        if (Line* have = l3->find(l.tag)) {   // inclusive, or a NINE L3 that has it
            have->dirty |= l.dirty;
            return;
        }
        if (l3->d.inclusion == Inclusion::Victim || l.dirty) fill_l3(core, l.tag, l.vline, l.dirty);
    }

    void fill_l3(Core& core, uint64_t tag, uint64_t vline, bool dirty) {
        auto e = core.l3->insert(tag, vline, dirty);
        if (!e) return;
        bool dirty_out = e->dirty;
        if (core.l3->d.inclusion == Inclusion::Inclusive) {   // remove it from every core above
            for (auto& [i, other] : cores) {
                if (other.l3 != core.l3) continue;
                for (Cache* c : {other.l1d, other.l1i, other.l2})
                    if (auto r = c->remove(e->tag)) {
                        dirty_out |= r->dirty;
                        evicted(c, *r, Eviction::kBackInvalidate);
                    }
            }
        }
        e->dirty = dirty_out;
        evicted(core.l3, *e, 0);
        if (dirty_out) ram_write();
    }

    void fill_l2(Core& core, uint64_t tag, uint64_t vline, bool dirty) {
        auto e = core.l2->insert(tag, vline, dirty);
        if (!e) return;
        if (core.l2->d.inclusion == Inclusion::Inclusive) {   // the L1s lose it too
            for (Cache* c : {core.l1d, core.l1i})
                if (auto r = c->remove(e->tag)) {
                    e->dirty |= r->dirty;
                    evicted(c, *r, Eviction::kBackInvalidate);
                }
        }
        bool to_next = core.l3 && (core.l3->d.inclusion == Inclusion::Victim || e->dirty);
        evicted(core.l2, *e, to_next ? Eviction::kToNext : 0);
        to_l3(core, *e);
    }

    void fill_l1(Core& core, Cache* l1, uint64_t tag, uint64_t vline, bool dirty) {
        auto e = l1->insert(tag, vline, dirty);
        if (!e) return;
        evicted(l1, *e, e->dirty ? Eviction::kToNext : 0);
        if (!e->dirty) return;
        if (Line* have = core.l2->find(e->tag)) have->dirty = true;   // write back into L2
        else fill_l2(core, e->tag, e->vline, true);
    }

    // Stores invalidate other cores' private copies.
    void invalidate_others(Core& core, uint64_t tag) {
        for (auto& [i, other] : cores) {
            if (i == core.index) continue;
            bool dirty = false;
            for (Cache* c : {other.l1d, other.l1i, other.l2})
                if (auto r = c->remove(tag)) {
                    ++c->stats->invalidations;
                    dirty |= r->dirty;
                    evicted(c, *r, Eviction::kCoherence);
                }
            if (dirty && core.l3) to_l3(core, Line{tag, 0, 0, true, true});
        }
    }

    // A copy in another core's private caches, for a miss in our own.
    bool from_other_core(Core& core, uint64_t tag) {
        for (auto& [i, other] : cores) {
            if (i == core.index) continue;
            for (Cache* c : {other.l2, other.l1d})
                if (Line* l = c->find(tag)) {
                    l->dirty = false;   // shared from now on; the data goes back to L3/memory
                    return true;
                }
        }
        return false;
    }

    // One line through the hierarchy, from an L1 down.
    Level access_line(Core& core, Cache* l1, uint64_t paddr, uint64_t vaddr, bool write) {
        uint64_t tag = paddr >> line_shift, vline = vaddr >> line_shift << line_shift;
        Level level;
        if (Line* l = l1->lookup(tag)) {
            l->dirty |= write;
            level = Level::L1;
        } else {
            bool dirty = false;
            if (core.l2->lookup(tag)) {
                level = Level::L2;
            } else if (core.l3 && core.l3->lookup(tag)) {
                level = Level::L3;
                if (core.l3->d.inclusion == Inclusion::Victim) {   // moves back up, out of L3
                    auto r = core.l3->remove(tag);
                    dirty = r && r->dirty;
                }
                fill_l2(core, tag, vline, dirty);
            } else if (cores.size() > 1 && from_other_core(core, tag)) {
                level = Level::OtherCore;
                fill_l2(core, tag, vline, false);
            } else {
                level = Level::Ram;
                ++summary.ram_reads;
                if (core.l3 && core.l3->d.inclusion != Inclusion::Victim) fill_l3(core, tag, vline, false);
                fill_l2(core, tag, vline, false);
            }
            fill_l1(core, l1, tag, vline, write);
        }
        if (write && cores.size() > 1) invalidate_others(core, tag);
        return level;
    }

    // A page-table entry read by the walker, through L2.
    Level walker_read(Core& core, uint64_t paddr) {
        uint64_t tag = paddr >> line_shift;
        if (core.l2->lookup(tag)) return Level::L2;
        if (core.l3 && core.l3->lookup(tag)) {
            bool dirty = false;
            if (core.l3->d.inclusion == Inclusion::Victim) {
                auto r = core.l3->remove(tag);
                dirty = r && r->dirty;
            }
            fill_l2(core, tag, 0, dirty);
            return Level::L3;
        }
        ++summary.ram_reads;
        if (core.l3 && core.l3->d.inclusion != Inclusion::Victim) fill_l3(core, tag, 0, false);
        fill_l2(core, tag, 0, false);
        return Level::Ram;
    }

    uint64_t table(int level, uint64_t prefix) {
        auto [it, added] = table_frame.try_emplace(prefix << 3 | uint64_t(level), 0);
        if (added) it->second = new_frame();
        return it->second;
    }

    TlbResult translate(Core& core, uint64_t vaddr, bool ifetch) {
        uint64_t vpn = vaddr >> kPageShift;
        Cache* t1 = ifetch ? core.itlb1 : core.dtlb1;
        Cache* t2 = ifetch ? core.itlb2 : core.dtlb2;
        if (t1->lookup(vpn)) return TlbResult::L1;
        if (t2->lookup(vpn)) {
            t1->insert(vpn, vpn << kPageShift, false);
            return TlbResult::L2;
        }
        // Page walk: PML4 (bits 47-39), PDPT (38-30), PD (29-21), PT (20-12). The page-walk
        // caches let it skip the upper levels.
        Walk w;
        w.ref_index = ref_index;
        w.vpage = vpn << kPageShift;
        w.entry.fill(Level::None);
        int first = 0;   // the first level to read from memory
        if (core.pwc[2]->lookup(vaddr >> 21)) first = 3;
        else if (core.pwc[1]->lookup(vaddr >> 30)) first = 2;
        else if (core.pwc[0]->lookup(vaddr >> 39)) first = 1;
        for (int lvl = first; lvl < 4; ++lvl) {
            int shift = 39 - 9 * lvl;
            uint64_t frame = table(lvl, lvl == 0 ? 0 : vaddr >> (shift + 9));
            uint64_t entry = frame << kPageShift | ((vaddr >> shift) & 511) * 8;
            w.entry[size_t(lvl)] = walker_read(core, entry);
        }
        for (int i = 0; i < 3; ++i) {
            uint64_t key = vaddr >> (39 - 9 * i);
            if (!core.pwc[i]->find(key)) core.pwc[i]->insert(key, 0, false);
        }
        t2->insert(vpn, vpn << kPageShift, false);
        t1->insert(vpn, vpn << kPageShift, false);
        ++summary.walks;
        if (walk_hook) walk_hook(w);
        if (out) {
            walk_buf.push_back(w);
            if (walk_buf.size() >= 4096) flush_walks();
        }
        return TlbResult::Walk;
    }

    Outcome access(uint32_t tid, const Ref& r) {
        Core& core = core_for(tid);
        bool ifetch = r.kind == RefKind::Instr;
        if (ifetch && !opts.ifetch) return Outcome{};
        Cache* l1 = ifetch ? core.l1i : core.l1d;
        bool write = r.kind == RefKind::Write;
        uint64_t size = std::max<uint32_t>(r.size, 1);
        uint64_t first = r.addr >> line_shift, last = (r.addr + size - 1) >> line_shift;
        Outcome o{Level::L1, TlbResult::L1, first != last};
        // An access larger than two lines (fxsave, a vector of 64+ bytes) touches each one.
        for (uint64_t line = first; line <= last && line - first < 64; ++line) {
            uint64_t va = line == first ? r.addr : line << line_shift;
            TlbResult t = translate(core, va, ifetch);
            Level l = access_line(core, l1, phys(va), va, write);
            if (uint8_t(t) > uint8_t(o.tlb)) o.tlb = t;
            if (uint8_t(l) > uint8_t(o.level)) o.level = l;
        }
        ++summary.simulated;
        return o;
    }

    // ---- output

    void put(const void* p, size_t n) {
        if (out && n && std::fwrite(p, 1, n, out) != n) write_ok = false;
    }
    void record(uint8_t type, const std::vector<uint8_t>& payload) {
        uint8_t h[8] = {type, 0, 0, 0};
        uint32_t n = uint32_t(payload.size());
        std::memcpy(h + 4, &n, 4);
        put(h, 8);
        put(payload.data(), payload.size());
    }

    void write_new_descs();
    void flush_outcomes();
    void flush_evictions();
    void flush_walks();
    void write_summary();
};

// ---- writing the .hre file ----------------------------------------------------------------

using namespace hre;

void Simulator::Impl::write_new_descs() {
    if (!out || descs_written == descs.size()) return;
    Bytes b;
    b.u32(uint32_t(descs.size() - descs_written));
    for (; descs_written < descs.size(); ++descs_written) {
        const CacheDesc& d = descs[descs_written];
        CacheFixed fx{d.id, uint8_t(d.tlb), d.level, uint8_t(d.type), uint8_t(d.inclusion), {}, d.sets, d.ways, d.line,
                      d.component, d.core, uint32_t(d.label.size()), d.size};
        b.put(&fx, sizeof fx);
        b.put(d.label.data(), d.label.size());
    }
    record(kCaches, b.b);
}

void Simulator::Impl::flush_outcomes() {
    if (!out || outcome_buf.empty()) return;
    Bytes b;
    b.u64(outcome_first);
    b.u32(uint32_t(outcome_buf.size()));
    for (size_t i = 0; i < outcome_buf.size();) {   // run-length: value, varint run
        size_t j = i;
        while (j < outcome_buf.size() && outcome_buf[j] == outcome_buf[i]) ++j;
        b.b.push_back(outcome_buf[i]);
        b.varint(j - i);
        i = j;
    }
    record(kOutcomes, b.b);
    outcome_first += outcome_buf.size();
    outcome_buf.clear();
}

void Simulator::Impl::flush_evictions() {
    if (!out || eviction_buf.empty()) return;
    Bytes b;
    b.u32(uint32_t(eviction_buf.size()));
    uint64_t ref = 0, vline = 0;
    for (const Eviction& e : eviction_buf) {
        b.varint(e.ref_index - ref);
        b.varint(hrt::zigzag(e.vline - vline));
        b.b.push_back(e.cache);
        b.b.push_back(e.flags);
        ref = e.ref_index;
        vline = e.vline;
    }
    record(kEvictions, b.b);
    eviction_buf.clear();
}

void Simulator::Impl::flush_walks() {
    if (!out || walk_buf.empty()) return;
    Bytes b;
    b.u32(uint32_t(walk_buf.size()));
    uint64_t ref = 0, page = 0;
    for (const Walk& w : walk_buf) {
        b.varint(w.ref_index - ref);
        b.varint(hrt::zigzag((w.vpage >> 12) - page));
        uint16_t e = 0;
        for (int i = 0; i < 4; ++i) e = uint16_t(e | uint16_t(uint8_t(w.entry[size_t(i)]) & 15) << (4 * i));
        b.put(&e, 2);
        ref = w.ref_index;
        page = w.vpage >> 12;
    }
    record(kWalks, b.b);
    walk_buf.clear();
}

void Simulator::Impl::write_summary() {
    Bytes b;
    for (uint64_t v : {summary.refs, summary.simulated, summary.walks, summary.ram_reads, summary.ram_writes, summary.pages})
        b.u64(v);
    for (uint64_t v : summary.level_count) b.u64(v);
    b.u32(uint32_t(summary.per_cache.size()));
    for (const CacheStats& c : summary.per_cache)
        for (uint64_t v : {c.accesses, c.hits, c.evictions, c.writebacks, c.invalidations}) b.u64(v);
    record(kSummary, b.b);
}

// ---- Simulator ------------------------------------------------------------------------------

Simulator::Simulator(const Machine& m, SimOptions opts) : impl_(std::make_unique<Impl>(m, opts)) {}

Simulator::~Simulator() {
    if (impl_->out) std::fclose(impl_->out);
}

bool Simulator::open_output(const std::string& path, const SimInfo& info) {
    impl_->out = std::fopen(path.c_str(), "wb");
    if (!impl_->out) return false;
    impl_->put(kEventsMagic, 8);
    impl_->put(&kEventsVersion, 4);
    Bytes b;
    b.u64(info.trace_bytes);
    for (const std::string* s : {&info.trace, &info.machine, &info.cpu, &info.options, &info.not_modelled}) b.str(*s);
    impl_->record(kInfo, b.b);
    impl_->write_new_descs();
    return impl_->write_ok;
}

bool Simulator::finish() {
    Impl& m = *impl_;
    m.flush_outcomes();
    m.flush_evictions();
    m.flush_walks();
    m.write_new_descs();
    // Dirty lines still cached are not written back: the run ended, nothing is evicted.
    if (m.out) {
        m.write_summary();
        if (std::fclose(m.out) != 0) m.write_ok = false;
        m.out = nullptr;
    }
    return m.write_ok;
}

const std::vector<CacheDesc>& Simulator::caches() const { return impl_->descs; }
const SimSummary& Simulator::summary() const { return impl_->summary; }
std::vector<std::string> Simulator::warnings() const { return impl_->warnings; }

// ---- looking inside ---------------------------------------------------------------------------

std::span<const CacheLine> Simulator::lines(uint8_t cache) const {
    if (cache >= impl_->caches.size()) return {};
    return impl_->caches[cache]->lines;
}

std::optional<uint32_t> Simulator::set_of(uint8_t cache, uint64_t vaddr) const {
    const Impl& m = *impl_;
    if (cache >= m.caches.size()) return std::nullopt;
    const Cache& c = *m.caches[cache];
    if (c.d.tlb) return uint32_t((vaddr >> kPageShift) % c.d.sets);
    auto it = m.page_frame.find(vaddr >> kPageShift);
    if (it == m.page_frame.end()) return std::nullopt;
    uint64_t paddr = it->second << kPageShift | (vaddr & (kPage - 1));
    return uint32_t((paddr >> m.line_shift) % c.d.sets);
}

bool Simulator::holds(uint8_t cache, uint64_t vaddr) const {
    const Impl& m = *impl_;
    if (cache >= m.caches.size()) return false;
    Cache& c = *m.caches[cache];
    uint64_t tag;
    if (c.d.tlb) {
        tag = vaddr >> kPageShift;
    } else {
        auto it = m.page_frame.find(vaddr >> kPageShift);
        if (it == m.page_frame.end()) return false;
        tag = (it->second << kPageShift | (vaddr & (kPage - 1))) >> m.line_shift;
    }
    return c.find(tag) != nullptr;
}

int Simulator::core_of(uint32_t tid) const {
    auto it = impl_->thread_core.find(tid);
    return it == impl_->thread_core.end() ? -1 : it->second;
}

void Simulator::set_eviction_hook(std::function<void(const Eviction&)> hook) { impl_->eviction_hook = std::move(hook); }
void Simulator::set_walk_hook(std::function<void(const Walk&)> hook) { impl_->walk_hook = std::move(hook); }

std::optional<uint64_t> Simulator::frame_of(uint64_t vaddr) const {
    auto it = impl_->page_frame.find(vaddr >> kPageShift);
    if (it == impl_->page_frame.end()) return std::nullopt;
    return it->second;
}

struct SimSnapshot {
    std::vector<std::vector<std::pair<uint32_t, CacheLine>>> lines;   // valid lines, by cache
    std::vector<uint64_t> clocks;
    SimSummary summary;
    std::unordered_map<uint32_t, int> thread_core;
    int next_core = -1;
    std::unordered_map<uint64_t, uint64_t> page_frame, table_frame;
    uint64_t next_frame = 0, ref_index = 0;
};

std::shared_ptr<const SimSnapshot> Simulator::snapshot() const {
    const Impl& m = *impl_;
    auto s = std::make_shared<SimSnapshot>();
    s->lines.resize(m.caches.size());
    for (size_t i = 0; i < m.caches.size(); ++i) {
        const auto& lines = m.caches[i]->lines;
        for (size_t j = 0; j < lines.size(); ++j)
            if (lines[j].valid) s->lines[i].emplace_back(uint32_t(j), lines[j]);
        s->clocks.push_back(m.caches[i]->clock);
    }
    s->summary = m.summary;
    s->thread_core = m.thread_core;
    s->next_core = m.next_core;
    s->page_frame = m.page_frame;
    s->table_frame = m.table_frame;
    s->next_frame = m.next_frame;
    s->ref_index = m.ref_index;
    return s;
}

void Simulator::restore(const SimSnapshot& s) {
    Impl& m = *impl_;
    // Caches built after the snapshot (a thread that started later) are emptied: the same
    // thread gets the same core again when it starts.
    for (size_t i = 0; i < m.caches.size(); ++i) {
        Cache& c = *m.caches[i];
        std::fill(c.lines.begin(), c.lines.end(), CacheLine{});
        c.clock = i < s.clocks.size() ? s.clocks[i] : 0;
        if (i < s.lines.size())
            for (const auto& [slot, line] : s.lines[i]) c.lines[slot] = line;
    }
    m.summary = s.summary;
    m.summary.per_cache.resize(m.caches.size());
    for (size_t i = 0; i < m.caches.size(); ++i) m.caches[i]->stats = &m.summary.per_cache[i];
    m.thread_core = s.thread_core;
    m.next_core = s.next_core;
    m.page_frame = s.page_frame;
    m.table_frame = s.table_frame;
    m.next_frame = s.next_frame;
    m.ref_index = s.ref_index;
}

size_t Simulator::snapshot_bytes(const SimSnapshot& s) {
    size_t n = sizeof s + s.clocks.size() * 8 + (s.page_frame.size() + s.table_frame.size()) * 32;
    for (const auto& v : s.lines) n += v.size() * sizeof(v[0]) + sizeof v;
    return n;
}

Outcome Simulator::access(uint32_t tid, const Ref& r) {
    impl_->ref_index = impl_->summary.refs++;
    Outcome o = impl_->access(tid, r);
    ++impl_->summary.level_count[uint8_t(o.level)];
    impl_->write_new_descs();
    return o;
}

void Simulator::refs(uint32_t tid, std::span<const Ref> refs) {
    Impl& m = *impl_;
    for (const Ref& r : refs) {
        m.ref_index = m.summary.refs++;
        Outcome o = m.access(tid, r);
        ++m.summary.level_count[uint8_t(o.level)];
        on_outcome(tid, r, o);
        if (m.out) {
            m.outcome_buf.push_back(o.pack());
            if (m.outcome_buf.size() >= 65536) m.flush_outcomes();
        }
    }
    m.write_new_descs();
}

}  // namespace heapray
