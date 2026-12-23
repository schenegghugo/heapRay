// heapRay tracer: a DynamoRIO client that records what a program executes, loads and stores.
//
// Run it through heapray-trace, or directly:
//   drrun -c libheapray_client.so [-o run.hrt] [-from SYMBOL] [-modules LIST] -- ./program args
//
// Before each application instruction, the code it inserts appends one Instr record (pc, length)
// and one Read or Write record per memory operand (address, size) to a per-thread drx_buf trace
// buffer. A full buffer is written to the .hrt file as one Refs record. The buffer is also
// written before each syscall record and at thread exit, so records stay in order within a thread.
// Each is packed with a delta encoding first (heapray/trace_pack.hpp).
// The layout is in heapray/trace_format.hpp.
//
// Memory regions: at start-up the client reads /proc/self/maps and writes one Map record per
// region that is not DynamoRIO's own. After each successful mmap, munmap, mprotect, mremap or
// brk it writes what changed. Not followed: shmat, and the kernel growing the main stack (the
// reader allows for that one).
//
// Filters:
//   -from SYMBOL   record nothing before SYMBOL first runs ("main", or "module!symbol" for a
//                  symbol in a library). drsyms finds it when its module loads, and a clean call
//                  is inserted at its first instruction. Before that, the buffers are still
//                  filled but thrown away, and syscall records are skipped: the start-up code
//                  runs as slowly as before, but the trace starts exactly at SYMBOL. Module,
//                  thread and region records are always kept.
//   -modules LIST  only instrument code in these modules (comma-separated file names; "libc"
//                  matches libc.so.6). Syscall records are kept whichever code made the call.
//                  An IFUNC symbol (many libc and libm functions) is refused: its address is
//                  the resolver, which the loader runs at start-up, not the function.
//
// Heap: malloc, calloc, realloc and free are wrapped with drwrap in every module that exports
// them (libc), from the very start and whatever the filters, so a block allocated before main
// is known when main uses it. Only the outermost call of a thread is recorded (realloc may call
// malloc inside). Not followed: aligned_alloc, posix_memalign, memalign, mmap-based allocators.
//
// Limit: a thread other than the one reaching SYMBOL may have a few earlier records buffered;
// they are written when its buffer next fills.
//
// The client uses DynamoRIO's API only (no C or C++ library), as DynamoRIO recommends.

#include <elf.h>   // structs and constants only

#include <cstddef>

#include "dr_api.h"
#include "drmgr.h"
#include "drreg.h"
#include "drutil.h"
#include "drsyms.h"
#include "drwrap.h"
#include "drx.h"
#include "heapray/trace_format.hpp"
#include "heapray/trace_pack.hpp"

using namespace heapray::hrt;

