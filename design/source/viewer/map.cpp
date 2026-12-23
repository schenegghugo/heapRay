// heapray-view: the map of the machine. Boxes from heapray/map_layout.hpp; zooming into one shows
// what it holds at this step.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "style.hpp"
#include "ui.hpp"

namespace viewer {

using namespace heapray;

// ---- the map ---------------------------------------------------------------------------------

void Ui::fit_map(const Rect& world, ImVec2 canvas) {
    float margin = 20;
    zoom_ = std::min((canvas.x - 2 * margin) / std::max(world.w, 1.0f), (canvas.y - 2 * margin) / std::max(world.h, 1.0f));
    zoom_ = std::clamp(zoom_, 0.05f, 40.0f);
    cam_ = ImVec2(world.x - (canvas.x / zoom_ - world.w) / 2, world.y - (canvas.y / zoom_ - world.h) / 2);
}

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
                col = IM_COL32(34, 38, 46, 255);
            } else {
                // Recent lines brighter; dirty (changed, not yet written back) lines purple.
                float fill = float(valid) / float(s1 - s0);
                float age = newest ? float(newest - stamp) / float(std::max<uint64_t>(newest, 1)) : 1;
                int bright = int(90 + 120 * std::pow(1 - std::min(age * 8, 1.0f), 2.0f));
                col = dirty ? IM_COL32(int(bright * 0.85f), int(bright * 0.45f), bright, int(120 + 135 * fill))
                            : IM_COL32(int(bright * 0.35f), int(bright * 0.6f), bright, int(120 + 135 * fill));
            }
            dl->AddRectFilled(a, b, col);
            if (here) dl->AddRect(ImVec2(a.x - 1, a.y - 1), ImVec2(b.x + 1, b.y + 1), IM_COL32(255, 255, 255, 255), 0.0f, 2.0f);
        }
        if (auto [s0, s1, way] = cell(c, 0); !wrap && cur_set && *cur_set >= s0 && *cur_set < s1)
            dl->AddRect(ImVec2(p0.x + float(c) * cw - 1, p0.y - 1), ImVec2(p0.x + float(c + 1) * cw + 1, p1.y + 1), IM_COL32(255, 255, 255, 140));
    }
    // Hover: which line is that.
    ImVec2 m = ImGui::GetIO().MousePos;
    if (ImGui::IsWindowHovered() && m.x >= p0.x && m.x < p1.x && m.y >= p0.y && m.y < p1.y) {
        auto [s0, s1, way] = cell(std::min(cols - 1, uint32_t((m.x - p0.x) / cw)), std::min(rows - 1, uint32_t((m.y - p0.y) / ch)));
        if (way >= ways) return;
        ImGui::BeginTooltip();
        if (s1 - s0 == 1) {
            const CacheLine& l = lines[size_t(s0) * ways + way];
            if (wrap) ImGui::Text("%s, entry %u", box.label.c_str(), way);
            else ImGui::Text("%s, set %u, way %u", box.label.c_str(), s0, way);
            if (l.valid && d.tlb) {
                ImGui::Text("knows where the page at %s is in RAM", hex(l.vline).c_str());
                std::string name = name_of_line(l.vline, d.line);
                if (!name.empty()) ImGui::Text("that page holds %s", name.c_str());
            } else if (l.valid) {
                ImGui::Text("holds the 64 bytes at %s%s", hex(l.vline).c_str(), l.dirty ? ", changed (dirty)" : "");
                std::string name = name_of_line(l.vline, d.line);
                if (!name.empty()) ImGui::Text("part of %s", name.c_str());
            } else {
                ImGui::TextUnformatted("empty");
            }
        } else {
            uint32_t valid = 0;
            for (uint32_t s = s0; s < s1; ++s) valid += lines[size_t(s) * ways + way].valid;
            ImGui::Text("%s, sets %u to %u, way %u: %u of %u in use", box.label.c_str(), s0, s1 - 1, way, valid, s1 - s0);
            ImGui::TextDisabled("zoom in to see them one by one");
        }
        ImGui::EndTooltip();
    }
}

