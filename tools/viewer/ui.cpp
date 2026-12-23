// heapray-view: the screens. Layout of the window:
//
//   step bar (back, the step, next, play, what one step is, next slow access)
//   timeline (the whole run), and how many loads and stores each level served so far
//   ┌ source ──────┬ map of the machine ───────────────┬ this step ─────┐
//   │ your code,   │ cores, caches, RAM; the access    │ what happened  │
//   │ current line │ travels from where it was found   ├ variables ─────┤
//   │              │ to the core; click to look inside │                │
//   │              ├ how the address was found ────────┤                │
//   └──────────────┴───────────────────────────────────┴────────────────┘
//   status (the waiting so far)
#include "ui.hpp"
#include "keys.hpp"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <utility>

#include "imgui_internal.h"   // SetKeyOwner
#include "style.hpp"
#include "widgets.hpp"

namespace viewer {

using namespace heapray;

namespace {

// A header of the compiler or of an installed library, not of the program.
bool is_system_file(const std::string& path) {
    return path.rfind("/usr/", 0) == 0 || path.find("/include/c++/") != std::string::npos || path.find("/lib/gcc/") != std::string::npos;
}

const std::vector<std::pair<StepBy, const char*>> kStepBy = {{StepBy::Line, "line"},
                                                             {StepBy::Instruction, "instruction"},
                                                             {StepBy::Access, "memory access"},
                                                             {StepBy::Slow, "slow access"},
                                                             {StepBy::Walk, "page walk"}};
const char* kStepByHelp = "line: one line of your code at a time\n"
                          "instruction: one machine instruction\n"
                          "memory access: the next time memory is read or written\n"
                          "slow access: the next one that had to leave the core, to the L3 or RAM\n"
                          "page walk: the next time the CPU had to look up where a page is in RAM";

void follow_color_note(ImDrawList* dl, ImVec2 p, float em) { dl->AddRectFilled(ImVec2(p.x, p.y + em * 0.3f), ImVec2(p.x + 4, p.y + em * 1.1f), kFollow); }

// "main()" from "main", "twice()" from "twice(double)".
std::string called(const std::string& fn) { return fn.empty() ? "code without a name" : fn.substr(0, fn.find_first_of("(<", fn.rfind("operator", 0) == 0 ? 10 : 1)) + "()"; }

}  // namespace

Ui::Ui(Replay& replay, const UiOptions& o) : r_(replay), layout_(layout_machine(replay.machine())) {
    // Read the sources now: the map shows the code that ran, even if the file is edited later.
    for (const auto& f : r_.files()) source(f);
    latencies_measured_ = o.latencies_measured;
    for (uint64_t i = 1; i < r_.size() && !many_threads_; ++i) many_threads_ = r_.trace().refs[i].tid != r_.trace().refs[0].tid;
    if (!o.follow.empty())
        for (uint32_t i = 0; i < r_.followed().size(); ++i)
            if (r_.followed()[i].name == o.follow) { follow_ = i; break; }
    go_to(o.start_step ? o.start_step : first_useful_step());
    moves_ = 0;
    relayout();

    const std::string& f = o.focus;
    const int core = layout_core_;
    if (f == "core0") look_at({Kind::Core, core});
    else if (f == "L1d") look_at({Kind::Cache, core, 1, CacheType::Data});
    else if (f == "L2") look_at({Kind::Cache, core, 2});
    else if (f == "L3") look_at({Kind::Cache, -1, 3});
    else if (f == "tlb") look_at({Kind::Tlb, core});
    else if (f == "ram") look_at({Kind::Memory});
    else if (f == "dimm") look_at({Kind::Dimm});
    else if (f == "walk") show_walk_ = true;
}

// ---- stepping --------------------------------------------------------------------------------

// The first load or store of a variable in the program's own code: something to see at once.
uint64_t Ui::first_useful_step() const {
    uint64_t access = r_.size(), line = r_.size();
    for (uint64_t i = 0; i < r_.size(); ++i) {
        uint32_t id = r_.line_id(i);
        if (id == kNone || is_system_file(r_.lines()[id].file)) continue;
        line = std::min(line, i);
        if (r_.trace().refs[i].kind == RefKind::Instr) continue;
        if (r_.followed_id(i) != kNone) return i;
        access = std::min(access, i);
    }
    return access < r_.size() ? access : line < r_.size() ? line : 0;
}

void Ui::go_to(uint64_t step) {
    if (r_.size() == 0) return;
    cur_ = std::min<uint64_t>(step, r_.size() - 1);
    r_.seek(cur_ + 1);   // the caches as just after this step
    ++moves_;
    changed_at_ = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0;
}

void Ui::step(bool forward) { step(step_by_, forward); }

void Ui::step(StepBy by, bool forward) {
    std::optional<uint64_t> next;
    switch (by) {
    case StepBy::Instruction:
        if (forward ? cur_ + 1 < r_.size() : cur_ > 0) next = forward ? cur_ + 1 : cur_ - 1;
        break;
    case StepBy::Access: next = r_.find(cur_, Replay::Find::Access, forward); break;
    case StepBy::Line: next = r_.find(cur_, Replay::Find::NextLine, forward); break;
    case StepBy::Slow: next = r_.find(cur_, Replay::Find::Slow, forward); break;
    case StepBy::Walk: next = r_.find(cur_, Replay::Find::Walk, forward); break;
    }
    if (next) go_to(*next);
    else playing_ = false;
}

// ---- the window ------------------------------------------------------------------------------

void Ui::frame() {
    fit_text();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("heapRay", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::BeginChild("run", ImVec2(0, -ImGui::GetFontSize() * 1.6f - ImGui::GetStyle().ItemSpacing.y));
    draw();
    ImGui::EndChild();
    draw_status();
    ImGui::End();
}

void Ui::draw() {
    ImGuiIO& io = ImGui::GetIO();
    if (playing_) {
        play_acc_ += io.DeltaTime * speed_;
        int n = 0;
        while (play_acc_ >= 1 && n++ < 1000) {
            play_acc_ -= 1;
            step(true);
        }
    }
    const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (!io.WantTextInput && !popup) {
        // These keys are the map's: without this, ImGui would also move its own focus with them.
        ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("map keys"));
        for (const auto& a : actions())
            if (a.where == Where::Map) ImGui::SetKeyOwner(ImGuiKey(chord(a.action) & ~ImGuiMod_Mask_), ImGui::GetID("map keys"));
        auto hit = [&](Action a) { return (!some_keys_ || the_key_ == a) && pressed(a); };
        if (hit(Action::StepOn)) step(true);
        if (hit(Action::StepBack)) step(false);
        if (hit(Action::NextSlow)) step(StepBy::Slow, true);
        if (hit(Action::SlowBefore)) step(StepBy::Slow, false);
        if (hit(Action::Play)) playing_ = !playing_;
        if (hit(Action::First)) go_to(0);
        if (hit(Action::Last)) go_to(r_.size());
        if (!some_keys_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {   // one thing at a time, back to the whole computer
            if (show_walk_) show_walk_ = false;
            else look_at(parent_of(place_));
        }
    }
    relayout();

    draw_toolbar();
    draw_timeline();

    const ImVec2 avail = ImGui::GetContentRegionAvail(), at = ImGui::GetCursorScreenPos();
    const float gap = ImGui::GetStyle().ItemSpacing.x, gy = ImGui::GetStyle().ItemSpacing.y, em = ImGui::GetFontSize();
    const bool small = avail.x < 1440 * ImGui::GetStyle().FontScaleDpi;
    // Source | map | the right column, as dragged (widgets.hpp); the map keeps room for itself.
    const float x_room = avail.x - 2 * gap, least = std::min(0.2f, em * 12 / x_room), map_least = std::min(0.4f, em * 22 / x_room);
    const float right_f = std::clamp(pane("map.right", std::max(em * 21, avail.x * 0.24f) / x_room), least, 1 - least - map_least);
    const float left_f = std::clamp(pane("map.source", std::max(em * 18, avail.x * 0.32f) / x_room), least, 1 - right_f - map_least);
    const float left_w = left_f * x_room, right_w = right_f * x_room;
    const float map_w = avail.x - left_w - right_w - 2 * gap;
    const Side source{"map.source", left_f, x_room, least, 1 - right_f - map_least}, right{"map.right", right_f, -x_room, least, 1 - left_f - map_least};
    const float gap1 = at.x + left_w, gap2 = gap1 + gap + map_w;

    ImGui::BeginChild("source", ImVec2(left_w, avail.y), ImGuiChildFlags_Borders);
    draw_source();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kBg);
    ImGui::BeginChild("map", ImVec2(map_w, avail.y), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    draw_map();
    ImGui::EndChild();
    mark("map");
    ImGui::SameLine();
    if (small) {
        ImGui::BeginChild("right", ImVec2(right_w, avail.y), ImGuiChildFlags_Borders);
        const std::string helper = draw_helper_ ? helper_label_() : "";
        std::vector<Segment> tabs = {{"This step"}, {"Variables"}};
        if (draw_helper_) tabs.push_back({helper.c_str()});
        if (int t = segments("which", tabs, right_tab_, em * 2, false); t >= 0) right_tab_ = t;
        ImGui::BeginChild(right_tab_ == 2 ? "helper" : "part");
        if (right_tab_ == 0) draw_details();
        else if (right_tab_ == 2) draw_helper_();
        else draw_follow();
        ImGui::EndChild();
        ImGui::EndChild();
        mark(right_tab_ == 0 ? "details" : right_tab_ == 1 ? "variables" : "helper");
    } else {
        ImGui::BeginGroup();
        const float y_least = std::min(0.4f, em * 7 / avail.y);
        const Side details{"map.details", std::clamp(pane("map.details", 0.6f), y_least, 1 - y_least), avail.y, y_least, 1 - y_least};
        const float top = details.now * avail.y;
        ImGui::BeginChild("details", ImVec2(right_w, top), ImGuiChildFlags_Borders);
        draw_details();
        ImGui::EndChild();
        mark("details");
        ImGui::BeginChild("follow", ImVec2(right_w, avail.y - top - ImGui::GetStyle().ItemSpacing.y), ImGuiChildFlags_Borders);
        if (draw_helper_) {
            const std::string helper = helper_label_();
            if (int t = segments("lower", {{"Variables"}, {helper.c_str()}}, lower_tab_, em * 2, false); t >= 0) lower_tab_ = t;
            ImGui::BeginChild(lower_tab_ == 1 ? "helper" : "variables");
            if (lower_tab_ == 1) draw_helper_();
            else draw_follow();
            ImGui::EndChild();
        } else {
            draw_follow();
        }
        ImGui::EndChild();
        mark("variables");
        ImGui::EndGroup();
        const float y = at.y + top;
        corner(right, details, ImVec2(gap2, y), ImVec2(gap2 + gap, y + gy));
        border(details, ImVec2(gap2 + gap, y), ImVec2(at.x + avail.x, y + gy), false);
    }
    border(source, ImVec2(gap1, at.y), ImVec2(gap1 + gap, at.y + avail.y), true);
    border(right, ImVec2(gap2, at.y), ImVec2(gap2 + gap, at.y + avail.y), true);
}

void Ui::draw_toolbar() {
    const float em = ImGui::GetFontSize(), h = em * 2.6f;   // 44 at scale 1
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float start = ImGui::GetCursorPosX(), all = ImGui::GetContentRegionAvail().x;
    if (button("Back", {.key = key_text(Action::StepBack), .icon = Icon::Left, .size = {0, h}})) step(false);
    ImGui::SetItemTooltip("The step before. %s goes to the very first.", key_text(Action::First));
    ImGui::SameLine();

    // Where we are: the largest text of the bar. Its room does not change from step to step.
    const std::string now = "Step " + commas(cur_ + 1);
    std::string rest = "of " + commas(r_.size());
    if (uint32_t l = r_.line_id(cur_); l != kNone) rest += " · line " + std::to_string(r_.lines()[l].line);
    const float big = em * 20 / kBody, less = em * kSmall / kBody;
    const float w = std::max(text_size("Step " + commas(r_.size()), big, true).x, text_size("of " + commas(r_.size()) + " · line 0000", less).x) + em;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(fonts().bold, big, ImVec2(p.x + (w - text_size(now, big, true).x) / 2, p.y + h * 0.04f), kText, now.c_str());
    dl->AddText(fonts().ui, less, ImVec2(p.x + (w - text_size(rest, less).x) / 2, p.y + h * 0.6f), kDim, rest.c_str());
    ImGui::Dummy(ImVec2(w, h));
    ImGui::SameLine();
    if (button("Next", {.look = Look::Primary, .key = key_text(Action::StepOn), .after = Icon::Right, .size = {0, h}})) step(true);
    mark("next");
    ImGui::SetItemTooltip("The next step. %s goes to the very last.", key_text(Action::Last));
    ImGui::SameLine();
    const ButtonStyle play{.key = key_text(Action::Play), .icon = playing_ ? Icon::Pause : Icon::Play, .size = {button_width("Pause", {.key = key_text(Action::Play), .icon = Icon::Play}), h}};
    if (button(playing_ ? "Pause##play" : "Play##play", play)) playing_ = !playing_;
    ImGui::SameLine();
    char speed[32];
    std::snprintf(speed, sizeof speed, "%.0f/s", speed_);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(em * 0.6f, (h - em) / 2));
    ImGui::SetNextItemWidth(em * 5.6f);
    if (ImGui::BeginCombo("##speed", speed, ImGuiComboFlags_NoArrowButton)) {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, 6));
        for (float s : {1.0f, 2.0f, 4.0f, 10.0f, 30.0f, 100.0f, 500.0f}) {
            std::snprintf(speed, sizeof speed, "%.0f steps a second", s);
            if (ImGui::Selectable(speed, s == speed_)) speed_ = s;
        }
        ImGui::PopStyleVar();
        ImGui::EndCombo();
    }
    ImGui::PopStyleVar();
    ImGui::SetItemTooltip("How fast Play goes");
    ImGui::SameLine();

    // What one step is: side by side when there is room, else in a menu.
    const ButtonStyle slow{.key = key_text(Action::NextSlow), .size = {0, h}};
    const float slow_w = button_width("Next slow access", slow);
    std::vector<Segment> choices;
    int current = 0;
    for (size_t i = 0; i < kStepBy.size(); ++i) {
        choices.push_back({kStepBy[i].second});
        if (kStepBy[i].first == step_by_) current = int(i);
    }
    auto choose = [&](StepBy s) {
        step_by_ = s;
        if (s == StepBy::Walk) show_walk_ = true;
    };
    const float room = start + all - ImGui::GetCursorPosX() - slow_w - gap, label_w = text_size("One step is a", em).x + gap;
    if (room > segments_width(choices) + label_w) {
        ImVec2 at = ImGui::GetCursorScreenPos();
        dl->AddText(ImVec2(at.x, at.y + (h - em) / 2), kDim, "One step is a");
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + label_w);
        if (int c = segments("step", choices, current, h, false); c >= 0) choose(kStepBy[size_t(c)].first);
        ImGui::SetItemTooltip("%s", kStepByHelp);
    } else {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(em * 0.6f, (h - em) / 2));
        ImGui::SetNextItemWidth(std::max(em * 10, std::min(room, em * 19)));
        std::string preview = std::string(room > em * 16 ? "One step is a " : "by ") + kStepBy[size_t(current)].second;
        if (ImGui::BeginCombo("##step", preview.c_str())) {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, 6));
            for (const auto& [s, name] : kStepBy)
                if (ImGui::Selectable(name, s == step_by_)) choose(s);
            ImGui::PopStyleVar();
            ImGui::EndCombo();
        }
        ImGui::PopStyleVar();
        ImGui::SetItemTooltip("%s", kStepByHelp);
    }
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), start + all - slow_w));
    if (button("Next slow access", slow)) step(StepBy::Slow, true);
    mark("next slow");
    ImGui::SetItemTooltip("The next load or store that had to leave the core, to the L3 or RAM (%s: the one before)", key_text(Action::SlowBefore));
}

