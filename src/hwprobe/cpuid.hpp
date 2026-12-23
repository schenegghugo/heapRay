// Thin, testable wrappers around the x86 cpuid instruction.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "heapray/machine.hpp"

namespace heapray::cpuid {

struct Regs { uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0; };

bool available();
Regs query(uint32_t leaf, uint32_t subleaf = 0);

struct Identity {
    std::string vendor, brand;
    uint32_t family = 0, model = 0, stepping = 0;
    std::vector<std::string> features;
};
Identity identity();

// Cache descriptors from leaf 4 (Intel) or 0x8000001D (AMD), for the CPU this thread runs on.
std::vector<CacheInfo> caches();

// TLB descriptors from leaf 0x18 (Intel) or 0x80000005/6 (AMD), for the CPU this thread runs on.
std::vector<TlbInfo> tlbs();

// Hybrid core type from leaf 0x1A, for the CPU this thread runs on.
std::optional<CoreType> core_type();

// Pure decoders, exposed for tests.
std::optional<CacheInfo> decode_deterministic_cache(const Regs& r);
uint32_t decode_amd_l2_assoc(uint32_t nibble);   // 0 = fully associative, UINT32_MAX = disabled

}  // namespace heapray::cpuid
