// heapRay: reading and writing .hrt traces (what a program executed, loaded and stored).
//
// No DynamoRIO dependency: the simulator, the viewer and the tests link this.
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "heapray/trace_format.hpp"

namespace heapray {

enum class RefKind : uint8_t { Instr, Read, Write };

struct Ref {
    enum Flags : uint8_t { kCall = 1, kReturn = 2 };   // on Instr refs, from version 5 traces
    uint64_t addr = 0;   // pc for Instr, data address for Read and Write
    uint32_t size = 0;   // instruction length, or bytes accessed
    RefKind kind = RefKind::Instr;
    uint8_t flags = 0;
    bool is_call() const { return flags & kCall; }
    bool is_return() const { return flags & kReturn; }
};

enum class AllocKind : uint8_t { Malloc, Calloc, Realloc };

struct HeapAlloc {
    uint32_t tid = 0;
    AllocKind kind = AllocKind::Malloc;
    uint64_t addr = 0, size = 0;
    uint64_t caller = 0;   // return address of the allocator call
};

struct HeapFree {
    uint32_t tid = 0;
    uint64_t addr = 0;
    uint64_t caller = 0;
};

struct TraceProcess {
    uint32_t pid = 0;
    uint64_t start_us = 0;
    std::string exe;
    std::string hostname;   // compare with Machine::hostname to pair a trace with its .hrm
};

struct TraceModule {
    uint32_t id = 0;
    uint64_t base = 0, size = 0;
    std::string path;
    bool contains(uint64_t a) const { return a >= base && a - base < size; }
};

struct SyscallEnter {
    uint32_t tid = 0;
    int64_t number = 0;
    std::array<uint64_t, 6> args{};
    std::vector<uint8_t> data;   // the first bytes written, for `write`
};

struct SyscallExit {
    uint32_t tid = 0;
    int64_t number = 0;
    int64_t result = 0;
};

enum class RegionKind : uint8_t { Anon, File, Stack, Heap, Kernel };

struct MemoryRegion {
    uint64_t base = 0, size = 0;
    uint64_t offset = 0;   // file offset of `base`
    uint32_t prot = 0;     // hrt::kProtRead | kProtWrite | kProtExec
    uint32_t flags = 0;    // mmap flags when known
    RegionKind kind = RegionKind::Anon;
    std::string path;      // file path, or a kernel name such as "[stack]"; may be empty
    uint64_t end() const { return base + size; }
    bool contains(uint64_t a) const { return a >= base && a - base < size; }
};

const char* region_kind_name(RegionKind k);

// The address space at one moment, as the Map, Unmap and Protect records describe it.
// Regions never overlap: a map replaces what was there, and an unmap or protect that covers
// part of a region splits it.
class MemoryMap {
public:
    void map(const MemoryRegion& r);
    void unmap(uint64_t base, uint64_t size);
    void protect(uint64_t base, uint64_t size, uint32_t prot);

    // The region holding `a`, or null. An address up to kStackGrowth below a region that grows
    // down (the main stack) belongs to it: the kernel extends that stack on first access, and
    // reports no change for it.
    const MemoryRegion* find(uint64_t a) const;
    std::vector<MemoryRegion> regions() const;   // in address order
    bool empty() const { return regions_.empty(); }

