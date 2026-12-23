// heapRay replay model. See heapray/replay.hpp.
#include "heapray/replay.hpp"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <unordered_map>
#include <unordered_set>

#include "heapray/explain.hpp"

namespace heapray {

namespace {

constexpr uint64_t kCountEvery = 4096;   // served_before() keeps a running count this often

}  // namespace

struct Replay::Impl {
    Machine machine;
    ReplayOptions opts;
    Trace trace;

    std::vector<uint8_t> outcomes;
    std::vector<uint64_t> pcs;
    std::vector<uint32_t> line_ids, function_ids, what_ids, followed_ids;
    std::vector<std::string> functions{""}, whats{""};
    std::vector<LineInfo> lines;
    std::vector<std::string> files;
    std::vector<Followed> followed;
    std::vector<Eviction> evictions;   // sorted by ref index
    std::vector<Walk> walks;           // the same
    std::vector<TouchedPage> pages;    // by first touch
    std::vector<Miss> misses;          // by ref
    std::vector<LoopOrder> loops;
    std::vector<Allocation> allocations;
    std::vector<std::array<uint64_t, 5>> counts;   // served before ref k * kCountEvery

    std::unique_ptr<Simulator> sim;
    std::vector<std::pair<uint64_t, std::shared_ptr<const SimSnapshot>>> snapshots;   // (position, state)
    uint64_t position = 0;
    std::string refused;

    uint32_t intern(std::vector<std::string>& table, std::unordered_map<std::string, uint32_t>& index, const std::string& s) {
        if (s.empty()) return 0;
        auto [it, added] = index.try_emplace(s, uint32_t(table.size()));
        if (added) table.push_back(s);
        return it->second;
    }

    std::array<double, 5> latencies() const;
    void find_loops();

    void advance_to(uint64_t target) {
        for (; position < target && position < trace.refs.size(); ++position) {
            const TraceRef& r = trace.refs[position];
            sim->access(r.tid, r);
        }
    }
};

// The pass at open: names and lines from the explainer, outcomes from the simulator.
namespace {

struct Pass : Explainer {
    Replay::Impl* m = nullptr;   // NOLINT: set right after construction
    Simulator* sim = nullptr;
    ReplayOptions* opts = nullptr;
    size_t snapshot_bytes = 0;
    uint64_t index = 0;   // refs seen so far
    std::unordered_map<uint64_t, uint32_t> pc_line, pc_function;
    std::unordered_map<std::string, uint32_t> line_index_key, function_index, what_index, file_index;
    std::map<std::pair<const void*, std::string>, uint32_t> followed_index;   // (variable or block, scope)
    std::array<uint64_t, 5> served{};
    uint64_t current_pc = 0;
    std::unique_ptr<Reasons> reasons;
    std::unordered_map<uint64_t, size_t> taken;   // blocks not freed yet, into allocations
    std::unordered_map<uint64_t, uint64_t> pc_times;   // how often each instruction ran
    std::unordered_set<uint64_t> touched;   // page numbers
    uint64_t last_page[2] = {UINT64_MAX, UINT64_MAX};   // of the last fetch, and of the last load or store

    uint32_t line_for(uint64_t pc) {
        auto [it, added] = pc_line.try_emplace(pc, kNone);
        if (!added) return it->second;
        auto sl = symbols().user_line(pc);
        if (!sl) sl = symbols().line(pc);
        if (!sl) return kNone;
        std::string key = sl->file + ":" + std::to_string(sl->line);
        auto [li, new_line] = line_index_key.try_emplace(key, uint32_t(m->lines.size()));
        if (new_line) {
            m->lines.push_back(LineInfo{sl->file, sl->line});
            if (file_index.try_emplace(sl->file, uint32_t(m->files.size())).second) m->files.push_back(sl->file);
        }
        return it->second = li->second;
    }
    uint32_t function_for(uint64_t pc) {
        auto [it, added] = pc_function.try_emplace(pc, 0);
        if (added) it->second = m->intern(m->functions, function_index, symbols().function_name(pc));
        return it->second;
    }