void Ui::draw_ram_regions(ImDrawList* dl, ImVec2 p0, ImVec2 p1) {
    // The program's memory, one row per mapping (consecutive pieces of the same file merged).
    MemoryMap mm = r_.trace().memory_at(cur_);
    struct Row {
        std::string name;
        RegionKind kind;
        uint64_t base, end;
        uint32_t prot;
    };
    std::vector<Row> rows;
    for (const auto& reg : mm.regions()) {
        std::string name = reg.path.empty() ? (reg.kind == RegionKind::Heap ? "[heap]" : "anonymous") : base_name(reg.path);
        if (!rows.empty() && rows.back().name == name && rows.back().end == reg.base && rows.back().prot == reg.prot) {
            rows.back().end = reg.end();
        } else {
            rows.push_back({name, reg.kind, reg.base, reg.end(), reg.prot});
        }
    }
    const TraceRef& ref = r_.trace().refs[cur_];
    float rh = std::max(12.0f, std::min(22.0f, (p1.y - p0.y) / std::max<float>(1, float(rows.size()))));
    size_t max_rows = size_t((p1.y - p0.y) / rh);
    // Keep the rows around the current access when they do not all fit.
    size_t first = 0;
    for (size_t i = 0; i < rows.size(); ++i)
        if (ref.addr >= rows[i].base && ref.addr < rows[i].end && i >= max_rows) first = i - max_rows / 2;
    ImFont* font = ImGui::GetFont();
    float fs = std::min(rh * 0.8f, ImGui::GetFontSize());
    for (size_t k = 0; k < max_rows && first + k < rows.size(); ++k) {
        const Row& row = rows[first + k];
        float y = p0.y + float(k) * rh;
        bool hit = ref.addr >= row.base && ref.addr < row.end;
        ImU32 bg = row.kind == RegionKind::Stack  ? IM_COL32(60, 70, 110, 255)
                   : row.kind == RegionKind::Heap ? IM_COL32(70, 100, 70, 255)
                   : (row.prot & 4)               ? IM_COL32(90, 70, 60, 255)
                                                  : IM_COL32(56, 62, 74, 255);
        dl->AddRectFilled(ImVec2(p0.x, y), ImVec2(p1.x, y + rh - 1), bg, 2);
        if (hit) dl->AddRect(ImVec2(p0.x - 1, y - 1), ImVec2(p1.x + 1, y + rh), level_color(r_.outcome(cur_).level), 2.0f, 2.0f);
        char perm[4] = {row.prot & 1 ? 'r' : '-', row.prot & 2 ? 'w' : '-', row.prot & 4 ? 'x' : '-', 0};
        const char* role = row.kind == RegionKind::Stack ? "  stack: locals, return addresses"
                           : row.kind == RegionKind::Heap ? "  heap: malloc and new"
                           : (row.prot & 4)               ? "  code"
                           : (row.prot & 2)               ? "  data"
                                                          : "  read-only data";
        std::string text = row.name + "  " + perm + role;
        dl->PushClipRect(ImVec2(p0.x, y), ImVec2(p1.x, y + rh), true);
        dl->AddText(font, fs, ImVec2(p0.x + 4, y + (rh - fs) / 2), hit ? kText : kDim, text.c_str());
        dl->PopClipRect();
    }
}

