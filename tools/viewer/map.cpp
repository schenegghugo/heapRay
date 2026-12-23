// heapray-view: the map of the machine. Boxes from heapray/map_layout.hpp: the core that runs is
// drawn large, the others are tiles; looking inside a box shows what it holds at this step.
#include <algorithm>
#include <cmath>
#include <functional>
#include <cstdio>
#include <string>
#include <vector>

#include "style.hpp"
#include "ui.hpp"
#include "widgets.hpp"

namespace viewer {

using namespace heapray;

// ---- where the map looks -----------------------------------------------------------------------

void Ui::relayout() {
    if (r_.size() == 0) return;
    int core = std::max(0, r_.sim().core_of(r_.trace().refs[cur_].tid)), other = other_core();
    if (core == layout_core_ && other == layout_other_) return;
    if (place_.core == layout_core_) place_.core = core;   // looking inside "the core that runs"
    whole_ = false;
    layout_core_ = core;
    layout_other_ = other;
    layout_ = layout_machine(r_.machine(), core, other);
    if (fit_) canvas_ = ImVec2(0, 0);   // fit again
}

int Ui::box_at(const Place& p) const {
    for (size_t i = 0; i < layout_.boxes.size(); ++i) {
        const MapBox& b = layout_.boxes[i];
        if (b.kind != p.kind || b.idle) continue;
        if (p.kind == Kind::Cache && (b.cache_level != p.level || (p.level == 1 && b.cache_type != p.type))) continue;
        if ((p.kind == Kind::Core || p.kind == Kind::Tlb || (p.kind == Kind::Cache && p.level < 3)) && b.core != p.core) continue;
        return int(i);
    }
    return -1;
}

Rect Ui::rect_of(const Place& p) const {
    const int at = box_at(p);
    if (p.kind == Kind::System && show_walk_)   // the panel leaves little room: the processor, where the TLBs are
        for (const MapBox& b : layout_.boxes)
            if (const int c = layout_.core_box(layout_core_); b.kind == Kind::Package && c >= 0 && b.rect.contains(layout_.boxes[size_t(c)].rect.x, layout_.boxes[size_t(c)].rect.y)) return b.rect;
    const int c = layout_.core_box(layout_core_), o = layout_other_ >= 0 ? layout_.core_box(layout_other_) : -1;
    if (p.kind == Kind::System && c >= 0 && o >= 0) {   // between two cores: those two, and what fits around them
        const Rect &a = layout_.boxes[size_t(c)].rect, &b = layout_.boxes[size_t(o)].rect;
        const float left = std::min(a.x, b.x), top = std::min(a.y, b.y) - 36;
        // Everything, when that leaves the two cores readable or was asked for.
        const float all = std::min(view_.x / std::max(1.0f, layout_.bounds.w), view_.y / std::max(1.0f, layout_.bounds.h));
        if (whole_ || a.w * all >= 225 * ImGui::GetStyle().FontScaleDpi) return layout_.bounds;
        return {left, top, std::max(a.right(), b.right()) - left, layout_.bounds.bottom() - top};
    }
    if (p.kind == Kind::System || at < 0) return layout_.bounds;
    Rect r = layout_.boxes[size_t(at)].rect;
    if (p.kind == Kind::Tlb || p.kind == Kind::Dimm)   // all of them together
        for (const MapBox& b : layout_.boxes) {
            if (b.kind != p.kind || b.core != layout_.boxes[size_t(at)].core) continue;
            const float right = std::max(r.right(), b.rect.right()), bottom = std::max(r.bottom(), b.rect.bottom());
            r.x = std::min(r.x, b.rect.x), r.y = std::min(r.y, b.rect.y);
            r.w = right - r.x, r.h = bottom - r.y;
        }
    return r;
}

std::string Ui::name_of(const Place& p) const {
    if (p.kind == Kind::Tlb) return "TLBs";
    if (p.kind == Kind::Dimm) return "memory sticks";
    const int at = box_at(p);
    return p.kind == Kind::System || at < 0 ? "Computer" : layout_.boxes[size_t(at)].label;
}

Ui::Place Ui::parent_of(const Place& p) const {
    if (p.kind == Kind::Tlb || (p.kind == Kind::Cache && p.level < 3)) return {Kind::Core, p.core};
    if (p.kind == Kind::Dimm) return {Kind::Memory};
    return {};
}

void Ui::look_at(const Place& p) {
    place_ = box_at(p) >= 0 ? p : Place{};
    whole_ = false;
    fit_ = true;
    canvas_ = ImVec2(0, 0);
}

void Ui::fit_map(const Rect& world, ImVec2 canvas) {
    const float margin = ImGui::GetFontSize() * 0.8f;
    zoom_ = std::min((canvas.x - 2 * margin) / std::max(world.w, 1.0f), (canvas.y - 2 * margin) / std::max(world.h, 1.0f));
    if (int b = box_at(place_); b >= 0) zoom_ = std::max(zoom_, layout_.boxes[size_t(b)].detail_zoom * ImGui::GetStyle().FontScaleDpi);
    zoom_ = std::clamp(zoom_, 0.05f, 40.0f);
    cam_ = ImVec2(world.x - (canvas.x / zoom_ - world.w) / 2, world.y - (canvas.y / zoom_ - world.h) / 2);
    if (world.w * zoom_ > canvas.x) cam_.x = world.x - margin / zoom_;   // too big for it: from its top left
    if (world.h * zoom_ > canvas.y) cam_.y = world.y - margin / zoom_;
}

// "Computer › core 0 › L1 data": where the map looks, and the way back.
void Ui::draw_map_header() {
    const float em = ImGui::GetFontSize(), h = em * 2.15f, right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    std::vector<Place> way = {place_};
    while (way.back().kind != Kind::System) way.push_back(parent_of(way.back()));
    std::reverse(way.begin(), way.end());
    // In a narrow window the start of the way goes: Back leads there too.
    const float buttons = 2 * h + 2 * gap + button_width("Back", {.key = "Esc", .bold = false});
    auto length = [&] {
        float w = 0;
        for (const auto& p : way) w += text_size(name_of(p), em, true).x + em * 1.4f;
        return w;
    };
    while (way.size() > 1 && ImGui::GetCursorPosX() + length() + buttons > right) way.erase(way.begin());
    for (size_t i = 0; i < way.size(); ++i) {
        const std::string name = name_of(way[i]);
        const bool last = i + 1 == way.size();
        if (i) ImGui::SameLine(0, em * 0.4f);
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImVec2 t = text_size(name, em, last);
        ImGui::PushID(int(i));
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        bool go = ImGui::InvisibleButton("crumb", ImVec2(t.x, h));
        ImGui::PopItemFlag();
        ImGui::PopID();
        const bool hot = ImGui::IsItemHovered() && !last;
        if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::GetWindowDrawList()->AddText(last ? fonts().bold : fonts().ui, em, ImVec2(p.x, p.y + (h - t.y) / 2), last ? kText : kAccentInk, name.c_str());
        if (hot) ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y + (h + t.y) / 2), ImVec2(p.x + t.x, p.y + (h + t.y) / 2), kAccentInk);
        if (go && !last) {
            look_at(way[i]);
            return draw_map_header();   // the new way, on the same line as the old one's start
        }
        if (!last || place_.kind == Kind::System) {
            ImGui::SameLine(0, em * 0.4f);
            p = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddText(ImVec2(p.x, p.y + (h - em) / 2 - 1), kDim, "›");
            ImGui::Dummy(ImVec2(em * 0.6f, h));
        }
    }
    const bool whole = place_.kind == Kind::System;
    const float used = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
    const char* all = "Whole computer";   // the first word of the way does the same, when there is no room
    const ButtonStyle up{.key = "Esc", .size = {0, h}, .bold = false}, plain{.size = {0, h}, .bold = false}, square{.size = {h, h}};
    float w = 2 * h + 2 * gap + button_width(all, plain) + (whole ? 0 : button_width("Back", up) + gap);
    const bool room_for_all = used + w + em * 0.5f < right;
    if (!room_for_all) w -= button_width(all, plain) + gap;
    if (whole) {
        ImGui::SameLine(0, em * 0.4f);
        const char* hint = "click a box to look inside";
        ImVec2 p = ImGui::GetCursorScreenPos();
        if (ImGui::GetCursorPosX() + text_size(hint, em).x < right - w - em) ImGui::GetWindowDrawList()->AddText(ImVec2(p.x, p.y + (h - em) / 2 - 1), kDim, hint);
        ImGui::Dummy(ImVec2(1, h));
    }
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right - w));
    if (!whole) {
        if (button("Back", up)) look_at(parent_of(place_));
        ImGui::SetItemTooltip("Up one level");
        ImGui::SameLine();
    }
    auto zoom_by = [&](float f) {
        ImVec2 c(cam_.x + canvas_.x / zoom_ / 2, cam_.y + canvas_.y / zoom_ / 2);
        zoom_ = std::clamp(zoom_ * f, 0.05f, 60.0f);
        cam_ = ImVec2(c.x - canvas_.x / zoom_ / 2, c.y - canvas_.y / zoom_ / 2);
        fit_ = false;
    };
    if (button("-", square)) zoom_by(1 / 1.4f);
    ImGui::SetItemTooltip("Further away (the mouse wheel does it too; drag to move)");
    ImGui::SameLine();
    if (button("+", square)) zoom_by(1.4f);
    ImGui::SetItemTooltip("Closer (the mouse wheel does it too; drag to move)");
    if (room_for_all) {
        ImGui::SameLine();
        if (button(all, plain)) look_at({}), whole_ = true;
    }
}

