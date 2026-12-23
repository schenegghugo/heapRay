// heapRay: on-disk layout of a .hrt trace file.
//
// Shared by the DynamoRIO client that writes traces and by the reader. It holds plain structs
// only, so the client can include it without the C++ standard library.
//
// File layout:
//   char     magic[8]  = "HRAYTRAC"
//   uint32_t version   = kTraceVersion
//   records...         each a RecordHeader followed by `size` payload bytes
//
// Records written by one thread appear in the order that thread produced them. Before a
// thread writes any other record (a syscall, its end), it first writes its buffered Refs, so a
// syscall record always follows the instruction that made it. All values are little-endian.
//
// Memory regions (version 2): the tracer first writes one Map record (tid 0) per region of the
// address space at start-up, read from /proc/self/maps without DynamoRIO's own memory. Then,
// after each successful mmap, munmap, mprotect, mremap or brk, it writes the Map, Unmap or
// Protect records that describe the change, right after that call's SyscallExit. A Map replaces
// whatever was mapped in its range, as the kernel does for MAP_FIXED.
//
// Filters (version 3): a Filter record, right after the Process record, says what the tracer
// was asked to keep. With a start symbol, no Refs and no syscall records come before the Start
// record, which marks the first execution of that symbol. Module, thread and region records
// are always written, filters or not, so the address space is complete. With a module list,
// only instructions inside those modules (and their loads and stores) are recorded; syscall
// records are kept whichever code made the call.
//
// Packed refs (version 4): instruction, load and store records are written as RefsPacked
// records, a delta encoding described in heapray/trace_pack.hpp (about 2 bytes per ref instead
// of 16). Readers still accept plain Refs records.
//
// Version 5, for symbolization: an Instr ref of a call or return instruction carries
// kRefCall or kRefReturn in `kind`, so a reader can rebuild each thread's call stack (a call's
// Write is its return address slot, which gives the callee's CFA). The Start record holds the
// stack pointer at the start symbol. Alloc and Free records follow the program's malloc,
// calloc, realloc and free (operator new and delete use them), from the very start of the run,
// filters or not.
#pragma once

#include <cstdint>

