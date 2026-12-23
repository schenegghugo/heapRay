// heapRay: reading .hre files. The layout is in events_format.hpp.
#include <cstdio>
#include <cstring>

#include "heapray/cachesim.hpp"
#include "sim/events_format.hpp"

namespace heapray {

using namespace hre;

namespace {

struct Cursor {
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;

    void take(void* dst, size_t n) {
        if (!ok || size_t(end - p) < n) { ok = false; return; }
        std::memcpy(dst, p, n);
        p += n;
    }
    uint8_t u8() { uint8_t v = 0; take(&v, 1); return v; }
    uint32_t u32() { uint32_t v = 0; take(&v, 4); return v; }
    uint64_t u64() { uint64_t v = 0; take(&v, 8); return v; }
    std::string str() {
        uint32_t n = u32();
        if (!ok || size_t(end - p) < n) { ok = false; return {}; }
        std::string s(reinterpret_cast<const char*>(p), n);
        p += n;
        return s;
    }
    uint64_t varint() {
        uint64_t v = 0;
        const uint8_t* q = ok ? hrt::get_varint(p, end, &v) : nullptr;
        if (!q) { ok = false; return 0; }
        p = q;
        return v;
    }
    bool done() const { return ok && p == end; }
};

struct FileCloser {
    std::FILE* f;
    ~FileCloser() { if (f) std::fclose(f); }
};

bool fail(std::string* error, std::string msg) {
    if (error) *error = std::move(msg);
    return false;
}

}  // namespace

bool read_events(const std::string& path, EventVisitor& v, std::string* error) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return fail(error, "cannot open " + path);
    FileCloser closer{f};
    char magic[8];
    uint32_t version = 0;
    if (std::fread(magic, 1, 8, f) != 8 || std::memcmp(magic, kEventsMagic, 8) != 0)
        return fail(error, path + " is not a heapRay events file");
    if (std::fread(&version, 4, 1, f) != 1 || version != kEventsVersion)
        return fail(error, path + ": unsupported events version " + std::to_string(version));