// ---- inside the caches -------------------------------------------------------------------------

std::string Ui::name_of_line(uint64_t vline, uint32_t line_bytes) const {
    for (const auto& f : r_.followed())
        if (f.size && f.addr < vline + line_bytes && vline < f.addr + f.size) return f.name + " (" + f.scope + ")";
    return "";
}

void Ui::draw_cache_grid(ImDrawList* dl, const MapBox& box, ImVec2 p0, ImVec2 p1, int cache_id) {
    const Simulator& sim = r_.sim();
    const CacheDesc& d = sim.caches()[size_t(cache_id)];
    auto lines = sim.lines(uint8_t(cache_id));
    if (lines.empty()) return;
    float w = p1.x - p0.x, h = p1.y - p0.y;
    if (w < 40 || h < 16) return;
    // Sets left to right, ways top to bottom. Many sets share a column when there are more sets
    // than pixels: the column then shows how full those sets are.
    // Fully associative (one set): the ways fill a grid, row by row.
    uint32_t sets = d.sets, ways = d.ways;
    bool wrap = sets == 1 && ways > 16;
    uint32_t cols = std::min<uint32_t>(sets, uint32_t(w / 2)), rows = ways;
    if (wrap) {
        cols = std::clamp<uint32_t>(uint32_t(std::ceil(std::sqrt(float(ways) * w / h))), 1, ways);
        rows = (ways + cols - 1) / cols;
    }
    float cw = w / float(cols), ch = h / float(rows);
    // The sets and the way that a cell stands for.
    struct Cell {
        uint32_t s0, s1, way;
    };
    auto cell = [&](uint32_t c, uint32_t row) {
        if (wrap) return Cell{0, 1, row * cols + c};
        uint32_t s0 = uint32_t(uint64_t(c) * sets / cols);
        return Cell{s0, std::max(s0 + 1, uint32_t(uint64_t(c + 1) * sets / cols)), row};
    };
    uint64_t newest = 0;
    for (const auto& l : lines) newest = std::max(newest, l.stamp);
    const TraceRef& ref = r_.trace().refs[cur_];
    std::optional<uint32_t> cur_set = sim.set_of(uint8_t(cache_id), ref.addr);
    uint64_t cur_tag_line = ref.addr / std::max(d.line, 1u) * d.line;
    const ImU32 empty = kRaisedHi;
    for (uint32_t c = 0; c < cols; ++c) {
        for (uint32_t row = 0; row < rows; ++row) {
            auto [s0, s1, way] = cell(c, row);
            if (way >= ways) continue;
            uint32_t valid = 0, dirty = 0;
            uint64_t stamp = 0;
            bool here = false;
            for (uint32_t s = s0; s < s1; ++s) {
                const CacheLine& l = lines[size_t(s) * ways + way];
                if (!l.valid) continue;
                ++valid;
                dirty += l.dirty;
                stamp = std::max(stamp, l.stamp);
                here |= l.vline == cur_tag_line && (d.tlb || ref.kind != RefKind::Instr);
            }
            ImVec2 a(p0.x + float(c) * cw, p0.y + float(row) * ch), b(a.x + std::max(cw - (cw > 4 ? 1 : 0), 1.0f), a.y + std::max(ch - (ch > 4 ? 1 : 0), 1.0f));
            ImU32 col;
            if (!valid) {
                col = empty;
            } else {
                // Recent lines brighter; changed (not yet written back) ones have a notch. In grey: colours
                // are the levels'.
                float fill = float(valid) / float(s1 - s0);
                float age = newest ? float(newest - stamp) / float(std::max<uint64_t>(newest, 1)) : 1;
                const float recent = 0.28f + 0.57f * std::pow(1 - std::min(age * 8, 1.0f), 2.0f);
                col = faded(mix(kBg, kText, recent), 0.47f + 0.53f * fill);
            }
            dl->AddRectFilled(a, b, col);
            if (dirty) {
                const float n = std::min({b.x - a.x, b.y - a.y, 9.0f});
                if (n >= 4) dl->AddTriangleFilled(ImVec2(b.x - n, a.y), ImVec2(b.x, a.y), ImVec2(b.x, a.y + n), kBg);
                else dl->AddRectFilled(a, ImVec2(b.x, a.y + (b.y - a.y) * 0.25f), kBg);
            }
            if (here) dl->AddRect(ImVec2(a.x - 1, a.y - 1), ImVec2(b.x + 1, b.y + 1), kText, 0.0f, 2.0f);
        }
        if (auto [s0, s1, way] = cell(c, 0); !wrap && cur_set && *cur_set >= s0 && *cur_set < s1)
            dl->AddRect(ImVec2(p0.x + float(c) * cw - 1, p0.y - 1), ImVec2(p0.x + float(c + 1) * cw + 1, p1.y + 1), faded(kText, 0.55f));
    }
    // Hover: which line is that.
    ImVec2 m = ImGui::GetIO().MousePos;
    if (ImGui::IsWindowHovered() && m.x >= p0.x && m.x < p1.x && m.y >= p0.y && m.y < p1.y) {
        auto [s0, s1, way] = cell(std::min(cols - 1, uint32_t((m.x - p0.x) / cw)), std::min(rows - 1, uint32_t((m.y - p0.y) / ch)));
        if (way >= ways) return;
        hover_inside_ = true;
        ImGui::BeginTooltip();
        if (s1 - s0 == 1) {
            const CacheLine& l = lines[size_t(s0) * ways + way];
            if (wrap) ImGui::Text("%s, entry %u", box.label.c_str(), way);
            else ImGui::Text("%s, row %u, place %u", box.label.c_str(), s0, way);
            if (l.valid && d.tlb) {
                ImGui::Text("knows where the page at %s is in RAM", hex(l.vline).c_str());
                std::string name = name_of_line(l.vline, d.line);
                if (!name.empty()) ImGui::Text("that page holds %s", name.c_str());
            } else if (l.valid) {
                ImGui::Text("holds the 64 bytes at %s%s", hex(l.vline).c_str(), l.dirty ? ", changed, not yet written back" : "");
                std::string name = name_of_line(l.vline, d.line);
                if (!name.empty()) ImGui::Text("part of %s", name.c_str());
            } else {
                ImGui::TextUnformatted("empty");
            }
        } else {
            uint32_t valid = 0;
            for (uint32_t s = s0; s < s1; ++s) valid += lines[size_t(s) * ways + way].valid;
            ImGui::Text("%s, rows %u to %u, place %u: %u of %u in use", box.label.c_str(), s0, s1 - 1, way, valid, s1 - s0);
            ImGui::TextDisabled("zoom in to see them one by one");
        }
        ImGui::EndTooltip();
    }
}