namespace {

// 64 KiB holds 4096 records. Each is packed (heapray/trace_pack.hpp) when written: a packed
// record is never larger than the raw one, about 8 times smaller in practice.
constexpr size_t kBufferBytes = 64 * 1024;
static_assert(kBufferBytes / sizeof(RawRef) * kMaxPackedRefBytes == kBufferBytes);
constexpr int kMaxModules = 4096;

// Linux x86-64 system calls and mmap flags.
constexpr int kSysWrite = 1, kSysMmap = 9, kSysMprotect = 10, kSysMunmap = 11, kSysBrk = 12,
              kSysMremap = 25;
constexpr uint32_t kAllocFree = 0xff;   // ThreadData::alloc_kind of a free call (never written)
constexpr uint64_t kMapAnonymous = 0x20, kMapStack = 0x20000, kMremapDontUnmap = 4;

drx_buf_t* g_buf;
file_t g_out = INVALID_FILE;
void* g_lock;   // serialises writes to g_out
bool g_write_failed;

struct ModuleSlot {
    app_pc start, end;
    uint32_t id;
    bool included;   // its code is instrumented (always true without -modules)
};
ModuleSlot g_modules[kMaxModules];   // guarded by g_lock
int g_module_count;
uint32_t g_next_module_id;

// ---- filters (set in dr_client_main, then read only, except as noted)
constexpr int kMaxFilterModules = 32;
constexpr size_t kMaxName = 256;
char g_from[kMaxName];              // -from as given
char g_start_module[kMaxName];      // its module part; empty: the main executable
char g_start_symbol[kMaxName];      // its symbol part
char g_filter_modules[kMaxName * 4];   // -modules as given
char g_module_names[kMaxFilterModules][kMaxName];
int g_module_name_count;
app_pc g_main_start;                // the executable, to find SYMBOL without a module part
bool g_until_return;                // -until-return: end the program when SYMBOL returns
uint64_t g_start_sp;                // the stack pointer at SYMBOL's first instruction
app_pc g_start_pc;                  // set when SYMBOL's module loads, before its code runs
bool g_start_module_seen;
int g_started;                      // 0 until SYMBOL first runs (1 at once without -from); atomic

bool started() { return __atomic_load_n(&g_started, __ATOMIC_ACQUIRE) != 0; }

uint64_t g_brk;   // page-aligned end of the brk heap; 0 until known. Guarded by g_lock.

// Anonymous regions of the start-up snapshot. DynamoRIO emulates brk: it reserves an anonymous
// region right after the program's data, where the kernel would map nothing until brk grows.
// The first brk result tells which region that is, and it is then dropped from the map.
constexpr int kMaxSnapshotAnon = 64;
struct Range {
    uint64_t start, end;
};
Range g_snapshot_anon[kMaxSnapshotAnon];
int g_snapshot_anon_count;

// Syscall parameters are only reliable in the pre-syscall event: keep them for the post event.
int g_tls = -1;
struct ThreadData {
    uint64_t args[6];
    int alloc_depth;          // nesting of wrapped allocator calls
    uint32_t alloc_kind;      // of the outermost one
    uint64_t alloc_size, alloc_old, alloc_caller;
    uint64_t alloc_sp;        // stack pointer at the outermost call's entry
    uint8_t packed[kBufferBytes];   // where this thread's buffer is packed before writing
};

// ---- output -------------------------------------------------------------------------------

void out(const void* p, size_t n) {
    if (n && dr_write_file(g_out, p, n) != ssize_t(n)) g_write_failed = true;
}

// Writes one record made of up to three parts. Caller holds g_lock.
void record(uint8_t type, const void* a, size_t na, const void* b = nullptr, size_t nb = 0,
            const void* c = nullptr, size_t nc = 0) {
    RecordHeader h{type, {0, 0, 0}, uint32_t(na + nb + nc)};
    out(&h, sizeof h);
    out(a, na);
    out(b, nb);
    out(c, nc);
}

uint32_t tid_of(void* drcontext) { return uint32_t(dr_get_thread_id(drcontext)); }

void write_refs(void* drcontext, const void* base, size_t bytes) {
    if (bytes == 0) return;
    RefsFixed fx{tid_of(drcontext), uint32_t(bytes / sizeof(RawRef))};
    auto* td = static_cast<ThreadData*>(drmgr_get_tls_field(drcontext, g_tls));
    size_t n = pack_refs(static_cast<const RawRef*>(base), fx.count, td->packed);   // outside the lock
    dr_mutex_lock(g_lock);
    record(kRefsPacked, &fx, sizeof fx, td->packed, n);
    dr_mutex_unlock(g_lock);
}

// Writes the thread's buffered records now, so that the next record follows them.
// Before the start symbol runs, the records are dropped instead.
void flush(void* drcontext) {
    auto base = static_cast<byte*>(drx_buf_get_buffer_base(drcontext, g_buf));
    auto ptr = static_cast<byte*>(drx_buf_get_buffer_ptr(drcontext, g_buf));
    if (started()) write_refs(drcontext, base, size_t(ptr - base));
    drx_buf_set_buffer_ptr(drcontext, g_buf, base);
}

// Called by drx_buf when a thread's buffer is full; drx_buf resets the pointer afterwards.
void buffer_full(void* drcontext, void* base, size_t size) {
    if (started()) write_refs(drcontext, base, size);
}

size_t str_len(const char* s) {
    size_t n = 0;
    while (s && s[n]) ++n;
    return n;
}

// Copies at most n-1 bytes of [s, s+len) and terminates.
void copy_str(char* dst, size_t n, const char* s, size_t len) {
    size_t i = 0;
    for (; i + 1 < n && i < len; ++i) dst[i] = s[i];
    dst[i] = '\0';
}

// Same rule as heapray::module_name_matches: the file name equals `name`, or starts with it
// followed by a dot.
bool name_matches(const char* name, const char* path) {
    const char* file = path;
    for (const char* p = path; *p; ++p)
        if (*p == '/') file = p + 1;
    size_t i = 0;
    for (; name[i]; ++i)
        if (file[i] != name[i]) return false;
    return i > 0 && (file[i] == '\0' || file[i] == '.');
}

// Whether `name` is an IFUNC in the ELF file at `path`, per its .symtab or .dynsym.
bool is_ifunc(const char* path, const char* name) {
    file_t f = dr_open_file(path, DR_FILE_READ);
    if (f == INVALID_FILE) return false;
    size_t size = 0;
    uint64_t file_size = 0;
    if (dr_file_size(f, &file_size)) size = size_t(file_size);
    auto* base = size ? static_cast<const byte*>(dr_map_file(f, &size, 0, nullptr, DR_MEMPROT_READ, 0)) : nullptr;
    dr_close_file(f);
    if (!base) return false;

    bool ifunc = false;
    auto in_file = [&](uint64_t off, uint64_t n) { return off <= size && n <= size - off; };
    auto* eh = reinterpret_cast<const Elf64_Ehdr*>(base);
    if (in_file(0, sizeof *eh) && eh->e_ident[EI_CLASS] == ELFCLASS64 && eh->e_shentsize == sizeof(Elf64_Shdr) &&
        in_file(eh->e_shoff, uint64_t(eh->e_shnum) * sizeof(Elf64_Shdr))) {
        auto* sh = reinterpret_cast<const Elf64_Shdr*>(base + eh->e_shoff);
        for (int i = 0; i < eh->e_shnum && !ifunc; ++i) {
            if ((sh[i].sh_type != SHT_SYMTAB && sh[i].sh_type != SHT_DYNSYM) || sh[i].sh_link >= eh->e_shnum) continue;
            const Elf64_Shdr& strs = sh[sh[i].sh_link];
            if (!in_file(sh[i].sh_offset, sh[i].sh_size) || !in_file(strs.sh_offset, strs.sh_size)) continue;
            auto* sym = reinterpret_cast<const Elf64_Sym*>(base + sh[i].sh_offset);
            auto* str = reinterpret_cast<const char*>(base + strs.sh_offset);
            for (uint64_t k = 0; k < sh[i].sh_size / sizeof(Elf64_Sym) && !ifunc; ++k) {
                if (ELF64_ST_TYPE(sym[k].st_info) != STT_GNU_IFUNC || sym[k].st_name >= strs.sh_size) continue;
                const char* s = str + sym[k].st_name;
                size_t j = 0;
                while (name[j] && sym[k].st_name + j < strs.sh_size && s[j] == name[j]) ++j;
                ifunc = !name[j] && sym[k].st_name + j < strs.sh_size && (s[j] == '\0' || s[j] == '@');
            }
        }
    }
    dr_unmap_file(const_cast<byte*>(base), size);
    return ifunc;
}

void parse_filters(const char* from, const char* modules) {
    copy_str(g_from, sizeof g_from, from, str_len(from));
    size_t bang = 0;
    while (from[bang] && from[bang] != '!') ++bang;
    if (from[bang] == '!') {
        copy_str(g_start_module, sizeof g_start_module, from, bang);
        copy_str(g_start_symbol, sizeof g_start_symbol, from + bang + 1, str_len(from + bang + 1));
    } else {
        copy_str(g_start_symbol, sizeof g_start_symbol, from, bang);
    }
    copy_str(g_filter_modules, sizeof g_filter_modules, modules, str_len(modules));
    for (const char* p = modules; *p;) {
        size_t n = 0;
        while (p[n] && p[n] != ',') ++n;
        if (n && g_module_name_count < kMaxFilterModules)
            copy_str(g_module_names[g_module_name_count++], kMaxName, p, n);
        p += n + (p[n] == ',');
    }
}

// ---- /proc/self/maps -----------------------------------------------------------------------

struct MapsLine {
    uint64_t start, end, offset;
    uint32_t prot;
    const char* path;   // not terminated
    uint32_t path_len;
};

const char* hex(const char* p, const char* e, uint64_t* v) {
    *v = 0;
    for (; p < e; ++p) {
        char c = *p;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0) break;
        *v = *v * 16 + uint64_t(d);
    }
    return p;
}

