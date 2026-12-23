// heapRay: what each load and store touched (M3), e.g. "store to x in main, line 7".
//
// An Explainer reads a trace as a stream (it is a TraceVisitor) and calls access() for every
// load and store, saying what the address was:
//   - a global or static variable, with the element or member ("g_points[2].y");
//   - a local or parameter in some frame of the thread's call stack: the current function's,
//     or a caller's reached through a pointer (frame_depth > 0);
//   - a heap block, with its size and the source line that allocated it;
//   - the return address slot of a frame, or another part of a stack frame (spills,
//     temporaries, saved registers);
//   - otherwise, the kind of memory region (anonymous mmap, mapped file...).
//
// Call stacks are rebuilt from the call and return marks of version 5 traces: a call's store
// is the return address slot, 8 bytes below the callee's CFA. A frame ends when execution
// reaches its return address. With --from, the Start record gives the first frame. Frames
// entered from code that was not traced (callbacks or thread functions with --modules) are not
// known, and their locals are reported as stack memory.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "heapray/symbols.hpp"
#include "heapray/trace.hpp"

namespace heapray {

struct HeapBlock {
    uint64_t id = 0;   // 1, 2, 3... in allocation order
    uint64_t addr = 0, size = 0;
    AllocKind kind = AllocKind::Malloc;
    uint32_t tid = 0;
    uint64_t site = 0;   // the first pc of the allocating call chain that is in the program's own
                         // source, or failing that has a source line
    std::string site_function;
    std::optional<SourceLine> site_line;
    bool copy = false;     // made by a copy constructor, called from the site
    bool direct = false;   // the site itself says new or malloc: not a container on its behalf
    bool own = false;      // the site is in the program's source, and libc does not keep it for itself
};

struct Access {
    enum class What : uint8_t { Global, Local, Heap, ReturnAddress, Frame, Region, Unknown };

    uint32_t tid = 0;
    uint64_t index = 0;   // position among all refs of the trace (instructions included)
    Ref ref;              // the load or store
    uint64_t pc = 0;      // the instruction that made it

    What what = What::Unknown;
    const Variable* var = nullptr;       // Global and Local
    uint64_t var_addr = 0;               // where the variable, or the heap block, starts
    std::string member;                  // "[3]", ".y", "+2"; empty for the whole variable
    const HeapBlock* block = nullptr;    // Heap
    int frame_depth = -1;                // Local, ReturnAddress, Frame: 0 = the running function
    std::string frame_function;          // the function owning that frame
    const MemoryRegion* region = nullptr;   // the region of the address, when known

    // "g_points[2].y", "x", "heap #3+12", "return address of bump", "stack frame of main".
    std::string describe() const;
};

class Explainer : public TraceVisitor {
public:
    Symbolizer& symbols() { return sym_; }
    const MemoryMap& memory() const { return memory_; }
    const std::map<uint64_t, HeapBlock>& live_blocks() const { return live_; }

    // Called for every load and store, in trace order (a call's store of its return address
    // is reported when the callee's first instruction is read, so it can name the callee).
    virtual void access(const Access&) {}

    // Module files that could not be read (moved, deleted since the run).
    const std::vector<std::string>& unreadable_modules() const { return unreadable_; }

    void module(const TraceModule& m) override;
    void refs(uint32_t tid, std::span<const Ref> refs) override;
    void start(uint32_t tid, uint64_t pc, uint64_t sp) override;
    void alloc(const HeapAlloc& a) override;
    void free(const HeapFree& f) override;
    void thread_end(uint32_t tid) override;
    void map(uint32_t, const MemoryRegion& r) override { memory_.map(r); }
    void unmap(uint32_t, uint64_t base, uint64_t size) override { memory_.unmap(base, size); }
    void protect(uint32_t, uint64_t base, uint64_t size, uint32_t prot) override { memory_.protect(base, size, prot); }

    // Where the thread's calls return to, innermost first: minus 1, each is inside a call.
    std::vector<uint64_t> return_addresses(uint32_t tid) const;

private:
    struct Frame {
        uint64_t cfa = 0;
        uint64_t ret = 0;   // where the caller resumes; 0 when unknown (the start frame)
    };
    struct Thread {
        std::vector<Frame> frames;
        uint64_t pc = 0, next_pc = 0;
        bool call_pending = false;   // the last instruction was a call whose store is to come
        bool after_return = false;
        std::optional<Access> pushed;   // a call's store, reported once the callee is known
    };

    void enter_instruction(Thread& t, const Ref& r);
    void classify(Access& a, Thread& t);
    uint64_t frame_pc(const Thread& t, size_t i) const;   // where frame i's function is

    Symbolizer sym_;
    MemoryMap memory_;
    std::unordered_map<uint32_t, Thread> threads_;
    std::map<uint64_t, HeapBlock> live_;       // by address
    uint64_t next_block_ = 1;
    uint64_t index_ = 0;
    std::vector<std::string> unreadable_;
};

const char* what_name(Access::What w);

}  // namespace heapray