namespace heapray::hrt {

inline constexpr char kTraceMagic[8] = {'H', 'R', 'A', 'Y', 'T', 'R', 'A', 'C'};
inline constexpr uint32_t kTraceVersion = 5;
inline constexpr uint32_t kOldestTraceVersion = 1;   // version 1 has no region records

// Bytes of a `write` syscall kept in the trace, at most.
inline constexpr uint32_t kMaxSyscallData = 256;

enum RecordType : uint8_t {
    kProcess = 1,        // ProcessFixed, exe path, hostname
    kModule = 2,         // ModuleFixed, path
    kModuleUnload = 3,   // ModuleUnloadFixed
    kThreadStart = 4,    // ThreadFixed
    kThreadEnd = 5,      // ThreadFixed
    kRefs = 6,           // RefsFixed, count * RawRef
    kSyscallEnter = 7,   // SyscallEnterFixed, data bytes
    kSyscallExit = 8,    // SyscallExitFixed
    kMap = 9,            // MapFixed, path (since version 2)
    kUnmap = 10,         // UnmapFixed
    kProtect = 11,       // ProtectFixed
    kFilter = 12,        // FilterFixed, start symbol, module list (since version 3)
    kStart = 13,         // StartFixed
    kRefsPacked = 14,    // RefsFixed, packed refs up to the end of the record (since version 4)
    kAlloc = 15,         // AllocFixed (since version 5)
    kFree = 16,          // FreeFixed
};

// How a region came to be. Code, data and read-only data are told apart by `prot`, and the
// executable or library a region belongs to by the Module records.
enum RegionKindRaw : uint8_t {
    kRegionAnon = 0,     // anonymous mmap (large malloc blocks, allocator arenas)
    kRegionFile = 1,     // file-backed: executables, libraries, other mapped files
    kRegionStack = 2,    // the main thread's stack, or a thread stack (MAP_STACK)
    kRegionHeap = 3,     // the brk heap, between the initial and the current program break
    kRegionKernel = 4,   // [vdso], [vvar], [vsyscall]: pages the kernel provides
};

// Linux values, as in <sys/mman.h>.
inline constexpr uint32_t kProtRead = 1, kProtWrite = 2, kProtExec = 4;
inline constexpr uint32_t kMapGrowsDown = 0x100;   // in MapFixed::flags: grows down on access

struct RecordHeader {
    uint8_t type;
    uint8_t reserved[3];
    uint32_t size;   // payload bytes that follow
};

// What one RawRef describes.
enum RefKindRaw : uint32_t {
    kInstr = 0,   // an executed instruction: addr = pc, size = instruction length
    kRead = 1,    // a load by the preceding instruction: addr = data address, size = bytes
    kWrite = 2,   // a store by the preceding instruction
};
// Bits above the kind, on Instr refs only (version 5).
inline constexpr uint32_t kRefKindMask = 3;
inline constexpr uint32_t kRefCall = 0x100;     // a call instruction; its Write is the return address slot
inline constexpr uint32_t kRefReturn = 0x200;   // a return instruction

struct RawRef {
    uint64_t addr;
    uint32_t size;
    uint32_t kind;   // RefKindRaw, plus kRefCall or kRefReturn
};

struct ProcessFixed {
    uint32_t pid;
    uint32_t reserved;
    uint64_t start_us;   // microseconds since the epoch
    uint32_t exe_len;
    uint32_t host_len;
};

struct ModuleFixed {
    uint32_t id;
    uint32_t path_len;
    uint64_t base;
    uint64_t size;
};

struct ModuleUnloadFixed {
    uint32_t id;
};

struct ThreadFixed {
    uint32_t tid;
};

struct RefsFixed {
    uint32_t tid;
    uint32_t count;
};

struct SyscallEnterFixed {
    uint32_t tid;
    uint32_t data_len;   // bytes that follow (only `write` keeps data)
    int64_t number;
    uint64_t args[6];
};

struct SyscallExitFixed {
    uint32_t tid;
    uint32_t reserved;
    int64_t number;
    int64_t result;
};

struct MapFixed {
    uint32_t tid;        // 0 for the start-up snapshot
    uint32_t path_len;   // file path or kernel name ("[stack]"); may be 0
    uint64_t base;
    uint64_t size;
    uint64_t offset;     // file offset of `base`
    uint32_t prot;       // kProt* bits
    uint32_t flags;      // mmap flags when known (kMapGrowsDown for the main stack)
    uint8_t kind;        // RegionKindRaw
    uint8_t reserved[7];
};

struct UnmapFixed {
    uint32_t tid;
    uint32_t reserved;
    uint64_t base;
    uint64_t size;
};

struct ProtectFixed {
    uint32_t tid;
    uint32_t prot;
    uint64_t base;
    uint64_t size;
};

struct FilterFixed {
    uint32_t start_len;     // "main", or "module!symbol"; 0 if recording starts at once
    uint32_t modules_len;   // comma-separated module names; 0 for every module
};

struct StartFixed {
    uint32_t tid;   // the thread that reached the start symbol
    uint32_t reserved;
    uint64_t pc;    // its address
    uint64_t sp;    // the stack pointer there (version 5; the record is 8 bytes shorter before)
};

enum AllocKindRaw : uint32_t { kAllocMalloc = 0, kAllocCalloc = 1, kAllocRealloc = 2 };

struct AllocFixed {
    uint32_t tid;
    uint32_t kind;     // AllocKindRaw
    uint64_t addr;     // the block returned
    uint64_t size;     // bytes asked for
    uint64_t caller;   // return address of the call to the allocator
};

// realloc writes a Free of the old block, then an Alloc of the new one.
struct FreeFixed {
    uint32_t tid;
    uint32_t reserved;
    uint64_t addr;
    uint64_t caller;
};

static_assert(sizeof(RecordHeader) == 8);
static_assert(sizeof(RawRef) == 16);
static_assert(sizeof(ProcessFixed) == 24);
static_assert(sizeof(ModuleFixed) == 24);
static_assert(sizeof(RefsFixed) == 8);
static_assert(sizeof(SyscallEnterFixed) == 64);
static_assert(sizeof(SyscallExitFixed) == 24);
static_assert(sizeof(MapFixed) == 48);
static_assert(sizeof(UnmapFixed) == 24);
static_assert(sizeof(ProtectFixed) == 24);
static_assert(sizeof(FilterFixed) == 8);
static_assert(sizeof(StartFixed) == 24);
static_assert(sizeof(AllocFixed) == 32);
static_assert(sizeof(FreeFixed) == 24);

}  // namespace heapray::hrt