// "start-end perms offset dev inode   path"
bool parse_maps_line(const char* p, const char* e, MapsLine* m) {
    p = hex(p, e, &m->start);
    if (p >= e || *p++ != '-') return false;
    p = hex(p, e, &m->end);
    if (e - p < 6 || *p++ != ' ') return false;
    m->prot = (p[0] == 'r' ? kProtRead : 0) | (p[1] == 'w' ? kProtWrite : 0) | (p[2] == 'x' ? kProtExec : 0);
    p += 4;
    if (p >= e || *p++ != ' ') return false;
    p = hex(p, e, &m->offset);
    for (int field = 0; field < 2; ++field) {   // dev, inode
        while (p < e && *p == ' ') ++p;
        while (p < e && *p != ' ') ++p;
    }
    while (p < e && *p == ' ') ++p;
    m->path = p;
    m->path_len = uint32_t(e - p);
    return m->end > m->start;
}

// Calls fn for each line until it returns false. Uses static buffers: caller holds g_lock.
void read_maps(bool (*fn)(const MapsLine&, void*), void* ctx) {
    static char chunk[4096];
    static char line[4096 + 256];   // a longer line keeps its first bytes
    file_t f = dr_open_file("/proc/self/maps", DR_FILE_READ);
    if (f == INVALID_FILE) return;
    size_t len = 0;
    bool more = true;
    for (ssize_t n; more && (n = dr_read_file(f, chunk, sizeof chunk)) > 0;) {
        for (ssize_t i = 0; more && i < n; ++i) {
            if (chunk[i] != '\n') {
                if (len < sizeof line) line[len++] = chunk[i];
                continue;
            }
            MapsLine m;
            if (parse_maps_line(line, line + len, &m)) more = fn(m, ctx);
            len = 0;
        }
    }
    dr_close_file(f);
}

bool starts_with(const char* s, uint32_t n, const char* prefix) {
    for (uint32_t i = 0; prefix[i]; ++i)
        if (i >= n || s[i] != prefix[i]) return false;
    return true;
}

RegionKindRaw kind_of(const MapsLine& m) {
    if (starts_with(m.path, m.path_len, "[stack]")) return kRegionStack;
    if (starts_with(m.path, m.path_len, "[heap]")) return kRegionHeap;
    if (starts_with(m.path, m.path_len, "[v")) return kRegionKernel;   // vdso, vvar, vsyscall
    if (starts_with(m.path, m.path_len, "/")) return kRegionFile;
    return kRegionAnon;
}

// Caller holds g_lock.
void write_map(uint32_t tid, uint64_t base, uint64_t size, uint64_t offset, uint32_t prot, uint32_t flags,
               RegionKindRaw kind, const char* path, uint32_t path_len) {
    MapFixed fx{tid, path_len, base, size, offset, prot & (kProtRead | kProtWrite | kProtExec), flags, kind, {}};
    record(kMap, &fx, sizeof fx, path, path_len);
}

void write_unmap(uint32_t tid, uint64_t base, uint64_t size) {
    UnmapFixed fx{tid, 0, base, size};
    record(kUnmap, &fx, sizeof fx);
}

