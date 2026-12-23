// heapray-view: the screens (Dear ImGui), on top of the Replay model.
#pragma once

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "heapray/map_layout.hpp"
#include "heapray/replay.hpp"
#include "imgui.h"
#include "keys.hpp"

namespace viewer {

enum class StepBy { Line, Instruction, Access, Slow, Walk };

struct UiOptions {
    uint64_t start_step = 0;     // 0: the first load or store of the program's own code
    std::string follow;          // select this followed variable at start
    std::string focus;           // "core0", "L1d", "L2", "L3", "tlb", "ram", "dimm": zoom the map on it at
                                 // start; "walk": show how the address was found
    bool latencies_measured = false;
};

struct Fonts {
    ImFont* ui = nullptr;        // a monospaced one: the code uses it too
    ImFont* bold = nullptr;
};
Fonts load_fonts();              // once, after Gfx::init

class Ui {
public:
    Ui(heapray::Replay& replay, const UiOptions& o);
    void frame();          // draws everything, full window
    void draw();           // the same, inside the current window (heapray-studio's Map tab), without
    void draw_status();    // this line, which goes at the bottom

    // The followed variable called `name` that is used on this source line or, failing that, the
    // program's own first one of that name, or the object used there that has a member `name`.
    // kNone if there is none.
    uint32_t find_variable(const std::string& name, const std::string& file, int line);
    void follow(uint32_t followed);   // and go to its first access
    bool go_to_function(const std::string& name);   // where it first starts; false if it never ran

    void show_step(uint64_t step) { playing_ = false, go_to(step); }
    // The helper's list, beside the variables: how to draw it, what its tab is called, and what to
    // do for a step that it can explain further.
    void set_helper(std::function<void()> draw, std::function<std::string()> label, std::function<void(const std::string& file, int line)> about) {
        draw_helper_ = std::move(draw), helper_label_ = std::move(label), about_ = std::move(about);
    }
    void show_helper() { right_tab_ = 2, lower_tab_ = 1; }
    void offer_helper() { lower_tab_ = 1; }   // only where this step stays in view

    uint64_t moves() const { return moves_; }       // how many times the step has changed

    // For the guided tour: what the reader did, and showing what it talks about.
    bool follows() const { return follow_ != heapray::kNone; }
    void follow_nothing() { follow_ = heapray::kNone; }
    bool looks_inside() const { return place_.kind != heapray::Kind::System; }   // the map is zoomed on a part
    void show_whole() { look_at({}), show_walk_ = false; }
    void show_details() { right_tab_ = 0; }
    void show_variables() { right_tab_ = 1, lower_tab_ = 0; }
    bool slow_ahead() const { return r_.find(cur_, heapray::Replay::Find::Slow, true).has_value(); }
    void go_to_start() { playing_ = false, go_to(first_useful_step()); }
    // Only this key works on the map; nullopt: none. all_keys(): as usual.
    void only_key(std::optional<Action> a) { some_keys_ = true, the_key_ = a; }
    void all_keys() { some_keys_ = false; }
    // The code was edited after this run: say so on the source, with a button that runs it again.
    // `of`, `now`: the program that ran, and the one that would run now, if it is another one.
    void set_stale(bool stale, std::function<void()> run_again, std::string of = "", std::string now = "") {
        stale_ = stale, run_again_ = std::move(run_again), run_of_ = std::move(of), run_now_ = std::move(now);
    }

private:
    // state
    heapray::Replay& r_;
    heapray::MapLayout layout_;
    bool whole_ = false;      // "Whole computer" was pressed: nothing cropped
    ImVec2 view_{0, 0};       // the size of the map on screen
    int layout_core_ = 0, layout_other_ = -1;   // the cores drawn large
    uint64_t cur_ = 0;               // the ref shown: the caches are as just after it ran
    uint64_t moves_ = 0;
    StepBy step_by_ = StepBy::Line;
    bool playing_ = false;
    float speed_ = 4;                // steps per second while playing
    double play_acc_ = 0;
    double changed_at_ = 0;          // ImGui time of the last step change, for the animation
    uint32_t follow_ = heapray::kNone;
    char filter_[64] = {};
    std::vector<bool> own_;          // followed entries that belong to the program itself
    bool latencies_measured_ = false, many_threads_ = false;
    bool stale_ = false;
    std::string run_of_, run_now_;
    std::function<void()> run_again_;
    int right_tab_ = 0;              // in a small window: this step, the variables, or the helper
    bool some_keys_ = false;         // see only_key()
    std::optional<Action> the_key_;
    int lower_tab_ = 0;              // else: the variables or the helper
    std::function<void()> draw_helper_;
    std::function<std::string()> helper_label_;
    std::function<void(const std::string&, int)> about_;

    // map camera
    ImVec2 cam_{0, 0};               // world point at the canvas's top-left
    float zoom_ = 1;
    struct Place {                   // where the map is zoomed: the whole computer, or one part
        heapray::Kind kind = heapray::Kind::System;
        int core = -1;
        uint8_t level = 0;
        heapray::CacheType type = heapray::CacheType::Unified;
    } place_;
    bool fit_ = true;                // keep place_ filling the canvas, until it is dragged or zoomed
    ImVec2 canvas_{0, 0};
    bool show_walk_ = false;         // how the address was found
    bool dragged_ = false, hover_inside_ = false;

    // source view
    size_t file_ = 0;
    std::map<std::string, std::vector<std::string>> source_cache_;
    uint32_t scrolled_to_line_ = heapray::kNone;

    // timeline: per bucket, how many loads and stores each level served
    std::vector<std::array<uint32_t, 5>> timeline_;

    void go_to(uint64_t step);
    uint64_t first_useful_step() const;
    void find_own();
    void step(bool forward);
    void step(StepBy by, bool forward);
    int other_core() const;          // whose cache gave or lost the line, when this step needed that; -1

    void draw_toolbar();
    void draw_timeline();
    void draw_source();
    void draw_map();
    void draw_details();
    void draw_verdict();             // is it normal that this step was slow?
    void draw_follow();

    // ---- map.cpp
    void relayout();
    int box_at(const Place& p) const;
    heapray::Rect rect_of(const Place& p) const;
    std::string name_of(const Place& p) const;
    Place parent_of(const Place& p) const;
    void look_at(const Place& p);
    void fit_map(const heapray::Rect& world, ImVec2 canvas);
    void draw_map_header();
    void draw_canvas(ImVec2 size);
    void draw_cache_grid(ImDrawList* dl, const heapray::MapBox& box, ImVec2 p0, ImVec2 p1, int cache_id);
    void draw_ram_regions(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float px);
    void draw_pages(ImDrawList* dl, ImVec2 p0, ImVec2 p1);   // the same memory, page by page
    float walk_height() const;
    void draw_walk(float height);
    bool refused_here() const { return cur_ + 1 == r_.size() && !r_.refused().empty(); }   // the access that crashed
    std::string name_of_line(uint64_t vline, uint32_t line_bytes) const;
    const std::vector<std::string>& source(const std::string& path);
};

}  // namespace viewer
