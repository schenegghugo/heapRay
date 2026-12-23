// heapRay map layout. See heapray/map_layout.hpp.
#include "heapray/map_layout.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace heapray {

std::string size_text(uint64_t b) {
    char s[32];
    if (b >= (1ull << 30)) std::snprintf(s, sizeof s, "%.1f GiB", double(b) / double(1ull << 30));
    else if (b >= (1ull << 20)) std::snprintf(s, sizeof s, "%llu MiB", (unsigned long long)(b >> 20));
    else if (b >= 1024) std::snprintf(s, sizeof s, "%llu KiB", (unsigned long long)(b >> 10));
    else std::snprintf(s, sizeof s, "%llu B", (unsigned long long)b);
    return s;
}

int MapLayout::box_of(uint32_t component) const {
    for (size_t i = 0; i < boxes.size(); ++i)
        if (boxes[i].component == component) return int(i);
    return -1;
}

int MapLayout::cache_box(int core, int level, bool instruction) const {
    if (level == 4) return ram_box();
    for (size_t i = 0; i < boxes.size(); ++i) {
        const MapBox& b = boxes[i];
        if (b.kind != Kind::Cache || b.cache_level != level) continue;
        if (level <= 2 && b.core != core) continue;
        if (level == 1 && (b.cache_type == CacheType::Instruction) != instruction) continue;
        return int(i);
    }
    return -1;
}

int MapLayout::core_box(int core) const {
    for (size_t i = 0; i < boxes.size(); ++i)
        if (boxes[i].kind == Kind::Core && boxes[i].core == core) return int(i);
    return -1;
}

int MapLayout::ram_box() const {
    for (size_t i = 0; i < boxes.size(); ++i)
        if (boxes[i].kind == Kind::Memory) return int(i);
    return -1;
}

int MapLayout::tlb_box(int core, int level, bool instruction) const {
    for (size_t i = 0; i < boxes.size(); ++i) {
        const MapBox& b = boxes[i];
        if (b.kind == Kind::Tlb && b.core == core && b.cache_level == level &&
            b.cache_type != (instruction ? CacheType::Data : CacheType::Instruction))
            return int(i);
    }
    return -1;
}

std::vector<int> MapLayout::dimm_boxes() const {
    std::vector<int> v;
    for (size_t i = 0; i < boxes.size(); ++i)
        if (boxes[i].kind == Kind::Dimm && boxes[i].component != kNoParent) v.push_back(int(i));
    return v;
}

int MapLayout::illustrated_dimm(uint64_t paddr) const {
    std::vector<std::vector<int>> channels;   // the boxes are in channel order
    char last = 0;
    for (int i : dimm_boxes()) {
        if (channels.empty() || boxes[size_t(i)].channel != last) channels.emplace_back();
        last = boxes[size_t(i)].channel;
        channels.back().push_back(i);
    }
    if (channels.empty()) return -1;
    const auto& sticks = channels[size_t(paddr / 256 % channels.size())];   // 256 bytes each in turn
    return sticks[size_t((paddr >> 12) % sticks.size())];
}

namespace {

std::string cache_label(const CacheInfo& c) {
    return "L" + std::to_string(c.level) + (c.type == CacheType::Data ? " data" : c.type == CacheType::Instruction ? " code" : "");
}

std::string cache_detail(const CacheInfo& c) {
    return size_text(c.size_bytes.value) + (c.level == 1 ? (c.type == CacheType::Instruction ? " · instructions" : " · the closest cache")
                                            : c.level == 2 ? " · this core only"
                                                           : " · shared by all cores");
}

// "called L1d in textbooks; 64 rows (sets) of 8 places (ways)"
std::string places(uint32_t sets, uint32_t ways) {
    if (sets <= 1 || ways == 0) return "anything can go in any of its places (fully associative)";
    return std::to_string(sets) + " rows of " + std::to_string(ways) + " places (" + std::to_string(sets) + " sets, " + std::to_string(ways) + " ways)";
}
std::string cache_more(const CacheInfo& c) {
    std::string s;
    if (c.level == 1) s = c.type == CacheType::Instruction ? "Textbooks call it L1i.\n" : c.type == CacheType::Data ? "Textbooks call it L1d.\n" : "";
    if (c.ways.known() && c.sets.known()) s += places(c.sets.value, c.ways.value);
    return s;
}

}  // namespace

