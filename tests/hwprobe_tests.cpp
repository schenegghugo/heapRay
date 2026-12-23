// Tests for hwprobe. No framework: each CHECK prints the failing line and the run exits non-zero.
#include <unistd.h>

#include <cmath>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "cpuid.hpp"
#include "heapray/probe.hpp"
#include "smbios.hpp"

namespace fs = std::filesystem;
using namespace heapray;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

static void put(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << s << "\n";
}

// ---- SMBIOS table builder ---------------------------------------------------------------------

static void type17(std::vector<uint8_t>& t, uint16_t size_mb, const char* slot, const char* bank, uint8_t ddr, uint16_t mts) {
    std::vector<uint8_t> s(0x28, 0);
    s[0] = 17;
    s[1] = 0x28;
    s[0x0C] = uint8_t(size_mb);
    s[0x0D] = uint8_t(size_mb >> 8);
    s[0x10] = 1;   // device locator = string 1
    s[0x11] = 2;   // bank locator = string 2
    s[0x12] = ddr;
    s[0x15] = uint8_t(mts);
    s[0x16] = uint8_t(mts >> 8);
    s[0x1A] = 3;   // part number = string 3
    s[0x20] = uint8_t(mts);
    s[0x21] = uint8_t(mts >> 8);
    t.insert(t.end(), s.begin(), s.end());
    for (const char* str : {slot, bank, "PART-123"}) {
        t.insert(t.end(), str, str + std::strlen(str));
        t.push_back(0);
    }
    t.push_back(0);
}

static std::vector<uint8_t> fake_smbios() {
    std::vector<uint8_t> t;
    t.insert(t.end(), {0, 4, 0, 0, 0, 0});        // type 0 with no strings
    type17(t, 16384, "DIMM_A1", "BANK 0", 0x22, 5600);
    type17(t, 0, "DIMM_A2", "BANK 1", 0x22, 0);  // empty slot
    type17(t, 16384, "DIMM_B1", "BANK 2", 0x22, 5600);
    t.insert(t.end(), {127, 4, 0, 0, 0, 0});
    return t;
}

// ---- Fake sysfs: a hybrid part with 2 SMT P-cores and a 4-core E-cluster ----------------------

static fs::path make_hybrid_sysroot() {
    fs::path r = fs::temp_directory_path() / ("heapray-test-" + std::to_string(getpid()));
    fs::remove_all(r);
    fs::path cpu = r / "sys/devices/system/cpu";
    put(cpu / "online", "0-7");
    put(r / "sys/devices/cpu_core/cpus", "0-3");
    put(r / "sys/devices/cpu_atom/cpus", "4-7");
    // P-core 0 = cpus 0,1; P-core 1 = cpus 2,3; E-cores = 4,5,6,7
    const char* siblings[] = {"0-1", "0-1", "2-3", "2-3", "4", "5", "6", "7"};
    const int core_id[] = {0, 0, 4, 4, 8, 9, 10, 11};
    for (int c = 0; c < 8; ++c) {
        fs::path d = cpu / ("cpu" + std::to_string(c));
        put(d / "topology/physical_package_id", "0");
        put(d / "topology/core_id", std::to_string(core_id[c]));
        put(d / "topology/thread_siblings_list", siblings[c]);
        put(d / "cpufreq/cpuinfo_max_freq", c < 4 ? "5400000" : "4200000");
        auto cache = [&](int idx, int level, const char* type, const char* size, int ways, int sets, const char* shared) {
            fs::path i = d / "cache" / ("index" + std::to_string(idx));
            put(i / "level", std::to_string(level));
            put(i / "type", type);
            put(i / "size", size);
            put(i / "ways_of_associativity", std::to_string(ways));
            put(i / "number_of_sets", std::to_string(sets));
            put(i / "coherency_line_size", "64");
            put(i / "physical_line_partition", "1");
            put(i / "shared_cpu_list", shared);
        };
        if (c < 4) {
            cache(0, 1, "Data", "48K", 12, 64, siblings[c]);
            cache(1, 1, "Instruction", "32K", 8, 64, siblings[c]);
            cache(2, 2, "Unified", "2048K", 16, 2048, siblings[c]);
        } else {
            cache(0, 1, "Data", "32K", 8, 64, siblings[c]);
            cache(1, 1, "Instruction", "64K", 8, 128, siblings[c]);
            cache(2, 2, "Unified", "4096K", 16, 4096, "4-7");
        }
        cache(3, 3, "Unified", "30720K", 12, 40960, "0-7");
    }
    put(r / "proc/cpuinfo", "processor\t: 0\nvendor_id\t: GenuineIntel\ncpu family\t: 6\nmodel\t\t: 183\nmodel name\t: Test Hybrid CPU\nstepping\t: 1\n\nprocessor\t: 1\n");
    put(r / "proc/meminfo", "MemTotal:       32768000 kB\nMemFree:        1000 kB");
    put(r / "proc/sys/kernel/hostname", "testbox");
    put(r / "proc/sys/kernel/ostype", "Linux");
    put(r / "proc/sys/kernel/osrelease", "6.8.0-test");
    fs::create_directories(r / "sys/devices/system/node/node0");
    fs::create_directories(r / "sys/kernel/mm/hugepages/hugepages-2048kB");

    auto dmi = fake_smbios();
    fs::create_directories(r / "sys/firmware/dmi/tables");
    std::ofstream(r / "sys/firmware/dmi/tables/DMI", std::ios::binary).write(reinterpret_cast<const char*>(dmi.data()), std::streamsize(dmi.size()));

    put(r / "sys/block/nvme0n1/size", "1953525168");
    put(r / "sys/block/nvme0n1/queue/rotational", "0");
    put(r / "sys/block/nvme0n1/queue/logical_block_size", "512");
    put(r / "sys/block/nvme0n1/queue/physical_block_size", "512");
    put(r / "sys/block/nvme0n1/device/model", "Test NVMe 1TB");
    put(r / "sys/block/nvme0n1/device/device/current_link_speed", "16.0 GT/s PCIe");
    put(r / "sys/block/nvme0n1/device/device/current_link_width", "4");
    put(r / "sys/block/loop0/size", "1000");
    return r;
}

