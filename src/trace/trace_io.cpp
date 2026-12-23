// heapRay: .hrt reader and writer. The layout is in heapray/trace_format.hpp.
#include <algorithm>
#include <cstring>

#include "heapray/trace.hpp"
#include "heapray/trace_pack.hpp"

namespace heapray {

using namespace hrt;

namespace {

// A record larger than this is treated as corruption rather than allocated.
constexpr uint32_t kMaxRecordBytes = 1u << 30;

struct Cursor {
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;

    template <class T>
    T fixed() {
        T v{};
        take(&v, sizeof v);
        return v;
    }
    void take(void* dst, size_t n) {
        if (!ok || size_t(end - p) < n) { ok = false; return; }
        std::memcpy(dst, p, n);
        p += n;
    }
    std::string str(uint32_t n) {
        if (!ok || size_t(end - p) < n) { ok = false; return {}; }
        std::string s(reinterpret_cast<const char*>(p), n);
        p += n;
        return s;
    }
    bool done() const { return ok && p == end; }   // every payload must be consumed exactly
};

bool fail(std::string* error, std::string msg) {
    if (error) *error = std::move(msg);
    return false;
}

struct FileCloser {
    std::FILE* f;
    ~FileCloser() { if (f) std::fclose(f); }
};

}  // namespace

bool read_trace(const std::string& path, TraceVisitor& v, std::string* error) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return fail(error, "cannot open " + path);
    FileCloser closer{f};

    char magic[8];
    uint32_t version = 0;
    if (std::fread(magic, 1, 8, f) != 8 || std::memcmp(magic, kTraceMagic, 8) != 0)
        return fail(error, path + " is not a heapRay trace");
    if (std::fread(&version, 4, 1, f) != 1 || version < kOldestTraceVersion || version > kTraceVersion)
        return fail(error, path + ": unsupported trace version " + std::to_string(version));