// ---- inside RAM --------------------------------------------------------------------------------

namespace {

// What a piece of the program's memory is for. In the order they are shown.
enum class Part { Data, Stack, Heap, Code, Other, Library, Gone };

const char* part_name(Part p) {
    switch (p) {
    case Part::Data: return "global variables";
    case Part::Stack: return "stack · local variables";
    case Part::Heap: return "heap · new and malloc";
    case Part::Code: return "your program's code";
    case Part::Other: return "other memory (big blocks)";
    case Part::Library: return "libraries";
    case Part::Gone: return "given back to the system";
    }
    return "";
}

Part part_of(const MemoryMap& mm, const MemoryRegion& region, const std::string& exe) {
    if (region.kind == RegionKind::Stack) return Part::Stack;
    if (region.kind == RegionKind::Heap) return Part::Heap;
    const MemoryRegion* r = &region;
    // Global variables that start at zero have no bytes in the file: the loader gives them memory
    // without a name, right after the file's own. It belongs to whom it follows.
    while (r && r->path.empty() && r->kind != RegionKind::Heap && r->base > 0) {
        const MemoryRegion* before = mm.find(r->base - 1);
        if (!before || before->kind == RegionKind::Heap || before->kind == RegionKind::Stack) break;
        r = before;
    }
    if (r->path.empty() || r->path[0] == '[') return Part::Other;
    if (r->path != exe) return Part::Library;
    return region.prot & 4 ? Part::Code : Part::Data;
}

ImU32 part_color(Part p) {
    return the_theme.parts[p == Part::Stack ? 0 : p == Part::Heap ? 1 : p == Part::Code ? 2 : 3];
}

}  // namespace

// From afar: one row for each kind of memory the program has.
void Ui::draw_ram_regions(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float px) {
    const MemoryMap mm = r_.trace().memory_at(cur_);
    const std::string exe = r_.trace().modules.empty() ? "" : r_.trace().modules.front().path;
    const TraceRef& ref = r_.trace().refs[cur_];
    std::vector<Part> parts;
    Part hit = Part::Gone;
    for (const auto& region : mm.regions()) {
        Part p = part_of(mm, region, exe);
        if (std::find(parts.begin(), parts.end(), p) == parts.end()) parts.push_back(p);
        if (region.contains(ref.addr) && !refused_here()) hit = p;
    }
    std::sort(parts.begin(), parts.end());
    // No room for a row each: the one in use, and how many there are.
    const size_t kinds = parts.size();
    const bool tight = float(kinds) * px * 1.15f > p1.y - p0.y;
    if (tight) std::erase_if(parts, [&](Part p) { return p != hit; });
    const float rh = std::min(px * 1.7f, (p1.y - p0.y) / std::max(1.0f, float(parts.size() + tight)));
    if (tight) {
        const std::string more = (parts.empty() ? "" : "and ") + std::to_string(kinds - parts.size()) + " more kinds of memory";
        dl->PushClipRect(p0, p1, true);
        dl->AddText(fonts().ui, px, ImVec2(p0.x + px, p0.y + float(parts.size()) * rh + 2), kDim, more.c_str());
        dl->PopClipRect();
    }
    const bool in_ram = r_.outcome(cur_).level == Level::Ram;
    for (size_t k = 0; k < parts.size(); ++k) {
        const float y = p0.y + float(k) * rh;
        const bool here = parts[k] == hit;
        dl->AddRectFilled(ImVec2(p0.x, y), ImVec2(p1.x, y + rh - 2), here ? kSelected : kRaisedHi);
        dl->AddRectFilled(ImVec2(p0.x, y), ImVec2(p0.x + 5, y + rh - 2), part_color(parts[k]));
        if (here) dl->AddRect(ImVec2(p0.x - 1, y - 1), ImVec2(p1.x + 1, y + rh - 1), in_ram ? kText : kDim, 0, 2.0f);
        std::string text = part_name(parts[k]);
        if (here) {
            const std::string& what = r_.what(cur_);
            const char* did = ref.kind == RefKind::Write ? "written" : "read";
            if (!what.empty() && what != "?" && text_size(text + what, px).x + px * 9 < p1.x - p0.x) text = what + " · " + text;
            // What a cache answered never reached RAM: its place there is shown all the same.
            if (const std::string more = text + (in_ram ? std::string(" · ") + did + " here" : " · its place"); text_size(more, px, true).x + px * 2 < p1.x - p0.x) text = more;
        }
        dl->PushClipRect(ImVec2(p0.x, y), ImVec2(p1.x, y + rh), true);
        dl->AddText(here ? fonts().bold : fonts().ui, px, ImVec2(p0.x + px, y + (rh - 2 - px) / 2 - 1), here ? kText : kSilver, text.c_str());
        dl->PopClipRect();
    }
}

