#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <type_traits>

#include "heapray/machine.hpp"

namespace heapray {

uint32_t Machine::add(uint32_t parent, Kind kind, std::string label, Info info) {
    uint32_t id = uint32_t(components.size());
    Component c;
    c.id = id;
    c.parent = parent;
    c.kind = kind;
    c.label = std::move(label);
    c.info = std::move(info);
    components.push_back(std::move(c));
    if (parent != kNoParent) components[parent].children.push_back(id);
    return id;
}

// ---- Text dump --------------------------------------------------------------------------------

namespace {

const char* source_tag(Source s) {
    switch (s) {
        case Source::Reported: return "reported";
        case Source::Decoded: return "cpuid";
        case Source::Inferred: return "inferred";
        case Source::Measured: return "measured";
        default: return "unknown";
    }
}

template <class T>
std::string fact(const Fact<T>& f) {
    if (!f.known()) return "?";
    std::ostringstream o;
    o << f.value << " [" << source_tag(f.source) << "]";
    return o.str();
}

std::string cpu_list(const std::vector<uint32_t>& v) {
    std::ostringstream o;
    for (size_t i = 0; i < v.size();) {
        size_t j = i;
        while (j + 1 < v.size() && v[j + 1] == v[j] + 1) ++j;
        if (i) o << ',';
        o << v[i];
        if (j > i) o << '-' << v[j];
        i = j + 1;
    }
    return o.str();
}

void dump(const Machine& m, uint32_t id, int depth, std::ostringstream& o) {
    const Component& c = m.components[id];
    std::string pad(size_t(depth) * 2, ' ');
    o << pad << c.label;
    std::visit([&](const auto& i) {
        using T = std::decay_t<decltype(i)>;
        if constexpr (std::is_same_v<T, PackageInfo>) {
            o << "  (" << i.vendor << ", family " << fact(i.family) << ", model " << fact(i.model) << ")";
            if (!i.features.empty()) {
                o << "\n" << pad << "  features:";
                for (auto& f : i.features) o << ' ' << f;
            }
        } else if constexpr (std::is_same_v<T, CoreInfo>) {
            if (i.max_khz.known()) o << "  max " << i.max_khz.value / 1000 << " MHz";
            if (i.measured_ghz.known()) o << ", busy " << std::fixed << std::setprecision(2) << i.measured_ghz.value << " GHz [measured]";
        } else if constexpr (std::is_same_v<T, CacheInfo>) {
            o << "  line " << fact(i.line_bytes) << ", sets " << fact(i.sets) << ", ways " << fact(i.ways)
              << ", shared by CPUs " << cpu_list(i.shared_by_cpus);
            if (i.latency_ns.known())
                o << ", latency " << std::fixed << std::setprecision(1) << i.latency_ns.value << " ns / "
                  << std::setprecision(0) << i.latency_cycles.value << " cycles [" << source_tag(i.latency_ns.source) << "]";
        } else if constexpr (std::is_same_v<T, TlbInfo>) {
            o << "  [cpuid]";
        } else if constexpr (std::is_same_v<T, MemoryInfo>) {
            o << "  NUMA nodes " << i.numa_nodes << ", channels " << fact(i.channels);
            if (i.latency_ns.known())
                o << ", latency " << std::fixed << std::setprecision(1) << i.latency_ns.value << " ns / "
                  << std::setprecision(0) << i.latency_cycles.value << " cycles [" << source_tag(i.latency_ns.source) << "]";
        } else if constexpr (std::is_same_v<T, DimmInfo>) {
            o << "  bank \"" << i.bank << "\", channel " << fact(i.channel);
            if (!i.part_number.empty()) o << ", part " << i.part_number;
        } else if constexpr (std::is_same_v<T, StorageInfo>) {
            o << "  /dev/" << i.device << ", blocks " << i.logical_block << "/" << i.physical_block;
        }
    }, c.info);
    o << '\n';
    for (uint32_t child : c.children) dump(m, child, depth + 1, o);
}

}  // namespace

std::string to_text(const Machine& m) {
    std::ostringstream o;
    o << m.os << ", page " << m.page_bytes << " B";
    for (auto h : m.huge_page_bytes) o << ", huge page " << (h >> 10) << " KiB";
    o << "\n\n";
    if (!m.components.empty()) dump(m, 0, 0, o);
    if (!m.links.empty()) {
        o << "\nLinks\n";
        for (const auto& l : m.links) {
            o << "  " << m.components[l.from].label << "  <->  " << m.components[l.to].label << "  : " << l.name;
            if (l.bandwidth_gb_s.known())
                o << ", " << std::fixed << std::setprecision(1) << l.bandwidth_gb_s.value << " GB/s peak ["
                  << source_tag(l.bandwidth_gb_s.source) << "]";
            o << '\n';
        }
    }
    return o.str();
}

// ---- Binary file ------------------------------------------------------------------------------
//
// Layout: "HRAYMACH" magic, u32 version, then fields in declaration order, little-endian.
// Bump kVersion whenever a struct below changes.

namespace {

constexpr char kMagic[8] = {'H', 'R', 'A', 'Y', 'M', 'A', 'C', 'H'};
constexpr uint32_t kVersion = 2;          // 2: measured latencies and clock (hwbench)
constexpr uint32_t kOldestVersion = 1;

struct Writer {
    std::vector<uint8_t> buf;
    uint32_t version = kVersion;
    static constexpr bool reading = false;
    void raw(const void* p, size_t n) {
        auto b = static_cast<const uint8_t*>(p);
        buf.insert(buf.end(), b, b + n);
    }
};

struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;
    uint32_t version = kVersion;
    static constexpr bool reading = true;
    void raw(void* dst, size_t n) {
        if (!ok || size_t(end - p) < n) { ok = false; std::memset(dst, 0, n); return; }
        std::memcpy(dst, p, n);
        p += n;
    }
};

template <class A, class T>
    requires(std::is_arithmetic_v<T> || std::is_enum_v<T>)
void io(A& a, T& v) { a.raw(&v, sizeof v); }   // host is little-endian on every target we support

template <class A>
void io(A& a, std::string& s) {
    uint32_t n = uint32_t(s.size());
    io(a, n);
    if constexpr (A::reading) {
        if (!a.ok || n > size_t(a.end - a.p)) { a.ok = false; return; }
        s.assign(reinterpret_cast<const char*>(a.p), n);
        a.p += n;
    } else {
        a.raw(s.data(), n);
    }
}

template <class A, class T>
void io(A& a, std::vector<T>& v) {
    uint32_t n = uint32_t(v.size());
    io(a, n);
    if constexpr (A::reading) {
        if (!a.ok || n > size_t(a.end - a.p)) { a.ok = false; return; }   // each element is >= 1 byte
        v.resize(n);
    }
    for (auto& e : v) io(a, e);
}

template <class A, class T>
void io(A& a, Fact<T>& f) { io(a, f.value); io(a, f.source); }

template <class A> void io(A& a, PackageInfo& i) { io(a, i.package_id); io(a, i.vendor); io(a, i.brand); io(a, i.family); io(a, i.model); io(a, i.stepping); io(a, i.features); }
template <class A> void io(A& a, CoreInfo& i) {
    io(a, i.core_id); io(a, i.type); io(a, i.max_khz);
    if (a.version >= 2) io(a, i.measured_ghz);
}
template <class A> void io(A& a, ThreadInfo& i) { io(a, i.cpu); }
template <class A> void io(A& a, CacheInfo& i) { io(a, i.level); io(a, i.type); io(a, i.size_bytes); io(a, i.line_bytes); io(a, i.ways); io(a, i.sets); io(a, i.partitions); io(a, i.latency_ns); io(a, i.shared_by_cpus);
    if (a.version >= 2) io(a, i.latency_cycles);
}
template <class A> void io(A& a, TlbInfo& i) { io(a, i.level); io(a, i.type); io(a, i.page_sizes); io(a, i.entries); io(a, i.ways); }
template <class A> void io(A& a, MemoryInfo& i) {
    io(a, i.total_bytes); io(a, i.numa_nodes); io(a, i.channels);
    if (a.version >= 2) { io(a, i.latency_ns); io(a, i.latency_cycles); }
}
template <class A> void io(A& a, DimmInfo& i) { io(a, i.slot); io(a, i.bank); io(a, i.size_bytes); io(a, i.ddr); io(a, i.speed_mts); io(a, i.configured_mts); io(a, i.part_number); io(a, i.channel); }
template <class A> void io(A& a, StorageInfo& i) { io(a, i.device); io(a, i.model); io(a, i.size_bytes); io(a, i.bus); io(a, i.rotational); io(a, i.logical_block); io(a, i.physical_block); }
template <class A> void io(A&, std::monostate&) {}

template <class A, size_t I = 0>
void io_variant_as(A& a, Info& v, uint8_t index) {
    if constexpr (I < std::variant_size_v<Info>) {
        if (index == I) {
            if (v.index() != I) v.template emplace<I>();
            io(a, std::get<I>(v));
        } else {
            io_variant_as<A, I + 1>(a, v, index);
        }
    } else {
        if constexpr (A::reading) a.ok = false;   // unknown alternative
    }
}

template <class A>
void io(A& a, Info& v) {
    uint8_t index = uint8_t(v.index());
    io(a, index);
    io_variant_as(a, v, index);
}

template <class A> void io(A& a, Component& c) { io(a, c.id); io(a, c.parent); io(a, c.children); io(a, c.kind); io(a, c.label); io(a, c.info); }
template <class A> void io(A& a, Link& l) { io(a, l.from); io(a, l.to); io(a, l.name); io(a, l.bandwidth_gb_s); }
template <class A> void io(A& a, Machine& m) { io(a, m.components); io(a, m.links); io(a, m.hostname); io(a, m.os); io(a, m.page_bytes); io(a, m.huge_page_bytes); }

}  // namespace