    std::vector<uint8_t> payload;
    std::vector<Ref> refs;
    std::vector<RawRef> raw;
    for (uint64_t index = 0;; ++index) {
        RecordHeader h{};
        size_t got = std::fread(&h, 1, sizeof h, f);
        if (got == 0 && std::feof(f)) return true;
        auto where = path + ": record " + std::to_string(index);
        if (got != sizeof h) return fail(error, where + ": truncated header");
        if (h.size > kMaxRecordBytes) return fail(error, where + ": record too large");
        payload.resize(h.size);
        if (h.size && std::fread(payload.data(), 1, h.size, f) != h.size)
            return fail(error, where + ": truncated payload");

        Cursor c{payload.data(), payload.data() + payload.size()};
        switch (h.type) {
        case kProcess: {
            auto fx = c.fixed<ProcessFixed>();
            TraceProcess p;
            p.pid = fx.pid;
            p.start_us = fx.start_us;
            p.exe = c.str(fx.exe_len);
            p.hostname = c.str(fx.host_len);
            if (!c.done()) return fail(error, where + ": bad process record");
            v.process(p);
            break;
        }
        case kModule: {
            auto fx = c.fixed<ModuleFixed>();
            TraceModule m{fx.id, fx.base, fx.size, c.str(fx.path_len)};
            if (!c.done()) return fail(error, where + ": bad module record");
            v.module(m);
            break;
        }
        case kModuleUnload: {
            auto fx = c.fixed<ModuleUnloadFixed>();
            if (!c.done()) return fail(error, where + ": bad module unload record");
            v.module_unload(fx.id);
            break;
        }
        case kThreadStart:
        case kThreadEnd: {
            auto fx = c.fixed<ThreadFixed>();
            if (!c.done()) return fail(error, where + ": bad thread record");
            if (h.type == kThreadStart) v.thread_start(fx.tid);
            else v.thread_end(fx.tid);
            break;
        }
        case kRefs: {
            auto fx = c.fixed<RefsFixed>();
            if (!c.ok || size_t(c.end - c.p) != size_t(fx.count) * sizeof(RawRef))
                return fail(error, where + ": bad refs record");
            refs.resize(fx.count);
            for (uint32_t i = 0; i < fx.count; ++i) {
                auto r = c.fixed<RawRef>();
                if ((r.kind & kRefKindMask) > kWrite) return fail(error, where + ": unknown ref kind");
                refs[i] = Ref{r.addr, r.size, RefKind(r.kind & kRefKindMask), uint8_t(r.kind >> 8)};
            }
            v.refs(fx.tid, refs);
            break;
        }
        case kRefsPacked: {
            auto fx = c.fixed<RefsFixed>();
            // A packed ref takes at least 1 byte: this bounds the count before allocating.
            if (!c.ok || size_t(c.end - c.p) < fx.count) return fail(error, where + ": bad packed refs record");
            raw.resize(fx.count);
            if (!unpack_refs(c.p, c.end, fx.count, raw.data())) return fail(error, where + ": bad packed refs");
            refs.resize(fx.count);
            for (uint32_t i = 0; i < fx.count; ++i)
                refs[i] = Ref{raw[i].addr, raw[i].size, RefKind(raw[i].kind & kRefKindMask), uint8_t(raw[i].kind >> 8)};
            v.refs(fx.tid, refs);
            break;
        }
        case kSyscallEnter: {
            auto fx = c.fixed<SyscallEnterFixed>();
            SyscallEnter s;
            s.tid = fx.tid;
            s.number = fx.number;
            std::copy(std::begin(fx.args), std::end(fx.args), s.args.begin());
            if (c.ok && fx.data_len <= size_t(c.end - c.p)) {
                s.data.assign(c.p, c.p + fx.data_len);
                c.p += fx.data_len;
            } else {
                c.ok = false;
            }
            if (!c.done()) return fail(error, where + ": bad syscall record");
            v.syscall_enter(s);
            break;
        }
        case kSyscallExit: {
            auto fx = c.fixed<SyscallExitFixed>();
            if (!c.done()) return fail(error, where + ": bad syscall exit record");
            v.syscall_exit(SyscallExit{fx.tid, fx.number, fx.result});
            break;
        }
        case kMap: {
            auto fx = c.fixed<MapFixed>();
            MemoryRegion r;
            r.base = fx.base;
            r.size = fx.size;
            r.offset = fx.offset;
            r.prot = fx.prot;
            r.flags = fx.flags;
            r.kind = RegionKind(fx.kind);
            r.path = c.str(fx.path_len);
            if (!c.done() || fx.kind > kRegionKernel) return fail(error, where + ": bad map record");
            v.map(fx.tid, r);
            break;
        }
        case kUnmap: {
            auto fx = c.fixed<UnmapFixed>();
            if (!c.done()) return fail(error, where + ": bad unmap record");
            v.unmap(fx.tid, fx.base, fx.size);
            break;
        }
        case kProtect: {
            auto fx = c.fixed<ProtectFixed>();
            if (!c.done()) return fail(error, where + ": bad protect record");
            v.protect(fx.tid, fx.base, fx.size, fx.prot);
            break;
        }
        case kFilter: {
            auto fx = c.fixed<FilterFixed>();
            TraceFilter tf;
            tf.start = c.str(fx.start_len);
            std::string list = c.str(fx.modules_len);
            if (!c.done()) return fail(error, where + ": bad filter record");
            for (size_t at = 0; at < list.size();) {
                size_t comma = std::min(list.find(',', at), list.size());
                if (comma > at) tf.modules.push_back(list.substr(at, comma - at));
                at = comma + 1;
            }
            v.filter(tf);
            break;
        }
        case kStart: {
            StartFixed fx{};
            c.take(&fx, version >= 5 ? sizeof fx : sizeof fx - sizeof fx.sp);
            if (!c.done()) return fail(error, where + ": bad start record");
            v.start(fx.tid, fx.pc, fx.sp);
            break;
        }
        case kAlloc: {
            auto fx = c.fixed<AllocFixed>();
            if (!c.done() || fx.kind > kAllocRealloc) return fail(error, where + ": bad alloc record");
            v.alloc(HeapAlloc{fx.tid, AllocKind(fx.kind), fx.addr, fx.size, fx.caller});
            break;
        }
        case kFree: {
            auto fx = c.fixed<FreeFixed>();
            if (!c.done()) return fail(error, where + ": bad free record");
            v.free(HeapFree{fx.tid, fx.addr, fx.caller});
            break;
        }
        default:
            return fail(error, where + ": unknown record type " + std::to_string(h.type));
        }
    }
}

bool module_name_matches(const std::string& filter, const std::string& path) {
    std::string name = path.substr(path.find_last_of('/') + 1);
    return !filter.empty() && name.compare(0, filter.size(), filter) == 0 &&
           (name.size() == filter.size() || name[filter.size()] == '.');
}

// ---- memory map ---------------------------------------------------------------------------

const char* region_kind_name(RegionKind k) {
    switch (k) {
    case RegionKind::Anon: return "anon";
    case RegionKind::File: return "file";
    case RegionKind::Stack: return "stack";
    case RegionKind::Heap: return "heap";
    case RegionKind::Kernel: return "kernel";
    }
    return "?";
}