static std::vector<const Component*> of_kind(const Machine& m, Kind k) {
    std::vector<const Component*> out;
    for (auto& c : m.components) if (c.kind == k) out.push_back(&c);
    return out;
}

static void test_hybrid_sysfs() {
    fs::path root = make_hybrid_sysroot();
    ProbeOptions o;
    o.sysroot = root.string();
    o.use_cpuid = false;
    auto res = probe(o);
    const Machine& m = res.machine;

    CHECK(m.hostname == "testbox");
    CHECK(m.huge_page_bytes.size() == 1 && m.huge_page_bytes[0] == 2u << 20);

    auto pkgs = of_kind(m, Kind::Package);
    CHECK(pkgs.size() == 1);
    CHECK(pkgs[0]->label == "Test Hybrid CPU");
    CHECK(std::get<PackageInfo>(pkgs[0]->info).model.value == 183);

    auto cores = of_kind(m, Kind::Core);
    CHECK(cores.size() == 6);
    CHECK(of_kind(m, Kind::Thread).size() == 8);
    CHECK(cores[0]->label == "Core 0 (P)");
    CHECK(cores[5]->label == "Core 5 (E)");
    CHECK(std::get<CoreInfo>(cores[0]->info).max_khz.value == 5400000);

    // P-cores: L1d, L1i, L2 under the core. E-cores: L1d, L1i under the core.
    auto caches_under = [&](const Component* c) {
        int n = 0;
        for (auto ch : c->children) n += m.components[ch].kind == Kind::Cache;
        return n;
    };
    CHECK(caches_under(cores[0]) == 3);
    CHECK(caches_under(cores[1]) == 3);
    CHECK(caches_under(cores[2]) == 2);
    // E-cluster L2 and the L3 belong to the package.
    CHECK(caches_under(pkgs[0]) == 2);
    bool found_cluster_l2 = false, found_l3 = false;
    for (auto ch : pkgs[0]->children) {
        const Component& c = m.components[ch];
        if (c.kind != Kind::Cache) continue;
        auto& ci = std::get<CacheInfo>(c.info);
        if (ci.level == 2) found_cluster_l2 = c.label == "L2 4 MiB, 16-way (4 CPUs)" && ci.shared_by_cpus.size() == 4;
        if (ci.level == 3) found_l3 = ci.size_bytes.value == 30720u << 10 && ci.sets.value == 40960 && ci.ways.source == Source::Reported;
    }
    CHECK(found_cluster_l2);
    CHECK(found_l3);

    auto mem = of_kind(m, Kind::Memory);
    CHECK(mem.size() == 1);
    auto& mi = std::get<MemoryInfo>(mem[0]->info);
    CHECK(mi.total_bytes.value == 32768000ull << 10);
    CHECK(mi.numa_nodes == 1);
    CHECK(mi.channels.known() && mi.channels.value == 2 && mi.channels.source == Source::Inferred);
    auto dimms = of_kind(m, Kind::Dimm);
    CHECK(dimms.size() == 2);
    CHECK(dimms[0]->label == "DIMM_A1 16 GiB DDR5-5600");

    auto disks = of_kind(m, Kind::Storage);
    CHECK(disks.size() == 1);   // loop0 skipped
    CHECK(std::get<StorageInfo>(disks[0]->info).bus == StorageBus::NVMe);
    CHECK(disks[0]->label == "Test NVMe 1TB 932 GiB");

    bool ddr_link = false, pcie_link = false;
    for (auto& l : m.links) {
        if (l.to == mem[0]->id) ddr_link = l.name == "DDR5 bus (2 channels)" && std::abs(l.bandwidth_gb_s.value - 89.6) < 1e-9;
        if (l.to == disks[0]->id) pcie_link = l.name == "PCIe 16 GT/s x4" && std::abs(l.bandwidth_gb_s.value - 7.877) < 1e-3;
    }
    CHECK(ddr_link);
    CHECK(pcie_link);

    // Round trip through the binary file.
    fs::path file = root / "m.hrm";
    CHECK(save(m, file.string()));
    Machine back;
    CHECK(load(back, file.string()));
    CHECK(to_text(back) == to_text(m));

    // A truncated file is rejected, not half-loaded.
    fs::resize_file(file, fs::file_size(file) / 2);
    Machine bad;
    CHECK(!load(bad, file.string()));

    fs::remove_all(root);
}