bool snapshot_line(const MapsLine& m, void*) {
    auto start = reinterpret_cast<const byte*>(m.start);
    if (dr_memory_is_dr_internal(start) || dr_memory_is_in_client(start)) return true;
    RegionKindRaw kind = kind_of(m);
    if (kind == kRegionHeap) g_brk = m.end;
    if (kind == kRegionAnon && g_snapshot_anon_count < kMaxSnapshotAnon)
        g_snapshot_anon[g_snapshot_anon_count++] = Range{m.start, m.end};
    write_map(0, m.start, m.end - m.start, m.offset, m.prot, kind == kRegionStack ? kMapGrowsDown : 0, kind,
              m.path, m.path_len);
    return true;
}

struct FindLine {
    uint64_t start;
    MapsLine line;
    bool found;
};

bool find_line(const MapsLine& m, void* ctx) {
    auto* f = static_cast<FindLine*>(ctx);
    if (m.start != f->start) return true;
    f->line = m;
    f->found = true;
    return false;   // its path points into read_maps's buffer: use it before the next read
}

uint64_t page_up(uint64_t n) {
    uint64_t page = dr_page_size();
    return (n + page - 1) & ~(page - 1);
}

// After a successful call that changed the address space. Caller holds g_lock.
void record_memory_change(uint32_t tid, int sysnum, const uint64_t* a, uint64_t result) {
    switch (sysnum) {
    case kSysMmap: {
        uint64_t flags = a[3];
        RegionKindRaw kind = flags & kMapAnonymous ? (flags & (kMapStack | kMapGrowsDown) ? kRegionStack : kRegionAnon)
                                                   : kRegionFile;
        FindLine f{result, {}, false};
        if (kind == kRegionFile) read_maps(find_line, &f);
        write_map(tid, result, page_up(a[1]), kind == kRegionFile ? a[5] : 0, uint32_t(a[2]), uint32_t(flags), kind,
                  f.found ? f.line.path : nullptr, f.found ? f.line.path_len : 0);
        break;
    }
    case kSysMunmap:
        write_unmap(tid, a[0], page_up(a[1]));
        break;
    case kSysMprotect: {
        ProtectFixed fx{tid, uint32_t(a[2]) & (kProtRead | kProtWrite | kProtExec), a[0], page_up(a[1])};
        record(kProtect, &fx, sizeof fx);
        break;
    }
    case kSysMremap: {
        if (!(a[3] & kMremapDontUnmap)) write_unmap(tid, a[0], page_up(a[1]));
        FindLine f{result, {}, false};
        read_maps(find_line, &f);   // the region keeps its protection, file and offset
        if (f.found)
            write_map(tid, result, page_up(a[2]), f.line.offset, f.line.prot, 0, kind_of(f.line), f.line.path,
                      f.line.path_len);
        break;
    }
    case kSysBrk: {
        // brk returns the new break (the old one on failure). The first call tells where the
        // heap starts, unless the start-up snapshot already showed it.
        uint64_t end = page_up(result);
        if (g_brk == 0) {
            for (int i = 0; i < g_snapshot_anon_count; ++i)
                if (g_snapshot_anon[i].start == end) write_unmap(tid, end, g_snapshot_anon[i].end - end);
            g_brk = end;
        } else if (end > g_brk) write_map(tid, g_brk, end - g_brk, 0, kProtRead | kProtWrite, 0, kRegionHeap, nullptr, 0);
        else if (end < g_brk) write_unmap(tid, end, g_brk - end);
        g_brk = end;
        break;
    }
    }
}

// ---- instrumentation ----------------------------------------------------------------------

void store_ref(void* dc, instrlist_t* bb, instr_t* where, reg_id_t ptr, reg_id_t addr,
               reg_id_t scratch, uint32_t size, uint32_t kind) {
    drx_buf_insert_load_buf_ptr(dc, g_buf, bb, where, ptr);
    drx_buf_insert_buf_store(dc, g_buf, bb, where, ptr, DR_REG_NULL, opnd_create_reg(addr), OPSZ_8,
                             offsetof(RawRef, addr));
    drx_buf_insert_buf_store(dc, g_buf, bb, where, ptr, scratch, OPND_CREATE_INT32(int(size)),
                             OPSZ_4, offsetof(RawRef, size));
    drx_buf_insert_buf_store(dc, g_buf, bb, where, ptr, scratch, OPND_CREATE_INT32(int(kind)),
                             OPSZ_4, offsetof(RawRef, kind));
    drx_buf_insert_update_buf_ptr(dc, g_buf, bb, where, ptr, scratch, sizeof(RawRef));
}

bool record_operand(void* dc, instrlist_t* bb, instr_t* instr, opnd_t ref, RefKindRaw kind,
                    reg_id_t ptr, reg_id_t addr, reg_id_t scratch) {
    // The address must be computed from application values, even of registers we reserved.
    reg_id_t swap = DR_REG_NULL;
    if (drreg_restore_app_values(dc, bb, instr, ref, &swap) != DRREG_SUCCESS) return false;
    if (!drutil_insert_get_mem_addr(dc, bb, instr, ref, addr, scratch)) return false;
    store_ref(dc, bb, instr, ptr, addr, scratch, drutil_opnd_mem_size_in_bytes(ref, instr), kind);
    return true;
}

