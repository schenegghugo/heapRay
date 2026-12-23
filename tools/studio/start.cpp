// heapray-studio: the start menu. First the icon comes alive in the middle of the window
// (tools/viewer/logo.cpp), then it goes to its place and the menu appears around it.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <system_error>
#include <utility>

#include "imgui.h"
#include "logo.hpp"
#include "studio.hpp"

namespace studio {

using namespace heapray;
using namespace viewer;
namespace fs = std::filesystem;

namespace {

constexpr double kGlide = 0.55, kFade = 0.4;   // after the intro

bool any_key_or_click() {
    for (int b = 0; b < 3; ++b)
        if (ImGui::IsMouseClicked(b)) return true;
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_GamepadStart; ++k)
        if (ImGui::IsKeyPressed(ImGuiKey(k), false)) return true;
    return false;
}

float smooth(double x) {
    const float t = float(std::clamp(x, 0.0, 1.0));
    return t * t * (3 - 2 * t);
}

}  // namespace

void Studio::show_start(bool splash) {
    start_ = true;
    start_splash_ = splash;
    start_since_ = -1;
}

void Studio::open_homepage() {
    std::string error;
    if (browser_.start({"xdg-open", options_.homepage}, {}, &error)) return;
    ImGui::SetClipboardText(options_.homepage.c_str());
    start_ = false;
    say("No browser could be opened: the address is copied, paste it in yours. " + options_.homepage, true);
}

