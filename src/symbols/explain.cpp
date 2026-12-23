// heapRay explainer: call stacks, heap blocks and names for every load and store.
#include "heapray/explain.hpp"

#include <algorithm>

namespace heapray {

const char* what_name(Access::What w) {
    switch (w) {
    case Access::What::Global: return "global";
    case Access::What::Local: return "local";
    case Access::What::Heap: return "heap";
    case Access::What::ReturnAddress: return "return address";
    case Access::What::Frame: return "stack frame";
    case Access::What::Region: return "region";
    case Access::What::Unknown: return "unknown";
    }
    return "?";
}

std::string Access::describe() const {
    std::string fn = frame_function.empty() ? "?" : frame_function;
    switch (what) {
    case What::Global:
    case What::Local: return (var ? var->name : "?") + member;
    case What::Heap: return "heap #" + std::to_string(block ? block->id : 0) + member;
    case What::ReturnAddress: return "return address of " + fn;
    case What::Frame: return "stack frame of " + fn;
    case What::Region: return region ? std::string(region_kind_name(region->kind)) +
                                           (region->path.empty() ? "" : " " + region->path.substr(region->path.find_last_of('/') + 1))
                                     : "?";
    case What::Unknown: return "?";
    }
    return "?";
}

void Explainer::module(const TraceModule& m) {
    std::string error;
    // "[vdso]" and the like are not files.
    if (!sym_.add_module(m.path, m.base, m.size, &error) && m.path.rfind('[', 0) != 0) unreadable_.push_back(m.path);
}

void Explainer::start(uint32_t tid, uint64_t pc, uint64_t sp) {
    // At the start symbol's first instruction the stack pointer is CFA - 8 (the return address
    // was just pushed). Before version 5 there is no sp.
    if (!sp) return;
    Thread& t = threads_[tid];
    t.frames.clear();
    t.frames.push_back(Frame{sp + 8, 0});
    t.pc = pc;
}

void Explainer::thread_end(uint32_t tid) {
    if (auto it = threads_.find(tid); it != threads_.end() && it->second.pushed) access(*it->second.pushed);
    threads_.erase(tid);
}

void Explainer::enter_instruction(Thread& t, const Ref& r) {
    if (t.pushed) {
        t.pushed->frame_function = sym_.function_name(r.addr);
        access(*t.pushed);
        t.pushed.reset();
    }
    // A frame ends when execution reaches its return address. Search from the top: with
    // recursion the same return address appears more than once, and the innermost one is the
    // frame that is returning. After a return to an address no frame expects (longjmp, a
    // hand-written stack switch), drop one frame.
    bool popped = false;
    for (size_t i = t.frames.size(); i-- > 0;) {
        if (t.frames[i].ret == r.addr) {
            t.frames.resize(i);
            popped = true;
            break;
        }
    }
    if (!popped && t.after_return && !t.frames.empty() && t.frames.back().ret != 0) t.frames.pop_back();

    t.pc = r.addr;
    t.next_pc = r.addr + r.size;
    t.call_pending = r.is_call();
    t.after_return = r.is_return();
}

uint64_t Explainer::frame_pc(const Thread& t, size_t i) const {
    // The running function is at the current pc; a caller is inside its call instruction,
    // just before the return address of the frame above it.
    return i + 1 == t.frames.size() ? t.pc : t.frames[i + 1].ret - 1;
}

void Explainer::refs(uint32_t tid, std::span<const Ref> rs) {
    Thread& t = threads_[tid];
    for (const Ref& r : rs) {
        uint64_t index = index_++;
        if (r.kind == RefKind::Instr) {
            enter_instruction(t, r);
            continue;
        }
        Access a;
        a.tid = tid;
        a.index = index;
        a.ref = r;
        a.pc = t.pc;
        if (t.call_pending && r.kind == RefKind::Write && r.size == 8) {
            // The call's own store: the return address. The callee's frame starts here.
            t.call_pending = false;
            t.frames.push_back(Frame{r.addr + 8, t.next_pc});
            a.what = Access::What::ReturnAddress;
            a.frame_depth = 0;
            a.region = memory_.find(r.addr);
            t.pushed = a;   // named after the callee at its first instruction
            continue;
        }
        classify(a, t);
        access(a);
    }
}

void Explainer::classify(Access& a, Thread& t) {
    uint64_t addr = a.ref.addr;
    a.region = memory_.find(addr);

    // A live heap block.
    auto hb = live_.upper_bound(addr);
    if (hb != live_.begin()) {
        --hb;
        const HeapBlock& b = hb->second;
        if (addr - b.addr < std::max<uint64_t>(b.size, 1)) {
            a.what = Access::What::Heap;
            a.block = &b;
            a.var_addr = b.addr;
            if (addr != b.addr) a.member = "+" + std::to_string(addr - b.addr);
            return;
        }
    }

    // A global or static variable.
    if (auto g = sym_.global_at(addr)) {
        a.what = Access::What::Global;
        a.var = g->var;
        a.var_addr = g->addr;
        a.member = sym_.member_path(*g->var, addr - g->addr);
        a.frame_function = g->var->function;   // a static local's function
        return;
    }

    // A local in one of the thread's frames, innermost first.
    if (!a.region || a.region->kind == RegionKind::Stack || a.region->kind == RegionKind::Anon) {
        for (size_t i = t.frames.size(); i-- > 0;) {
            const Frame& f = t.frames[i];
            uint64_t pc = frame_pc(t, i);
            for (const LocalAt& l : sym_.locals_at(pc)) {
                uint64_t start = f.cfa + uint64_t(l.cfa_offset);
                if (addr - start < std::max<uint64_t>(l.var->size, 1)) {
                    a.what = Access::What::Local;
                    a.var = l.var;
                    a.var_addr = start;
                    a.member = sym_.member_path(*l.var, addr - start);
                    a.frame_depth = int(t.frames.size() - 1 - i);
                    a.frame_function = l.var->function;
                    return;
                }
            }
        }
        // Not a named variable: which frame's memory is it? Frame i spans from the CFA of the
        // frame above it (exclusive of that frame's return address slot) up to its own CFA.
        for (size_t i = t.frames.size(); i-- > 0;) {
            const Frame& f = t.frames[i];
            uint64_t low = i + 1 < t.frames.size() ? t.frames[i + 1].cfa : 0;
            if (addr >= f.cfa || addr < low) continue;
            // The running function's frame has no known lower end: stay within the stack's limit,
            // so that a null pointer is not called a part of it.
            if (!a.region && f.cfa - addr > (8u << 20)) continue;
            a.frame_depth = int(t.frames.size() - 1 - i);
            a.frame_function = sym_.function_name(frame_pc(t, i));
            a.what = addr >= f.cfa - 8 ? Access::What::ReturnAddress : Access::What::Frame;
            return;
        }
    }

    a.what = a.region ? Access::What::Region : Access::What::Unknown;
}

std::vector<uint64_t> Explainer::return_addresses(uint32_t tid) const {
    std::vector<uint64_t> out;
    if (auto it = threads_.find(tid); it != threads_.end())
        for (size_t i = it->second.frames.size(); i-- > 0;)
            if (it->second.frames[i].ret) out.push_back(it->second.frames[i].ret);
    return out;
}

void Explainer::alloc(const HeapAlloc& h) {
    HeapBlock b;
    b.id = next_block_++;
    b.addr = h.addr;
    b.size = h.size;
    b.kind = h.kind;
    b.tid = h.tid;
    // The allocating line: the allocator's caller if it has one (malloc called from your code),
    // else the first return address up the stack that has one (operator new called from your
    // code, or std::vector's allocator).
    std::vector<uint64_t> chain = {h.caller};
    for (uint64_t ret : return_addresses(h.tid)) chain.push_back(ret);
    // Who called the allocator: the C library allocates for itself too (the buffer of printf), and
    // keeps that until the end.
    const std::string caller = sym_.function_name(h.caller - 1);
    const bool by_new = caller.rfind("operator new", 0) == 0;
    const auto own_source = [&](uint64_t pc) {
        auto l = sym_.user_line(pc - 1);
        return l && !is_system_source(l->file) ? l : std::nullopt;
    };
    bool copying = false, only_new = by_new;   // nothing between the line and the allocator but new
    for (size_t i = 0; i < chain.size(); ++i) {
        if (sym_.in_copy_constructor(chain[i] - 1)) {   // also one the compiler wrote, which has the class's line
            copying = true;
            continue;
        }
        auto l = own_source(chain[i]);
        if (!l) {
            only_new = only_new && sym_.function_name(chain[i] - 1).rfind("operator new", 0) == 0;
            continue;
        }
        b.site = chain[i];
        b.site_line = l;
        b.site_function = sym_.function_name(chain[i] - 1);
        b.copy = copying;
        b.own = by_new || i == 0;
        b.direct = i == 0 || only_new;
        break;
    }
    if (!b.site)
        for (uint64_t pc : chain)
            if (auto l = sym_.user_line(pc - 1)) {
                b.site = pc;
                b.site_line = l;
                b.site_function = sym_.function_name(pc - 1);
                break;
            }
    if (!b.site) {
        b.site = h.caller;
        b.site_function = caller;
    }
    live_[h.addr] = std::move(b);
}

void Explainer::free(const HeapFree& f) { live_.erase(f.addr); }

}  // namespace heapray