// RAM, closer: one cell per 4 KiB page that the program has used so far, by region.
void Ui::draw_pages(ImDrawList* dl, ImVec2 p0, ImVec2 p1) {
    struct Page {
        uint64_t at;
        RegionKind kind;
        uint32_t prot;
    };
    struct Group {
        std::string name;
        int order;   // the program's own memory first, then the libraries'
        std::vector<Page> pages;
    };
    auto touched = r_.pages_before(cur_ + 1);
    std::vector<uint64_t> pages;
    for (const auto& p : touched) pages.push_back(p.vpage);
    std::sort(pages.begin(), pages.end());
    const MemoryMap mm = r_.trace().memory_at(cur_);
    const std::string exe = r_.trace().modules.empty() ? "" : r_.trace().modules.front().path;
    std::vector<Group> groups;
    const MemoryRegion* reg = nullptr;
    size_t last = 0;
    for (uint64_t p : pages) {
        if (!reg || p < reg->base || p >= reg->end()) {
            reg = mm.find(p);
            const Part part = reg ? part_of(mm, *reg, exe) : Part::Gone;
            auto it = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.order == int(part); });
            last = size_t(it - groups.begin());
            if (it == groups.end()) groups.push_back({part_name(part), int(part), {}});
        }
        groups[last].pages.push_back({p, reg ? reg->kind : RegionKind::Anon, reg ? reg->prot : 0});
    }
    std::stable_sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return a.order < b.order; });
    const TraceRef& ref = r_.trace().refs[cur_];
    const uint64_t here = ref.addr >> 12 << 12;
    ImFont* font = fonts().ui;
    const float fs = ImGui::GetFontSize() * kSmall / kBody;
    std::string head = commas(pages.size()) + (pages.size() == 1 ? " page" : " pages") + " of 4 KiB used so far";
    if (const std::string& what = r_.what(cur_); !what.empty() && what != "?") head += "; this step: " + what;
    dl->AddText(font, fs, p0, kDim, head.c_str());
    p0.y += fs * 1.5f;

    // The biggest cells that fit; names on the left, cells on the right.
    const float name_w = std::min(text_size("other memory (big blocks)", fs).x + fs, (p1.x - p0.x) * 0.5f), room = p1.x - p0.x - name_w;
    float cell = std::clamp(12 * zoom_, 8.0f, 26.0f);
    auto per_row = [&] { return std::max<size_t>(1, size_t(room / cell)); };
    auto height = [&](const Group& g) { return std::max(fs * 1.25f, float((g.pages.size() + per_row() - 1) / per_row()) * cell + 3); };
    auto total = [&] {
        float h = 0;
        for (const auto& g : groups) h += height(g);
        return h;
    };
    while (cell > 7 && total() > p1.y - p0.y) cell -= 1;
    // Still too many: start further down, so that this step's page shows.
    size_t first = 0, current = 0;
    for (size_t i = 0; i < groups.size(); ++i)
        for (const Page& p : groups[i].pages)
            if (p.at == here) current = i;
    auto until_current = [&] {
        float h = 0;
        for (size_t i = first; i <= current && i < groups.size(); ++i) h += height(groups[i]);
        return h;
    };
    while (first < current && until_current() > p1.y - p0.y) ++first;

    const Followed* f = follow_ != kNone ? &r_.followed()[follow_] : nullptr;
    ImVec2 mouse = ImGui::GetIO().MousePos;
    float y = p0.y;
    for (size_t i = first; i < groups.size() && y < p1.y; ++i) {
        const Group& g = groups[i];
        dl->PushClipRect(ImVec2(p0.x, y), ImVec2(p0.x + name_w - 6, p1.y), true);
        dl->AddText(font, fs, ImVec2(p0.x, y), i == current ? kText : kDim, g.name.c_str());
        dl->PopClipRect();
        for (size_t k = 0; k < g.pages.size(); ++k) {
            const auto [p, kind, prot] = g.pages[k];
            ImVec2 a(p0.x + name_w + float(k % per_row()) * cell, y + float(k / per_row()) * cell);
            ImVec2 b(a.x + cell - (cell > 4 ? 2 : 1), a.y + cell - (cell > 4 ? 2 : 1));
            if (a.y > p1.y) break;
            dl->AddRectFilled(a, b, part_color(Part(g.order)), 0.0f);
            if (f && f->size && f->addr < p + 4096 && p < f->addr + f->size) dl->AddRect(a, b, kFollow, 0.0f, 2.0f);
            if (p == here) dl->AddRect(ImVec2(a.x - 2, a.y - 2), ImVec2(b.x + 2, b.y + 2), kText, 0.0f, 2.0f);
            if (ImGui::IsWindowHovered() && mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y) {
                hover_inside_ = true;
                ImGui::BeginTooltip();
                ImGui::Text("%s: the page at %s", g.name.c_str(), hex(p).c_str());
                if (auto frame = r_.sim().frame_of(p)) ImGui::Text("in RAM at %s (simulated: the kernel chooses, and does not say)", hex(*frame << 12).c_str());
                int names = 0;
                for (const auto& v : r_.followed())
                    if (v.size && v.addr < p + 4096 && p < v.addr + v.size && !v.refs.empty() && v.refs.front() <= cur_) {
                        if (++names > 6) {
                            ImGui::TextUnformatted("...");
                            break;
                        }
                        ImGui::BulletText("%s (%s)", v.name.c_str(), v.scope.c_str());
                    }
                ImGui::EndTooltip();
            }
        }
        y += height(g);
    }
}

// ---- how the address was found ------------------------------------------------------------------

float Ui::walk_height() const { return ImGui::GetFontSize() * 14; }

// This step's address, cut into its parts, table after table. Under the map, which makes room.
void Ui::draw_walk(float height) {
    const float em = ImGui::GetFontSize(), small = em * kSmall / kBody;
    ImGui::BeginChild("walk", ImVec2(0, height), ImGuiChildFlags_Borders);
    const TraceRef& ref = r_.trace().refs[cur_];
    const TlbResult tlb = r_.outcome(cur_).tlb;
    auto walks = r_.walks_at(cur_);
    auto lat = r_.latencies();
    uint64_t addr = ref.addr;
    if (!walks.empty() && walks[0].vpage != addr >> 12 << 12) addr = walks[0].vpage;   // it straddles two pages: the second one
    // An access that crashed went nowhere: the simulator does not know that.
    auto frame = refused_here() ? std::nullopt : r_.sim().frame_of(addr);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 at = ImGui::GetCursorScreenPos();
    const float all = ImGui::GetContentRegionAvail().x;
    dl->AddRectFilled(ImVec2(ImGui::GetWindowPos().x, ImGui::GetWindowPos().y), ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowWidth(), ImGui::GetWindowPos().y + 2), kAccentInk);
    const ButtonStyle quiet{.look = Look::Quiet, .key = "Esc", .size = {0, em * 1.8f}, .bold = false};
    const float close_w = button_width("close", quiet);
    std::string head = "How the address was found";
    if (text_size(head + " " + hex(addr), em, true).x + close_w + em < all) head = "How the address " + hex(addr) + " was found";
    else if (text_size(head, em, true).x + close_w > all) head = "Finding the address";
    dl->AddText(fonts().bold, em, ImVec2(at.x, at.y + em * 0.3f), kText, head.c_str());
    ImGui::SetCursorScreenPos(ImVec2(at.x + all - close_w, at.y));
    if (button("close", quiet)) show_walk_ = false;

    at = ImVec2(at.x, at.y + em * 2);
    const float gap = em * 0.6f, w = (all - 4 * gap) / 5, box_h = em * 4.5f;
    const bool narrow = w < text_size("remembered", small).x + 4;
    auto text = [&](float x, float y, float px, ImU32 color, const std::string& s, bool bold = false) {   // centred in a column
        dl->PushClipRect(ImVec2(x, y), ImVec2(x + w, y + px * 1.5f), true);
        dl->AddText(bold ? fonts().bold : fonts().ui, px, ImVec2(x + std::max(2.0f, (w - text_size(s, px, bold).x) / 2), y), color, s.c_str());
        dl->PopClipRect();
    };
    int reads = 0;
    double cycles = 0;
    for (int i = 0; i < 5; ++i) {
        const float x = at.x + float(i) * (w + gap);
        const uint64_t number = i < 4 ? addr >> (39 - 9 * i) & 511 : addr & 4095;
        ImU32 border = kLineStrong, found_color = kDim;
        std::string found;
        if (i == 4) {
            found = frame ? (narrow ? "RAM" : "in RAM") : (narrow ? "none" : "no access");
            if (!frame) found_color = border = kErrorText;
        } else if (refused_here()) {
            found = "";
        } else if (walks.empty()) {
            found = narrow ? "-" : "not needed";
        } else if (Level l = walks[0].entry[size_t(i)]; l == Level::None) {
            found = narrow ? "known" : "remembered";
        } else {
            found = std::string(narrow ? "" : w > text_size("read from RAM", small).x + 6 ? "read from " : "from ") + level_name(l);
            found_color = border = level_color(l);
            ++reads;
            cycles += lat[size_t(l)];
        }
        dl->AddRectFilled(ImVec2(x, at.y), ImVec2(x + w, at.y + box_h), kRaised);
        dl->AddRect(ImVec2(x, at.y), ImVec2(x + w, at.y + box_h), border, 0, border == kLineStrong ? 1.0f : 2.0f);
        text(x, at.y + em * 0.3f, em, kAccentInk, std::to_string(number), true);
        text(x, at.y + em * 1.7f, small, kText, i == 4 ? "byte" : narrow ? std::vector<std::string>{"1st", "2nd", "3rd", "4th"}[size_t(i)] : "table " + std::to_string(i + 1));
        text(x, at.y + em * 3.0f, small, found_color, found);
        if (i < 4) draw_icon(dl, Icon::Right, ImVec2(x + w + gap / 2, at.y + box_h / 2), em * 0.45f, kSilver);   // each entry says where the next table is
    }
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + box_h + em * 0.5f));
    std::string line;
    if (refused_here()) {
        line = "The tables have no page that this access may use: that is how the CPU notices the mistake.";
    } else if (walks.empty()) {
        line = tlb == TlbResult::None ? "Not simulated for this step."
                                      : "The " + std::string(tlb == TlbResult::L1 ? "TLB" : "2nd TLB") + " remembered this page: no table was read. Step by page walk to see one.";
    } else {
        char b[128];
        std::snprintf(b, sizeof b, "%d extra read%s before the access itself: about %.0f cycles.", reads, reads == 1 ? "" : "s", cycles);
        line = std::string(b) + (walks.size() > 1 ? " It straddles two pages: the second needed a walk too." : " The TLB now remembers this page.");
    }
    if (frame) flow({{"Place in RAM: page " + commas(*frame) + ", byte " + std::to_string(addr & 4095) + " = " + hex(*frame << 12 | (addr & 4095)) + " (simulated)"}}, kSmall);
    flow({{line, kSilver}}, kSmall);
    caption("Programs use addresses of their own. Tables in memory say which page of RAM each one is; a TLB remembers the recent answers.");
    ImGui::EndChild();
}