void Studio::draw_start() {
    if (open_unsaved_) {   // the window is closing: the question is asked over the editor
        start_ = false;
        return;
    }
    if (browser_.running()) {
        std::string ignored;
        browser_.poll(ignored);
    }
    const double now = ImGui::GetTime();
    if (start_since_ < 0) start_since_ = start_splash_ ? now : now - kLogoIntro - kGlide - kFade;
    const bool splash = now - start_since_ < kLogoIntro + kGlide;
    if (splash && any_key_or_click()) {
        start_since_ = now - kLogoIntro - kGlide - kFade;   // the next frame shows the menu; this key does nothing else
        return;
    }
    const double t = now - start_since_;

    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(screen);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("heapRay start", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar();

    // Two columns in the middle of the window: what heapRay is, and where to go.
    const float w = std::min(screen.x - em * 4, em * 66), h = std::min(screen.y - em * 3, start_height_ > 0 ? start_height_ : em * 41), gap = em * 4;
    const ImVec2 at(std::floor((screen.x - w) / 2), std::floor((screen.y - h) / 2));   // whole pixels
    const float left = (w - gap) * 0.47f, right = w - gap - left;
    const float side = std::min(em * 13, (screen.y - em * 3) * 0.3f), margin = side * 8 / kLogoSide;   // the square has a margin of its own
    const ImVec2 logo_place(at.x - margin, at.y - margin);

    if (t >= kLogoIntro) {
        ImGui::SetCursorScreenPos(at);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, v4(kBg));
        ImGui::BeginChild("what", ImVec2(left, h));
        ImGui::PopStyleColor();
        if (t >= kLogoIntro + kGlide) draw_logo(ImGui::GetWindowDrawList(), logo_place, side, t);
        ImGui::Dummy(ImVec2(left, side - margin));
        title("heapRay", 40);
        caption("version " HEAPRAY_VERSION);
        ImGui::Dummy(ImVec2(0, em * 0.3f));
        title("Write C++ and watch where your data goes.", 21);
        flow({{"heapRay runs your program, records every step, and shows on a map of your own computer where each variable was and how long it waited.", kSilver}});
        ImGui::Dummy(ImVec2(0, em * 0.2f));
        for (const auto& [name, about] : {std::pair{"Code", " · write it, with errors in plain words"}, std::pair{"Map", " · follow a variable from RAM to the core"}, std::pair{"Growth", " · see how the work grows with the data"}})
            flow({{name, kAccentInk, true}, {about, kSilver}}, kSmall);
        ImGui::Dummy(ImVec2(0, em * 0.2f));
        if (!options_.homepage.empty()) {
            const bool github = options_.homepage.find("github.com") != std::string::npos;
            if (button(github ? "GitHub###homepage" : "Website###homepage", {.bold = false})) open_homepage();
            mark("homepage");
            ImGui::SetItemTooltip("%s", options_.homepage.c_str());
            ImGui::SameLine(0, em);
            ImGui::AlignTextToFramePadding();
        }
        ImGui::TextDisabled("Free and open source, MIT licence");
        // From the top of the column itself, not from `at`: a height that depended on the place, which
        // depends on the height, would never settle.
        const float what_h = ImGui::GetCursorPosY();
        ImGui::EndChild();

        std::error_code ec;
        const bool known = !remembered_.welcomed.empty() || fs::exists(project_.path(), ec);   // not the very first time
        const bool enter = !splash && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
        auto leave = [this] { start_ = false; };
        ImGui::SetCursorScreenPos(ImVec2(at.x + left + gap, at.y));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, v4(kBg));
        ImGui::BeginChild("where", ImVec2(right, h));
        ImGui::PopStyleColor();
        const float room = ImGui::GetContentRegionAvail().x, half = (room - ImGui::GetStyle().ItemSpacing.x) / 2;
        const ButtonStyle main{.look = Look::Primary, .key = "Enter", .size = {room, em * 3}}, other{.size = {room, em * 2.6f}, .bold = false};
        const std::string go_on = known ? "Continue: " + project_.name() + "###continue" : "Go to the editor###continue";
        auto continues = [&] {
            if (button(go_on.c_str(), known ? main : other) || (known && enter)) leave();
            mark("continue");
        };
        auto tour = [&] {
            if (button("Take the tour###tour", known ? other : main) || (!known && enter)) leave(), unless_unsaved(unsaved(), [this] { start_tour(); });
            mark("take the tour");
        };
        if (known) continues(), tour();
        else tour(), continues();
        caption("The tour shows each part of heapRay in turn, on a small program that you run yourself.");
        if (button("New program", {.size = {half, em * 2.6f}, .bold = false})) {
            leave();
            unless_unsaved(unsaved(), [this] { ask_program(); });
        }
        ImGui::SameLine();
        if (button("Open folder", {.key = key_text(Action::Open), .size = {half, em * 2.6f}, .bold = false}) || (!splash && pressed(Action::Open))) {
            leave();
            unless_unsaved(unsaved(), [this] { ask_open(); });
        }

        std::vector<fs::path> recent;
        for (size_t from = 0; from < remembered_.recent.size() && recent.size() < 4;) {
            const size_t end = std::min(remembered_.recent.find('\n', from), remembered_.recent.size());
            const fs::path p = remembered_.recent.substr(from, end - from);
            from = end + 1;
            if (!p.empty() && p != project_.path() && fs::exists(p, ec)) recent.push_back(p);
        }
        if (!recent.empty()) {
            ImGui::Dummy(ImVec2(0, em * 0.3f));
            title("Recent");
            const char* h_env = std::getenv("HOME");
            const std::string home = std::string(h_env ? h_env : "") + "/";
            for (const auto& p : recent) {
                std::string in = p.parent_path().string() + "/";
                if (home.size() > 1 && in.rfind(home, 0) == 0) in = "~/" + in.substr(home.size());
                if (row((p.filename().string() + "##" + p.string()).c_str(), false, text_size(in, em).x < room * 0.55f ? in : "")) {
                    leave();
                    unless_unsaved(unsaved(), [this, p] {
                        std::string error;
                        if (!open_root(p, &error)) say(error, true);
                    });
                }
                ImGui::SetItemTooltip("%s", p.c_str());
            }
        }
        ImGui::Dummy(ImVec2(0, em * 0.3f));
        title("Examples");
        for (const auto& e : examples()) {
            if (row((std::string(e.title) + "##" + e.folder).c_str(), false, e.where)) {
                leave();
                unless_unsaved(unsaved(), [this, &e] { open_example(e); });
            }
            ImGui::SetItemTooltip("%s", e.about);
        }
        ImGui::Dummy(ImVec2(0, em * 0.4f));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float seg = em * 1.9f;
        ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + em * 0.6f, p.y + (seg - em) / 2 - 1), kDim, "Show this at start");
        ImGui::SetCursorScreenPos(ImVec2(p.x + room - segments_width({{"On"}, {"Off"}}), p.y));
        if (int c = segments("at start", {{"On"}, {"Off"}}, preferences_.start_menu ? 0 : 1, seg, false); c >= 0) preferences_.start_menu = c == 0;
        mark("at start");
        start_height_ = std::ceil(std::max(ImGui::GetCursorPosY(), what_h));   // what it needs: to be in the middle
        ImGui::EndChild();
        if (!splash && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) leave();
    }

    // The animation, over the menu until it has faded in.
    ImDrawList* over = ImGui::GetForegroundDrawList();
    if (const float cover = 1 - smooth((t - kLogoIntro - kGlide * 0.5) / kFade); cover > 0) over->AddRectFilled(ImVec2(0, 0), screen, faded(kBg, cover));
    if (t < kLogoIntro + kGlide) {
        const float big = std::min(screen.x, screen.y) * 0.42f, u = smooth((t - kLogoIntro) / kGlide);
        const ImVec2 middle((screen.x - big) / 2, (screen.y - big) / 2);
        draw_logo(over, ImVec2(middle.x + (logo_place.x - middle.x) * u, middle.y + (logo_place.y - middle.y) * u), big + (side - big) * u, t);
    }
    ImGui::End();
}

}  // namespace studio