bool save(const Machine& m, const std::string& path) {
    Writer w;
    w.raw(kMagic, sizeof kMagic);
    uint32_t version = kVersion;
    io(w, version);
    io(w, const_cast<Machine&>(m));   // Writer never modifies
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(w.buf.data()), std::streamsize(w.buf.size()));
    return bool(f);
}

bool load(Machine& m, const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    Reader r{bytes.data(), bytes.data() + bytes.size()};
    char magic[8];
    r.raw(magic, sizeof magic);
    uint32_t version = 0;
    io(r, version);
    if (!r.ok || std::memcmp(magic, kMagic, 8) != 0 || version < kOldestVersion || version > kVersion) return false;
    r.version = version;
    Machine out;
    io(r, out);
    if (!r.ok) return false;
    // Reject trees whose ids do not match their position; every consumer relies on it.
    for (size_t i = 0; i < out.components.size(); ++i) {
        const auto& c = out.components[i];
        if (c.id != i || (c.parent != kNoParent && c.parent >= out.components.size())) return false;
        for (auto ch : c.children) if (ch >= out.components.size()) return false;
    }
    for (const auto& l : out.links)
        if (l.from >= out.components.size() || l.to >= out.components.size()) return false;
    m = std::move(out);
    return true;
}

}  // namespace heapray