void Ui::draw_timeline() {
    const uint64_t n = r_.size();
    if (n == 0) return;
    const float em = ImGui::GetFontSize(), small = em * kSmall / kBody;
    const auto lat = r_.latencies();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();

    // On the right: what each colour is, and how many loads and stores it served so far. The room
    // is for the numbers at the end of the run, so that nothing moves.
    const auto so_far = r_.served_before(cur_ + 1), total = r_.served_before(n);
    float legend_w = 0;
    std::vector<std::pair<Level, float>> legend;
    for (Level l : {Level::L1, Level::L2, Level::L3, Level::OtherCore, Level::Ram}) {
        if (l == Level::OtherCore && !total[uint8_t(l)]) continue;
        legend.emplace_back(l, legend_w);
        legend_w += em * 0.95f + text_size(std::string(level_name(l)) + " " + commas(total[uint8_t(l)]), em, true).x + em * 0.8f;
    }
    const char* what = "loads and stores so far, by where they were found";
    if (legend_w < text_size(what, small).x) what = "loads and stores so far";
    legend_w = std::max(legend_w, text_size(what, small).x);

    const float h = em * 2.4f, lane = 6, w = ImGui::GetContentRegionAvail().x - legend_w - em * 1.3f;   // 40 at scale 1
    ImGui::InvisibleButton("timeline", ImVec2(std::max(w, 50.0f), h + lane + 2));
    const size_t buckets = size_t(std::max(1.0f, w / 3));
    if (buckets != timeline_.size()) {
        timeline_.assign(buckets, {});
        for (uint64_t i = 0; i < n; ++i) {
            if (r_.trace().refs[i].kind == RefKind::Instr) continue;
            if (uint8_t l = uint8_t(r_.outcome(i).level); l < 5) ++timeline_[size_t(i * buckets / n)][l];
        }
    }
    const float x = p0.x + float(double(cur_) / double(n) * w);
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), kPanel);
    dl->AddRectFilled(p0, ImVec2(x, p0.y + h), kRaisedHi);
    // Each bucket: as high as its average wait, and in it each level as much as it caused.
    for (size_t b = 0; b < buckets; ++b) {
        const auto& served = timeline_[b];
        double count = 0, cycles = 0;
        for (size_t l = 0; l < 5; ++l) count += served[l], cycles += served[l] * lat[l];
        if (count == 0) continue;
        double tall = std::log(std::max(cycles / count / lat[0], 1.0)) / std::log(std::max(lat[4] / lat[0], 2.0));
        const float bar = h * float(0.18 + 0.78 * std::sqrt(std::min(tall, 1.0)));   // small differences show too
        const float x0 = p0.x + float(b) * w / float(buckets), x1 = p0.x + float(b + 1) * w / float(buckets);
        float y = p0.y + h;
        for (size_t l = 0; l < 5; ++l) {
            if (!served[l]) continue;
            float part = bar * float(served[l] * lat[l] / cycles);
            dl->AddRectFilled(ImVec2(x0, y - part), ImVec2(x1, y), level_color(Level(l), x0 <= x ? 255 : 190));
            y -= part;
        }
    }
    for (const auto& s : r_.trace().syscalls) {
        float sx = p0.x + float(double(s.ref_index) / double(n) * w);
        dl->AddLine(ImVec2(sx, p0.y), ImVec2(sx, p0.y + 4), kSilver);
    }
    if (follow_ != kNone)
        for (uint64_t i : r_.followed()[follow_].refs) {
            float fx = p0.x + float(double(i) / double(n) * w);
            dl->AddRectFilled(ImVec2(fx - 1, p0.y + h + 2), ImVec2(fx + 1, p0.y + h + 2 + lane), kFollow);
        }
    // The current step, with its number on a flag that stays inside.
    const std::string flag = commas(cur_ + 1);
    const float fw = text_size(flag, small, true).x + 8, left = x + fw > p0.x + w ? x - fw : x;
    const float px = std::clamp(x, p0.x + 1, p0.x + w - 1);
    dl->AddLine(ImVec2(px, p0.y), ImVec2(px, p0.y + h), kText, 2);
    dl->AddRectFilled(ImVec2(left, p0.y), ImVec2(left + fw, p0.y + small + 4), kText);
    dl->AddText(fonts().bold, small, ImVec2(left + 4, p0.y + 1), kBg, flag.c_str());

    if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        float fx = std::clamp((ImGui::GetIO().MousePos.x - p0.x) / w, 0.0f, 1.0f);
        uint64_t target = uint64_t(double(fx) * double(n - 1));
        if (target != cur_) go_to(target);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The whole run, left to right. The higher, the longer its loads and stores waited;\n"
                          "the colours are where that waiting came from. Small ticks at the top: system calls.\n"
                          "Click or drag to jump.");

    ImGui::SameLine(0, em * 1.3f);
    ImVec2 at = ImGui::GetCursorScreenPos();
    for (const auto& [l, off] : legend) {
        const std::string text = std::string(level_name(l)) + " " + commas(so_far[uint8_t(l)]);
        dl->AddRectFilled(ImVec2(at.x + off, at.y + em * 0.25f), ImVec2(at.x + off + em * 0.7f, at.y + em * 0.95f), level_color(l));
        dl->AddText(fonts().bold, em, ImVec2(at.x + off + em * 0.95f, at.y), kText, text.c_str());
    }
    dl->AddText(fonts().ui, small, ImVec2(at.x, at.y + em * 1.5f), kDim, what);
    ImGui::Dummy(ImVec2(legend_w, h));
    ImGui::SetItemTooltip("Reading the program's instructions is not counted here, only its data.");
}