MapLayout layout_machine(const Machine& m, int focus, int other) {
    MapLayout out;
    // At zoom 1 the labels are 15 high and their details 13: these boxes have room for both, and
    // still for 13 when the whole machine is drawn at 0.7.
    constexpr float kPad = 14, kGap = 12, kTitle = 36, kCoreW = 410, kL1H = 92, kL2H = 96, kTlbH = 34, kGutter = 26;
    constexpr float kTileW = 168, kNarrowW = 92, kL3H = 70;

    std::vector<const Component*> packages, cores, memories, storages;
    for (const auto& c : m.components) {
        if (c.kind == Kind::Package) packages.push_back(&c);
        else if (c.kind == Kind::Core) cores.push_back(&c);
        else if (c.kind == Kind::Memory) memories.push_back(&c);
        else if (c.kind == Kind::Storage) storages.push_back(&c);
    }
    if (focus < 0 || focus >= int(cores.size())) focus = 0;
    if (other == focus || other >= int(cores.size())) other = -1;
    auto cpus_of = [&](const Component& core) {
        std::vector<uint32_t> v;
        for (uint32_t ch : core.children)
            if (auto* t = std::get_if<ThreadInfo>(&m.components[ch].info)) v.push_back(t->cpu);
        return v;
    };
    auto tlbs_of = [&](const Component& core) {   // for 4 KiB pages
        std::vector<const Component*> v;
        for (const auto& c : m.components)
            if (auto* ti = std::get_if<TlbInfo>(&c.info); ti && c.parent == core.id && ti->page_sizes.find("4K") != std::string::npos) v.push_back(&c);
        return v;
    };
    size_t tlb_rows = 0;
    for (const Component* c : cores) tlb_rows = std::max(tlb_rows, (tlbs_of(*c).size() + 1) / 2);
    const float core_h = kTitle + kL1H + kGap + kL2H + kGap + float(tlb_rows) * (kTlbH + 6) + (tlb_rows ? 6 : 0);

    // One core, large, with its caches and TLBs.
    auto place_core = [&](const Component& core, int index, float cx, float cy) {
        MapBox cb;
        cb.component = core.id;
        cb.kind = Kind::Core;
        cb.rect = {cx, cy, kCoreW, core_h};
        cb.label = "core " + std::to_string(index);
        auto cpus = cpus_of(core);
        for (size_t i = 0; i < cpus.size(); ++i) cb.more += (i ? ", " : "Linux calls it CPU ") + std::to_string(cpus[i]);
        cb.core = index;
        out.boxes.push_back(cb);
        const float iw = (kCoreW - 3 * kGap) / 2;
        for (const auto& c : m.components) {
            auto* ci = std::get_if<CacheInfo>(&c.info);
            if (!ci || ci->level >= 3) continue;
            bool shared_with_me = std::any_of(cpus.begin(), cpus.end(), [&](uint32_t cpu) {
                return std::find(ci->shared_by_cpus.begin(), ci->shared_by_cpus.end(), cpu) != ci->shared_by_cpus.end();
            });
            if (c.parent != core.id && !shared_with_me) continue;
            MapBox b;
            b.component = c.id;
            b.kind = Kind::Cache;
            b.core = index;
            b.cache_level = ci->level;
            b.cache_type = ci->type;
            b.label = cache_label(*ci);
            b.detail = cache_detail(*ci);
            b.more = cache_more(*ci);
            b.detail_zoom = 1.6f;
            if (ci->level == 1) b.rect = {cx + kGap + (ci->type == CacheType::Instruction ? iw + kGap : 0), cy + kTitle, iw, kL1H};
            else b.rect = {cx + kGap, cy + kTitle + kL1H + kGap, kCoreW - 2 * kGap, kL2H};
            out.boxes.push_back(b);
        }
        auto tlbs = tlbs_of(core);
        for (size_t i = 0; i < tlbs.size(); ++i) {
            const auto& ti = std::get<TlbInfo>(tlbs[i]->info);
            MapBox b;
            b.component = tlbs[i]->id;
            b.kind = Kind::Tlb;
            b.core = index;
            b.cache_level = ti.level;
            b.cache_type = ti.type;
            const char* what = ti.type == CacheType::Data ? "data" : ti.type == CacheType::Instruction ? "code" : "";
            b.label = ti.level == 1 ? std::string("TLB for ") + (*what ? what : "pages") : std::string("2nd TLB") + (*what ? ", " : "") + what;
            b.detail = "remembers " + std::to_string(ti.entries.value) + " pages";
            b.more = "An address cache: it remembers where recent pages are in RAM.\nTextbooks call it the L" + std::to_string(ti.level) +
                     (ti.type == CacheType::Data ? " dTLB." : ti.type == CacheType::Instruction ? " iTLB." : " TLB.");
            b.detail_zoom = 2.2f;
            const bool alone = i + 1 == tlbs.size() && i % 2 == 0;   // the last of an odd number: the whole row
            b.rect = {cx + kGap + float(i % 2) * (iw + kGap), cy + kTitle + kL1H + kGap + kL2H + kGap + float(i / 2) * (kTlbH + 6),
                      alone ? kCoreW - 2 * kGap : iw, kTlbH};
            out.boxes.push_back(b);
        }
    };

    float x = 0, package_bottom = 0, focus_package_right = 0;
    for (const Component* pkg : packages.empty() ? std::vector<const Component*>{nullptr} : packages) {
        auto inside = [&](const Component& c) {
            for (uint32_t p = c.parent; pkg && p != kNoParent; p = m.components[p].parent)
                if (p == pkg->id) return true;
            return pkg == nullptr;
        };
        std::vector<int> large, tiles;
        for (int i = 0; i < int(cores.size()); ++i)
            if (inside(*cores[size_t(i)])) (i == focus || i == other ? large : tiles).push_back(i);
        if (large.size() == 2 && large[0] != focus) std::swap(large[0], large[1]);

        const size_t at = out.boxes.size();
        out.boxes.emplace_back();   // the package: its size is known at the end
        const float top = kTitle;
        float cx = x + kPad;
        for (int i : large) {
            place_core(*cores[size_t(i)], i, cx, top);
            cx += kCoreW;
            if (i == focus) out.gutter_x = cx + kGutter / 2;
            cx += kGutter;
        }
        // The others: one column of tiles, or more when there are many.
        size_t per_column = std::max<size_t>(tiles.size(), 1), columns = tiles.empty() ? 0 : 1;
        while (columns && core_h / float(per_column) < 28) {
            ++columns;
            per_column = (tiles.size() + columns - 1) / columns;
        }
        const float tile_w = columns > 1 ? kNarrowW : kTileW, tile_h = std::min(core_h / float(per_column), 44.0f);
        for (size_t k = 0; k < tiles.size(); ++k) {
            MapBox b;
            b.component = cores[size_t(tiles[k])]->id;
            b.kind = Kind::Core;
            b.core = tiles[k];
            b.idle = true;
            b.label = "core " + std::to_string(tiles[k]);
            b.detail = columns > 1 ? "" : "idle";
            b.more = "It has caches of its own, like the core that is running.";
            b.rect = {cx + float(k / per_column) * (tile_w + 6), top + float(k % per_column) * tile_h, tile_w, tile_h - 6};
            out.boxes.push_back(b);
        }
        if (columns) cx += float(columns) * (tile_w + 6) - 6;
        else if (!large.empty()) cx -= kGutter - 20;
        const float pw = std::max(cx - x + kPad, 220.0f);
        // Shared caches (L3) across the bottom.
        float sy = top + core_h + kGap;
        for (const auto& c : m.components) {
            auto* ci = std::get_if<CacheInfo>(&c.info);
            if (!ci || ci->level < 3 || !inside(c)) continue;
            MapBox b;
            b.component = c.id;
            b.kind = Kind::Cache;
            b.cache_level = ci->level;
            b.cache_type = ci->type;
            b.label = cache_label(*ci);
            b.detail = cache_detail(*ci);
            b.more = cache_more(*ci);
            b.detail_zoom = 1.6f;
            b.rect = {x + kPad, sy, pw - 2 * kPad, kL3H};
            out.boxes.push_back(b);
            sy += kL3H + kGap;
        }
        MapBox& pb = out.boxes[at];
        pb.component = pkg ? pkg->id : kNoParent;
        pb.kind = Kind::Package;
        pb.rect = {x, 0, pw, sy - kGap + kPad};
        pb.label = "CPU";
        if (pkg) {
            const auto& pi = std::get<PackageInfo>(pkg->info);
            pb.label = pi.brand.empty() ? pkg->label : pi.brand;
            pb.detail = std::to_string(large.size() + tiles.size()) + " cores";
        }
        package_bottom = std::max(package_bottom, pb.rect.bottom());
        if (!large.empty() && large[0] == focus) focus_package_right = pb.rect.right();
        x += pw + 40;
    }

    // RAM under the package (the memory bus goes straight down), storage beside it.
    const float rx = out.gutter_x - kGutter / 2 - kCoreW, ram_w = kCoreW + kGutter + 50, ry = package_bottom + 48;
    // Its sticks, one column per channel, under the program's memory.
    std::vector<std::pair<char, const Component*>> dimms;
    for (const auto& c : m.components)
        if (auto* d = std::get_if<DimmInfo>(&c.info); d && d->size_bytes)
            dimms.emplace_back(d->channel.known() ? d->channel.value : 0, &c);
    std::stable_sort(dimms.begin(), dimms.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    size_t columns = 0, rows = 0;
    for (size_t i = 0, run = 0; i < dimms.size(); ++i) {
        bool same = i && dimms[i].first == dimms[i - 1].first;
        if (!same) ++columns;
        run = same ? run + 1 : 1;
        rows = std::max(rows, run);
    }
    constexpr float kRamTop = 176, kStickH = 36;
    float ram_h = kRamTop + (dimms.empty() ? kStickH : float(rows) * (kStickH + 6) - 6) + kPad;
    MapBox ram;
    ram.kind = Kind::Memory;
    ram.rect = {rx, ry, ram_w, ram_h};
    ram.label = "RAM";
    ram.more = "Every program's memory. Yours is the part shown here.";
    ram.detail_zoom = 1.3f;
    if (!memories.empty()) {   // one box: NUMA nodes are not drawn apart
        const auto& mi = std::get<MemoryInfo>(memories.front()->info);
        ram.component = memories.front()->id;
        ram.detail = size_text(mi.total_bytes.value);
        if (mi.channels.known()) ram.detail += ", " + std::to_string(mi.channels.value) + " channels";
    }
    out.boxes.push_back(ram);
    if (dimms.empty()) {
        MapBox b;
        b.kind = Kind::Dimm;
        b.rect = {rx + kPad, ry + kRamTop, ram_w - 2 * kPad, kStickH};
        b.label = "memory sticks: not known";
        b.more = "sudo heapray-probe -o me.hrm reads them; then start with --machine me.hrm";
        out.boxes.push_back(b);
    }
    float stick_w = (ram_w - 2 * kPad - 8 * float(columns ? columns - 1 : 0)) / float(std::max<size_t>(columns, 1));
    for (size_t i = 0, col = 0, row = 0; i < dimms.size(); ++i) {
        if (i) {
            bool same = dimms[i].first == dimms[i - 1].first;
            row = same ? row + 1 : 0;
            col += !same;
        }
        const auto& d = std::get<DimmInfo>(dimms[i].second->info);
        MapBox b;
        b.component = dimms[i].second->id;
        b.kind = Kind::Dimm;
        b.channel = dimms[i].first;
        b.rect = {rx + kPad + float(col) * (stick_w + 8), ry + kRamTop + float(row) * (kStickH + 6), stick_w, kStickH};
        b.label = d.slot.empty() ? "stick " + std::to_string(i + 1) : d.slot;
        b.detail = (b.channel ? std::string("channel ") + b.channel + ", " : std::string()) + size_text(d.size_bytes) + (d.ddr.empty() ? "" : " " + d.ddr);
        if (uint32_t speed = d.configured_mts ? d.configured_mts : d.speed_mts) b.detail += ", " + std::to_string(speed) + " MT/s";
        out.boxes.push_back(b);
    }
    // Beside it: room for an access that leads to no memory, then the storage, which takes no part
    // once the program is loaded.
    const float sx = rx + ram_w + 18, sw = std::max(150.0f, focus_package_right - sx);
    out.nowhere = {sx, ry, sw, 96};
    const float sy = ry + 110;
    if (!storages.empty()) {   // one box for all: none of them matters here
        MapBox b;
        b.component = storages.front()->id;
        b.kind = Kind::Storage;
        b.rect = {sx, sy, sw, 46};
        b.label = storages.size() > 1 ? "SSDs and disks" : std::get<StorageInfo>(storages.front()->info).bus == StorageBus::NVMe ? "SSD" : "storage";
        b.detail = "not used now";
        for (const Component* st : storages) {
            const auto& si = std::get<StorageInfo>(st->info);
            b.more += (si.model.empty() ? si.device : si.model) + ", " + size_text(si.size_bytes) +
                      (si.bus == StorageBus::NVMe ? ", NVMe" : si.bus == StorageBus::SATA ? ", SATA" : "") + "\n";
        }
        b.more += "Your program's file was read from storage before it started. heapRay does not follow that.";
        out.boxes.push_back(b);
    }

    out.bounds = {0, 0, std::max(out.nowhere.right(), 0.0f), 0};
    for (const auto& b : out.boxes) {
        out.bounds.w = std::max(out.bounds.w, b.rect.right());
        out.bounds.h = std::max(out.bounds.h, b.rect.bottom());
    }
    return out;
}

}  // namespace heapray