static void test_smbios() {
    auto d = smbios::memory_devices(fake_smbios());
    CHECK(d.size() == 2);
    CHECK(d[0].size_bytes == 16ull << 30);
    CHECK(d[0].ddr == "DDR5");
    CHECK(d[0].speed_mts == 5600 && d[0].configured_mts == 5600);
    CHECK(d[0].part_number == "PART-123");

    CHECK(smbios::infer_channel("P0 CHANNEL A", "DIMM 0") == 'A');
    CHECK(smbios::infer_channel("BANK 0", "ChannelB-DIMM0") == 'B');
    CHECK(smbios::infer_channel("BANK 2", "DIMM_B1") == 'B');
    CHECK(smbios::infer_channel("BANK 0", "CPU1_DIMM_C2") == 'C');
    CHECK(smbios::infer_channel("BANK 0", "DIMM 0") == 0);
    CHECK(smbios::infer_channel("", "") == 0);
}

static void test_cpuid_decode() {
    // L1d: 48 KiB, 12-way, 64 sets, 64-byte lines.
    cpuid::Regs r{1u | (1u << 5), 63u | (11u << 22), 63u, 0};
    auto c = cpuid::decode_deterministic_cache(r);
    CHECK(c.has_value());
    CHECK(c->level == 1 && c->type == CacheType::Data);
    CHECK(c->size_bytes.value == 48u << 10);
    CHECK(c->ways.value == 12 && c->sets.value == 64 && c->line_bytes.value == 64);
    CHECK(!cpuid::decode_deterministic_cache(cpuid::Regs{}).has_value());
    CHECK(cpuid::decode_amd_l2_assoc(0x6) == 8);
    CHECK(cpuid::decode_amd_l2_assoc(0xF) == 0);
}

static void test_live_machine() {
    auto res = probe();
    CHECK(!of_kind(res.machine, Kind::Package).empty());
    CHECK(!of_kind(res.machine, Kind::Core).empty());
    CHECK(!of_kind(res.machine, Kind::Memory).empty());
}

// A file written by version 1 (before measured latencies) still loads, with them unknown; a
// saved and reloaded model keeps them.
static void test_file_versions() {
    Machine m;
    CHECK(load(m, std::string(HEAPRAY_TEST_DATA) + "/tiny_v1.hrm"));
    CHECK(m.hostname == "tiny-v1");
    CHECK(m.components.size() == 6);
    const CacheInfo* l1 = nullptr;
    MemoryInfo* ram = nullptr;
    for (auto& c : m.components) {
        if (auto* ci = std::get_if<CacheInfo>(&c.info)) l1 = ci;
        if (auto* mi = std::get_if<MemoryInfo>(&c.info)) ram = mi;
    }
    CHECK(l1 && l1->sets.value == 64 && !l1->latency_cycles.known());
    CHECK(ram && ram->total_bytes.value == (8ull << 30) && !ram->latency_ns.known());
    if (!ram) return;
    ram->latency_ns = Fact<double>::of(80.5, Source::Measured);
    ram->latency_cycles = Fact<double>::of(322, Source::Measured);
    std::string path = "/tmp/heapray_hwprobe_v2_" + std::to_string(getpid()) + ".hrm";
    CHECK(save(m, path));
    Machine back;
    CHECK(load(back, path));
    std::remove(path.c_str());
    bool found = false;
    for (auto& c : back.components)
        if (auto* mi = std::get_if<MemoryInfo>(&c.info))
            found = mi->latency_ns.value == 80.5 && mi->latency_cycles.source == Source::Measured;
    CHECK(found);
}

int main() {
    test_smbios();
    test_cpuid_decode();
    test_hybrid_sysfs();
    test_live_machine();
    test_file_versions();
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::puts("all hwprobe tests passed");
    return 0;
}