    void refs(uint32_t tid, std::span<const Ref> refs) override {
        // Names first (the explainer reports accesses as it goes), then outcomes.
        uint64_t first = index;
        for (const Ref& r : refs) {
            uint64_t i = index++;
            if (r.kind == RefKind::Instr) current_pc = r.addr;
            m->pcs[i] = current_pc;
        }
        Explainer::refs(tid, refs);
        for (size_t k = 0; k < refs.size(); ++k) {
            uint64_t i = first + k;
            const Ref& r = refs[k];
            if (i % opts->snapshot_every == 0) take_snapshot(i);
            if (i % kCountEvery == 0) m->counts.push_back(served);
            Outcome o = sim->access(tid, r);
            m->outcomes[i] = o.pack();
            uint64_t& last = last_page[r.kind != RefKind::Instr];
            for (uint64_t p = r.addr >> 12, end = (r.addr + std::max<uint32_t>(r.size, 1) - 1) >> 12; p <= end; ++p) {
                if (p == last) continue;
                last = p;
                if (touched.insert(p).second) m->pages.push_back(TouchedPage{p << 12, i});
            }
            if (r.kind != RefKind::Instr && uint8_t(o.level) < 5) ++served[uint8_t(o.level)];
            if (r.kind != RefKind::Instr) reasons->access(i, sim->core_of(tid), r.addr, r.size, r.kind == RefKind::Write, o.level);
            uint32_t line = line_for(m->pcs[i]);
            m->line_ids[i] = line;
            if (r.kind == RefKind::Instr && line != kNone) {
                LineInfo& l = m->lines[line];
                ++l.count;
                l.times = std::max(l.times, ++pc_times[r.addr]);
            }
            m->function_ids[i] = function_for(m->pcs[i]);
        }
    }

    void alloc(const HeapAlloc& h) override {
        Explainer::alloc(h);
        const HeapBlock& b = live_blocks().at(h.addr);
        Allocation a;
        a.addr = h.addr;
        a.size = h.size;
        a.at = index;
        a.tid = h.tid;
        a.copy = b.copy;
        a.direct = b.direct;
        if (b.own) a.line = line_for(b.site - 1);
        taken[h.addr] = m->allocations.size();
        m->allocations.push_back(a);
    }
    void free(const HeapFree& f) override {
        Explainer::free(f);
        if (auto it = taken.find(f.addr); it != taken.end()) {
            m->allocations[it->second].freed = index;
            taken.erase(it);
        }
    }

    void access(const Access& a) override {
        if (a.index >= m->what_ids.size()) return;
        m->what_ids[a.index] = m->intern(m->whats, what_index, a.describe());
        const void* key = nullptr;
        Followed f;
        if (a.var) {
            key = a.var;
            f.name = a.var->name;
            f.type = a.var->type;
            f.scope = a.what != Access::What::Global ? a.frame_function
                      : a.var->function.empty()     ? "global"
                                                    : a.var->function + ", static";
            f.addr = a.var_addr;
            f.size = a.var->size;
        } else if (a.block) {
            key = a.block;
            f.name = "heap block #" + std::to_string(a.block->id);
            f.type = std::to_string(a.block->size) + " bytes";
            f.scope = a.block->site_line ? "allocated at " + a.block->site_line->file.substr(a.block->site_line->file.rfind('/') + 1) +
                                               ":" + std::to_string(a.block->site_line->line)
                                         : "allocated in " + a.block->site_function;
            f.addr = a.block->addr;
            f.size = a.block->size;
        }
        if (!key) return;
        // Blocks are kept by the explainer until freed, then their memory may be reused by a
        // new block: the id in the name keeps them apart.
        auto [it, added] = followed_index.try_emplace({key, f.name + "|" + f.scope}, uint32_t(m->followed.size()));
        if (added) m->followed.push_back(std::move(f));
        m->followed[it->second].refs.push_back(a.index);
        m->followed_ids[a.index] = it->second;
    }