// ---- source ---------------------------------------------------------------------------------

const std::vector<std::string>& Ui::source(const std::string& path) {
    auto [it, added] = source_cache_.try_emplace(path);
    if (added) {
        std::ifstream f(path);
        std::string line;
        while (std::getline(f, line)) {
            for (size_t p; (p = line.find('\t')) != std::string::npos;) line.replace(p, 1, "    ");
            it->second.push_back(line);
        }
    }
    return it->second;
}

void Ui::draw_source() {
    const auto& files = r_.files();
    uint32_t line_id = r_.line_id(cur_);
    const LineInfo* cur_line = line_id != kNone ? &r_.lines()[line_id] : nullptr;
    const float em = ImGui::GetFontSize(), small = em * kSmall / kBody;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (stale_) {
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, h = em * 2.6f;
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kChosen);
        dl->AddLine(ImVec2(p.x, p.y + h), ImVec2(p.x + w, p.y + h), kAccentInk);
        draw_icon(dl, Icon::Warning, ImVec2(p.x + em, p.y + h / 2), em, kAccentInk);
        const ButtonStyle again{.look = Look::Primary, .key = key_text(Action::Run)};
        const std::string label = run_now_.empty() ? "Run again" : "Run " + run_now_;
        const float bw = button_width(label.c_str(), again);
        const std::string text = !run_of_.empty() ? "This is the run of " + run_of_ : w - bw > em * 20 ? "This run is from older code" : "From older code";
        dl->PushClipRect(p, ImVec2(p.x + w - bw - em * 0.6f, p.y + h), true);
        dl->AddText(fonts().bold, em, ImVec2(p.x + em * 2, p.y + (h - em) / 2), kAccentInk, text.c_str());
        dl->PopClipRect();
        ImGui::SetCursorScreenPos(ImVec2(p.x + w - bw - 4, p.y + (h - em * 2.15f) / 2));
        if (button((label + "##stale").c_str(), again) && run_again_) run_again_();
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + ImGui::GetStyle().ItemSpacing.y));
        ImGui::Dummy(ImVec2(0, 0));
    }
    // Follow the current line's file.
    if (cur_line)
        for (size_t i = 0; i < files.size(); ++i)
            if (files[i] == cur_line->file && i != file_ && scrolled_to_line_ != line_id) file_ = i;
    if (files.empty()) {
        flow({{"No source lines: compile your program with -g."}});
        return;
    }
    // The program's own files first in the menu; library and header files after.
    const float note_w = text_size("times run", small).x;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - note_w - em);
    if (ImGui::BeginCombo("##file", base_name(files[file_]).c_str())) {
        for (bool system : {false, true}) {
            bool first = true;
            for (size_t i = 0; i < files.size(); ++i) {
                if (is_system_file(files[i]) != system) continue;
                if (system && std::exchange(first, false)) ImGui::SeparatorText("library headers");
                if (ImGui::Selectable((base_name(files[i]) + "##" + files[i]).c_str(), i == file_)) file_ = i;
                ImGui::SetItemTooltip("%s", files[i].c_str());
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine(0, em);
    ImVec2 np = ImGui::GetCursorScreenPos();
    dl->AddText(fonts().ui, small, ImVec2(np.x, np.y + em * 0.5f), kDim, "times run");
    ImGui::Dummy(ImVec2(note_w, em));
    ImGui::SetItemTooltip("The number beside each line: how many times it ran.");

    const std::string& path = files[file_];
    const auto& text = source(path);
    // Instructions run per line of this file.
    std::vector<uint64_t> counts(text.size() + 1, 0);
    std::vector<uint32_t> ids(text.size() + 1, kNone);
    uint64_t most = 0;
    for (uint32_t i = 0; i < r_.lines().size(); ++i) {
        const LineInfo& l = r_.lines()[i];
        if (l.file == path && l.line > 0 && size_t(l.line) <= text.size()) {
            counts[size_t(l.line)] = std::max(counts[size_t(l.line)], l.times);
            most = std::max(most, counts[size_t(l.line)]);
            ids[size_t(l.line)] = i;
        }
    }
    if (text.empty()) {
        flow({{"This step is in library code", kText, true}});
        flow({{"Its source (" + base_name(path) + ") is not on this computer. Step by line to come back to your own code."}}, kSmall);
        return;
    }
    const float lh = ImGui::GetTextLineHeight() * 1.35f;
    const float number_w = text_size(std::to_string(text.size()), em).x + em * 0.5f, count_w = std::max(text_size(commas(most), em).x, em * 2) + em * 0.6f;
    const float code_x = number_w + count_w + em * 0.8f;
    const bool here = cur_line && cur_line->file == path && cur_line->line > 0 && size_t(cur_line->line) <= text.size();

    // The current line in full, under the code, when the panel cuts it.
    const std::string whole = here ? text[size_t(cur_line->line) - 1] : "";
    const bool cut = here && code_x + text_size(whole, em).x > ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize;
    const std::string trimmed = cut ? whole.substr(std::min(whole.find_first_not_of(' '), whole.size())) : "";
    const std::vector<Span> whole_line = {Span{trimmed}};
    const float strip = cut ? flow_height(whole_line, kBody, ImGui::GetContentRegionAvail().x - em) + em * 0.8f : 0;

    ImGui::BeginChild("text", ImVec2(0, cut ? -strip - ImGui::GetStyle().ItemSpacing.y : 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    if (here && scrolled_to_line_ != line_id) {
        float y = float(cur_line->line - 1) * lh, view = ImGui::GetWindowHeight();
        if (y < ImGui::GetScrollY() + lh || y > ImGui::GetScrollY() + view - 3 * lh) ImGui::SetScrollY(y - view * 0.35f);
        scrolled_to_line_ = line_id;
    }
    dl = ImGui::GetWindowDrawList();
    float widest = 0;
    ImGuiListClipper clip;
    clip.Begin(int(text.size()), lh);
    while (clip.Step())
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
            const int line = i + 1;
            const bool current = here && cur_line->line == line;
            const uint64_t count = counts[size_t(line)];
            widest = std::max(widest, code_x + text_size(text[size_t(i)], em).x);
            ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::PushID(i);
            bool clicked = ImGui::InvisibleButton("##line", ImVec2(std::max(ImGui::GetContentRegionAvail().x, 1.0f), lh));
            bool hot = ImGui::IsItemHovered() && count;
            ImGui::PopID();
            const float left = ImGui::GetWindowPos().x, right = left + ImGui::GetWindowWidth(), ty = p.y + (lh - em) / 2 - 1;
            if (current) {
                dl->AddRectFilled(ImVec2(left, p.y), ImVec2(right, p.y + lh), kChosen);
                dl->AddRectFilled(ImVec2(left, p.y), ImVec2(left + 3, p.y + lh), kAccentInk);
            } else if (hot) {
                dl->AddRectFilled(ImVec2(left, p.y), ImVec2(right, p.y + lh), kRaised);
            }
            auto right_align = [&](const std::string& s, float to, ImU32 color, bool bold) {
                dl->AddText(bold ? fonts().bold : fonts().ui, em, ImVec2(p.x + to - text_size(s, em, bold).x, ty), color, s.c_str());
            };
            right_align(std::to_string(line), number_w, current ? kText : kDim, current);
            if (count) right_align(commas(count), number_w + count_w, stale_ ? mix(kBg, kText, 0.33f) : current ? kText : kDim, false);
            dl->AddText(ImVec2(p.x + code_x, ty), current ? kText : kSilver, text[size_t(i)].c_str());
            if (hot) ImGui::SetTooltip("Ran %s %s. Click: go to the next time.", commas(count).c_str(), count == 1 ? "time" : "times");
            if (clicked && ids[size_t(line)] != kNone) {
                // The next time this line runs, after the current step (else the first time).
                std::optional<uint64_t> to;
                for (uint64_t k = cur_ + 1; k < r_.size() && !to; ++k)
                    if (r_.line_id(k) == ids[size_t(line)] && r_.trace().refs[k].kind == RefKind::Instr) to = k;
                if (!to) to = r_.first_of_line(ids[size_t(line)]);
                if (to) go_to(*to);
            }
        }
    ImGui::Dummy(ImVec2(widest, 0));
    ImGui::PopStyleVar();
    ImGui::EndChild();
    if (cut) {
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x;
        dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + strip), kChosen);
        dl->AddRectFilled(p, ImVec2(p.x + 3, p.y + strip), kAccentInk);
        ImGui::SetCursorScreenPos(ImVec2(p.x + em * 0.6f, p.y + em * 0.4f));
        flow(whole_line, kBody, w - em);
    }
}

// ---- the step, in words ------------------------------------------------------------------

int Ui::other_core() const {
    if (r_.size() == 0 || r_.outcome(cur_).level != Level::OtherCore) return -1;
    const TraceRef& ref = r_.trace().refs[cur_];
    const int mine = r_.sim().core_of(ref.tid);
    const auto& caches = r_.sim().caches();
    for (const auto& d : caches)
        if (!d.tlb && d.core >= 0 && d.core != mine && r_.sim().holds(d.id, ref.addr)) return d.core;
    for (const auto& e : r_.evictions_at(cur_))   // a write: the other core has just lost it
        if ((e.flags & Eviction::kCoherence) && e.cache < caches.size() && caches[e.cache].core >= 0 && caches[e.cache].core != mine)
            return caches[e.cache].core;
    return -1;
}

// Being slow is not being wrong: a first use has to come from RAM. Only what this run proves is
// called avoidable (see heapray/advice.hpp).
void Ui::draw_verdict() {
    const Reason why = r_.reason(cur_);
    const Level level = r_.outcome(cur_).level;
    uint64_t size = 0;
    uint32_t ways = 0;
    for (const auto& d : r_.sim().caches())
        if (!d.tlb && d.level == why.cache && d.type != CacheType::Instruction && !size) size = d.size, ways = d.ways;
    const std::string cache = why.cache == 2 ? "L2" : "L1", used = std::to_string(why.used);
    std::string label, text;
    switch (why.why) {
    case Reason::Why::None: return;
    case Reason::Why::FirstUse:
        label = "Normal.";
        text = level == Level::Ram ? "It is the first use of this memory, so it has to come from RAM once." : "This core had not used this memory yet, so it has to be brought once.";
        if (why.in_a_row && level == Level::Ram) text += " The line beside it came just before: a real CPU often guesses that and brings the next one early (not simulated).";
        break;
    case Reason::Why::MoreSince: {
        const std::string room = size >= 1 << 20 ? std::to_string(size >> 20) + " MiB" : std::to_string(size >> 10) + " KiB";
        text = "It had been used before, but since then the program used more memory than the " + room + " that " + cache + " holds, so it was pushed out.";
        if (why.judgement() == Judgement::Normal) label = "Normal.", text += " And this trip is put to good use: " + used + " of the 64 bytes of its line get used.";
        else label = "It depends.", text += " This trip only serves " + used + (why.used == 1 ? " byte" : " bytes") + " of the 64 in its line. Data used together travels less when it lies together.";
        break;
    }
    case Reason::Why::SamePlace:
        label = "Bad luck.";
        text = cache + " had room, but not where this line must go: each line has only " + (ways ? std::to_string(ways) : "a few") + " possible places, and others had taken them.";
        break;
    case Reason::Why::Order: {
        const LoopOrder& l = r_.loops()[why.loop];
        label = "Avoidable.";
        text = "This line of code jumps " + commas(uint64_t(std::llabs(l.jump))) + " bytes each time, so each trip serves one use. In memory order, " + commas(l.slow_in_order) + " of its accesses would be slow instead of " +
               commas(l.slow) + " (both simulated).";
        break;
    }
    case Reason::Why::Shared:
        label = "Normal.";
        text = "Another core changed these very bytes. The threads share this value, so it has to travel between them.";
        break;
    case Reason::Why::SharedLine:
        label = "Avoidable.";
        text = "Another core changed something else in the same 64-byte line, not this. The line has to travel all the same: that is \"false sharing\".";
        break;
    }
    const bool avoidable = why.judgement() == Judgement::Avoidable;
    const float em = ImGui::GetFontSize(), pad = em * 0.6f, icon = em * 1.5f;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, text_w = w - 2 * pad - icon;
    const std::vector<Span> spans = {{label + " ", kText, true}, {text, kSilver}};
    const uint32_t line = r_.line_id(cur_);
    const bool more = avoidable && about_ && line != kNone;
    const float h = flow_height(spans, kBody, text_w) + 2 * pad + (more ? em * 2.4f : 0);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kRaised);
    dl->AddRectFilled(p, ImVec2(p.x + 3, p.y + h), avoidable ? kAccentInk : kLineStrong);
    draw_icon(dl, avoidable ? Icon::Warning : why.judgement() == Judgement::Normal ? Icon::Check : Icon::Square, ImVec2(p.x + pad + em * 0.5f, p.y + pad + em * 0.6f),
              why.judgement() == Judgement::Depends ? em * 0.5f : em * 0.9f, avoidable ? kAccentInk : kSilver, kRaised);
    ImGui::SetCursorScreenPos(ImVec2(p.x + pad + icon, p.y + pad));
    flow(spans, kBody, text_w);
    if (more) {
        ImGui::SetCursorScreenPos(ImVec2(p.x + pad + icon, p.y + h - pad - em * 1.9f));
        if (button("What to do about it")) about_(r_.lines()[line].file, r_.lines()[line].line);
    }
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(w, h));
}