    std::vector<uint8_t> payload, outcomes;
    std::vector<Eviction> evictions;
    std::vector<Walk> walks;
    for (uint64_t index = 0;; ++index) {
        uint8_t h[8];
        size_t got = std::fread(h, 1, 8, f);
        if (got == 0 && std::feof(f)) return true;
        auto where = path + ": record " + std::to_string(index);
        if (got != 8) return fail(error, where + ": truncated header");
        uint32_t size = 0;
        std::memcpy(&size, h + 4, 4);
        if (size > (1u << 30)) return fail(error, where + ": record too large");
        payload.resize(size);
        if (size && std::fread(payload.data(), 1, size, f) != size) return fail(error, where + ": truncated payload");
        Cursor c{payload.data(), payload.data() + payload.size()};

        switch (h[0]) {
        case kInfo: {
            SimInfo info;
            info.trace_bytes = c.u64();
            for (std::string* s : {&info.trace, &info.machine, &info.cpu, &info.options, &info.not_modelled}) *s = c.str();
            if (!c.done()) return fail(error, where + ": bad info record");
            v.info(info);
            break;
        }
        case kCaches: {
            uint32_t n = c.u32();
            std::vector<CacheDesc> descs;
            for (uint32_t i = 0; i < n && c.ok; ++i) {
                CacheFixed fx{};
                c.take(&fx, sizeof fx);
                CacheDesc d;
                d.id = fx.id;
                d.tlb = fx.tlb;
                d.level = fx.level;
                d.type = CacheType(fx.type);
                d.inclusion = Inclusion(fx.inclusion);
                d.sets = fx.sets;
                d.ways = fx.ways;
                d.line = fx.line;
                d.component = fx.component;
                d.core = fx.core;
                d.size = fx.size;
                if (c.ok && size_t(c.end - c.p) >= fx.label_len) {
                    d.label.assign(reinterpret_cast<const char*>(c.p), fx.label_len);
                    c.p += fx.label_len;
                } else {
                    c.ok = false;
                }
                descs.push_back(std::move(d));
            }
            if (!c.done()) return fail(error, where + ": bad caches record");
            v.caches(descs);
            break;
        }
        case kOutcomes: {
            uint64_t first = c.u64();
            uint32_t n = c.u32();
            outcomes.clear();
            while (c.ok && c.p < c.end && outcomes.size() < n) {
                uint8_t value = c.u8();
                uint64_t run = c.varint();
                if (!c.ok || run == 0 || run > n - outcomes.size()) return fail(error, where + ": bad outcome run");
                outcomes.insert(outcomes.end(), run, value);
            }
            if (!c.done() || outcomes.size() != n) return fail(error, where + ": bad outcomes record");
            v.outcomes(first, outcomes);
            break;
        }
        case kEvictions: {
            uint32_t n = c.u32();
            evictions.clear();
            uint64_t ref = 0, vline = 0;
            for (uint32_t i = 0; i < n && c.ok; ++i) {
                Eviction e;
                ref += c.varint();
                vline += hrt::unzigzag(c.varint());
                e.ref_index = ref;
                e.vline = vline;
                e.cache = c.u8();
                e.flags = c.u8();
                evictions.push_back(e);
            }
            if (!c.done()) return fail(error, where + ": bad evictions record");
            v.evictions(evictions);
            break;
        }
        case kWalks: {
            uint32_t n = c.u32();
            walks.clear();
            uint64_t ref = 0, page = 0;
            for (uint32_t i = 0; i < n && c.ok; ++i) {
                Walk w;
                ref += c.varint();
                page += hrt::unzigzag(c.varint());
                uint16_t e = 0;
                c.take(&e, 2);
                w.ref_index = ref;
                w.vpage = page << 12;
                for (int k = 0; k < 4; ++k) w.entry[size_t(k)] = Level((e >> (4 * k)) & 15);
                walks.push_back(w);
            }
            if (!c.done()) return fail(error, where + ": bad walks record");
            v.walks(walks);
            break;
        }
        case kSummary: {
            SimSummary s;
            for (uint64_t* p : {&s.refs, &s.simulated, &s.walks, &s.ram_reads, &s.ram_writes, &s.pages}) *p = c.u64();
            for (uint64_t& x : s.level_count) x = c.u64();
            uint32_t n = c.u32();
            for (uint32_t i = 0; i < n && c.ok; ++i) {
                CacheStats cs;
                for (uint64_t* p : {&cs.accesses, &cs.hits, &cs.evictions, &cs.writebacks, &cs.invalidations}) *p = c.u64();
                s.per_cache.push_back(cs);
            }
            if (!c.done()) return fail(error, where + ": bad summary record");
            v.summary(s);
            break;
        }
        default:
            return fail(error, where + ": unknown record type " + std::to_string(h[0]));
        }
    }
}

namespace {

struct EventsLoader : EventVisitor {
    Events& e;
    explicit EventsLoader(Events& e) : e(e) {}
    void info(const SimInfo& i) override { e.info = i; }
    void caches(const std::vector<CacheDesc>& d) override { e.caches.insert(e.caches.end(), d.begin(), d.end()); }
    void outcomes(uint64_t first, std::span<const uint8_t> o) override {
        if (e.outcomes.size() < first + o.size()) e.outcomes.resize(first + o.size(), 0xff);
        std::copy(o.begin(), o.end(), e.outcomes.begin() + std::ptrdiff_t(first));
    }
    void evictions(std::span<const Eviction> v) override { e.evictions.insert(e.evictions.end(), v.begin(), v.end()); }
    void walks(std::span<const Walk> v) override { e.walks.insert(e.walks.end(), v.begin(), v.end()); }
    void summary(const SimSummary& s) override { e.summary = s; }
};

}  // namespace

bool load(Events& e, const std::string& path, std::string* error) {
    Events out;
    EventsLoader l{out};
    if (!read_events(path, l, error)) return false;
    e = std::move(out);
    return true;
}

}  // namespace heapray
