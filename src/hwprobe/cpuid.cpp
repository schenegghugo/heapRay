#include "cpuid.hpp"

#include <cstring>

#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#define HEAPRAY_X86 1
#else
#define HEAPRAY_X86 0
#endif

namespace heapray::cpuid {

namespace {

uint32_t bits(uint32_t v, unsigned hi, unsigned lo) {
    return (v >> lo) & ((hi - lo == 31) ? 0xFFFFFFFFu : ((1u << (hi - lo + 1)) - 1));
}

std::string vendor_string() {
    Regs r0 = query(0);
    char vendor[13] = {};
    std::memcpy(vendor + 0, &r0.ebx, 4);
    std::memcpy(vendor + 4, &r0.edx, 4);
    std::memcpy(vendor + 8, &r0.ecx, 4);
    return vendor;
}

bool is_vendor(const char* v) { return vendor_string() == v; }

uint32_t max_leaf(uint32_t base) { return query(base).eax; }

CacheType cache_type_from(uint32_t t) {
    switch (t) {
        case 1: return CacheType::Data;
        case 2: return CacheType::Instruction;
        default: return CacheType::Unified;
    }
}

}  // namespace

bool available() { return HEAPRAY_X86 != 0; }

Regs query(uint32_t leaf, uint32_t subleaf) {
    Regs r;
#if HEAPRAY_X86
    __cpuid_count(leaf, subleaf, r.eax, r.ebx, r.ecx, r.edx);
#else
    (void)leaf;
    (void)subleaf;
#endif
    return r;
}

Identity identity() {
    Identity id;
    if (!available()) return id;

    Regs r0 = query(0);
    id.vendor = vendor_string();

    Regs r1 = query(1);
    uint32_t base_family = bits(r1.eax, 11, 8);
    uint32_t base_model = bits(r1.eax, 7, 4);
    id.stepping = bits(r1.eax, 3, 0);
    id.family = base_family == 0xF ? base_family + bits(r1.eax, 27, 20) : base_family;
    id.model = (base_family == 0x6 || base_family == 0xF) ? (bits(r1.eax, 19, 16) << 4) | base_model
                                                          : base_model;

    if (max_leaf(0x80000000) >= 0x80000004) {
        char brand[49] = {};
        for (uint32_t i = 0; i < 3; ++i) {
            Regs b = query(0x80000002 + i);
            std::memcpy(brand + 16 * i + 0, &b.eax, 4);
            std::memcpy(brand + 16 * i + 4, &b.ebx, 4);
            std::memcpy(brand + 16 * i + 8, &b.ecx, 4);
            std::memcpy(brand + 16 * i + 12, &b.edx, 4);
        }
        std::string s = brand;
        size_t a = s.find_first_not_of(' '), z = s.find_last_not_of(' ');
        id.brand = a == std::string::npos ? "" : s.substr(a, z - a + 1);
    }

    auto add = [&](bool on, const char* name) { if (on) id.features.emplace_back(name); };
    add(r1.ecx & (1u << 20), "sse4.2");
    add(r1.ecx & (1u << 28), "avx");
    if (r0.eax >= 7) {
        Regs r7 = query(7);
        add(r7.ebx & (1u << 5), "avx2");
        add(r7.ebx & (1u << 8), "bmi2");
        add(r7.ebx & (1u << 16), "avx512f");
        add(r7.ebx & (1u << 23), "clflushopt");
        add(r7.ebx & (1u << 24), "clwb");
        add(r7.edx & (1u << 15), "hybrid");
    }
    if (max_leaf(0x80000000) >= 0x80000007) add(query(0x80000007).edx & (1u << 8), "invariant_tsc");
    return id;
}

std::optional<CacheInfo> decode_deterministic_cache(const Regs& r) {
    uint32_t type = bits(r.eax, 4, 0);
    if (type == 0) return std::nullopt;   // end of list
    CacheInfo c;
    c.level = static_cast<uint8_t>(bits(r.eax, 7, 5));
    c.type = cache_type_from(type);
    bool fully = r.eax & (1u << 9);
    uint32_t line = bits(r.ebx, 11, 0) + 1;
    uint32_t parts = bits(r.ebx, 21, 12) + 1;
    uint32_t ways = bits(r.ebx, 31, 22) + 1;
    uint32_t sets = r.ecx + 1;
    c.line_bytes = Fact<uint32_t>::of(line, Source::Decoded);
    c.partitions = Fact<uint32_t>::of(parts, Source::Decoded);
    c.ways = Fact<uint32_t>::of(fully ? 0 : ways, Source::Decoded);
    c.sets = Fact<uint32_t>::of(sets, Source::Decoded);
    c.size_bytes = Fact<uint64_t>::of(uint64_t(line) * parts * ways * sets, Source::Decoded);
    return c;
}

std::vector<CacheInfo> caches() {
    std::vector<CacheInfo> out;
    if (!available()) return out;
    uint32_t leaf = 0;
    if (is_vendor("GenuineIntel") && max_leaf(0) >= 4) {
        leaf = 4;
    } else if (is_vendor("AuthenticAMD") || is_vendor("HygonGenuine")) {
        bool topoext = max_leaf(0x80000000) >= 0x8000001D && (query(0x80000001).ecx & (1u << 22));
        if (topoext) leaf = 0x8000001D;
    }
    if (leaf == 0) return out;
    for (uint32_t i = 0; i < 16; ++i) {
        auto c = decode_deterministic_cache(query(leaf, i));
        if (!c) break;
        out.push_back(*c);
    }
    return out;
}

uint32_t decode_amd_l2_assoc(uint32_t n) {
    switch (n) {
        case 0x0: return UINT32_MAX;
        case 0x1: return 1;
        case 0x2: return 2;
        case 0x3: return 3;
        case 0x4: return 4;
        case 0x5: return 6;
        case 0x6: return 8;
        case 0x8: return 16;
        case 0xA: return 32;
        case 0xB: return 48;
        case 0xC: return 64;
        case 0xD: return 96;
        case 0xE: return 128;
        case 0xF: return 0;
        default: return UINT32_MAX;
    }
}

std::vector<TlbInfo> tlbs() {
    std::vector<TlbInfo> out;
    if (!available()) return out;

    if (is_vendor("GenuineIntel") && max_leaf(0) >= 0x18) {
        uint32_t max_sub = query(0x18, 0).eax;
        for (uint32_t i = 0; i <= max_sub && i < 64; ++i) {
            Regs r = query(0x18, i);
            uint32_t type = bits(r.edx, 4, 0);
            if (type == 0) continue;
            TlbInfo t;
            t.level = static_cast<uint8_t>(bits(r.edx, 7, 5));
            // 4 = load-only, 5 = store-only data TLBs; both are data TLBs.
            t.type = type == 2 ? CacheType::Instruction : type == 3 ? CacheType::Unified : CacheType::Data;
            std::string ps;
            const char* names[] = {"4K", "2M", "4M", "1G"};
            for (unsigned b = 0; b < 4; ++b)
                if (r.ebx & (1u << b)) ps += (ps.empty() ? "" : "/") + std::string(names[b]);
            t.page_sizes = ps;
            bool fully = r.edx & (1u << 8);
            uint32_t ways = bits(r.ebx, 31, 16);
            t.ways = Fact<uint32_t>::of(fully ? 0 : ways, Source::Decoded);
            t.entries = Fact<uint32_t>::of(ways * r.ecx, Source::Decoded);
            out.push_back(t);
        }
        return out;
    }

    if ((is_vendor("AuthenticAMD") || is_vendor("HygonGenuine")) && max_leaf(0x80000000) >= 0x80000006) {
        Regs l1 = query(0x80000005), l2 = query(0x80000006);
        auto l1tlb = [&](uint32_t reg, bool instr, const char* ps) {
            uint32_t entries = instr ? bits(reg, 7, 0) : bits(reg, 23, 16);
            uint32_t assoc = instr ? bits(reg, 15, 8) : bits(reg, 31, 24);
            if (entries == 0) return;
            TlbInfo t;
            t.level = 1;
            t.type = instr ? CacheType::Instruction : CacheType::Data;
            t.page_sizes = ps;
            t.entries = Fact<uint32_t>::of(entries, Source::Decoded);
            t.ways = Fact<uint32_t>::of(assoc == 0xFF ? 0 : assoc, Source::Decoded);
            out.push_back(t);
        };
        auto l2tlb = [&](uint32_t reg, bool instr, const char* ps) {
            uint32_t entries = instr ? bits(reg, 11, 0) : bits(reg, 27, 16);
            uint32_t assoc = decode_amd_l2_assoc(instr ? bits(reg, 15, 12) : bits(reg, 31, 28));
            if (entries == 0 || assoc == UINT32_MAX) return;
            TlbInfo t;
            t.level = 2;
            t.type = instr ? CacheType::Instruction : CacheType::Data;
            t.page_sizes = ps;
            t.entries = Fact<uint32_t>::of(entries, Source::Decoded);
            t.ways = Fact<uint32_t>::of(assoc, Source::Decoded);
            out.push_back(t);
        };
        l1tlb(l1.ebx, false, "4K");
        l1tlb(l1.ebx, true, "4K");
        l1tlb(l1.eax, false, "2M/4M");
        l1tlb(l1.eax, true, "2M/4M");
        l2tlb(l2.ebx, false, "4K");
        l2tlb(l2.ebx, true, "4K");
        l2tlb(l2.eax, false, "2M/4M");
        l2tlb(l2.eax, true, "2M/4M");
    }
    return out;
}

std::optional<CoreType> core_type() {
    if (!available() || max_leaf(0) < 0x1A) return std::nullopt;
    if (!(query(7).edx & (1u << 15))) return std::nullopt;   // not a hybrid part
    switch (bits(query(0x1A).eax, 31, 24)) {
        case 0x40: return CoreType::Performance;
        case 0x20: return CoreType::Efficiency;
        default: return CoreType::Unknown;
    }
}

}  // namespace heapray::cpuid