void Ui::draw_details() {
    if (r_.size() == 0) {
        flow({{"Nothing was recorded."}});
        return;
    }
    const TraceRef& ref = r_.trace().refs[cur_];
    const bool refused = refused_here(), fetch = ref.kind == RefKind::Instr, write = ref.kind == RefKind::Write;
    const Outcome out = refused ? Outcome{} : r_.outcome(cur_);
    const auto lat = r_.latencies();
    const float em = ImGui::GetFontSize(), small = em * kSmall / kBody;
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const uint32_t lid = r_.line_id(cur_);
    std::string place = "This step · " + (lid != kNone ? "line " + std::to_string(r_.lines()[lid].line) + " · " : std::string()) + called(r_.function(cur_));
    if (many_threads_) place += " · thread " + std::to_string(ref.tid);
    flow({{place, kDim, true}}, kSmall);

    // The answer: the largest text, and complete without its colours.
    const std::string& what = r_.what(cur_);
    const bool named = !fetch && !what.empty() && what != "?";
    const Span subject{fetch ? "The next instruction" : named ? what : "This memory", kAccentInk, true};
    const std::string l1 = fetch ? "L1 code" : "L1";
    if (refused) {
        flow({{"The program crashed here:", kText, true}, {" it tried to " + std::string(write ? "write" : "read") + " at address " + (ref.addr < 4096 ? std::to_string(ref.addr) : hex(ref.addr)) + ".", kText, true}}, kTitle);
        flow({{r_.refused()}});
        flow({{"The CPU cannot do this, so it calls the kernel, and the kernel ends the program: a \"segmentation fault\".", kSilver}});
        // The pointer it came from: the last one loaded before, on the same line, and who set it.
        uint32_t pointer = kNone;
        for (uint64_t i = cur_; i-- > 0 && r_.line_id(i) == lid && pointer == kNone;)
            if (uint32_t f = r_.followed_id(i); r_.trace().refs[i].kind == RefKind::Read && f != kNone && r_.followed()[f].type.find('*') != std::string::npos) pointer = f;
        if (pointer != kNone) {
            const Followed& f = r_.followed()[pointer];
            std::optional<uint64_t> set;
            for (uint64_t i : f.refs)
                if (i < cur_ && r_.trace().refs[i].kind == RefKind::Write) set = i;
            if (set && button(("Step back to where " + f.name + " was set").c_str(), {.icon = Icon::Left})) {
                follow_ = pointer;
                go_to(*set);
            }
        }
        return;
    }
    const Span from[] = {{l1, level_color(Level::L1), true}, {"L2", level_color(Level::L2), true}, {"L3", level_color(Level::L3), true},
                         {"another core's cache", level_color(Level::OtherCore), true}, {"RAM", level_color(Level::Ram), true}};
    switch (out.level) {
    case Level::L1: flow({subject, {" was in ", kText, true}, from[0], {", the closest cache.", kText, true}}, kTitle); break;
    case Level::L2: flow({subject, {" was not in " + l1 + ". It came from ", kText, true}, from[1], {".", kText, true}}, kTitle); break;
    case Level::L3: flow({subject, {" was not in " + l1 + " or L2. It came from ", kText, true}, from[2], {".", kText, true}}, kTitle); break;
    case Level::OtherCore: flow({subject, {" was not in this core. It came from ", kText, true}, from[3], {".", kText, true}}, kTitle); break;
    case Level::Ram: flow({subject, {" was in no cache. It came from ", kText, true}, from[4], {".", kText, true}}, kTitle); break;
    case Level::None: flow({subject, {": not simulated.", kText, true}}, kTitle); break;
    }
    if (out.level != Level::None) {
        char b[256];
        const double cycles = lat[uint8_t(out.level)], times = cycles / std::max(lat[0], 1.0);
        std::string act = fetch ? "Reading the next instruction, " + std::to_string(ref.size) + (ref.size == 1 ? " byte" : " bytes")
                                : std::string(write ? "Writing " : "Reading ") + std::to_string(ref.size) + (ref.size == 1 ? " byte" : " bytes") + (out.split ? ", in two cache lines" : "");
        if (out.level == Level::L1) std::snprintf(b, sizeof b, "%s. About %.0f cycles: as fast as it gets.", act.c_str(), cycles);
        else std::snprintf(b, sizeof b, "%s. About %.0f cycles: %.0f times slower than if it had been in L1.", act.c_str(), cycles, times);
        flow({{b, kSilver}});
        if (!fetch && out.level != Level::L1) draw_verdict();

        // The ruler: how long each level takes, and this step on it.
        std::vector<Level> levels = {Level::L1, Level::L2, Level::L3, Level::Ram};
        if (out.level == Level::OtherCore) levels.insert(levels.begin() + 3, Level::OtherCore);
        double sum = 0;
        for (Level l : levels) sum += std::sqrt(lat[uint8_t(l)]);
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x - 4, bar = em * 0.85f;
        float x = p.x + 2;
        std::string fast;
        for (Level l : levels) {
            const float part = float(std::sqrt(lat[uint8_t(l)]) / sum) * w;
            dl->AddRectFilled(ImVec2(x, p.y + 4), ImVec2(x + part - 2, p.y + 4 + bar), level_color(l, l == out.level ? 255 : 120));
            if (l == out.level) {
                dl->AddRect(ImVec2(x - 2, p.y + 2), ImVec2(x + part, p.y + 6 + bar), kText, 0, 2.0f);
                const float mid = x + part / 2 - 1;
                dl->AddTriangleFilled(ImVec2(mid, p.y + bar + 8), ImVec2(mid - 5, p.y + bar + 14), ImVec2(mid + 5, p.y + bar + 14), kText);
            }
            if (l != Level::Ram) {
                std::snprintf(b, sizeof b, "%s%s %.0f", fast.empty() ? "" : " · ", l == Level::OtherCore ? "other" : level_name(l), lat[uint8_t(l)]);
                fast += b;
            }
            x += part;
        }
        std::snprintf(b, sizeof b, "RAM %.0f cycles", lat[4]);
        dl->AddText(fonts().ui, small, ImVec2(p.x, p.y + bar + 16), kSilver, fast.c_str());
        dl->AddText(fonts().ui, small, ImVec2(p.x + w - text_size(b, small).x, p.y + bar + 16), kSilver, b);
        ImGui::Dummy(ImVec2(w, bar + 16 + small));
        caption(latencies_measured_ ? "Measured latencies; where it was found is simulated." : "Typical latencies, simulated.");

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 2));
        if (out.level != Level::L1 && fold("What happens to the line it brought")) {
            caption("The whole 64-byte line around it is copied into every cache on the way, so the next accesses close to it are fast.", kSilver);
            ImGui::Spacing();
        }
        // Opens the same panel as the TLB on the map.
        const char* tlb = out.tlb == TlbResult::L1 || out.tlb == TlbResult::L2 ? "remembered" : out.tlb == TlbResult::Walk ? "page walk" : "";
        ImGui::GetStateStorage()->SetBool(ImGui::GetID("How the address was found"), show_walk_);
        show_walk_ = fold("How the address was found", tlb);
        if (show_walk_) {
            caption("See the panel under the map.", kSilver);
            ImGui::Spacing();
        }
        if (write && fold("Why it stays changed in L1")) {
            caption("Writing needs the line too: it is brought into L1, then changed there. It stays changed, not yet written back to RAM, "
                    "until its place is needed. Inside the caches on the map, such lines have a marked corner.", kSilver);
            ImGui::Spacing();
        }
        auto ev = r_.evictions_at(cur_);
        if (!ev.empty() && fold("What it pushed out", std::to_string(ev.size()) + (ev.size() == 1 ? " line" : " lines"))) {
            caption("The caches are full: to make room, this left them.", kSilver);
            const auto& descs = r_.sim().caches();
            for (const auto& e : ev) {
                std::string where = e.cache < descs.size() ? descs[e.cache].label : "?", name = name_of_line(e.vline, 64);
                caption(("· from " + where + ": " + (name.empty() ? "the line at " + hex(e.vline) : name) + (e.flags & Eviction::kDirty ? ", changed: written back" : "")).c_str(), kSilver);
            }
            ImGui::Spacing();
        }
        if (!fetch && fold("Its address")) {
            caption((hex(ref.addr) + (named ? ", where " + what + " is" : "") + ", as the program sees it.").c_str(), kSilver);
            ImGui::Spacing();
        }
        ImGui::PopStyleVar();
    }
    // A system call right here.
    for (const auto& s : r_.trace().syscalls)
        if (s.ref_index == cur_ + 1) {
            ImGui::Separator();
            flow({{"Then it calls the kernel: "}, {syscall_name(s.enter.number), kText, true}});
            if (!s.enter.data.empty()) {
                std::string text(s.enter.data.begin(), s.enter.data.end());
                for (auto& c : text)
                    if (c == '\n') c = ' ';
                flow({{"\"" + text + "\"", kAccentInk}});
                caption("The bytes leave the program here: the kernel takes them (not traced).");
            }
        }
}