dr_emit_flags_t app2app(void* dc, void*, instrlist_t* bb, bool, bool) {
    // One record per iteration of rep string loops, and per element of scatter/gather.
    if (!drutil_expand_rep_string(dc, bb)) DR_ASSERT_MSG(false, "drutil_expand_rep_string failed");
    bool expanded = false;
    if (!drx_expand_scatter_gather(dc, bb, &expanded)) DR_ASSERT_MSG(false, "drx_expand_scatter_gather failed");
    return DR_EMIT_DEFAULT;
}

void on_start(app_pc pc) {
    if (started()) return;
    void* dc = dr_get_current_drcontext();
    dr_mutex_lock(g_lock);
    if (!started()) {
        // Drop what this thread buffered before: the trace starts with SYMBOL's instruction.
        drx_buf_set_buffer_ptr(dc, g_buf, drx_buf_get_buffer_base(dc, g_buf));
        dr_mcontext_t mc;
        mc.size = sizeof mc;
        mc.flags = DR_MC_CONTROL;
        uint64_t sp = dr_get_mcontext(dc, &mc) ? uint64_t(mc.xsp) : 0;
        g_start_sp = sp;
        StartFixed fx{tid_of(dc), 0, reinterpret_cast<uint64_t>(pc), sp};
        record(kStart, &fx, sizeof fx);
        __atomic_store_n(&g_started, 1, __ATOMIC_RELEASE);
    }
    dr_mutex_unlock(g_lock);
}

bool pc_included(app_pc pc) {
    if (g_module_name_count == 0) return true;
    bool in = false;
    dr_mutex_lock(g_lock);
    for (int i = 0; i < g_module_count; ++i)
        if (pc >= g_modules[i].start && pc < g_modules[i].end) { in = g_modules[i].included; break; }
    dr_mutex_unlock(g_lock);
    return in;
}

dr_emit_flags_t insert(void* dc, void*, instrlist_t* bb, instr_t* instr, bool, bool, void*) {
    if (!instr_is_app(instr)) return DR_EMIT_DEFAULT;
    app_pc pc = instr_get_app_pc(instr);
    if (g_start_pc && pc == g_start_pc && !started())
        dr_insert_clean_call(dc, bb, instr, reinterpret_cast<void*>(on_start), false, 1, OPND_CREATE_INTPTR(pc));
    if (!pc_included(pc)) return DR_EMIT_DEFAULT;

    reg_id_t ptr, addr, scratch;
    if (drreg_reserve_register(dc, bb, instr, nullptr, &ptr) != DRREG_SUCCESS ||
        drreg_reserve_register(dc, bb, instr, nullptr, &addr) != DRREG_SUCCESS ||
        drreg_reserve_register(dc, bb, instr, nullptr, &scratch) != DRREG_SUCCESS) {
        DR_ASSERT_MSG(false, "drreg_reserve_register failed");
        return DR_EMIT_DEFAULT;
    }

    // The instruction itself.
    instrlist_insert_mov_immed_ptrsz(dc, reinterpret_cast<ptr_int_t>(pc),
                                     opnd_create_reg(addr), bb, instr, nullptr, nullptr);
    uint32_t kind = instr_is_call(instr) ? kInstr | kRefCall : instr_is_return(instr) ? kInstr | kRefReturn : kInstr;
    store_ref(dc, bb, instr, ptr, addr, scratch, uint32_t(instr_length(dc, instr)), kind);

    // Its memory operands: loads first, then stores, as the CPU would perform them.
    if (instr_reads_memory(instr)) {
        for (int i = 0; i < instr_num_srcs(instr); ++i) {
            opnd_t src = instr_get_src(instr, i);
            if (opnd_is_memory_reference(src) &&
                !record_operand(dc, bb, instr, src, kRead, ptr, addr, scratch))
                DR_ASSERT_MSG(false, "cannot record a load");
        }
    }
    if (instr_writes_memory(instr)) {
        for (int i = 0; i < instr_num_dsts(instr); ++i) {
            opnd_t dst = instr_get_dst(instr, i);
            if (opnd_is_memory_reference(dst) &&
                !record_operand(dc, bb, instr, dst, kWrite, ptr, addr, scratch))
                DR_ASSERT_MSG(false, "cannot record a store");
        }
    }

    if (drreg_unreserve_register(dc, bb, instr, scratch) != DRREG_SUCCESS ||
        drreg_unreserve_register(dc, bb, instr, addr) != DRREG_SUCCESS ||
        drreg_unreserve_register(dc, bb, instr, ptr) != DRREG_SUCCESS)
        DR_ASSERT_MSG(false, "drreg_unreserve_register failed");
    return DR_EMIT_DEFAULT;
}

// ---- events -------------------------------------------------------------------------------

void thread_init(void* dc) {
    auto* td = static_cast<ThreadData*>(dr_thread_alloc(dc, sizeof(ThreadData)));
    td->alloc_depth = 0;   // the rest is written before it is read
    drmgr_set_tls_field(dc, g_tls, td);
    ThreadFixed fx{tid_of(dc)};
    dr_mutex_lock(g_lock);
    record(kThreadStart, &fx, sizeof fx);
    dr_mutex_unlock(g_lock);
}

void thread_exit(void* dc) {
    flush(dc);
    ThreadFixed fx{tid_of(dc)};
    dr_mutex_lock(g_lock);
    record(kThreadEnd, &fx, sizeof fx);
    dr_mutex_unlock(g_lock);
    dr_thread_free(dc, drmgr_get_tls_field(dc, g_tls), sizeof(ThreadData));
}

