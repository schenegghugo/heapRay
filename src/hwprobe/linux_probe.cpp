// Linux backend: sysfs + procfs + SMBIOS + cpuid.
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>

#include "cpuid.hpp"
#include "heapray/probe.hpp"
#include "smbios.hpp"

namespace fs = std::filesystem;

namespace heapray {

namespace {

std::string trim(std::string s) {
    size_t a = s.find_first_not_of(" \t\r\n"), z = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, z - a + 1);
}

std::optional<std::string> read_text(const fs::path& p) {
    std::ifstream f(p);
    if (!f) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    return trim(ss.str());
}

std::optional<uint64_t> read_u64(const fs::path& p) {
    auto s = read_text(p);
    if (!s || s->empty()) return std::nullopt;
    try { return std::stoull(*s); } catch (...) { return std::nullopt; }
}

std::vector<uint8_t> read_bytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// "0-3,8,10-11" -> {0,1,2,3,8,10,11}
std::vector<uint32_t> parse_cpu_list(const std::string& s) {
    std::vector<uint32_t> out;
    std::stringstream ss(s);
    std::string part;
    while (std::getline(ss, part, ',')) {
        part = trim(part);
        if (part.empty()) continue;
        try {
            size_t dash = part.find('-');
            uint32_t a = std::stoul(part.substr(0, dash));
            uint32_t b = dash == std::string::npos ? a : std::stoul(part.substr(dash + 1));
            for (uint32_t i = a; i <= b; ++i) out.push_back(i);
        } catch (...) {
        }
    }
    return out;
}

// "48K" -> 49152
std::optional<uint64_t> parse_size(const std::string& s) {
    if (s.empty()) return std::nullopt;
    try {
        size_t idx = 0;
        uint64_t v = std::stoull(s, &idx);
        char unit = idx < s.size() ? s[idx] : 0;
        if (unit == 'K') v <<= 10;
        else if (unit == 'M') v <<= 20;
        else if (unit == 'G') v <<= 30;
        return v;
    } catch (...) {
        return std::nullopt;
    }
}

std::string human_bytes(uint64_t b) {
    const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    int u = 0;
    double v = double(b);
    while (v >= 1024 && u < 4) { v /= 1024; ++u; }
    std::ostringstream o;
    if (v == double(uint64_t(v))) o << uint64_t(v);
    else o.precision(v < 10 ? 2 : 3), o << v;
    o << ' ' << units[u];
    return o.str();
}

std::map<std::string, std::string> parse_cpuinfo_first_block(const fs::path& p) {
    std::map<std::string, std::string> kv;
    std::ifstream f(p);
    std::string line;
    while (std::getline(f, line)) {
        if (trim(line).empty()) { if (!kv.empty()) break; continue; }
        size_t c = line.find(':');
        if (c == std::string::npos) continue;
        kv.emplace(trim(line.substr(0, c)), trim(line.substr(c + 1)));
    }
    return kv;
}

// Runs fn on the given logical CPU by pinning the calling thread, then restores the mask.
void run_on_cpu(uint32_t cpu, const std::function<void()>& fn) {
    cpu_set_t old;
    CPU_ZERO(&old);
    bool have_old = sched_getaffinity(0, sizeof(old), &old) == 0;
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(cpu, &one);
    bool pinned = sched_setaffinity(0, sizeof(one), &one) == 0;
    if (pinned) fn();
    if (have_old) sched_setaffinity(0, sizeof(old), &old);
}

const char* type_name(CacheType t) {
    return t == CacheType::Data ? "d" : t == CacheType::Instruction ? "i" : "";
}

std::string cache_label(const CacheInfo& c) {
    std::ostringstream o;
    o << 'L' << int(c.level) << type_name(c.type);
    if (c.size_bytes.known()) o << " " << human_bytes(c.size_bytes.value);
    if (c.ways.known()) {
        if (c.ways.value == 0) o << ", fully assoc.";
        else o << ", " << c.ways.value << "-way";
    }
    return o.str();
}

struct CpuTopo {
    uint32_t cpu;
    uint32_t package;
    std::string core_key;   // thread_siblings_list: identical for SMT siblings
    uint32_t core_id;
};

}  // namespace