    static constexpr uint64_t kStackGrowth = 8ull << 20;   // Linux's default RLIMIT_STACK

private:
    void cut(uint64_t base, uint64_t end);   // removes [base, end), splitting regions at its edges
    std::map<uint64_t, MemoryRegion> regions_;   // by base
};

// What the tracer was asked to keep (see trace_format.hpp).
struct TraceFilter {
    std::string start;                  // "main" or "module!symbol"; empty: from the first instruction
    std::vector<std::string> modules;   // empty: every module
    bool empty() const { return start.empty() && modules.empty(); }
};

// Whether a module name filter matches a module path: the file name equals the name, or starts
// with it followed by a dot ("libc" matches /usr/lib64/libc.so.6).
bool module_name_matches(const std::string& filter, const std::string& path);

// Streaming access, for traces too large to hold in memory. Override what you need.
struct TraceVisitor {
    virtual ~TraceVisitor() = default;
    virtual void process(const TraceProcess&) {}
    virtual void module(const TraceModule&) {}
    virtual void module_unload(uint32_t /*id*/) {}
    virtual void thread_start(uint32_t /*tid*/) {}
    virtual void thread_end(uint32_t /*tid*/) {}
    virtual void refs(uint32_t /*tid*/, std::span<const Ref>) {}
    virtual void syscall_enter(const SyscallEnter&) {}
    virtual void syscall_exit(const SyscallExit&) {}
    // tid is 0 for the start-up snapshot.
    virtual void map(uint32_t /*tid*/, const MemoryRegion&) {}
    virtual void unmap(uint32_t /*tid*/, uint64_t /*base*/, uint64_t /*size*/) {}
    virtual void protect(uint32_t /*tid*/, uint64_t /*base*/, uint64_t /*size*/, uint32_t /*prot*/) {}
    virtual void filter(const TraceFilter&) {}
    virtual void start(uint32_t /*tid*/, uint64_t /*pc*/, uint64_t /*sp*/) {}   // sp is 0 before version 5
    virtual void alloc(const HeapAlloc&) {}
    virtual void free(const HeapFree&) {}
};

// Reads the whole file, calling `v` for each record in order. On failure returns false and
// sets `error` (if given); records before the bad one have already been delivered.
bool read_trace(const std::string& path, TraceVisitor& v, std::string* error = nullptr);

// A whole trace in memory: convenient for tests and small programs.
struct TraceSyscall {
    SyscallEnter enter;
    std::optional<int64_t> result;   // empty if the call never returned (exit_group)
    uint64_t ref_index = 0;          // number of refs (all threads) recorded before it
};

struct TraceRef : Ref {
    uint32_t tid = 0;
};

struct TraceMemoryEvent {
    enum class Type : uint8_t { Map, Unmap, Protect } type = Type::Map;
    uint32_t tid = 0;
    MemoryRegion region;   // Unmap and Protect use base, size and (Protect) prot only
    uint64_t ref_index = 0;   // number of refs (all threads) recorded before it

    void apply(MemoryMap& m) const;
};

struct TraceStart {
    uint32_t tid = 0;
    uint64_t pc = 0;
    uint64_t sp = 0;   // 0 in traces before version 5
};

struct TraceHeapEvent {
    bool is_free = false;
    HeapAlloc alloc;   // for a free: tid, addr and caller only
    uint64_t ref_index = 0;   // number of refs (all threads) recorded before it
};

struct Trace {
    TraceProcess process;
    TraceFilter filter;
    std::optional<TraceStart> start;   // set when a start symbol was asked for and reached
    std::vector<TraceModule> modules;   // every module ever loaded, unloaded ones included
    std::vector<uint32_t> threads;
    std::vector<TraceRef> refs;
    std::vector<TraceSyscall> syscalls;
    std::vector<TraceMemoryEvent> memory;   // empty for version 1 traces
    std::vector<TraceHeapEvent> heap;       // empty before version 5

    const TraceModule* module_of(uint64_t addr) const;
    // The address space just before refs[ref_index]; memory_at(refs.size()) is the final one.
    MemoryMap memory_at(uint64_t ref_index) const;
};

bool load(Trace& t, const std::string& path, std::string* error = nullptr);

// Writes a .hrt file. The tracer writes the same format itself; this one is for tests and
// tools that produce traces without running a program.
class TraceWriter {
public:
    TraceWriter() = default;
    ~TraceWriter();
    TraceWriter(const TraceWriter&) = delete;
    TraceWriter& operator=(const TraceWriter&) = delete;

    bool open(const std::string& path);
    bool close();   // returns false if any write failed

    void process(const TraceProcess& p);
    void module(const TraceModule& m);
    void module_unload(uint32_t id);
    void thread_start(uint32_t tid);
    void thread_end(uint32_t tid);
    void refs(uint32_t tid, std::span<const Ref> refs);
    void syscall_enter(const SyscallEnter& s);
    void syscall_exit(const SyscallExit& s);
    void map(uint32_t tid, const MemoryRegion& r);
    void unmap(uint32_t tid, uint64_t base, uint64_t size);
    void protect(uint32_t tid, uint64_t base, uint64_t size, uint32_t prot);
    void filter(const TraceFilter& f);
    void start(uint32_t tid, uint64_t pc, uint64_t sp);
    void alloc(const HeapAlloc& a);
    void free(const HeapFree& f);

private:
    void record(uint8_t type, std::span<const uint8_t> payload);
    std::FILE* f_ = nullptr;
    bool ok_ = true;
};

// Name of a Linux x86-64 system call number, or "" if not in heapRay's short table.
const char* syscall_name(int64_t number);

}  // namespace heapray
