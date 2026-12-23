// heapRay: on-disk layout of a .hre file (simulated events). Private to src/sim.
//
//   char     magic[8] = "HRAYEVNT"
//   uint32_t version  = kEventsVersion
//   records...        each: uint8 type, 3 reserved bytes, uint32 payload size, payload
//
// Info     uint64 trace bytes, then 5 strings (uint32 length + bytes): trace, machine, cpu,
//          options, not modelled
// Caches   uint32 count, then per cache a CacheFixed and its label; appended as caches appear
// Outcomes uint64 first ref, uint32 count, then runs: one outcome byte, a varint run length
// Evictions uint32 count, then per eviction: varint ref delta, zigzag varint line delta,
//          uint8 cache, uint8 flags (deltas from the previous one in the record, from 0)
// Walks    uint32 count, then per walk: varint ref delta, zigzag varint page-number delta,
//          uint16 with the 4 entry levels, 4 bits each, PML4 in the low bits
// Summary  uint64 refs, simulated, walks, ram reads, ram writes, pages, level counts[8],
//          uint32 caches, then per cache uint64 accesses, hits, evictions, writebacks,
//          invalidations
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "heapray/trace_pack.hpp"

namespace heapray::hre {

inline constexpr char kEventsMagic[8] = {'H', 'R', 'A', 'Y', 'E', 'V', 'N', 'T'};
inline constexpr uint32_t kEventsVersion = 1;

enum : uint8_t { kInfo = 1, kCaches = 2, kOutcomes = 3, kEvictions = 4, kWalks = 5, kSummary = 6 };

struct CacheFixed {
    uint8_t id, tlb, level, type, inclusion, reserved[3];
    uint32_t sets, ways, line, component;
    int32_t core;
    uint32_t label_len;
    uint64_t size;
};
static_assert(sizeof(CacheFixed) == 40);

struct Bytes {
    std::vector<uint8_t> b;
    void put(const void* p, size_t n) {
        auto s = static_cast<const uint8_t*>(p);
        b.insert(b.end(), s, s + n);
    }
    void u32(uint32_t v) { put(&v, 4); }
    void u64(uint64_t v) { put(&v, 8); }
    void str(const std::string& s) {
        u32(uint32_t(s.size()));
        put(s.data(), s.size());
    }
    void varint(uint64_t v) {
        uint8_t tmp[10];
        b.insert(b.end(), tmp, hrt::put_varint(tmp, v));
    }
};

}  // namespace heapray::hre