// What a piece of the program's memory is for, in words, and its colour.
static const char* role_of(RegionKind kind, uint32_t prot) {
    return kind == RegionKind::Stack ? "stack" : kind == RegionKind::Heap ? "heap" : prot & 4 ? "code" : prot & 2 ? "data" : "read-only data";
}
static ImU32 page_color(RegionKind kind, uint32_t prot) {
    return kind == RegionKind::Stack  ? IM_COL32(104, 124, 200, 255)
           : kind == RegionKind::Heap ? IM_COL32(104, 168, 104, 255)
           : prot & 4                 ? IM_COL32(176, 128, 100, 255)
                                      : IM_COL32(112, 124, 146, 255);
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
    MemoryMap mm = r_.trace().memory_at(cur_);
    const auto& modules = r_.trace().modules;
    const std::string exe = modules.empty() ? "" : modules.front().path;
    std::vector<Group> groups;
    const MemoryRegion* reg = nullptr;
    size_t last = 0;
    for (uint64_t p : pages) {
        bool same = reg && p >= reg->base && p < reg->end();
        if (!same) {
            reg = mm.find(p);
            std::string name;
            int order;
            if (!reg) name = "given back to the system", order = 4;
            else if (reg->kind == RegionKind::Stack) name = "stack", order = 1;
            else if (reg->kind == RegionKind::Heap) name = "heap", order = 2;
            else if (reg->path.empty() || reg->path[0] == '[') name = "big blocks, other data", order = 3;
            else name = base_name(reg->path), order = reg->path == exe ? 0 : 5;
            auto it = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.name == name; });
            last = size_t(it - groups.begin());
            if (it == groups.end()) groups.push_back({name, order, {}});
        }
        groups[last].pages.push_back({p, reg ? reg->kind : RegionKind::Anon, reg ? reg->prot : 0});
    }
    std::stable_sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return a.order < b.order; });
    const TraceRef& ref = r_.trace().refs[cur_];
    const uint64_t here = ref.addr >> 12 << 12;
    ImFont* font = ui_font_;
    const float fs = std::clamp(10 * zoom_, 10.0f, 16.0f);
    std::string head = commas(pages.size()) + (pages.size() == 1 ? " page" : " pages") + " of 4 KiB used so far";
    if (const std::string& what = r_.what(cur_); !what.empty() && what != "?") head += "; this step: " + what;
    dl->AddText(font, fs, p0, kDim, head.c_str());
    p0.y += fs * 1.5f;

    // The biggest cells that fit; names on the left, cells on the right.
    const float name_w = (p1.x - p0.x) * 0.36f, room = p1.x - p0.x - name_w;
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
            dl->AddRectFilled(a, b, page_color(kind, prot), cell > 8 ? 2.0f : 0.0f);
            if (f && f->size && f->addr < p + 4096 && p < f->addr + f->size) dl->AddRect(a, b, kFollow, 2.0f, 2.0f);
            if (p == here) dl->AddRect(ImVec2(a.x - 2, a.y - 2), ImVec2(b.x + 2, b.y + 2), IM_COL32(255, 255, 255, 255), 2.0f, 2.0f);
            if (ImGui::IsWindowHovered() && mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y) {
                ImGui::BeginTooltip();
                ImGui::Text("%s, %s: the page at %s", g.name.c_str(), role_of(kind, prot), hex(p).c_str());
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

// How this step's address was translated: cut into its parts, table after table.
void Ui::draw_walk_panel(ImVec2 origin, ImVec2 size) {
    const float em = ImGui::GetFontSize();
    ImVec2 panel(std::min(size.x - 20, em * 44), em * 16.5f);
    if (panel.x < em * 20 || panel.y > size.y - em * 4) return;
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 10, origin.y + em * 2.2f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(28, 31, 38, 248));
    ImGui::BeginChild("walk", panel, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    const TraceRef& ref = r_.trace().refs[cur_];
    const TlbResult tlb = r_.outcome(cur_).tlb;
    auto walks = r_.walks_at(cur_);
    auto lat = r_.latencies();
    ImGui::TextUnformatted("From the program's address to the place in RAM");
    ImGui::SameLine(panel.x - em * 4);
    if (ImGui::SmallButton("close")) show_walk_ = false;

    uint64_t addr = ref.addr;
    if (!walks.empty() && walks[0].vpage != addr >> 12 << 12) addr = walks[0].vpage;   // it straddles two pages: the second one
    // An access that crashed went nowhere: the simulator does not know that.
    auto frame = refused_here() ? std::nullopt : r_.sim().frame_of(addr);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 at = ImGui::GetCursorScreenPos();
    const float gap = em * 0.6f, w = (ImGui::GetContentRegionAvail().x - 4 * gap) / 5, small = em * 0.85f;
    const ImU32 yellow = IM_COL32(255, 210, 90, 255);
    auto text = [&](float x, float y, float fs, ImU32 color, const std::string& s) {   // centred in a column
        float tw = ui_font_->CalcTextSizeA(fs, FLT_MAX, 0, s.c_str()).x;
        dl->AddText(ui_font_, fs, ImVec2(x + std::max(0.0f, (w - tw) / 2), y), color, s.c_str());
    };
    dl->AddText(at, kDim, ("virtual address " + hex(addr) + ", cut into 5 numbers:").c_str());
    const float y1 = at.y + em * 1.5f, y2 = y1 + em * 3.4f, box_h = em * 4.2f;
    int reads = 0;
    double cycles = 0;
    for (int i = 0; i < 5; ++i) {
        const float x = at.x + float(i) * (w + gap);
        const uint64_t number = i < 4 ? addr >> (39 - 9 * i) & 511 : addr & 4095;
        dl->AddRectFilled(ImVec2(x, y1), ImVec2(x + w, y1 + em * 1.7f), IM_COL32(50, 58, 74, 255), 3);
        text(x, y1 + em * 0.3f, em, yellow, std::to_string(number));
        dl->AddLine(ImVec2(x + w / 2, y1 + em * 1.7f), ImVec2(x + w / 2, y2), IM_COL32(110, 118, 134, 255), 1.5f);
        ImU32 border = IM_COL32(70, 78, 94, 255);
        std::string title = "table " + std::to_string(i + 1), line = "entry " + std::to_string(number), found;
        ImU32 found_color = kDim;
        if (i == 4) {
            title = "the page";
            line = "byte " + std::to_string(number);
            found = frame ? "in RAM" : "no access";
            if (!frame) found_color = border = level_color(Level::Ram);
        } else if (refused_here()) {
            found = "";
        } else if (walks.empty()) {
            found = "not needed";
        } else if (Level l = walks[0].entry[size_t(i)]; l == Level::None) {
            found = "remembered";
        } else {
            found = std::string("read from ") + level_name(l);
            found_color = border = level_color(l);
            ++reads;
            cycles += lat[size_t(l)];
        }
        dl->AddRectFilled(ImVec2(x, y2), ImVec2(x + w, y2 + box_h), IM_COL32(40, 46, 58, 255), 3);
        dl->AddRect(ImVec2(x, y2), ImVec2(x + w, y2 + box_h), border, 3.0f, 1.5f);
        text(x, y2 + em * 0.3f, em, kText, title);
        text(x, y2 + em * 1.6f, small, kDim, line);
        text(x, y2 + em * 2.8f, small, found_color, found);
        if (i < 4) {   // each entry says where the next table is
            float ay = y2 + box_h / 2, ax = x + w + gap;
            dl->AddLine(ImVec2(x + w, ay), ImVec2(ax, ay), IM_COL32(150, 156, 170, 255), 1.5f);
            dl->AddTriangleFilled(ImVec2(ax - 5, ay - 4), ImVec2(ax - 5, ay + 4), ImVec2(ax, ay), IM_COL32(150, 156, 170, 255));
        }
    }
    ImGui::Dummy(ImVec2(1, y2 + box_h - at.y + em * 0.3f));
    ImGui::PushTextWrapPos(0);
    if (frame)
        ImGui::Text("Place in RAM: page %s + byte %u = %s (simulated)", commas(*frame).c_str(), unsigned(addr & 4095), hex(*frame << 12 | (addr & 4095)).c_str());
    if (refused_here()) {
        ImGui::TextUnformatted("The tables have no page that this access may use: that is how the CPU notices the mistake.");
    } else if (walks.empty()) {
        ImGui::TextDisabled("%s", tlb == TlbResult::None ? "Not simulated for this step."
                                  : tlb == TlbResult::L1 ? "The L1 TLB remembered this page, so the CPU read none of the tables. Step by 'page walk' to see one."
                                                         : "The L2 TLB remembered this page, so the CPU read none of the tables. Step by 'page walk' to see one.");
    } else {
        ImGui::Text("%d extra read%s before the access itself: about %.0f cycles.", reads, reads == 1 ? "" : "s", cycles);
        ImGui::TextDisabled("%s%s", reads < 4 ? "'Remembered': the CPU keeps the first tables' recent entries in a small cache. " : "",
                            walks.size() > 1 ? "This access straddles two pages: the second needed a walk too." : "The TLB now remembers this page.");
    }
    ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

int Ui::part_box() const {
    auto kind = [&](Kind k) {
        for (size_t i = 0; i < layout_.boxes.size(); ++i)
            if (layout_.boxes[i].kind == k && layout_.boxes[i].core <= 0) return int(i);
        return -1;
    };
    if (focus_ == "core0") return kind(Kind::Core);
    if (focus_ == "L1d") return layout_.cache_box(0, 1);
    if (focus_ == "L2") return layout_.cache_box(0, 2);
    if (focus_ == "L3") return layout_.cache_box(0, 3);
    if (focus_ == "ram") return layout_.ram_box();
    if (focus_ == "tlb") return kind(Kind::Tlb);
    if (focus_ == "dimm") return kind(Kind::Dimm);
    return -1;
}

void Ui::draw_map() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImVec2 size = ImGui::GetContentRegionAvail();
    if (size.x < 50 || size.y < 50) return;
    ImGui::InvisibleButton("canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    ImGuiIO& io = ImGui::GetIO();

    const ImVec2 clear(size.x, size.y - ImGui::GetFontSize() * 2);   // above the legend
    if (!fitted_) {
        fit_map(layout_.bounds, clear);
        // Focus on one part at start (screenshots): all the parts of its kind for TLBs and sticks.
        if (int b = part_box(); b >= 0) {
            const MapBox& part = layout_.boxes[size_t(b)];
            Rect rect = part.rect;
            for (const MapBox& o : layout_.boxes) {
                if (o.kind != part.kind || o.core != part.core || (part.kind != Kind::Tlb && part.kind != Kind::Dimm)) continue;
                rect.w = std::max(rect.right(), o.rect.right()) - rect.x;
                rect.h = std::max(rect.bottom(), o.rect.bottom()) - rect.y;
            }
            fit_map(rect, clear);
            if (zoom_ < part.detail_zoom) {   // close enough to see inside, from its top left
                zoom_ = part.detail_zoom;
                cam_ = ImVec2(rect.x - 10 / zoom_, rect.y - 10 / zoom_);
            }
        }
        show_walk_ |= focus_ == "walk";
        fitted_ = true;
    }
    // Pan by dragging, zoom with the wheel around the mouse.
    if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(ImGuiMouseButton_Left) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle))) {
        cam_.x -= io.MouseDelta.x / zoom_;
        cam_.y -= io.MouseDelta.y / zoom_;
    }
    if (ImGui::IsItemHovered() && io.MouseWheel != 0) {
        ImVec2 m(io.MousePos.x - origin.x, io.MousePos.y - origin.y);
        ImVec2 world(cam_.x + m.x / zoom_, cam_.y + m.y / zoom_);
        zoom_ = std::clamp(zoom_ * std::pow(1.2f, io.MouseWheel), 0.05f, 60.0f);
        cam_ = ImVec2(world.x - m.x / zoom_, world.y - m.y / zoom_);
    }
    auto to_screen = [&](float x, float y) { return ImVec2(origin.x + (x - cam_.x) * zoom_, origin.y + (y - cam_.y) * zoom_); };

    dl->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    dl->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(22, 24, 29, 255));

    // What this step did.
    const TraceRef& ref = r_.trace().refs[cur_];
    Outcome out = refused_here() ? Outcome{} : r_.outcome(cur_);
    int core = r_.sim().core_of(ref.tid);
    bool ifetch = ref.kind == RefKind::Instr;
    // The boxes the access went through, from L1 down to where it was found.
    std::vector<int> path;
    int served_box = -1;
    if (core >= 0 && out.level != Level::None) {
        int lvl_end = out.level == Level::Ram ? 4 : out.level == Level::OtherCore ? 3 : int(out.level) + 1;
        for (int lvl = 1; lvl <= lvl_end; ++lvl) {
            int b = layout_.cache_box(core, lvl, ifetch && lvl == 1);
            if (b >= 0) path.push_back(b);
        }
        if (!path.empty()) served_box = path.back();
    }

    // The TLBs it looked in, and the stick of memory.
    int tlb1 = core >= 0 && out.tlb != TlbResult::None ? layout_.tlb_box(core, 1, ifetch) : -1;
    int tlb2 = tlb1 >= 0 && out.tlb != TlbResult::L1 ? layout_.tlb_box(core, 2, ifetch) : -1;
    int stick = -1;
    if (out.level == Level::Ram)
        if (auto frame = r_.sim().frame_of(ref.addr)) stick = layout_.illustrated_dimm(*frame << 12 | (ref.addr & 4095));

    // Followed variable: which caches hold its lines now.
    std::vector<int> follow_boxes;
    if (follow_ != kNone) {
        const Followed& f = r_.followed()[follow_];
        const auto& descs = r_.sim().caches();
        for (const auto& d : descs) {
            if (d.tlb || d.component == kNoParent) continue;
            bool held = false;
            for (uint64_t a = f.addr >> 6 << 6; a < f.addr + std::max<uint64_t>(f.size, 1) && a < f.addr + 64 * 64 && !held; a += 64)
                held = r_.sim().holds(d.id, a);
            if (held) {
                int b = layout_.box_of(d.component);
                if (b >= 0) follow_boxes.push_back(b);
            }
        }
    }

    // The memory bus between the package and RAM.
    int ram = layout_.ram_box();
    if (ram >= 0 && !layout_.boxes.empty()) {
        const Rect& pk = layout_.boxes[0].rect;
        const Rect& rm = layout_.boxes[size_t(ram)].rect;
        ImVec2 a = to_screen(rm.cx(), pk.bottom()), b = to_screen(rm.cx(), rm.y);
        bool active = out.level == Level::Ram;
        dl->AddLine(a, b, active ? level_color(Level::Ram) : IM_COL32(70, 76, 90, 255), std::max(2.0f, 8 * zoom_));
        dl->AddText(ui_font_, std::clamp(13 * zoom_, 9.0f, 20.0f), ImVec2(a.x + 10 * zoom_ + 4, (a.y + b.y) / 2 - 7 * zoom_), kDim,
                    "memory bus");
    }

    const auto& descs = r_.sim().caches();
    for (size_t i = 0; i < layout_.boxes.size(); ++i) {
        const MapBox& b = layout_.boxes[i];
        ImVec2 p0 = to_screen(b.rect.x, b.rect.y), p1 = to_screen(b.rect.right(), b.rect.bottom());
        if (p1.x < origin.x || p1.y < origin.y || p0.x > origin.x + size.x || p0.y > origin.y + size.y) continue;
        ImU32 bg = b.kind == Kind::Package  ? IM_COL32(32, 36, 44, 255)
                   : b.kind == Kind::Core   ? IM_COL32(42, 48, 60, 255)
                   : b.kind == Kind::Cache  ? IM_COL32(50, 58, 74, 255)
                   : b.kind == Kind::Memory ? IM_COL32(46, 54, 68, 255)
                   : b.kind == Kind::Dimm   ? (b.component == kNoParent ? IM_COL32(46, 54, 68, 255) : IM_COL32(38, 66, 56, 255))
                   : b.kind == Kind::Tlb    ? IM_COL32(58, 54, 74, 255)
                                            : IM_COL32(40, 44, 52, 255);
        bool active_core = b.kind == Kind::Core && b.core == core;
        if (active_core) bg = IM_COL32(50, 60, 82, 255);
        float round = std::min(6 * zoom_, 8.0f);
        dl->AddRectFilled(p0, p1, bg, round);
        // On the access path: missed here (thin red), or found here (thick, level colour).
        auto on_path = std::find(path.begin(), path.end(), int(i));
        if (on_path != path.end()) {
            if (int(i) == served_box) {
                dl->AddRectFilled(p0, p1, level_color(out.level, 60), round);
                dl->AddRect(p0, p1, level_color(out.level), round, 3.0f);
            } else {
                dl->AddRect(p0, p1, IM_COL32(200, 80, 80, 200), round, 1.5f);
            }
        } else if (int(i) == tlb1 || int(i) == tlb2) {   // the page was known here, or not
            bool hit = out.tlb == (int(i) == tlb1 ? TlbResult::L1 : TlbResult::L2);
            dl->AddRect(p0, p1, hit ? level_color(int(i) == tlb1 ? Level::L1 : Level::L2) : IM_COL32(200, 80, 80, 200), round, hit ? 2.0f : 1.5f);
        } else if (int(i) == stick) {
            dl->AddRect(p0, p1, level_color(Level::Ram, 150), round, 2.0f);
        } else {
            dl->AddRect(p0, p1, active_core ? IM_COL32(110, 140, 200, 255) : IM_COL32(70, 78, 94, 255), round);
        }
        if (std::find(follow_boxes.begin(), follow_boxes.end(), int(i)) != follow_boxes.end())
            dl->AddRect(ImVec2(p0.x - 3, p0.y - 3), ImVec2(p1.x + 3, p1.y + 3), kFollow, round, 2.0f);

        // Labels: bigger boxes get the detail line too.
        bool narrow = b.kind == Kind::Tlb || b.kind == Kind::Dimm;
        float fs = std::clamp((narrow ? 10 : 15) * zoom_, 8.0f, 22.0f);
        float w = p1.x - p0.x;
        if (w > 30 && fs >= 8) {
            dl->PushClipRect(p0, p1, true);
            dl->AddText(ui_font_, fs, ImVec2(p0.x + 6, p0.y + 4), kText, b.label.c_str());
            float used = fs + 6;
            if (!b.detail.empty() && w > 120) {
                float ds = fs * 0.8f;
                dl->AddText(ui_font_, ds, ImVec2(p0.x + 6, p0.y + 4 + fs), kDim, b.detail.c_str());
                used += ds;
            }
            if (int(i) == stick && w > 160) {
                const char* note = "which stick: for illustration";
                float ns = fs * 0.8f, nw = ui_font_->CalcTextSizeA(ns, FLT_MAX, 0, note).x;
                if (nw < w * 0.6f) dl->AddText(ui_font_, ns, ImVec2(p1.x - nw - 6, p0.y + 4), kDim, note);
            }
            // Inside caches and TLBs: the sets and ways, once there is room for them.
            if ((b.kind == Kind::Cache && w > 140) || (b.kind == Kind::Tlb && zoom_ >= b.detail_zoom)) {
                for (const auto& d : descs)
                    if (d.component == b.component && d.component != kNoParent) {
                        draw_cache_grid(dl, b, ImVec2(p0.x + 6, p0.y + used + 4), ImVec2(p1.x - 6, p1.y - 6), d.id);
                        break;
                    }
            }
            if (b.kind == Kind::Memory && w > 120) {
                float bottom = p1.y - 6;   // above the sticks
                for (const MapBox& d : layout_.boxes)
                    if (d.kind == Kind::Dimm) bottom = std::min(bottom, to_screen(0, d.rect.y).y - 6);
                ImVec2 a(p0.x + 6, p0.y + used + 6), z(p1.x - 6, bottom);
                if (zoom_ >= b.detail_zoom) draw_pages(dl, a, z);
                else draw_ram_regions(dl, a, z);
            }
            dl->PopClipRect();
        }
    }

    // The data travelling: from where it was found, up the path, to the core.
    if (!path.empty() && core >= 0) {
        int core_box = -1;
        for (size_t i = 0; i < layout_.boxes.size(); ++i)
            if (layout_.boxes[i].kind == Kind::Core && layout_.boxes[i].core == core) core_box = int(i);
        // Along the wires, in map units: from RAM up the memory bus to the package, along the
        // L3 to below this core, then up through L2 and L1 to the core's registers.
        std::vector<ImVec2> w;   // world points
        const Rect* core_rect = core_box >= 0 ? &layout_.boxes[size_t(core_box)].rect : nullptr;
        float core_x = core_rect ? core_rect->cx() : 0;
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
            const MapBox& b = layout_.boxes[size_t(*it)];
            if (b.kind == Kind::Memory) {
                w.push_back(ImVec2(b.rect.cx(), b.rect.y + 20));
                w.push_back(ImVec2(b.rect.cx(), layout_.boxes[0].rect.bottom()));
            } else if (b.kind == Kind::Cache && b.cache_level >= 3) {
                if (!w.empty()) w.push_back(ImVec2(w.back().x, b.rect.cy()));
                w.push_back(ImVec2(core_x, b.rect.cy()));
            } else {
                if (!w.empty()) w.push_back(ImVec2(b.rect.cx(), w.back().y));
                w.push_back(ImVec2(b.rect.cx(), b.rect.cy()));
            }
        }
        if (core_rect) {
            ImVec2 regs(core_rect->right() - 24, core_rect->y + 12);   // the core's registers
            w.push_back(ImVec2(w.back().x, regs.y));
            w.push_back(regs);
        }
        std::vector<ImVec2> pts;
        for (const ImVec2& p : w) pts.push_back(to_screen(p.x, p.y));
        float thick = std::clamp(3 * zoom_, 2.0f, 4.0f);
        for (size_t k = 0; k + 1 < pts.size(); ++k) dl->AddLine(pts[k], pts[k + 1], level_color(out.level, 110), thick);
        double dur = playing_ ? std::min(0.5, 0.9 / speed_) : 0.6;
        float t = float(std::clamp((ImGui::GetTime() - changed_at_) / dur, 0.0, 1.0));
        float seg = t * float(pts.size() - 1);
        size_t k = std::min(pts.size() - 2, size_t(seg));
        float u = seg - float(k);
        if (pts.size() >= 2) {
            ImVec2 p(pts[k].x + (pts[k + 1].x - pts[k].x) * u, pts[k].y + (pts[k + 1].y - pts[k].y) * u);
            float radius = std::clamp(7 * zoom_, 5.0f, 10.0f);
            dl->AddCircleFilled(p, radius, level_color(out.level));
            dl->AddCircle(p, radius, IM_COL32(255, 255, 255, 220), 0, 1.5f);
        }
        if (out.tlb == TlbResult::Walk && core_box >= 0) {
            const Rect& rc = layout_.boxes[size_t(core_box)].rect;
            ImVec2 p = to_screen(rc.x + 70, rc.y + 6);
            dl->AddText(ui_font_, std::clamp(13 * zoom_, 9.0f, 18.0f), p, IM_COL32(255, 210, 90, 255), "page walk");
        }
    }

    // Legend and buttons, fixed in the corner.
    ImVec2 lp(origin.x + 10, origin.y + size.y - ImGui::GetFontSize() * 1.6f);
    dl->AddRectFilled(ImVec2(origin.x, lp.y - 6), ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(22, 24, 29, 235));
    for (Level l : {Level::L1, Level::L2, Level::L3, Level::Ram}) {
        dl->AddRectFilled(ImVec2(lp.x, lp.y + 3), ImVec2(lp.x + 12, lp.y + 15), level_color(l), 2);
        dl->AddText(ImVec2(lp.x + 16, lp.y), kText, level_name(l));
        lp.x += 30 + ImGui::CalcTextSize(level_name(l)).x;
    }
    dl->AddText(ImVec2(lp.x + 10, lp.y), kDim, "drag to move, wheel to zoom: look inside caches, TLBs and RAM");
    dl->PopClipRect();
    ImGui::SetCursorScreenPos(ImVec2(origin.x + size.x - ImGui::GetFontSize() * 4, origin.y + 6));
    if (ImGui::SmallButton("fit")) fit_map(layout_.bounds, clear);
    ImGui::SetItemTooltip("Show the whole machine");
    if (show_walk_) draw_walk_panel(origin, size);
}

}  // namespace viewer