// ---- heap -----------------------------------------------------------------------------------
//
// Only the outermost allocator call of a thread is recorded: realloc may call malloc, and
// glibc's free tail-jumps back into free's own entry the first time it runs (after setting up
// its tcache). Calls are told apart by the stack pointer at entry, which points at the return
// address: a tail jump re-enters with the same one, and is ignored. The outermost call ends at
// the post callback whose stack pointer is just above it (its return address popped), whatever
// drwrap does with the extra entries.

ThreadData* thread_data(void* wrapcxt) {
    return static_cast<ThreadData*>(drmgr_get_tls_field(drwrap_get_drcontext(wrapcxt), g_tls));
}

uint64_t wrap_sp(void* wrapcxt) {
    dr_mcontext_t* mc = drwrap_get_mcontext_ex(wrapcxt, DR_MC_CONTROL);
    return mc ? uint64_t(mc->xsp) : 0;
}

// Called before each wrapped allocator; true if this is the thread's outermost call.
bool enter_alloc(void* wrapcxt, uint32_t kind, uint64_t size, uint64_t old) {
    ThreadData* td = thread_data(wrapcxt);
    uint64_t sp = wrap_sp(wrapcxt);
    if (td->alloc_depth > 0 && sp == td->alloc_sp) return false;   // re-entered by a tail jump
    if (td->alloc_depth++ > 0) return false;                         // called by another allocator
    td->alloc_sp = sp;
    td->alloc_kind = kind;
    td->alloc_size = size;
    td->alloc_old = old;
    td->alloc_caller = reinterpret_cast<uint64_t>(drwrap_get_retaddr(wrapcxt));
    return true;
}

// Called after each wrapped allocator; true when the outermost call has just returned.
bool leave_alloc(void* wrapcxt) {
    if (!wrapcxt) return false;   // left by an exception or longjmp
    ThreadData* td = thread_data(wrapcxt);
    if (td->alloc_depth == 0) return false;
    if (wrap_sp(wrapcxt) != td->alloc_sp + 8) {
        --td->alloc_depth;
        return false;
    }
    td->alloc_depth = 0;
    return true;
}

void pre_malloc(void* wrapcxt, void**) {
    enter_alloc(wrapcxt, kAllocMalloc, uint64_t(drwrap_get_arg(wrapcxt, 0)), 0);
}

void pre_calloc(void* wrapcxt, void**) {
    uint64_t n = uint64_t(drwrap_get_arg(wrapcxt, 0)), each = uint64_t(drwrap_get_arg(wrapcxt, 1));
    enter_alloc(wrapcxt, kAllocCalloc, n * each, 0);
}

void pre_realloc(void* wrapcxt, void**) {
    enter_alloc(wrapcxt, kAllocRealloc, uint64_t(drwrap_get_arg(wrapcxt, 1)), uint64_t(drwrap_get_arg(wrapcxt, 0)));
}

void pre_free(void* wrapcxt, void**) {
    uint64_t addr = uint64_t(drwrap_get_arg(wrapcxt, 0));
    if (!enter_alloc(wrapcxt, kAllocFree, 0, addr) || addr == 0) return;
    // The block dies when free is called: record it now, after the caller's own refs.
    void* dc = drwrap_get_drcontext(wrapcxt);
    flush(dc);
    FreeFixed fx{tid_of(dc), 0, addr, reinterpret_cast<uint64_t>(drwrap_get_retaddr(wrapcxt))};
    dr_mutex_lock(g_lock);
    record(kFree, &fx, sizeof fx);
    dr_mutex_unlock(g_lock);
}

void post_alloc(void* wrapcxt, void*) {
    if (!leave_alloc(wrapcxt)) return;
    ThreadData* td = thread_data(wrapcxt);
    if (td->alloc_kind == kAllocFree) return;   // recorded on entry
    void* dc = drwrap_get_drcontext(wrapcxt);
    uint64_t result = uint64_t(drwrap_get_retval(wrapcxt));
    flush(dc);   // the allocator's own loads and stores come first
    uint32_t tid = tid_of(dc);
    dr_mutex_lock(g_lock);
    // realloc(p, n) frees p when it returns a block (or when n is 0).
    if (td->alloc_kind == kAllocRealloc && td->alloc_old && (result || td->alloc_size == 0)) {
        FreeFixed fx{tid, 0, td->alloc_old, td->alloc_caller};
        record(kFree, &fx, sizeof fx);
    }
    if (result) {
        AllocFixed fx{tid, td->alloc_kind, result, td->alloc_size, td->alloc_caller};
        record(kAlloc, &fx, sizeof fx);
    }
    dr_mutex_unlock(g_lock);
}

void wrap_allocators(const module_data_t* m) {
    struct {
        const char* name;
        void (*pre)(void*, void**);
        void (*post)(void*, void*);
    } fns[] = {{"malloc", pre_malloc, post_alloc},
               {"calloc", pre_calloc, post_alloc},
               {"realloc", pre_realloc, post_alloc},
               {"free", pre_free, post_alloc}};
    for (const auto& f : fns) {
        app_pc pc = reinterpret_cast<app_pc>(dr_get_proc_address(m->handle, f.name));
        if (pc && !drwrap_wrap(pc, f.pre, f.post))
            dr_fprintf(STDERR, "heapray: cannot wrap %s in %s\n", f.name, dr_module_preferred_name(m));
    }
}