// ---- the map ---------------------------------------------------------------------------------

void Ui::draw_map() {
    draw_map_header();
    ImVec2 size = ImGui::GetContentRegionAvail();
    const float band = walk_height(), gap = ImGui::GetStyle().ItemSpacing.y;
    const bool walk = show_walk_ && size.y > band * 1.8f;
    if (show_walk_ && !walk) return draw_walk(size.y);   // no room for both
    if (walk) size.y -= band + gap;
    if (size.x < 50 || size.y < 50 || r_.size() == 0) return;
    if (!walk) size.y -= ImGui::GetFontSize() * 1.3f;
    draw_canvas(size);
    if (walk) draw_walk(band);
    else caption("Caches, TLBs and addresses are simulated.");
}

void Ui::draw_canvas(ImVec2 size) {
    view_ = size;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos(), end(origin.x + size.x, origin.y + size.y);
    const float em = ImGui::GetFontSize(), least = em * kSmall / kBody;   // nothing on the map is smaller
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    const bool over = ImGui::IsItemHovered(), released = ImGui::IsItemDeactivated();

    if (fit_ && (canvas_.x != size.x || canvas_.y != size.y)) fit_map(rect_of(place_), size);
    canvas_ = size;
    if (ImGui::IsItemActivated()) dragged_ = false;
    if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(ImGuiMouseButton_Left) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle))) {
        cam_.x -= io.MouseDelta.x / zoom_;
        cam_.y -= io.MouseDelta.y / zoom_;
        fit_ = false;
        dragged_ = true;
    }
    if (over && io.MouseWheel != 0) {   // around the mouse
        ImVec2 m(io.MousePos.x - origin.x, io.MousePos.y - origin.y);
        ImVec2 world(cam_.x + m.x / zoom_, cam_.y + m.y / zoom_);
        zoom_ = std::clamp(zoom_ * std::pow(1.2f, io.MouseWheel), 0.05f, 60.0f);
        cam_ = ImVec2(world.x - m.x / zoom_, world.y - m.y / zoom_);
        fit_ = false;
    }
    auto to_screen = [&](float x, float y) { return ImVec2(origin.x + (x - cam_.x) * zoom_, origin.y + (y - cam_.y) * zoom_); };
    auto place_of = [&](const MapBox& b) -> Place {
        if (b.kind == Kind::Core && !b.idle) return {Kind::Core, b.core};
        if (b.kind == Kind::Cache) return {Kind::Cache, b.core, b.cache_level, b.cache_type};
        if (b.kind == Kind::Tlb) return {Kind::Tlb, b.core};
        if (b.kind == Kind::Memory || b.kind == Kind::Dimm) return {Kind::Memory};
        return {};
    };
    if (!fit_) {   // moved by hand: the name of the place is the box that fills the view
        const float x = cam_.x + size.x / zoom_ / 2, y = cam_.y + size.y / zoom_ / 2;
        place_ = {};
        for (const MapBox& b : layout_.boxes) {
            Place p = place_of(b);
            if (p.kind == Kind::System) continue;
            Rect r = rect_of(p);
            if (r.contains(x, y) && (r.w * zoom_ > size.x * 0.85f || r.h * zoom_ > size.y * 0.85f)) place_ = p;
        }
    }

    dl->PushClipRect(origin, end, true);
    dl->AddRectFilled(origin, end, kBg);

    // What this step did.
    const TraceRef& ref = r_.trace().refs[cur_];
    const bool refused = refused_here(), ifetch = ref.kind == RefKind::Instr;
    const Outcome out = refused ? Outcome{} : r_.outcome(cur_);
    const int core = r_.sim().core_of(ref.tid);
    // The boxes searched, from L1 down to where it was found.
    std::vector<int> path;
    int served_box = -1;
    if (core >= 0 && out.level != Level::None) {
        const int lvl_end = out.level == Level::Ram ? 4 : out.level == Level::OtherCore ? 3 : int(out.level) + 1;
        for (int lvl = 1; lvl <= lvl_end; ++lvl)
            if (int b = layout_.cache_box(core, lvl, ifetch && lvl == 1); b >= 0) path.push_back(b);
        if (out.level == Level::OtherCore)
            if (int b = layout_.core_box(layout_other_); b >= 0) path.push_back(b);
        if (!path.empty()) served_box = path.back();
    }
    const ImU32 found_color = level_color(out.level);

    // The TLBs it looked in, and the stick of memory.
    const int tlb1 = core >= 0 && out.tlb != TlbResult::None ? layout_.tlb_box(core, 1, ifetch) : -1;
    const int tlb2 = tlb1 >= 0 && out.tlb != TlbResult::L1 ? layout_.tlb_box(core, 2, ifetch) : -1;
    int stick = -1;
    if (out.level == Level::Ram)
        if (auto frame = r_.sim().frame_of(ref.addr)) stick = layout_.illustrated_dimm(*frame << 12 | (ref.addr & 4095));

    // Followed variable: which caches hold its lines now. Of a core drawn as a tile, the tile.
    const auto& descs = r_.sim().caches();
    std::vector<int> follow_boxes;
    std::vector<bool> ran;   // cores that some thread has used
    for (const auto& d : descs)
        if (d.core >= 0) {
            if (size_t(d.core) >= ran.size()) ran.resize(size_t(d.core) + 1);
            ran[size_t(d.core)] = true;
        }
    if (follow_ != kNone) {
        const Followed& f = r_.followed()[follow_];
        for (const auto& d : descs) {
            if (d.tlb || d.component == kNoParent) continue;
            bool held = false;
            for (uint64_t a = f.addr >> 6 << 6; a < f.addr + std::max<uint64_t>(f.size, 1) && a < f.addr + 64 * 64 && !held; a += 64)
                held = r_.sim().holds(d.id, a);
            if (!held) continue;
            int b = layout_.box_of(d.component);
            if (b < 0) b = layout_.core_box(d.core);
            if (b >= 0) follow_boxes.push_back(b);
        }
    }

    const int ram = layout_.ram_box();
    const int hovered = [&] {
        if (!over) return -1;
        const float x = cam_.x + (io.MousePos.x - origin.x) / zoom_, y = cam_.y + (io.MousePos.y - origin.y) / zoom_;
        int at = -1;
        for (size_t i = 0; i < layout_.boxes.size(); ++i)
            if (layout_.boxes[i].rect.contains(x, y)) at = int(i);
        return at;
    }();
    hover_inside_ = false;
    bool over_walked = false;

    // A number and two words on a searched box: they carry the meaning, the outlines only help.
    auto badge = [&](ImVec2 right_bottom, const std::string& number, const char* words, bool found, float room) {
        const float px = least, side = px * 1.35f, words_w = text_size(words, px, true).x + px * 0.8f;
        const bool full = side + words_w < room;
        ImVec2 a(right_bottom.x - side - (full ? words_w : 0), right_bottom.y - side);
        dl->AddRectFilled(ImVec2(a.x - 2, a.y - 2), ImVec2(right_bottom.x + 2, right_bottom.y + 2), kBg);
        if (found) dl->AddRect(ImVec2(a.x - 2, a.y - 2), ImVec2(right_bottom.x + 2, right_bottom.y + 2), found_color);
        number_box(dl, a, side, number, found ? found_color : kText, kBg, px);
        if (full) dl->AddText(fonts().bold, px, ImVec2(a.x + side + px * 0.4f, a.y + side * 0.13f), kText, words);
    };

    bool tiles_named = false;
    std::vector<std::function<void()>> badges;   // over the boxes
    for (size_t i = 0; i < layout_.boxes.size(); ++i) {
        const MapBox& b = layout_.boxes[i];
        const ImVec2 p0 = to_screen(b.rect.x, b.rect.y), p1 = to_screen(b.rect.right(), b.rect.bottom());
        if (p1.x < origin.x || p1.y < origin.y || p0.x > end.x || p0.y > end.y) continue;
        const float w = p1.x - p0.x, h = p1.y - p0.y;
        const auto step = std::find(path.begin(), path.end(), int(i));
        const bool searched = step != path.end(), served = int(i) == served_box;
        const bool active = b.kind == Kind::Core && b.core == core && !b.idle;
        const bool tlb_looked = int(i) == tlb1 || int(i) == tlb2;
        const bool tlb_hit = tlb_looked && out.tlb == (int(i) == tlb1 ? TlbResult::L1 : TlbResult::L2);
        const bool walked = int(i) == tlb1 && out.tlb == TlbResult::Walk;

        ImU32 bg = b.kind == Kind::Package ? kPanel : b.kind == Kind::Core ? (b.idle ? kPanel : kRaised) : b.kind == Kind::Memory ? kPanel : kRaised;
        if (b.kind == Kind::Cache || b.kind == Kind::Tlb) bg = kRaisedHi;
        if (int(i) == hovered && !b.idle && place_of(b).kind != Kind::System && place_of(b).kind != place_.kind) bg = mix(kRaisedHi, kSelected, 0.3f);
        if (b.kind != Kind::Storage) dl->AddRectFilled(p0, p1, bg);
        // The outline: found here in the level's colour; searched in vain dashed; the rest quiet.
        if (served) dl->AddRect(p0, p1, found_color, 0, 3.0f);
        else if (searched) dashed_rect(dl, p0, p1, kSilver, 2);
        else if (tlb_hit) dl->AddRect(p0, p1, level_color(int(i) == tlb1 ? Level::L1 : Level::L2), 0, 2.0f);
        else if (walked) dl->AddRect(p0, p1, kAccentInk, 0, 2.0f);
        else if (tlb_looked) dashed_rect(dl, p0, p1, kSilver, 1.5f);
        else if (b.kind == Kind::Storage) dashed_rect(dl, p0, p1, kLineStrong, 1);
        else if (active) dl->AddRect(p0, p1, kAccentInk, 0, 2.0f);
        else dl->AddRect(p0, p1, kLineStrong);
        if (std::find(follow_boxes.begin(), follow_boxes.end(), int(i)) != follow_boxes.end())
            dl->AddRect(ImVec2(p0.x - 4, p0.y - 4), ImVec2(p1.x + 4, p1.y + 4), kFollow, 0, 2.0f);

        // Labels. Zoomed in, a box can start outside the view: its label stays in sight.
        if (w < 30) continue;
        float px = std::clamp(em * zoom_ / ImGui::GetStyle().FontScaleDpi, least, em * 23 / kBody);
        if (b.kind == Kind::Tlb && h < px * 3) px = least;
        const float dx = std::max(least, px * 0.85f);
        const float pad = std::min(px * 0.6f, w * 0.1f);
        const bool one_line = b.idle || b.kind == Kind::Core || b.kind == Kind::Package || h < (px + dx) * 1.35f;
        ImVec2 lp(std::max(p0.x, std::min(origin.x, p1.x - w * 0.5f)) + pad, one_line && h < px * 3 ? p0.y + (h - px) / 2 - 1 : p0.y + px * 0.45f);
        if ((b.kind == Kind::Core && !b.idle) || b.kind == Kind::Package) lp.y = p0.y + std::max(2.0f, (34 * zoom_ - px) / 2);   // in the middle of its title
        dl->PushClipRect(p0, p1, true);
        const bool bold = b.kind != Kind::Package && !b.idle;
        std::string label = b.label;
        if (b.kind == Kind::Tlb && text_size(label, px, bold).x > w - 2 * pad) {   // "TLB for data", "2nd TLB, data"
            const std::string side = label.substr(label.rfind(' ') + 1);
            label = (label.rfind("2nd", 0) == 0 ? "2nd " : "TLB ") + side;
        }
        dl->AddText(bold ? fonts().bold : fonts().ui, px, lp, b.idle || b.kind == Kind::Package || b.kind == Kind::Storage ? kSilver : kText, label.c_str());
        const float label_w = text_size(label, px, bold).x;
        float used = lp.y - p0.y + px * 1.15f;
        std::string detail = b.detail;
        if (b.kind == Kind::Core && b.idle && size_t(b.core) < ran.size() && ran[size_t(b.core)] && !detail.empty()) detail = "another thread";
        if (active) detail = "· running " + [&] {
            const std::string& fn = r_.function(cur_);
            return fn.empty() ? std::string("library code") : fn.substr(0, fn.find('(')) + "()";
        }();
        if (b.kind == Kind::Core && !b.idle && !active) detail = "· its cache had it";
        if (searched && b.kind == Kind::Cache && h < px * 1.6f + dx * 1.3f + least * 1.6f) detail.clear();   // the badge needs its room
        // The whole of it, or its first words, or nothing: never half a word.
        auto fits = [&](const std::string& s, float room) { return text_size(s, dx).x <= room; };
        if (b.idle) {
            if (fits(detail, w - label_w - 3 * pad)) dl->AddText(fonts().ui, dx, ImVec2(p1.x - pad - text_size(detail, dx).x, lp.y + px - dx), kDim, detail.c_str());
        } else if (b.kind == Kind::Core || b.kind == Kind::Memory || b.kind == Kind::Package) {
            if (b.kind != Kind::Package && fits(detail, w - label_w - 4 * pad - px - (searched ? least * 8 : 0))) dl->AddText(fonts().ui, dx, ImVec2(lp.x + label_w + px * 0.6f, lp.y + px - dx), kDim, detail.c_str());
        } else if (!one_line && !detail.empty()) {
            if (!fits(detail, w - 2 * pad)) detail = detail.substr(0, detail.find(" ·"));
            if (fits(detail, w - 2 * pad)) {
                dl->AddText(fonts().ui, dx, ImVec2(lp.x, lp.y + px * 1.15f), kDim, detail.c_str());
                used += dx * 1.25f;
            }
        }
        if (b.idle && !tiles_named) {   // a title over the tiles
            tiles_named = true;
            size_t tiles = 0;
            for (const auto& t : layout_.boxes) tiles += t.idle;
            const std::string text = std::to_string(tiles) + (tiles == 1 ? " more core" : " more cores");
            dl->PopClipRect();
            dl->AddText(fonts().ui, dx, ImVec2(p0.x, p0.y - dx * 1.25f), kDim, text.c_str());
            dl->PushClipRect(p0, p1, true);
        }
        if (walked) {   // opens the panel that explains it
            const float tw = text_size("walked ›", dx).x;
            ImVec2 a(std::min(p1.x, end.x) - pad - tw, lp.y + px - dx);
            if (a.x > lp.x + label_w + pad) {
                over_walked = over && io.MousePos.x >= a.x - pad && io.MousePos.x < p1.x && io.MousePos.y >= p0.y && io.MousePos.y < a.y + dx * 1.5f;
                dl->AddText(fonts().ui, dx, a, kAccentInk, "walked ›");
                if (over_walked) dl->AddLine(ImVec2(a.x, a.y + dx * 1.2f), ImVec2(a.x + tw, a.y + dx * 1.2f), kAccentInk);
            }
        }
        if (int(i) == stick) {   // lit only together with the words that say how far to trust it
            const char* note = "which stick: for illustration";
            if (text_size(note, dx).x > w - label_w - 3 * pad) note = "for illustration";
            const float nw = text_size(note, dx).x;
            if (nw < w - label_w - 3 * pad) {
                dl->AddText(fonts().ui, dx, ImVec2(p1.x - nw - pad, lp.y + px - dx), kSilver, note);
                dl->AddRect(p0, p1, level_color(Level::Ram), 0, 2.0f);
            }
        }
        // Inside caches and TLBs: their places, once there is room for them.
        const bool inside = zoom_ >= b.detail_zoom * ImGui::GetStyle().FontScaleDpi * 0.999f;
        if ((b.kind == Kind::Cache || b.kind == Kind::Tlb) && inside) {
            const float badge_h = least * 1.9f;   // also room for what the shades mean
            const char* shades = b.kind == Kind::Tlb ? (the_theme.light ? "darker: used later" : "lighter: used later") : (the_theme.light ? "darker: used later · pale corner: changed" : "lighter: used later · dark corner: changed");
            if (text_size(shades, least).x < w - 2 * pad - (searched ? least * 9 : 0) && h > least * 8) dl->AddText(fonts().ui, least, ImVec2(std::max(p0.x, origin.x) + pad, p1.y - least * 1.6f), kDim, shades);
            for (const auto& d : descs)
                if (d.component == b.component && d.component != kNoParent) {
                    draw_cache_grid(dl, b, ImVec2(p0.x + pad, p0.y + used + 4), ImVec2(p1.x - pad, p1.y - pad - badge_h), d.id);
                    break;
                }
        }
        if (b.kind == Kind::Memory) {
            float bottom = p1.y - 6;   // above the sticks
            for (const MapBox& d : layout_.boxes)
                if (d.kind == Kind::Dimm) bottom = std::min(bottom, to_screen(0, d.rect.y).y - 6);
            const ImVec2 a(p0.x + pad, p0.y + used + px * 0.5f), z(p1.x - pad, bottom);
            if (inside) draw_pages(dl, a, z);
            else draw_ram_regions(dl, a, z, dx);
        }
        dl->PopClipRect();
        if (searched) {
            // Left of the gutter on the wide boxes: the data passes there.
            float right = p1.x - 6;
            const float gutter = to_screen(layout_.gutter_x, 0).x - 12;
            if ((b.kind == Kind::Cache && b.cache_level >= 3) || b.kind == Kind::Memory) right = std::min(right, gutter);
            const float y = b.kind == Kind::Memory              ? p0.y + least * 1.35f + 6
                            : b.kind == Kind::Core && !active ? p0.y + 34 * zoom_ - 3   // in its title, and out at the top if need be
                                                              : p1.y - 6;
            const float room = std::min(w, right - p0.x) - pad;
            const auto number = step - path.begin() + 1;
            if (right - p0.x > 24) badges.push_back([=] { badge(ImVec2(right, y), std::to_string(number), served ? "found here" : "not here", served, room); });
        }
    }
    for (const auto& draw : badges) draw();

    // The data travelling: from where it was found to the core. It keeps to the gutter beside the
    // core and, inside it, to the gap between the two L1: no label is in its way.
    const int core_box = layout_.core_box(core);
    std::vector<ImVec2> w;   // map units
    const char* from_name = "";
    if (core_box >= 0 && (!path.empty() || refused)) {
        const Rect& c = layout_.boxes[size_t(core_box)].rect;
        const float title_y = c.y + 18, gx = layout_.gutter_x;
        if (refused) {
            const Rect& no = layout_.nowhere;
            const float between = layout_.boxes[size_t(ram)].rect.y - 24;
            w = {ImVec2(c.right(), title_y), ImVec2(gx, title_y), ImVec2(gx, between), ImVec2(no.cx(), between), ImVec2(no.cx(), no.y)};
        } else {
            const MapBox& b = layout_.boxes[size_t(served_box)];
            from_name = out.level == Level::OtherCore ? "another core" : level_name(out.level);
            if (b.kind == Kind::Core) {
                w = {ImVec2(b.rect.x, title_y), ImVec2(c.right(), title_y)};
                if (b.rect.x < c.x) w = {ImVec2(b.rect.right(), title_y), ImVec2(c.x, title_y)};
            } else if (b.kind == Kind::Memory || b.cache_level >= 3) {
                w = {ImVec2(gx, b.rect.y), ImVec2(gx, title_y), ImVec2(c.right(), title_y)};
            } else {
                const float gap_x = c.cx();   // between L1 data and L1 code
                if (b.cache_level == 1) w = {ImVec2(b.rect.cx() < gap_x ? b.rect.right() : b.rect.x, b.rect.y + 20), ImVec2(gap_x, b.rect.y + 20), ImVec2(gap_x, c.y + 24)};
                else w = {ImVec2(gap_x, b.rect.y), ImVec2(gap_x, c.y + 24)};
            }
        }
    }
    // The bus between the processor and RAM is there even when nothing travels on it.
    if (ram >= 0 && core_box >= 0) {
        float bottom = 0;
        for (const auto& b : layout_.boxes)
            if (b.kind == Kind::Package) bottom = std::max(bottom, b.rect.bottom());
        ImVec2 a = to_screen(layout_.gutter_x, bottom), z = to_screen(layout_.gutter_x, layout_.boxes[size_t(ram)].rect.y);
        if (out.level != Level::Ram) dl->AddLine(a, z, kLineStrong, 3);
        const float px = std::max(least, em * 0.85f * zoom_ / ImGui::GetStyle().FontScaleDpi);
        if (z.y - a.y > px * 1.4f && px < em * 2) dl->AddText(fonts().ui, px, ImVec2(a.x - text_size("memory bus", px).x - px, (a.y + z.y - px) / 2 - 1), kDim, "memory bus");
    }
    std::vector<ImVec2> pts;
    for (const ImVec2& p : w) pts.push_back(to_screen(p.x, p.y));
    if (pts.size() >= 2 && refused) {
        dashed_line(dl, pts, kError, 2);
        const ImVec2 a = to_screen(layout_.nowhere.x, layout_.nowhere.y), z = to_screen(layout_.nowhere.right(), layout_.nowhere.bottom());
        draw_icon(dl, Icon::Down, ImVec2(pts.back().x, pts.back().y - 5), em * 0.8f, kError);
        dl->AddRectFilled(a, z, kBg);
        dashed_rect(dl, a, z, kError, 2);
        const MemoryMap mm = r_.trace().memory_at(cur_);
        const float room = z.x - a.x - em;
        draw_icon(dl, Icon::Cross, ImVec2(a.x + em * 1.1f, a.y + em * 1.2f), em * 0.8f, kError);
        std::string address = "address " + (ref.addr < 4096 ? std::to_string(ref.addr) : hex(ref.addr));
        if (text_size(address, least, true).x > room - em * 1.2f) address = hex(ref.addr);
        dl->AddText(fonts().bold, least, ImVec2(a.x + em * 1.9f, a.y + em * 0.75f), kErrorText, address.c_str());
        ImGui::SetCursorScreenPos(ImVec2(a.x + em * 0.6f, a.y + em * 2.1f));
        const std::string why = mm.find(ref.addr) ? "not allowed here" : ref.addr < 4096 && room > em * 7 ? "no memory here: a null pointer" : "no memory here";
        ImGui::PushClipRect(a, z, true);
        flow({{why}}, kSmall, room);
        ImGui::PopClipRect();
    } else if (pts.size() >= 2) {
        const float thick = std::clamp(4 * zoom_, 3.0f, 5.0f);
        for (size_t k = 0; k + 1 < pts.size(); ++k) dl->AddLine(pts[k], pts[k + 1], found_color, thick);
        const ImVec2 tip = pts.back(), before = pts[pts.size() - 2];
        const bool up = std::abs(tip.x - before.x) < 0.5f;
        const float s = std::clamp(10 * zoom_, 9.0f, 16.0f);
        if (up) dl->AddTriangleFilled(ImVec2(tip.x, tip.y - s * 0.5f), ImVec2(tip.x - s * 0.6f, tip.y + s * 0.5f), ImVec2(tip.x + s * 0.6f, tip.y + s * 0.5f), found_color);
        else draw_icon(dl, tip.x < before.x ? Icon::Left : Icon::Right, ImVec2(tip.x, tip.y), s * 1.3f, found_color);
        // The data itself, at the same speed all along.
        float length = 0;
        for (size_t k = 0; k + 1 < pts.size(); ++k) length += std::abs(pts[k + 1].x - pts[k].x) + std::abs(pts[k + 1].y - pts[k].y);
        const double dur = playing_ ? std::min(0.5, 0.9 / speed_) : 0.6;
        const double t = std::clamp((ImGui::GetTime() - changed_at_) / dur, 0.0, 1.0);
        float left = length * float(t);
        for (size_t k = 0; k + 1 < pts.size() && t < 1; ++k) {
            const float len = std::abs(pts[k + 1].x - pts[k].x) + std::abs(pts[k + 1].y - pts[k].y);
            if (left <= len && len > 0) {
                const float u = left / len;
                const ImVec2 p(pts[k].x + (pts[k + 1].x - pts[k].x) * u, pts[k].y + (pts[k + 1].y - pts[k].y) * u);
                draw_icon(dl, Icon::Square, p, s * 1.5f, kText);
                draw_icon(dl, Icon::Square, p, s * 1.5f - 4, found_color);
                break;
            }
            left -= len;
        }
    }
    // From the panel under the map to the TLB it is about, along the left margin.
    if (show_walk_ && tlb1 >= 0 && core_box >= 0) {
        const Rect& t = layout_.boxes[size_t(tlb1)].rect;
        const Rect& c = layout_.boxes[size_t(core_box)].rect;
        const float lane = (c.x - 7 > 0) ? c.x - 7 : 0;
        const bool second = t.x > c.cx();   // the TLB for code: under the first row, then left
        std::vector<ImVec2> l = {to_screen(t.x, t.cy()), to_screen(lane, t.cy()), ImVec2(to_screen(lane, 0).x, end.y)};
        if (second) l = {to_screen(t.x + 10, t.bottom()), to_screen(t.x + 10, t.bottom() + 3), to_screen(lane, t.bottom() + 3), ImVec2(to_screen(lane, 0).x, end.y)};
        for (size_t k = 0; k + 1 < l.size(); ++k) dl->AddLine(l[k], l[k + 1], kAccentInk, 1.5f);
    }
    dl->PopClipRect();

    // The ends of the path that are out of sight: where they are, and a click goes there.
    if (pts.size() >= 2 && !refused) {
        auto off = [&](ImVec2 p) { return p.x < origin.x || p.y < origin.y || p.x > end.x || p.y > end.y; };
        auto marker = [&](const char* id, ImVec2 p, const Place& to, const std::string& text) {
            if (!off(p)) return;
            const char* arrow = p.y > end.y ? "↓ " : p.y < origin.y ? "↑ " : p.x < origin.x ? "← " : "→ ";
            const std::string label = arrow + text;
            const float bw = button_width(label.c_str()), bh = em * 1.9f;
            ImVec2 at(std::clamp(p.x + (p.x + bw + 20 < end.x ? 10 : -bw / 2), origin.x + 8, end.x - bw - 8), std::clamp(p.y - bh / 2, origin.y + 8, end.y - bh - 8));
            ImGui::SetCursorScreenPos(at);
            if (button((label + "##" + id).c_str(), {.size = {bw, bh}})) look_at(to);
            ImGui::GetWindowDrawList()->AddRect(at, ImVec2(at.x + bw, at.y + bh), found_color, 0, 2.0f);
            ImGui::SetItemTooltip("Go there");
        };
        marker("from", pts.front(), place_of(layout_.boxes[size_t(served_box)]), std::string("from ") + from_name);
        marker("to", pts.back(), {Kind::Core, core}, "to core " + std::to_string(core));
    }

    // Pointing at a box, and clicking to look inside.
    if (hovered >= 0 && over) {
        const MapBox& b = layout_.boxes[size_t(hovered)];
        const Place to = place_of(b);
        const bool opens = to.kind != Kind::System && !(to.kind == place_.kind && to.level == place_.level && to.core == place_.core && to.type == place_.type && fit_);
        if (opens || over_walked) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (!hover_inside_ && b.kind != Kind::Package) {
            ImGui::BeginTooltip();
            ImGui::TextUnformatted(over_walked ? "How the address was found" : (b.label + (b.detail.empty() ? "" : " · " + b.detail)).c_str());
            if (!over_walked && !b.more.empty()) ImGui::TextDisabled("%s", b.more.c_str());
            if (opens && !over_walked) ImGui::TextUnformatted("Click to look inside");
            ImGui::EndTooltip();
        }
        if (released && !dragged_ && !ImGui::IsMouseReleased(ImGuiMouseButton_Middle)) {
            if (over_walked) show_walk_ = true;
            else if (opens) look_at(to);
        }
    }
    ImGui::SetCursorScreenPos(origin);   // whatever was put on it, the canvas is what takes the room
    ImGui::Dummy(size);
}

}  // namespace viewer