void MemoryMap::cut(uint64_t base, uint64_t end) {
    if (end <= base) return;
    auto it = regions_.upper_bound(base);
    if (it != regions_.begin() && std::prev(it)->second.end() > base) --it;
    std::vector<MemoryRegion> hit;
    while (it != regions_.end() && it->first < end) {
        hit.push_back(std::move(it->second));
        it = regions_.erase(it);
    }
    for (auto& r : hit) {
        if (r.base < base) {   // the part on the left survives
            MemoryRegion left = r;
            left.size = base - r.base;
            regions_.emplace(left.base, std::move(left));
        }
        if (r.end() > end) {   // and the part on the right
            MemoryRegion right = r;
            right.base = end;
            right.size = r.end() - end;
            right.offset = r.offset + (end - r.base);
            regions_.emplace(right.base, std::move(right));
        }
    }
}

void MemoryMap::map(const MemoryRegion& r) {
    if (r.size == 0) return;
    cut(r.base, r.end());
    regions_.emplace(r.base, r);
}

void MemoryMap::unmap(uint64_t base, uint64_t size) { cut(base, base + size); }

void MemoryMap::protect(uint64_t base, uint64_t size, uint32_t prot) {
    uint64_t end = base + size;
    std::vector<MemoryRegion> inside;
    auto it = regions_.upper_bound(base);
    if (it != regions_.begin() && std::prev(it)->second.end() > base) --it;
    for (; it != regions_.end() && it->first < end; ++it) inside.push_back(it->second);
    cut(base, end);
    for (auto& r : inside) {
        uint64_t b = std::max(r.base, base), e = std::min(r.end(), end);
        r.offset += b - r.base;
        r.base = b;
        r.size = e - b;
        r.prot = prot;
        regions_.emplace(r.base, std::move(r));
    }
}

const MemoryRegion* MemoryMap::find(uint64_t a) const {
    auto it = regions_.upper_bound(a);
    if (it != regions_.begin() && std::prev(it)->second.contains(a)) return &std::prev(it)->second;
    if (it != regions_.end() && (it->second.flags & kMapGrowsDown) && it->first - a <= kStackGrowth)
        return &it->second;
    return nullptr;
}

std::vector<MemoryRegion> MemoryMap::regions() const {
    std::vector<MemoryRegion> out;
    out.reserve(regions_.size());
    for (const auto& [base, r] : regions_) out.push_back(r);
    return out;
}

void TraceMemoryEvent::apply(MemoryMap& m) const {
    switch (type) {
    case Type::Map: m.map(region); break;
    case Type::Unmap: m.unmap(region.base, region.size); break;
    case Type::Protect: m.protect(region.base, region.size, region.prot); break;
    }
}

// ---- whole trace in memory ----------------------------------------------------------------

namespace {

struct Loader : TraceVisitor {
    Trace& t;
    explicit Loader(Trace& t) : t(t) {}

    void process(const TraceProcess& p) override { t.process = p; }
    void filter(const TraceFilter& f) override { t.filter = f; }
    void start(uint32_t tid, uint64_t pc, uint64_t sp) override { t.start = TraceStart{tid, pc, sp}; }
    void alloc(const HeapAlloc& a) override { t.heap.push_back(TraceHeapEvent{false, a, t.refs.size()}); }
    void free(const HeapFree& f) override {
        HeapAlloc a;
        a.tid = f.tid;
        a.addr = f.addr;
        a.caller = f.caller;
        t.heap.push_back(TraceHeapEvent{true, a, t.refs.size()});
    }
    void module(const TraceModule& m) override { t.modules.push_back(m); }
    void thread_start(uint32_t tid) override { t.threads.push_back(tid); }
    void refs(uint32_t tid, std::span<const Ref> rs) override {
        for (const auto& r : rs) {
            TraceRef tr;
            static_cast<Ref&>(tr) = r;
            tr.tid = tid;
            t.refs.push_back(tr);
        }
    }
    void syscall_enter(const SyscallEnter& s) override {
        t.syscalls.push_back(TraceSyscall{s, std::nullopt, t.refs.size()});
    }
    void syscall_exit(const SyscallExit& s) override {
        // The exit belongs to this thread's latest call still waiting for a result.
        for (auto it = t.syscalls.rbegin(); it != t.syscalls.rend(); ++it) {
            if (it->enter.tid == s.tid && !it->result) {
                if (it->enter.number == s.number) it->result = s.result;
                return;
            }
        }
    }
    void memory_event(TraceMemoryEvent::Type type, uint32_t tid, MemoryRegion r) {
        t.memory.push_back(TraceMemoryEvent{type, tid, std::move(r), t.refs.size()});
    }
    void map(uint32_t tid, const MemoryRegion& r) override { memory_event(TraceMemoryEvent::Type::Map, tid, r); }
    void unmap(uint32_t tid, uint64_t base, uint64_t size) override {
        MemoryRegion r;
        r.base = base;
        r.size = size;
        memory_event(TraceMemoryEvent::Type::Unmap, tid, std::move(r));
    }
    void protect(uint32_t tid, uint64_t base, uint64_t size, uint32_t prot) override {
        MemoryRegion r;
        r.base = base;
        r.size = size;
        r.prot = prot;
        memory_event(TraceMemoryEvent::Type::Protect, tid, std::move(r));
    }
};

}  // namespace