    void take_snapshot(uint64_t i) {
        auto s = sim->snapshot();
        snapshot_bytes += Simulator::snapshot_bytes(*s);
        m->snapshots.emplace_back(i, std::move(s));
        // Over budget: keep every other snapshot, and take them half as often from now on.
        if (snapshot_bytes > opts->snapshot_budget && m->snapshots.size() > 2) {
            std::vector<std::pair<uint64_t, std::shared_ptr<const SimSnapshot>>> kept;
            snapshot_bytes = 0;
            for (size_t k = 0; k < m->snapshots.size(); k += 2) {
                snapshot_bytes += Simulator::snapshot_bytes(*m->snapshots[k].second);
                kept.push_back(std::move(m->snapshots[k]));
            }
            m->snapshots = std::move(kept);
            opts->snapshot_every *= 2;
        }
    }
};

}  // namespace

Replay::Replay() : impl_(std::make_unique<Impl>()) {}
Replay::~Replay() = default;

bool Replay::open(const std::string& path, const Machine& machine, const ReplayOptions& opts, std::string* error) {
    auto m = std::make_unique<Impl>();
    m->machine = machine;
    m->opts = opts;
    if (!load(m->trace, path, error)) return false;
    uint64_t n = m->trace.refs.size();
    if (n > opts.max_refs) {
        if (error)
            *error = path + " has " + std::to_string(n) + " instructions, loads and stores, more than the viewer keeps (" +
                     std::to_string(opts.max_refs) + "). Trace less of the program: --from FUNCTION, --modules.";
        return false;
    }
    m->outcomes.assign(n, Outcome{}.pack());
    m->pcs.assign(n, 0);
    m->line_ids.assign(n, kNone);
    m->function_ids.assign(n, 0);
    m->what_ids.assign(n, 0);
    m->followed_ids.assign(n, kNone);

    m->sim = std::make_unique<Simulator>(m->machine, opts.sim);
    m->sim->set_eviction_hook([&](const Eviction& e) { m->evictions.push_back(e); });
    m->sim->set_walk_hook([&](const Walk& w) { m->walks.push_back(w); });
    Pass pass;
    pass.m = m.get();
    pass.sim = m->sim.get();
    pass.opts = &m->opts;
    size_t l1 = 512, l2 = 8192;   // in lines
    for (const auto& d : m->sim->caches())
        if (!d.tlb && d.core == 0 && d.type != CacheType::Instruction) (d.level == 1 ? l1 : d.level == 2 ? l2 : l1) = std::max<size_t>(1, d.size / 64);
    pass.reasons = std::make_unique<Reasons>(l1, l2, m->trace.threads.size() > 1);
    if (!read_trace(path, pass, error)) return false;
    m->misses = pass.reasons->finish();
    m->sim->set_eviction_hook(nullptr);
    m->sim->set_walk_hook(nullptr);
    if (pass.index != n) {
        if (error) *error = path + ": the trace changed while it was read";
        return false;
    }
    if (n && m->trace.refs.back().kind != RefKind::Instr) {
        const TraceRef& last = m->trace.refs.back();
        const MemoryMap memory = m->trace.memory_at(n - 1);
        const MemoryRegion* region = memory.find(last.addr);
        uint32_t needs = last.kind == RefKind::Write ? hrt::kProtWrite : hrt::kProtRead;
        if (!region && !memory.regions().empty())
            m->refused = last.addr < 65536 ? "This is a null pointer: there is no memory at that address."
                                           : "There is no memory at this address.";
        else if (region && !(region->prot & needs))
            m->refused = region->prot & hrt::kProtRead ? "This memory can only be read, never changed (text between quotes is kept in such memory)."
                                                       : "The program may not use this memory.";
    }
    m->counts.push_back(pass.served);   // the totals, for served_before(n)
    m->find_loops();
    std::stable_sort(m->evictions.begin(), m->evictions.end(),
                     [](const Eviction& a, const Eviction& b) { return a.ref_index < b.ref_index; });

    // Back to the start, for stepping.
    m->position = n;
    impl_ = std::move(m);
    seek(0);
    return true;
}

const Trace& Replay::trace() const { return impl_->trace; }
const Machine& Replay::machine() const { return impl_->machine; }
uint64_t Replay::size() const { return impl_->trace.refs.size(); }

Outcome Replay::outcome(uint64_t i) const { return i < size() ? Outcome::unpack(impl_->outcomes[i]) : Outcome{}; }
uint64_t Replay::pc(uint64_t i) const { return i < size() ? impl_->pcs[i] : 0; }
uint32_t Replay::line_id(uint64_t i) const { return i < size() ? impl_->line_ids[i] : kNone; }
const std::string& Replay::function(uint64_t i) const { return impl_->functions[i < size() ? impl_->function_ids[i] : 0]; }
const std::string& Replay::what(uint64_t i) const { return impl_->whats[i < size() ? impl_->what_ids[i] : 0]; }
uint32_t Replay::followed_id(uint64_t i) const { return i < size() ? impl_->followed_ids[i] : kNone; }

std::vector<Eviction> Replay::evictions_at(uint64_t i) const {
    const auto& ev = impl_->evictions;
    auto lo = std::lower_bound(ev.begin(), ev.end(), i, [](const Eviction& e, uint64_t v) { return e.ref_index < v; });
    std::vector<Eviction> out;
    for (; lo != ev.end() && lo->ref_index == i; ++lo) out.push_back(*lo);
    return out;
}

std::vector<Walk> Replay::walks_at(uint64_t i) const {
    const auto& w = impl_->walks;   // made in the order of the refs
    auto lo = std::lower_bound(w.begin(), w.end(), i, [](const Walk& a, uint64_t v) { return a.ref_index < v; });
    std::vector<Walk> out;
    for (; lo != w.end() && lo->ref_index == i; ++lo) out.push_back(*lo);
    return out;
}

std::span<const TouchedPage> Replay::pages_before(uint64_t end) const {
    const auto& p = impl_->pages;
    auto it = std::lower_bound(p.begin(), p.end(), end, [](const TouchedPage& a, uint64_t v) { return a.first_ref < v; });
    return {p.data(), size_t(it - p.begin())};
}

Reason Replay::reason(uint64_t i) const {
    const auto& all = impl_->misses;
    auto it = std::lower_bound(all.begin(), all.end(), i, [](const Miss& x, uint64_t v) { return x.ref < v; });
    return it != all.end() && it->ref == i ? it->reason : Reason{};
}
const std::vector<Miss>& Replay::misses() const { return impl_->misses; }
const std::vector<LoopOrder>& Replay::loops() const { return impl_->loops; }
const std::vector<Allocation>& Replay::allocations() const { return impl_->allocations; }

const std::string& Replay::refused() const { return impl_->refused; }
const std::vector<LineInfo>& Replay::lines() const { return impl_->lines; }
const std::vector<Followed>& Replay::followed() const { return impl_->followed; }
const std::vector<std::string>& Replay::files() const { return impl_->files; }

void Replay::seek(uint64_t target) {
    Impl& m = *impl_;
    target = std::min<uint64_t>(target, size());
    if (target < m.position || target - m.position > 2 * m.opts.snapshot_every) {
        // From the last snapshot at or before the target.
        auto it = std::upper_bound(m.snapshots.begin(), m.snapshots.end(), target,
                                   [](uint64_t v, const auto& s) { return v < s.first; });
        if (it != m.snapshots.begin()) {
            --it;
            if (target < m.position || it->first > m.position) {
                m.sim->restore(*it->second);
                m.position = it->first;
            }
        }
    }
    m.advance_to(target);
}

uint64_t Replay::position() const { return impl_->position; }
const Simulator& Replay::sim() const { return *impl_->sim; }

std::array<uint64_t, 5> Replay::served_before(uint64_t end) const {
    const Impl& m = *impl_;
    end = std::min<uint64_t>(end, size());
    size_t k = std::min<size_t>(size_t(end / kCountEvery), m.counts.size() - 1);
    std::array<uint64_t, 5> c = m.counts[k];
    for (uint64_t i = uint64_t(k) * kCountEvery; i < end; ++i) {
        if (m.trace.refs[i].kind == RefKind::Instr) continue;
        uint8_t l = m.outcomes[i] & 7;
        if (l < 5) ++c[l];
    }
    return c;
}

std::optional<uint64_t> Replay::find(uint64_t from, Find what, bool forward) const {
    const Impl& m = *impl_;
    uint64_t n = size();
    if (what == Find::Syscall) {
        std::optional<uint64_t> best;
        for (const auto& s : m.trace.syscalls) {
            uint64_t at = s.ref_index == 0 ? 0 : s.ref_index - 1;   // the syscall instruction
            if (forward ? at > from && (!best || at < *best) : at < from && (!best || at > *best)) best = at;
        }
        return best;
    }
    uint32_t start_line = from < n ? m.line_ids[from] : kNone;
    auto match = [&](uint64_t i) {
        const TraceRef& r = m.trace.refs[i];
        Level l = Level(m.outcomes[i] & 7);
        switch (what) {
        case Find::Access: return r.kind != RefKind::Instr;
        case Find::Miss: return r.kind != RefKind::Instr && l != Level::L1 && l != Level::None;
        case Find::Slow: return r.kind != RefKind::Instr && (l == Level::L3 || l == Level::OtherCore || l == Level::Ram);
        case Find::Ram: return r.kind != RefKind::Instr && l == Level::Ram;
        case Find::NextLine: return r.kind == RefKind::Instr && m.line_ids[i] != kNone && m.line_ids[i] != start_line;
        case Find::Walk: return Outcome::unpack(m.outcomes[i]).tlb == TlbResult::Walk;
        case Find::Syscall: return false;
        }
        return false;
    };
    if (forward) {
        for (uint64_t i = from + 1; i < n; ++i)
            if (match(i)) return i;
    } else {
        for (uint64_t i = std::min(from, n); i-- > 0;)
            if (match(i)) {
                if (what != Find::NextLine) return i;
                // Back to the first instruction of that line's run.
                uint32_t line = m.line_ids[i];
                while (i > 0 && (m.line_ids[i - 1] == line || m.trace.refs[i - 1].kind != RefKind::Instr)) --i;
                while (i < n && m.trace.refs[i].kind != RefKind::Instr) ++i;
                return i;
            }
    }
    return std::nullopt;
}

std::optional<uint64_t> Replay::find_followed(uint64_t from, uint32_t id, bool forward) const {
    if (id >= impl_->followed.size()) return std::nullopt;
    const auto& refs = impl_->followed[id].refs;
    if (forward) {
        auto it = std::upper_bound(refs.begin(), refs.end(), from);
        if (it != refs.end()) return *it;
    } else {
        auto it = std::lower_bound(refs.begin(), refs.end(), from);
        if (it != refs.begin()) return *--it;
    }
    return std::nullopt;
}

std::optional<uint64_t> Replay::first_of_line(uint32_t line) const {
    const Impl& m = *impl_;
    for (uint64_t i = 0; i < size(); ++i)
        if (m.line_ids[i] == line && m.trace.refs[i].kind == RefKind::Instr) return i;
    return std::nullopt;
}

// Instructions that walk against memory order, and what that cost. Being far from the last address
// proves nothing: the same addresses are simulated again in memory order, alone, and compared with the
// same walk as it was made, alone too.
void Replay::Impl::find_loops() {
    struct Walk {
        uint64_t last = 0, first = 0, count = 0, steady = 0, missed = 0;
        int64_t jump = 0, steady_jump = 0;
        uint32_t tid = 0;
    };
    std::unordered_map<uint64_t, Walk> walks_by_pc;
    for (uint64_t i = 0; i < trace.refs.size(); ++i) {
        const TraceRef& r = trace.refs[i];
        if (r.kind == RefKind::Instr || line_ids[i] == kNone) continue;
        Walk& w = walks_by_pc[pcs[i] * 2 + (r.kind == RefKind::Write)];
        if (w.count == 0) w.tid = r.tid, w.first = i;
        else if (r.tid != w.tid) continue;   // one thread's walk is enough to tell
        const int64_t jump = int64_t(r.addr - w.last);
        if (w.count > 0 && jump == w.jump) ++w.steady, w.steady_jump = jump;
        w.jump = jump;
        w.last = r.addr;
        ++w.count;
        w.missed += Level(outcomes[i] & 7) != Level::L1;
    }
    std::unordered_map<uint64_t, std::vector<uint64_t>> chosen;   // the refs of each suspect
    for (const auto& [pc, w] : walks_by_pc)
        if (w.count >= 256 && w.steady * 2 > w.count && std::llabs(w.steady_jump) >= 64 && w.missed * 4 >= w.count) chosen[pc].reserve(w.count);
    if (chosen.empty()) return;
    for (uint64_t i = 0; i < trace.refs.size(); ++i) {
        const TraceRef& r = trace.refs[i];
        if (r.kind == RefKind::Instr) continue;
        const uint64_t key = pcs[i] * 2 + (r.kind == RefKind::Write);
        if (auto it = chosen.find(key); it != chosen.end() && r.tid == walks_by_pc[key].tid) it->second.push_back(i);
    }
    const auto lat = latencies();
    SimOptions alone = opts.sim;
    alone.ifetch = false;
    auto simulate = [&](const std::vector<uint64_t>& refs, double& cycles) {
        Simulator s(machine, alone);
        uint64_t slow = 0;
        for (uint64_t i : refs) {
            const Level l = s.access(1, trace.refs[i]).level;
            slow += l != Level::L1;
            cycles += lat[std::min<size_t>(size_t(l), 4)];
        }
        return slow;
    };
    for (auto& [key, refs] : chosen) {
        // Each address once: a second visit starts another walk, and may not be moved into the first.
        std::vector<uint64_t> in_order;
        std::unordered_set<uint64_t> seen;
        size_t start = 0;
        auto sort_walk = [&] {
            std::sort(in_order.begin() + long(start), in_order.end(), [&](uint64_t a, uint64_t b) { return trace.refs[a].addr < trace.refs[b].addr; });
            start = in_order.size();
            seen.clear();
        };
        for (uint64_t i : refs) {
            if (!seen.insert(trace.refs[i].addr).second) {
                sort_walk();
                seen.insert(trace.refs[i].addr);
            }
            in_order.push_back(i);
        }
        sort_walk();
        const Walk& w = walks_by_pc[key];
        LoopOrder l;
        double before = 0, after = 0;
        l.slow = simulate(refs, before);
        l.slow_in_order = simulate(in_order, after);
        l.cycles = before - after;
        if (l.slow < 2 * l.slow_in_order || l.cycles < 2000) continue;
        l.pc = key / 2;
        l.line = line_ids[w.first];
        l.jump = w.steady_jump;
        l.accesses = w.count;
        l.first = w.first;
        loops.push_back(l);
    }
    std::sort(loops.begin(), loops.end(), [](const LoopOrder& a, const LoopOrder& b) { return a.cycles > b.cycles; });
    std::unordered_map<uint64_t, uint32_t> by_pc;
    for (uint32_t k = 0; k < loops.size(); ++k) by_pc.emplace(loops[k].pc, k);
    std::vector<bool> seen(loops.size());
    for (Miss& x : misses) {
        auto it = by_pc.find(pcs[x.ref]);
        if (it == by_pc.end() || (x.reason.why != Reason::Why::MoreSince && x.reason.why != Reason::Why::SamePlace)) continue;
        x.reason.why = Reason::Why::Order;
        x.reason.loop = it->second;
        if (!seen[it->second]) loops[it->second].first = x.ref, seen[it->second] = true;
    }
}

std::array<double, 5> Replay::latencies() const { return impl_->latencies(); }
std::array<double, 5> Replay::Impl::latencies() const {
    std::array<double, 5> c = {4, 14, 50, 70, 300};
    const Impl& m = *this;
    for (const auto& d : m.sim->caches()) {
        if (d.tlb || d.type == CacheType::Instruction || d.level < 1 || d.level > 3 || d.component == kNoParent || d.core > 0)
            continue;
        const auto& ci = std::get<CacheInfo>(m.machine.components[d.component].info);
        if (ci.latency_cycles.known()) c[d.level - 1] = ci.latency_cycles.value;
    }
    c[3] = c[2] * 1.4;
    for (const auto& comp : m.machine.components)
        if (auto* mi = std::get_if<MemoryInfo>(&comp.info); mi && mi->latency_cycles.known()) c[4] = mi->latency_cycles.value;
    return c;
}

}  // namespace heapray
