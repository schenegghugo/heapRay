// heapRay: where each component of the machine goes on the 2D map (the viewer, M6). No GUI here.
//
// Units are abstract (one unit is about one pixel at zoom 1). The layout follows the tree:
//
//   ┌ package ─────────────────────────────┐
//   │ ┌ core 0 ─────────┐ ║ ┌ core 1 ─────┐ │   The core that runs is drawn large, with its caches.
//   │ │ L1 data L1 code │ ║ ├ core 2 ─────┤ │   The others are tiles, named, with nothing inside.
//   │ │ L2              │ ║ ├ core 3 ─────┤ │
//   │ │ TLBs            │ ║ │ ...         │ │   ║ is the gutter: what comes from the L3 or RAM
//   │ └─────────────────┘ ║ └─────────────┘ │   travels there, and crosses no label.
//   │ ┌ L3 ───────────────║───────────────┐ │
//   │ └───────────────────║───────────────┘ │
//   └─────────────────────║─────────────────┘
//                         ║ memory bus
//   ┌ RAM ────────────────╨──┐   ┌ storage ─┐
//   │ regions, or pages      │   └──────────┘
//   │ sticks, by channel     │
//   └────────────────────────┘
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "heapray/machine.hpp"

namespace heapray {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    float cx() const { return x + w / 2; }
    float cy() const { return y + h / 2; }
};

struct MapBox {
    uint32_t component = kNoParent;   // in the machine; kNoParent for drawn-only boxes
    Kind kind = Kind::System;
    Rect rect;
    std::string label;      // short and plain: "core 3", "L1 data", "L3", "RAM"
    std::string detail;     // "32 KiB · the closest cache"
    std::string more;       // for who points at it: the textbook name, how it is organised
    bool idle = false;      // of a core: a tile, its caches are not drawn
    int core = -1;          // core index (in machine order) for a core and its private caches
    uint8_t cache_level = 0;        // of a cache or TLB
    CacheType cache_type = CacheType::Unified;
    char channel = 0;               // of a memory stick: 'A', 'B', ..., 0 if not known
    float detail_zoom = 0;          // from this zoom on, there is room to show what is inside
};

struct MapLayout {
    std::vector<MapBox> boxes;   // containers before their contents
    Rect bounds;
    int box_of(uint32_t component) const;    // index into boxes, -1 if not drawn
    // The data cache of `core` at `level` (1, 2, 3), or the RAM box for level 4; -1 if none.
    int cache_box(int core, int level, bool instruction = false) const;
    int ram_box() const;
    int core_box(int core) const;
    float gutter_x = 0;      // where the data travels, beside the large core
    Rect nowhere;            // room outside RAM: where an access to no memory is drawn
    // The TLB of `core` that an instruction fetch (or a load or store) looks in; -1 if none.
    int tlb_box(int core, int level, bool instruction) const;
    std::vector<int> dimm_boxes() const;      // sticks that the machine model knows
    // A stick for this physical address, going round the channels. FOR ILLUSTRATION: vendors do
    // not publish how addresses are spread, and the address itself is simulated. -1 if none.
    int illustrated_dimm(uint64_t paddr) const;
};

// `core` is drawn large; so is `other`, when another core's cache takes part (-1: none).
MapLayout layout_machine(const Machine& m, int core = 0, int other = -1);

std::string size_text(uint64_t bytes);   // "32 KiB", "96 MiB", "46.9 GiB"

}  // namespace heapray