ProbeResult probe(const ProbeOptions& opts) {
    ProbeResult res;
    Machine& m = res.machine;
    auto& warn = res.warnings;
    const fs::path root = opts.sysroot;
    const fs::path cpu_dir = root / "sys/devices/system/cpu";
    std::error_code ec;
    const bool live = fs::equivalent(root, "/", ec);
    const bool use_cpuid = opts.use_cpuid && cpuid::available();

    m.hostname = read_text(root / "proc/sys/kernel/hostname").value_or("unknown");
    m.os = read_text(root / "proc/sys/kernel/ostype").value_or("Linux") + " " +
           read_text(root / "proc/sys/kernel/osrelease").value_or("");
    m.page_bytes = uint32_t(live ? sysconf(_SC_PAGESIZE) : 4096);
    for (auto& e : fs::directory_iterator(root / "sys/kernel/mm/hugepages", ec)) {
        auto name = e.path().filename().string();   // hugepages-2048kB
        if (auto kb = parse_size(name.substr(name.find('-') + 1))) m.huge_page_bytes.push_back(*kb << 10);
    }
    std::sort(m.huge_page_bytes.begin(), m.huge_page_bytes.end());

    const uint32_t sys = m.add(kNoParent, Kind::System, m.hostname);

    // ---- CPU topology -------------------------------------------------------------------------
    auto online = read_text(cpu_dir / "online");
    std::vector<uint32_t> cpus = online ? parse_cpu_list(*online) : std::vector<uint32_t>{};
    if (cpus.empty()) warn.push_back("could not read the list of online CPUs");

    std::vector<CpuTopo> topo;
    for (uint32_t cpu : cpus) {
        fs::path t = cpu_dir / ("cpu" + std::to_string(cpu)) / "topology";
        CpuTopo ct{cpu, uint32_t(read_u64(t / "physical_package_id").value_or(0)),
                   read_text(t / "thread_siblings_list").value_or(std::to_string(cpu)),
                   uint32_t(read_u64(t / "core_id").value_or(cpu))};
        topo.push_back(ct);
    }

    // Hybrid parts expose the CPUs of each core type through the PMU devices.
    std::set<uint32_t> p_cpus, e_cpus;
    if (auto s = read_text(root / "sys/devices/cpu_core/cpus")) for (auto c : parse_cpu_list(*s)) p_cpus.insert(c);
    if (auto s = read_text(root / "sys/devices/cpu_atom/cpus")) for (auto c : parse_cpu_list(*s)) e_cpus.insert(c);

    auto cpuinfo = parse_cpuinfo_first_block(root / "proc/cpuinfo");
    cpuid::Identity ident;
    if (use_cpuid) ident = cpuid::identity();

    std::map<uint32_t, uint32_t> package_node;              // package id -> component
    std::map<std::string, uint32_t> core_node;              // core key -> component
    std::map<uint32_t, uint32_t> thread_core;               // cpu -> core component
    std::map<uint32_t, uint32_t> cpu_package;               // cpu -> package component
    std::map<uint32_t, std::vector<uint32_t>> core_threads; // core component -> cpus

    for (const auto& ct : topo) {
        auto pit = package_node.find(ct.package);
        if (pit == package_node.end()) {
            PackageInfo pi;
            pi.package_id = ct.package;
            pi.vendor = cpuinfo.count("vendor_id") ? cpuinfo["vendor_id"] : "";
            pi.brand = cpuinfo.count("model name") ? cpuinfo["model name"] : "";
            auto num = [&](const char* k) {
                Fact<uint32_t> f;
                if (cpuinfo.count(k)) try { f = Fact<uint32_t>::of(std::stoul(cpuinfo[k]), Source::Reported); } catch (...) {}
                return f;
            };
            pi.family = num("cpu family");
            pi.model = num("model");
            pi.stepping = num("stepping");
            if (use_cpuid) {
                if (!ident.vendor.empty()) pi.vendor = ident.vendor;
                if (!ident.brand.empty()) pi.brand = ident.brand;
                pi.family = Fact<uint32_t>::of(ident.family, Source::Decoded);
                pi.model = Fact<uint32_t>::of(ident.model, Source::Decoded);
                pi.stepping = Fact<uint32_t>::of(ident.stepping, Source::Decoded);
                pi.features = ident.features;
            }
            std::string label = pi.brand.empty() ? "CPU " + std::to_string(ct.package) : pi.brand;
            uint32_t id = m.add(sys, Kind::Package, label, pi);
            pit = package_node.emplace(ct.package, id).first;
        }
        cpu_package[ct.cpu] = pit->second;

        std::string key = std::to_string(ct.package) + "/" + ct.core_key;
        auto cit = core_node.find(key);
        if (cit == core_node.end()) {
            CoreInfo ci;
            ci.core_id = ct.core_id;
            if (p_cpus.count(ct.cpu)) ci.type = Fact<CoreType>::of(CoreType::Performance, Source::Reported);
            else if (e_cpus.count(ct.cpu)) ci.type = Fact<CoreType>::of(CoreType::Efficiency, Source::Reported);
            if (auto khz = read_u64(cpu_dir / ("cpu" + std::to_string(ct.cpu)) / "cpufreq/cpuinfo_max_freq"))
                ci.max_khz = Fact<uint32_t>::of(uint32_t(*khz), Source::Reported);
            uint32_t id = m.add(pit->second, Kind::Core, "Core", ci);
            cit = core_node.emplace(key, id).first;
        }
        thread_core[ct.cpu] = cit->second;
        core_threads[cit->second].push_back(ct.cpu);
        m.add(cit->second, Kind::Thread, "CPU " + std::to_string(ct.cpu), ThreadInfo{ct.cpu});
    }

    // Number cores within each package and finish their labels.
    for (auto& [pkg_id, pkg] : package_node) {
        uint32_t n = 0;
        for (uint32_t child : m.components[pkg].children) {
            Component& c = m.components[child];
            if (c.kind != Kind::Core) continue;
            auto& ci = std::get<CoreInfo>(c.info);
            if (live && use_cpuid && !ci.type.known()) {
                run_on_cpu(core_threads[child].front(), [&] {
                    if (auto t = cpuid::core_type()) ci.type = Fact<CoreType>::of(*t, Source::Decoded);
                });
            }
            c.label = "Core " + std::to_string(n++);
            if (ci.type.known() && ci.type.value == CoreType::Performance) c.label += " (P)";
            if (ci.type.known() && ci.type.value == CoreType::Efficiency) c.label += " (E)";
        }
    }

    // ---- Caches ---------------------------------------------------------------------------------
    // Attach each cache to the smallest component whose threads cover all CPUs sharing it.
    auto attach_point = [&](const std::vector<uint32_t>& shared) -> uint32_t {
        if (shared.empty()) return sys;
        uint32_t core = thread_core.count(shared.front()) ? thread_core[shared.front()] : kNoParent;
        bool one_core = core != kNoParent &&
                        std::all_of(shared.begin(), shared.end(), [&](uint32_t c) { return thread_core.count(c) && thread_core[c] == core; });
        if (one_core) return core;
        uint32_t pkg = cpu_package.count(shared.front()) ? cpu_package[shared.front()] : sys;
        return pkg;
    };

    std::set<std::string> seen;
    std::vector<std::pair<uint32_t, CacheInfo>> found;   // attach point, cache
    for (uint32_t cpu : cpus) {
        fs::path cdir = cpu_dir / ("cpu" + std::to_string(cpu)) / "cache";
        for (auto& e : fs::directory_iterator(cdir, ec)) {
            std::string name = e.path().filename().string();
            if (name.rfind("index", 0) != 0) continue;
            fs::path d = e.path();
            auto level = read_u64(d / "level");
            auto type = read_text(d / "type");
            auto shared_s = read_text(d / "shared_cpu_list");
            if (!level || !type) continue;
            std::string key = std::to_string(*level) + *type + shared_s.value_or(std::to_string(cpu));
            if (!seen.insert(key).second) continue;

            CacheInfo c;
            c.level = uint8_t(*level);
            c.type = *type == "Data" ? CacheType::Data : *type == "Instruction" ? CacheType::Instruction : CacheType::Unified;
            if (auto s = read_text(d / "size"); s && parse_size(*s)) c.size_bytes = Fact<uint64_t>::of(*parse_size(*s), Source::Reported);
            if (auto v = read_u64(d / "coherency_line_size")) c.line_bytes = Fact<uint32_t>::of(uint32_t(*v), Source::Reported);
            if (auto v = read_u64(d / "ways_of_associativity")) c.ways = Fact<uint32_t>::of(uint32_t(*v), Source::Reported);
            if (auto v = read_u64(d / "number_of_sets")) c.sets = Fact<uint32_t>::of(uint32_t(*v), Source::Reported);
            if (auto v = read_u64(d / "physical_line_partition")) c.partitions = Fact<uint32_t>::of(uint32_t(*v), Source::Reported);
            c.shared_by_cpus = shared_s ? parse_cpu_list(*shared_s) : std::vector<uint32_t>{cpu};

            // Cross-check against cpuid on a CPU that actually has this cache.
            if (live && use_cpuid) {
                run_on_cpu(c.shared_by_cpus.front(), [&] {
                    for (const auto& d2 : cpuid::caches()) {
                        if (d2.level != c.level || d2.type != c.type) continue;
                        if (!c.ways.known()) c.ways = d2.ways;
                        if (!c.sets.known()) c.sets = d2.sets;
                        if (!c.line_bytes.known()) c.line_bytes = d2.line_bytes;
                        if (!c.partitions.known()) c.partitions = d2.partitions;
                        if (!c.size_bytes.known()) c.size_bytes = d2.size_bytes;
                        else if (c.size_bytes.value != d2.size_bytes.value)
                            warn.push_back(cache_label(c) + ": sysfs says " + human_bytes(c.size_bytes.value) +
                                           ", cpuid says " + human_bytes(d2.size_bytes.value) + " (keeping sysfs)");
                    }
                });
            }
            found.emplace_back(attach_point(c.shared_by_cpus), std::move(c));
        }
    }

    if (found.empty() && live && use_cpuid) {
        warn.push_back("no cache info in sysfs; using cpuid and assuming L1/L2 per core, L3+ per package");
        for (auto& [core, threads] : core_threads) {
            run_on_cpu(threads.front(), [&] {
                for (auto c : cpuid::caches()) {
                    if (c.level >= 3) continue;
                    c.shared_by_cpus = threads;
                    found.emplace_back(core, std::move(c));
                }
            });
        }
        for (auto& [pkg_id, pkg] : package_node) {
            std::vector<uint32_t> pcpus;
            for (auto& [cpu, p] : cpu_package) if (p == pkg) pcpus.push_back(cpu);
            if (pcpus.empty()) continue;
            run_on_cpu(pcpus.front(), [&] {
                for (auto c : cpuid::caches()) {
                    if (c.level < 3) continue;
                    c.shared_by_cpus = pcpus;
                    found.emplace_back(pkg, std::move(c));
                }
            });
        }
    }
    if (found.empty()) warn.push_back("no cache information available");

    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
        return std::tie(a.second.level, a.second.type) < std::tie(b.second.level, b.second.type);
    });
    for (auto& [where, c] : found) {
        std::string label = cache_label(c);
        if (m.components[where].kind == Kind::Package) {
            size_t total = 0;
            for (auto& [cpu, p] : cpu_package) total += p == where;
            if (c.shared_by_cpus.size() < total) label += " (" + std::to_string(c.shared_by_cpus.size()) + " CPUs)";
        }
        m.add(where, Kind::Cache, label, std::move(c));
    }

    // ---- TLBs (cpuid only) ----------------------------------------------------------------------
    if (live && use_cpuid) {
        size_t before = m.components.size();
        for (auto& [core, threads] : core_threads) {
            run_on_cpu(threads.front(), [&] {
                for (auto& t : cpuid::tlbs()) {
                    std::ostringstream o;
                    o << 'L' << int(t.level) << ' ' << (t.type == CacheType::Instruction ? "iTLB" : t.type == CacheType::Data ? "dTLB" : "TLB")
                      << ' ' << t.page_sizes << ", " << t.entries.value << " entries";
                    m.add(core, Kind::Tlb, o.str(), t);
                }
            });
        }
        if (m.components.size() == before) warn.push_back("cpuid reports no TLB details (common under hypervisors)");
    }

    // ---- Memory ---------------------------------------------------------------------------------
    MemoryInfo mi;
    {
        std::ifstream f(root / "proc/meminfo");
        std::string k;
        uint64_t v;
        std::string unit;
        while (f >> k >> v) {
            std::getline(f, unit);
            if (k == "MemTotal:") { mi.total_bytes = Fact<uint64_t>::of(v << 10, Source::Reported); break; }
        }
    }
    for (auto& e : fs::directory_iterator(root / "sys/devices/system/node", ec)) {
        std::string n = e.path().filename().string();
        if (n.rfind("node", 0) == 0 && n.size() > 4 && std::isdigit(static_cast<unsigned char>(n[4]))) ++mi.numa_nodes;
    }

    std::vector<DimmInfo> dimms;
    fs::path dmi = root / "sys/firmware/dmi/tables/DMI";
    if (fs::exists(dmi, ec)) {
        auto bytes = read_bytes(dmi);
        if (bytes.empty()) warn.push_back("SMBIOS table not readable (run as root to see DIMMs and channels)");
        else dimms = smbios::memory_devices(bytes);
    } else {
        warn.push_back("no SMBIOS table (virtual machine?): DIMMs and channels unknown");
    }

    std::set<char> channels;
    bool all_have_channel = !dimms.empty();
    for (auto& d : dimms) {
        if (d.channel.known()) channels.insert(d.channel.value);
        else all_have_channel = false;
    }
    if (all_have_channel) mi.channels = Fact<uint32_t>::of(uint32_t(channels.size()), Source::Inferred);

    std::string mem_label = "RAM";
    if (mi.total_bytes.known()) mem_label += " " + human_bytes(mi.total_bytes.value);
    uint32_t mem = m.add(sys, Kind::Memory, mem_label, mi);
    uint32_t min_mts = 0;
    std::string ddr;
    for (auto& d : dimms) {
        std::string label = (d.slot.empty() ? std::string("DIMM") : d.slot) + " " + human_bytes(d.size_bytes);
        if (!d.ddr.empty()) label += " " + d.ddr;
        uint32_t mts = d.configured_mts ? d.configured_mts : d.speed_mts;
        if (mts) label += "-" + std::to_string(mts);
        if (mts && (!min_mts || mts < min_mts)) min_mts = mts;
        if (ddr.empty()) ddr = d.ddr;
        m.add(mem, Kind::Dimm, label, d);
    }

    for (auto& [pkg_id, pkg] : package_node) {
        uint32_t mc = m.add(pkg, Kind::MemoryController, "Memory controller");
        Link l{mc, mem, ddr.empty() ? "memory bus" : ddr + " bus", {}};
        if (mi.channels.known() && min_mts) {
            l.name += " (" + std::to_string(mi.channels.value) + " channel" + (mi.channels.value > 1 ? "s" : "") + ")";
            // Peak = channels x transfers/s x 8 bytes per transfer.
            l.bandwidth_gb_s = Fact<double>::of(mi.channels.value * double(min_mts) * 8 / 1000.0, Source::Inferred);
        }
        m.links.push_back(l);
    }

    // ---- Storage --------------------------------------------------------------------------------
    uint32_t first_pkg = package_node.empty() ? sys : package_node.begin()->second;
    std::vector<fs::path> blocks;
    for (auto& e : fs::directory_iterator(root / "sys/block", ec)) blocks.push_back(e.path());
    std::sort(blocks.begin(), blocks.end());
    for (const auto& b : blocks) {
        std::string name = b.filename().string();
        bool virtual_dev = false;
        for (const char* skip : {"loop", "ram", "zram", "sr", "fd", "dm-", "md", "nbd"})
            virtual_dev = virtual_dev || name.rfind(skip, 0) == 0;
        if (virtual_dev) continue;
        {
            StorageInfo s;
            s.device = name;
            s.size_bytes = read_u64(b / "size").value_or(0) * 512;
            if (s.size_bytes == 0) continue;
            s.rotational = read_u64(b / "queue/rotational").value_or(0) != 0;
            s.logical_block = uint32_t(read_u64(b / "queue/logical_block_size").value_or(0));
            s.physical_block = uint32_t(read_u64(b / "queue/physical_block_size").value_or(0));
            s.model = read_text(b / "device/model").value_or("");
            std::string real = fs::canonical(b, ec).string();
            if (name.rfind("nvme", 0) == 0) s.bus = StorageBus::NVMe;
            else if (name.rfind("vd", 0) == 0) s.bus = StorageBus::Virtio;
            else if (name.rfind("mmcblk", 0) == 0) s.bus = StorageBus::MMC;
            else if (name.rfind("sd", 0) == 0) s.bus = real.find("/usb") != std::string::npos ? StorageBus::USB : StorageBus::SATA;

            const char* bus_name[] = {"bus", "PCIe (NVMe)", "SATA/SAS", "USB", "virtio", "MMC"};
            Link l{first_pkg, 0, bus_name[int(s.bus)], {}};
            if (s.bus == StorageBus::NVMe) {
                // device -> nvme controller, device/device -> its PCI function
                auto speed = read_text(b / "device/device/current_link_speed");   // "16.0 GT/s PCIe"
                auto width = read_u64(b / "device/device/current_link_width");
                if (speed && width) {
                    try {
                        double gts = std::stod(*speed);
                        double enc = gts >= 8.0 ? 128.0 / 130.0 : 0.8;
                        l.bandwidth_gb_s = Fact<double>::of(gts * double(*width) * enc / 8.0, Source::Reported);
                        std::ostringstream o;
                        o << "PCIe " << gts << " GT/s x" << *width;
                        l.name = o.str();
                    } catch (...) {
                    }
                }
            }
            std::string label = (s.model.empty() ? name : s.model) + " " + human_bytes(s.size_bytes);
            label += s.rotational ? " (HDD)" : "";
            l.to = m.add(sys, Kind::Storage, label, std::move(s));
            m.links.push_back(l);
        }
    }
    return res;
}

}  // namespace heapray