// -until-return: the first call of SYMBOL has returned (its return address is popped; a
// recursive call returns lower on the stack). The rest of the program is not wanted.
void post_start_symbol(void* wrapcxt, void*) {
    if (!started() || g_start_sp == 0 || wrap_sp(wrapcxt) != g_start_sp + 8) return;
    flush(drwrap_get_drcontext(wrapcxt));
    dr_exit_process(0);
}

void module_load(void*, const module_data_t* m, bool) {
    // DynamoRIO and this client are loaded in the process too, but they are not the program.
    if (dr_memory_is_dr_internal(m->start) || dr_memory_is_in_client(m->start)) return;
    const char* path = m->full_path ? m->full_path : dr_module_preferred_name(m);
    uint32_t path_len = uint32_t(str_len(path));

    wrap_allocators(m);

    bool included = g_module_name_count == 0;
    for (int i = 0; i < g_module_name_count && !included; ++i) included = name_matches(g_module_names[i], path);

    // Find the start symbol when its module loads: before any of its code runs.
    if (g_start_symbol[0] && !g_start_module_seen &&
        (g_start_module[0] ? name_matches(g_start_module, path) : m->start == g_main_start)) {
        g_start_module_seen = true;
        size_t offset = 0;
        if (drsym_lookup_symbol(path, g_start_symbol, &offset, DRSYM_DEFAULT_FLAGS) != DRSYM_SUCCESS) {
            dr_fprintf(STDERR, "heapray: no symbol %s in %s\n", g_start_symbol, path);
            dr_abort();
        }
        if (is_ifunc(path, g_start_symbol)) {
            dr_fprintf(STDERR,
                       "heapray: %s in %s is an IFUNC: its address is the resolver that the loader runs at "
                       "start-up, not the function. Start from a function that calls it instead.\n",
                       g_start_symbol, path);
            dr_abort();
        }
        g_start_pc = m->start + offset;
        if (g_until_return && !drwrap_wrap(g_start_pc, nullptr, post_start_symbol))
            dr_fprintf(STDERR, "heapray: cannot stop when %s returns: recording to the end\n", g_start_symbol);
    }

    dr_mutex_lock(g_lock);
    ModuleFixed fx{g_next_module_id++, path_len, reinterpret_cast<uint64_t>(m->start),
                   uint64_t(m->end - m->start)};
    if (g_module_count < kMaxModules) g_modules[g_module_count++] = ModuleSlot{m->start, m->end, fx.id, included};
    record(kModule, &fx, sizeof fx, path, path_len);
    dr_mutex_unlock(g_lock);
}

void module_unload(void*, const module_data_t* m) {
    dr_mutex_lock(g_lock);
    for (int i = 0; i < g_module_count; ++i) {
        if (g_modules[i].start != m->start) continue;
        ModuleUnloadFixed fx{g_modules[i].id};
        record(kModuleUnload, &fx, sizeof fx);
        g_modules[i] = g_modules[--g_module_count];
        break;
    }
    dr_mutex_unlock(g_lock);
}

bool want_syscall(void*, int) { return true; }

bool pre_syscall(void* dc, int sysnum) {
    flush(dc);   // the syscall instruction and everything before it come first
    SyscallEnterFixed fx{tid_of(dc), 0, sysnum, {}};
    for (int i = 0; i < 6; ++i) fx.args[i] = uint64_t(dr_syscall_get_param(dc, i));
    auto* td = static_cast<ThreadData*>(drmgr_get_tls_field(dc, g_tls));
    for (int i = 0; i < 6; ++i) td->args[i] = fx.args[i];

    byte data[kMaxSyscallData];
    size_t got = 0;
    if (sysnum == kSysWrite) {
        size_t want = fx.args[2] < kMaxSyscallData ? size_t(fx.args[2]) : kMaxSyscallData;
        if (!dr_safe_read(reinterpret_cast<void*>(fx.args[1]), want, data, &got)) got = 0;
        fx.data_len = uint32_t(got);
    }
    if (!started()) return true;
    dr_mutex_lock(g_lock);
    record(kSyscallEnter, &fx, sizeof fx, data, got);
    dr_mutex_unlock(g_lock);
    return true;   // run the syscall
}

void post_syscall(void* dc, int sysnum) {
    flush(dc);
    SyscallExitFixed fx{tid_of(dc), 0, sysnum, int64_t(dr_syscall_get_result(dc))};
    bool failed = fx.result < 0 && fx.result >= -4095;   // -errno
    auto* td = static_cast<ThreadData*>(drmgr_get_tls_field(dc, g_tls));
    dr_mutex_lock(g_lock);
    if (started()) record(kSyscallExit, &fx, sizeof fx);
    if (!failed) record_memory_change(fx.tid, sysnum, td->args, uint64_t(fx.result));
    dr_mutex_unlock(g_lock);
}

void write_process_record() {
    module_data_t* main = dr_get_main_module();
    if (main) g_main_start = main->start;
    const char* exe = main && main->full_path ? main->full_path : dr_get_application_name();
    uint32_t exe_len = uint32_t(str_len(exe));

    char host[256];
    uint32_t host_len = 0;
    file_t hf = dr_open_file("/proc/sys/kernel/hostname", DR_FILE_READ);
    if (hf != INVALID_FILE) {
        ssize_t n = dr_read_file(hf, host, sizeof host);
        dr_close_file(hf);
        if (n > 0) host_len = uint32_t(n);
        while (host_len && (host[host_len - 1] == '\n' || host[host_len - 1] == '\0')) --host_len;
    }

    ProcessFixed fx{uint32_t(dr_get_process_id()), 0, dr_get_microseconds(), exe_len, host_len};
    record(kProcess, &fx, sizeof fx, exe, exe_len, host, host_len);
    if (main) dr_free_module_data(main);
}