const TraceModule* Trace::module_of(uint64_t addr) const {
    // Latest load wins: an address range can be reused after an unload.
    for (auto it = modules.rbegin(); it != modules.rend(); ++it)
        if (it->contains(addr)) return &*it;
    return nullptr;
}

MemoryMap Trace::memory_at(uint64_t ref_index) const {
    MemoryMap m;
    for (const auto& e : memory) {
        if (e.ref_index > ref_index) break;
        e.apply(m);
    }
    return m;
}

bool load(Trace& t, const std::string& path, std::string* error) {
    Trace out;
    Loader l{out};
    if (!read_trace(path, l, error)) return false;
    t = std::move(out);
    return true;
}

// ---- writer -------------------------------------------------------------------------------

namespace {

struct Bytes {
    std::vector<uint8_t> b;
    void put(const void* p, size_t n) {
        auto s = static_cast<const uint8_t*>(p);
        b.insert(b.end(), s, s + n);
    }
    template <class T>
    void fixed(const T& v) { put(&v, sizeof v); }
};

}  // namespace

TraceWriter::~TraceWriter() { close(); }

bool TraceWriter::open(const std::string& path) {
    close();
    f_ = std::fopen(path.c_str(), "wb");
    ok_ = f_ != nullptr;
    if (!ok_) return false;
    ok_ = std::fwrite(kTraceMagic, 1, 8, f_) == 8 && std::fwrite(&kTraceVersion, 4, 1, f_) == 1;
    return ok_;
}

bool TraceWriter::close() {
    if (!f_) return ok_;
    if (std::fclose(f_) != 0) ok_ = false;
    f_ = nullptr;
    return ok_;
}

void TraceWriter::record(uint8_t type, std::span<const uint8_t> payload) {
    if (!f_) { ok_ = false; return; }
    RecordHeader h{type, {0, 0, 0}, uint32_t(payload.size())};
    if (std::fwrite(&h, sizeof h, 1, f_) != 1) ok_ = false;
    if (!payload.empty() && std::fwrite(payload.data(), 1, payload.size(), f_) != payload.size()) ok_ = false;
}

void TraceWriter::process(const TraceProcess& p) {
    Bytes b;
    b.fixed(ProcessFixed{p.pid, 0, p.start_us, uint32_t(p.exe.size()), uint32_t(p.hostname.size())});
    b.put(p.exe.data(), p.exe.size());
    b.put(p.hostname.data(), p.hostname.size());
    record(kProcess, b.b);
}

void TraceWriter::module(const TraceModule& m) {
    Bytes b;
    b.fixed(ModuleFixed{m.id, uint32_t(m.path.size()), m.base, m.size});
    b.put(m.path.data(), m.path.size());
    record(kModule, b.b);
}

void TraceWriter::module_unload(uint32_t id) {
    Bytes b;
    b.fixed(ModuleUnloadFixed{id});
    record(kModuleUnload, b.b);
}

void TraceWriter::thread_start(uint32_t tid) {
    Bytes b;
    b.fixed(ThreadFixed{tid});
    record(kThreadStart, b.b);
}

void TraceWriter::thread_end(uint32_t tid) {
    Bytes b;
    b.fixed(ThreadFixed{tid});
    record(kThreadEnd, b.b);
}

