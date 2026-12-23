// heapRay: hardware model shared by the probe, the cache simulator and the viewer.
#pragma once

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace heapray {

// How a value was obtained. The viewer shows this next to every number.
enum class Source : uint8_t {
    Unknown = 0,   // not available on this machine
    Reported,      // the OS or firmware said so
    Decoded,       // read from the cpuid instruction
    Inferred,      // derived by heuristics, may be wrong
    Measured,      // timed by a microbenchmark on this machine
};

template <class T>
struct Fact {
    T value{};
    Source source = Source::Unknown;

    bool known() const { return source != Source::Unknown; }
    static Fact of(T v, Source s) { return Fact{v, s}; }
};

enum class Kind : uint8_t {
    System,
    Package,
    Core,
    Thread,
    Cache,
    Tlb,
    MemoryController,
    Memory,     // all of RAM, the layer-0 "RAM" box
    Dimm,
    Storage,
};

enum class CacheType : uint8_t { Data, Instruction, Unified };

struct PackageInfo {
    uint32_t package_id = 0;
    std::string vendor;   // "GenuineIntel", "AuthenticAMD"
    std::string brand;    // "13th Gen Intel(R) Core(TM) i7-13700K"
    Fact<uint32_t> family, model, stepping;
    std::vector<std::string> features;   // a short, relevant subset
};

enum class CoreType : uint8_t { Unknown, Performance, Efficiency };

struct CoreInfo {
    uint32_t core_id = 0;
    Fact<CoreType> type;
    Fact<uint32_t> max_khz;
    Fact<double> measured_ghz;    // hwbench: the clock while busy (turbo included); .hrm v2
};

struct ThreadInfo {
    uint32_t cpu = 0;     // logical CPU number as the OS numbers it
};

struct CacheInfo {
    uint8_t level = 0;
    CacheType type = CacheType::Unified;
    Fact<uint64_t> size_bytes;
    Fact<uint32_t> line_bytes;
    Fact<uint32_t> ways;          // 0 with source != Unknown means fully associative
    Fact<uint32_t> sets;
    Fact<uint32_t> partitions;    // "physical line partitions" from cpuid
    Fact<double> latency_ns;      // hwbench: a load that hits this level, dependent on the last
    Fact<double> latency_cycles;  // the same in core clock cycles; .hrm v2
    std::vector<uint32_t> shared_by_cpus;
};

struct TlbInfo {
    uint8_t level = 0;
    CacheType type = CacheType::Unified;
    std::string page_sizes;       // "4K", "2M/4M", "4K/2M/4M/1G"
    Fact<uint32_t> entries;
    Fact<uint32_t> ways;          // 0 = fully associative
};

struct MemoryInfo {
    Fact<uint64_t> total_bytes;
    uint32_t numa_nodes = 0;
    Fact<uint32_t> channels;
    Fact<double> latency_ns;      // hwbench: a load that misses every cache; .hrm v2
    Fact<double> latency_cycles;
};

struct DimmInfo {
    std::string slot;             // device locator, "DIMM_A1"
    std::string bank;             // bank locator, "BANK 0" / "CHANNEL A"
    uint64_t size_bytes = 0;
    std::string ddr;              // "DDR4", "DDR5"
    uint32_t speed_mts = 0;       // rated
    uint32_t configured_mts = 0;  // running
    std::string part_number;
    Fact<char> channel;           // 'A', 'B', ... inferred from locators
};

enum class StorageBus : uint8_t { Unknown, NVMe, SATA, USB, Virtio, MMC };

struct StorageInfo {
    std::string device;           // "nvme0n1"
    std::string model;
    uint64_t size_bytes = 0;
    StorageBus bus = StorageBus::Unknown;
    bool rotational = false;
    uint32_t logical_block = 0;
    uint32_t physical_block = 0;
};

using Info = std::variant<std::monostate, PackageInfo, CoreInfo, ThreadInfo, CacheInfo,
                          TlbInfo, MemoryInfo, DimmInfo, StorageInfo>;

inline constexpr uint32_t kNoParent = UINT32_MAX;

struct Component {
    uint32_t id = 0;
    uint32_t parent = kNoParent;
    std::vector<uint32_t> children;
    Kind kind = Kind::System;
    std::string label;
    Info info;
};

// An edge drawn between components that are not parent and child, animated during replay.
struct Link {
    uint32_t from = 0, to = 0;
    std::string name;
    Fact<double> bandwidth_gb_s;
};

struct Machine {
    std::vector<Component> components;   // index == id, root at 0
    std::vector<Link> links;
    std::string hostname;
    std::string os;                      // "Linux 6.8.0-49-generic"
    uint32_t page_bytes = 0;
    std::vector<uint64_t> huge_page_bytes;

    uint32_t add(uint32_t parent, Kind kind, std::string label, Info info = {});
    const Component& root() const { return components.front(); }
};

// Text rendering used by `heapray-probe` and for debugging.
std::string to_text(const Machine& m);

// Versioned binary file. Returns false on I/O error or unknown version.
bool save(const Machine& m, const std::string& path);
bool load(Machine& m, const std::string& path);

}  // namespace heapray
