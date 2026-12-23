// heapray-view: the screens (Dear ImGui), on top of the Replay model.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "heapray/map_layout.hpp"
#include "heapray/replay.hpp"
#include "imgui.h"

namespace viewer {

enum class StepBy { Instruction, Access, Line, Miss, Ram, Walk };

struct UiOptions {
    uint64_t start_step = 0;
    std::string follow;          // select this followed variable at start
    std::string focus;           // "core0", "L1d", "L2", "L3", "tlb", "ram", "dimm": zoom the map on it at
                                 // start; "walk": show the page walk
    bool latencies_measured = false;
};

struct Fonts {
    ImFont* ui = nullptr;
    ImFont* mono = nullptr;
};
Fonts load_fonts(float scale);   // once, after Gfx::init

class Ui {
public:
    Ui(heapray::Replay& replay, const UiOptions& o, Fonts fonts);
    void frame();   // draws everything, full window
    void draw();    // the same, inside the current window (heapray-studio's Map tab)

    // The followed variable called `name` that is used on this source line or, failing that, the
    // program's own first one of that name, or the object used there that has a member `name`.
    // kNone if there is none.
    uint32_t find_variable(const std::string& name, const std::string& file, int line);
    void follow(uint32_t followed);   // and go to its first access

private:
    // state
    heapray::Replay& r_;
    heapray::MapLayout layout_;
    uint64_t cur_ = 0;               // the ref shown: the caches are as just after it ran
    StepBy step_by_ = StepBy::Line;
    bool playing_ = false;
    float speed_ = 4;                // steps per second while playing
    double play_acc_ = 0;
    double changed_at_ = 0;          // ImGui time of the last step change, for the animation
    uint32_t follow_ = heapray::kNone;
    char filter_[64] = {};
    std::vector<bool> own_;          // followed entries that belong to the program itself
    bool latencies_measured_ = false;
    std::string focus_;

    // map camera
    ImVec2 cam_{0, 0};               // world point at the canvas's top-left
    float zoom_ = 1;
    bool fitted_ = false;
    bool show_walk_ = false;         // the page-walk panel

    // source view
    size_t file_ = 0;
    std::map<std::string, std::vector<std::string>> source_cache_;
    uint32_t scrolled_to_line_ = heapray::kNone;

    // timeline
    std::vector<uint8_t> timeline_;   // worst level per pixel column
    int timeline_width_ = 0;

    // fonts
    ImFont* ui_font_ = nullptr;
    ImFont* mono_font_ = nullptr;

    void go_to(uint64_t step);
    void find_own();
    void step(bool forward);

    void draw_toolbar();
    void draw_timeline();
    void draw_source();
    void draw_map();
    void draw_details();
    void draw_follow();
    void draw_status();

    void fit_map(const heapray::Rect& world, ImVec2 canvas);
    void draw_cache_grid(ImDrawList* dl, const heapray::MapBox& box, ImVec2 p0, ImVec2 p1, int cache_id);
    void draw_ram_regions(ImDrawList* dl, ImVec2 p0, ImVec2 p1);
    void draw_pages(ImDrawList* dl, ImVec2 p0, ImVec2 p1);   // the same memory, page by page
    void draw_walk_panel(ImVec2 origin, ImVec2 size);
    int part_box() const;            // the box that focus_ names, -1 if none
    bool refused_here() const { return cur_ + 1 == r_.size() && !r_.refused().empty(); }   // the access that crashed
    std::string name_of_line(uint64_t vline, uint32_t line_bytes) const;
    const std::vector<std::string>& source(const std::string& path);
};

}  // namespace viewer