void TraceWriter::refs(uint32_t tid, std::span<const Ref> refs) {
    // Like the tracer: packed, at most 4096 refs per record.
    constexpr size_t kPerRecord = 4096;
    std::vector<RawRef> raw;
    std::vector<uint8_t> packed;
    for (size_t at = 0; at < refs.size(); at += kPerRecord) {
        size_t n = std::min(kPerRecord, refs.size() - at);
        raw.clear();
        for (size_t i = 0; i < n; ++i) {
            const Ref& r = refs[at + i];
            raw.push_back(RawRef{r.addr, r.size, uint32_t(r.kind) | uint32_t(r.flags) << 8});
        }
        packed.resize(n * kMaxPackedRefBytes);
        packed.resize(pack_refs(raw.data(), uint32_t(n), packed.data()));
        Bytes b;
        b.fixed(RefsFixed{tid, uint32_t(n)});
        b.put(packed.data(), packed.size());
        record(kRefsPacked, b.b);
    }
}

void TraceWriter::syscall_enter(const SyscallEnter& s) {
    Bytes b;
    SyscallEnterFixed fx{s.tid, uint32_t(s.data.size()), s.number, {}};
    std::copy(s.args.begin(), s.args.end(), fx.args);
    b.fixed(fx);
    b.put(s.data.data(), s.data.size());
    record(kSyscallEnter, b.b);
}

void TraceWriter::syscall_exit(const SyscallExit& s) {
    Bytes b;
    b.fixed(SyscallExitFixed{s.tid, 0, s.number, s.result});
    record(kSyscallExit, b.b);
}

void TraceWriter::map(uint32_t tid, const MemoryRegion& r) {
    Bytes b;
    b.fixed(MapFixed{tid, uint32_t(r.path.size()), r.base, r.size, r.offset, r.prot, r.flags,
                     uint8_t(r.kind), {}});
    b.put(r.path.data(), r.path.size());
    record(kMap, b.b);
}

void TraceWriter::unmap(uint32_t tid, uint64_t base, uint64_t size) {
    Bytes b;
    b.fixed(UnmapFixed{tid, 0, base, size});
    record(kUnmap, b.b);
}

void TraceWriter::protect(uint32_t tid, uint64_t base, uint64_t size, uint32_t prot) {
    Bytes b;
    b.fixed(ProtectFixed{tid, prot, base, size});
    record(kProtect, b.b);
}

void TraceWriter::filter(const TraceFilter& f) {
    std::string list;
    for (const auto& m : f.modules) list += (list.empty() ? "" : ",") + m;
    Bytes b;
    b.fixed(FilterFixed{uint32_t(f.start.size()), uint32_t(list.size())});
    b.put(f.start.data(), f.start.size());
    b.put(list.data(), list.size());
    record(kFilter, b.b);
}

void TraceWriter::start(uint32_t tid, uint64_t pc, uint64_t sp) {
    Bytes b;
    b.fixed(StartFixed{tid, 0, pc, sp});
    record(kStart, b.b);
}

void TraceWriter::alloc(const HeapAlloc& a) {
    Bytes b;
    b.fixed(AllocFixed{a.tid, uint32_t(a.kind), a.addr, a.size, a.caller});
    record(kAlloc, b.b);
}

void TraceWriter::free(const HeapFree& f) {
    Bytes b;
    b.fixed(FreeFixed{f.tid, 0, f.addr, f.caller});
    record(kFree, b.b);
}

// ---- syscall names ------------------------------------------------------------------------

const char* syscall_name(int64_t n) {
    // The calls a small C++ program typically makes on Linux x86-64.
    switch (n) {
    case 0: return "read";
    case 1: return "write";
    case 2: return "open";
    case 3: return "close";
    case 4: return "stat";
    case 5: return "fstat";
    case 8: return "lseek";
    case 9: return "mmap";
    case 10: return "mprotect";
    case 11: return "munmap";
    case 12: return "brk";
    case 13: return "rt_sigaction";
    case 14: return "rt_sigprocmask";
    case 16: return "ioctl";
    case 17: return "pread64";
    case 20: return "writev";
    case 21: return "access";
    case 25: return "mremap";
    case 39: return "getpid";
    case 56: return "clone";
    case 57: return "fork";
    case 59: return "execve";
    case 60: return "exit";
    case 63: return "uname";
    case 89: return "readlink";
    case 158: return "arch_prctl";
    case 186: return "gettid";
    case 202: return "futex";
    case 218: return "set_tid_address";
    case 228: return "clock_gettime";
    case 231: return "exit_group";
    case 257: return "openat";
    case 262: return "newfstatat";
    case 273: return "set_robust_list";
    case 302: return "prlimit64";
    case 318: return "getrandom";
    case 334: return "rseq";
    case 435: return "clone3";
    default: return "";
    }
}

}  // namespace heapray