void process_exit() {
    dr_mutex_lock(g_lock);
    dr_close_file(g_out);
    g_out = INVALID_FILE;
    dr_mutex_unlock(g_lock);
    if (g_write_failed) dr_fprintf(STDERR, "heapray: some trace records could not be written\n");
    if (!started() && !g_start_module_seen)
        dr_fprintf(STDERR, "heapray: the module of %s was never loaded: the trace has no instructions\n", g_from);
    else if (!started())
        dr_fprintf(STDERR, "heapray: %s never ran: the trace has no instructions\n", g_from);

    drx_buf_free(g_buf);
    dr_mutex_destroy(g_lock);
    drmgr_unregister_bb_app2app_event(app2app);
    drmgr_unregister_bb_insertion_event(insert);
    drmgr_unregister_tls_field(g_tls);
    drx_exit();
    drsym_exit();
    drwrap_exit();
    drutil_exit();
    drreg_exit();
    drmgr_exit();
}

}  // namespace

DR_EXPORT void dr_client_main(client_id_t, int argc, const char* argv[]) {
    dr_set_client_name("heapRay tracer", "the heapRay README");

    auto is = [](const char* a, const char* b) {
        while (*a && *a == *b) ++a, ++b;
        return *a == *b;
    };
    const char* path = "heapray.hrt";
    const char* from = "";
    const char* modules = "";
    for (int i = 1; i < argc; ++i) {
        if (is(argv[i], "-o") && i + 1 < argc) path = argv[++i];
        else if (is(argv[i], "-from") && i + 1 < argc) from = argv[++i];
        else if (is(argv[i], "-until-return")) g_until_return = true;
        else if (is(argv[i], "-modules") && i + 1 < argc) modules = argv[++i];
        else {
            dr_fprintf(STDERR, "heapray: unknown client option %s (usage: [-o FILE] [-from SYMBOL [-until-return]] [-modules LIST])\n",
                       argv[i]);
            dr_abort();
        }
    }
    parse_filters(from, modules);
    g_started = g_start_symbol[0] ? 0 : 1;
    if (g_from[0] && !g_start_symbol[0]) {
        dr_fprintf(STDERR, "heapray: -from needs a symbol\n");
        dr_abort();
    }

    drreg_options_t ops = {sizeof(ops), 4, false, nullptr, false};
    if (!drmgr_init() || drreg_init(&ops) != DRREG_SUCCESS || !drutil_init() || !drx_init() ||
        drsym_init(0) != DRSYM_SUCCESS || !drwrap_init()) {
        dr_fprintf(STDERR, "heapray: cannot initialise DynamoRIO extensions\n");
        dr_abort();
    }

    g_out = dr_open_file(path, DR_FILE_WRITE_OVERWRITE | DR_FILE_ALLOW_LARGE);
    if (g_out == INVALID_FILE) {
        dr_fprintf(STDERR, "heapray: cannot write %s\n", path);
        dr_abort();
    }
    g_lock = dr_mutex_create();
    out(kTraceMagic, sizeof kTraceMagic);
    out(&kTraceVersion, sizeof kTraceVersion);
    write_process_record();
    if (g_from[0] || g_filter_modules[0]) {
        uint32_t from_len = uint32_t(str_len(g_from)), modules_len = uint32_t(str_len(g_filter_modules));
        FilterFixed fx{from_len, modules_len};
        record(kFilter, &fx, sizeof fx, g_from, from_len, g_filter_modules, modules_len);
    }
    read_maps(snapshot_line, nullptr);   // no other thread runs yet

    g_tls = drmgr_register_tls_field();
    DR_ASSERT_MSG(g_tls != -1, "drmgr_register_tls_field failed");

    g_buf = drx_buf_create_trace_buffer(kBufferBytes, buffer_full);
    DR_ASSERT_MSG(g_buf != nullptr, "drx_buf_create_trace_buffer failed");

    // Our thread exit must run before drx_buf frees the thread's buffer.
    drmgr_priority_t exit_pri = {sizeof(exit_pri), "heapray.thread_exit", nullptr, nullptr,
                                 DRMGR_PRIORITY_THREAD_EXIT_DRX_BUF - 1};

    if (!drmgr_register_exit_event(process_exit) ||
        !drmgr_register_filter_syscall_event(want_syscall) ||
        !drmgr_register_bb_app2app_event(app2app, nullptr) ||
        !drmgr_register_bb_instrumentation_event(nullptr, insert, nullptr) ||
        !drmgr_register_thread_init_event(thread_init) ||
        !drmgr_register_thread_exit_event_ex(thread_exit, &exit_pri) ||
        !drmgr_register_module_load_event(module_load) ||
        !drmgr_register_module_unload_event(module_unload) ||
        !drmgr_register_pre_syscall_event(pre_syscall) ||
        !drmgr_register_post_syscall_event(post_syscall)) {
        dr_fprintf(STDERR, "heapray: cannot register DynamoRIO events\n");
        dr_abort();
    }
}