// Which followed entries belong to the program itself, not to the libraries.
void Ui::find_own() {
    if (own_.size() == r_.followed().size()) return;
    own_.assign(r_.followed().size(), false);
    const TraceModule* exe = nullptr;
    if (r_.trace().start) exe = r_.trace().module_of(r_.trace().start->pc);
    if (!exe && !r_.trace().modules.empty()) exe = &r_.trace().modules.front();
    for (uint32_t i = 0; i < r_.followed().size(); ++i) {
        const Followed& f = r_.followed()[i];
        if (f.refs.empty() || f.name.find("@got") != std::string::npos || f.name.rfind("GOT[", 0) == 0) continue;
        // Templates of the library are compiled into the program, and are not the reader's all the same.
        const bool library = f.scope.find("std::") < f.scope.find('(') || f.scope.rfind("__", 0) == 0 ||
                             f.scope.rfind("_ZNSt", 0) == 0 || f.scope.rfind("_ZSt", 0) == 0 || f.scope.rfind("void (", 0) == 0 || f.name.rfind("__", 0) == 0;
        own_[i] = !library && exe && exe->contains(r_.pc(f.refs.front()));
    }
}

uint32_t Ui::find_variable(const std::string& name, const std::string& file, int line) {
    find_own();
    uint32_t first = kNone;
    for (uint32_t i = 0; i < r_.followed().size(); ++i) {
        const Followed& f = r_.followed()[i];
        if (f.name != name || !own_[i]) continue;
        if (first == kNone) first = i;
        for (uint64_t ref : f.refs) {
            uint32_t id = r_.line_id(ref);
            if (id != kNone && r_.lines()[id].line == line && r_.lines()[id].file == file) return i;
        }
    }
    if (first != kNone) return first;
    // A member ("count_")? Then the object it belongs to, as used on that line.
    const std::string member = "." + name;
    for (uint64_t i = 0; i < r_.size(); ++i) {
        uint32_t id = r_.line_id(i), f = r_.followed_id(i);
        if (id == kNone || f == kNone || r_.lines()[id].line != line || r_.lines()[id].file != file) continue;
        const std::string& what = r_.what(i);
        size_t at = what.find(member);
        if (at != std::string::npos && (at + member.size() == what.size() || what[at + member.size()] == '[' || what[at + member.size()] == '.')) return f;
    }
    return kNone;
}

void Ui::follow(uint32_t followed) {
    if (followed >= r_.followed().size()) return;
    follow_ = followed;
    playing_ = false;
    if (const auto& refs = r_.followed()[followed].refs; !refs.empty()) go_to(refs.front());
}

bool Ui::go_to_function(const std::string& name) {
    for (uint64_t i = 0; i < r_.size(); ++i) {
        if (r_.trace().refs[i].kind != RefKind::Instr) continue;
        std::string fn = r_.function(i);
        if (fn.find(name) == std::string::npos) continue;
        fn.resize(std::min(fn.find('('), fn.size()));
        if (size_t colon = fn.rfind("::"); colon != std::string::npos) fn.erase(0, colon + 2);
        if (fn != name) continue;
        playing_ = false;
        go_to(i);
        return true;
    }
    return false;
}

void Ui::draw_follow() {
    find_own();
    const float em = ImGui::GetFontSize();
    title("Variables");
    caption("Click one to follow it: it is marked on the timeline, and around every cache that holds it.");
    size_t mine = size_t(std::count(own_.begin(), own_.end(), true));
    if (mine > 12 || filter_[0]) {
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##filter", "filter by name", filter_, sizeof filter_);
    }
    const std::string filter = filter_;

    // One group per function, in the order they were first used; globals first, blocks of the heap last.
    struct Group {
        std::string name;
        int order = 1;
        std::vector<uint32_t> items;
    };
    auto groups_of = [&](bool own) {
        std::vector<Group> groups;
        for (uint32_t i = 0; i < r_.followed().size(); ++i) {
            const Followed& f = r_.followed()[i];
            if (own_[i] != own) continue;
            if (!filter.empty() && f.name.find(filter) == std::string::npos && f.scope.find(filter) == std::string::npos) continue;
            const bool block = f.scope.rfind("allocated", 0) == 0, global = f.scope == "global";
            std::string name = block ? "new and malloc" : global ? "global variables" : called(f.scope);
            auto it = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.name == name; });
            if (it == groups.end()) it = groups.insert(groups.end(), {name, global ? 0 : block ? 2 : 1, {}});
            it->items.push_back(i);
        }
        std::stable_sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return a.order < b.order; });
        return groups;
    };
    auto draw_groups = [&](const std::vector<Group>& groups) {
        for (const Group& g : groups) {
            caption(g.name.c_str());
            for (uint32_t i : g.items) {
                const Followed& f = r_.followed()[i];
                std::string uses = commas(f.refs.size()) + (f.refs.size() == 1 ? " use" : " uses");
                if (g.order == 2)   // "allocated at sort.cpp:12"
                    if (size_t colon = f.scope.rfind(':'); colon != std::string::npos) uses = "line " + f.scope.substr(colon + 1) + " · " + uses;
                const bool on = follow_ == i;
                if (row((f.name + "##" + std::to_string(i)).c_str(), on, uses)) {
                    follow_ = i;
                    if (auto p = r_.find_followed(cur_, i, true)) go_to(*p);
                    else if (!f.refs.empty()) go_to(f.refs.front());
                }
                ImGui::SetItemTooltip("%s %s, %s", f.type.c_str(), f.name.c_str(), f.scope.c_str());
                if (!on) continue;
                follow_color_note(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), em);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + em * 0.6f);
                if (button("##before", {.icon = Icon::Left, .size = {em * 2.4f, em * 1.8f}}))
                    if (auto p = r_.find_followed(cur_, i, false)) go_to(*p);
                ImGui::SetItemTooltip("The access before");
                ImGui::SameLine();
                if (button("##after", {.icon = Icon::Right, .size = {em * 2.4f, em * 1.8f}}))
                    if (auto p = r_.find_followed(cur_, i, true)) go_to(*p);
                ImGui::SetItemTooltip("The next access");
                ImGui::SameLine();
                auto at = std::upper_bound(f.refs.begin(), f.refs.end(), cur_);
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s of %s", commas(uint64_t(at - f.refs.begin())).c_str(), commas(f.refs.size()).c_str());
                ImGui::SameLine();
                if (button("stop", {.look = Look::Quiet, .size = {0, em * 1.8f}, .bold = false})) follow_ = kNone;
            }
        }
    };
    ImGui::BeginChild("list");
    draw_groups(groups_of(true));
    if (fold("in libraries and the loader")) draw_groups(groups_of(false));
    ImGui::EndChild();
}

void Ui::draw_status() {
    auto served = r_.served_before(cur_ + 1);
    auto lat = r_.latencies();
    double cycles = 0;
    for (size_t l = 0; l < 5; ++l) cycles += double(served[l]) * lat[l];
    const double ram = double(served[4]) * lat[4];
    std::string text = "Waiting for memory so far: about " + commas(uint64_t(cycles)) + " cycles";
    if (cycles > 0) text += ", " + std::to_string(int(std::lround(100 * ram / cycles))) + "% of it for RAM";
    flow({{text + ".  "}, {std::string(latencies_measured_ ? "Measured" : "Typical") + " latencies; real CPUs overlap much of this waiting.", kDim}});
}

}  // namespace viewer
