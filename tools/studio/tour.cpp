// heapray-studio: the guided tour. One part of the window at a time stays lit, the rest is dimmed
// and cannot be clicked; a card beside it says what it is and what to do. The reader does it with
// the real buttons, and that is what moves the tour on.
//
// The dimming is four windows around the lit part, so that ImGui itself keeps the mouse from what
// is under them. Where the parts are: viewer::mark(), called where they are drawn.
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

#include "imgui.h"
#include "imgui_internal.h"
#include "studio.hpp"

namespace studio {

using namespace heapray;
using namespace viewer;
namespace fs = std::filesystem;

// What the reader has to do. Read: nothing, the card has a Next button.
enum class Do { Read, Run, Step, Follow, Slow, Inside, Growth, Measure };

struct Studio::TourStep {
    const char* place;           // as marked; "": nothing, the card is in the middle
    Tab tab;
    Do what;
    const char* title;
    const char* text;            // {run}, {next}, {slow}: their keys
    const char* ask = "";        // what to do, in yellow
    std::optional<Action> key = std::nullopt;   // the only key that works meanwhile
    bool needs_run = false, needs_study = false;
};

const std::vector<Studio::TourStep>& Studio::tour_steps() {
    static const std::vector<TourStep> steps = {
        {"editor", Tab::Code, Do::Read, "This is your program",
         "main() sets x to 5, then add_one() changes it through a pointer. After that, count_pairs() does a lot of small work. You can write any C++ program here."},
        {"run", Tab::Code, Do::Run, "Run it",
         "heapRay compiles the program, runs it, and records every single step it makes.", "Press Run, or {run}.", Action::Run},
        {"map", Tab::Map, Do::Read, "This is your computer",
         "The core does the work. The caches, L1, L2 and L3, keep copies of recent data close to it. RAM holds everything, but it is far away. The line shows where the data of this step came from.", "", {}, true},
        {"next", Tab::Map, Do::Step, "Walk through the run",
         "Your program has already ended: this is its recording, so you can go forward and back as you like. The line of code of each step is on the left.", "Press Next three times, or {next}.", Action::StepOn, true},
        {"details", Tab::Map, Do::Read, "What this step did",
         "In words: what was read or written, where it was found, and how long the core waited. L1 answers in a few cycles. RAM can take hundreds.", "", {}, true},
        {"variables", Tab::Map, Do::Follow, "Follow a variable",
         "These are the variables of your program. The one you follow is marked in blue on the map and on the timeline.", "Click x.", {}, true},
        {"next slow", Tab::Map, Do::Slow, "Find where it waited",
         "Most steps are fast. The slow ones had to go to L3 or RAM, and they are what makes a program slow.", "Press Next slow access, or {slow}.", Action::NextSlow, true},
        {"map", Tab::Map, Do::Inside, "Look inside",
         "Each box opens: a cache shows its lines, RAM shows its pages. Esc or Back takes you out again later.", "Click a box, such as L2 or RAM.", {}, true},
        {"tabs", Tab::Map, Do::Growth, "One run is not the whole story",
         "A program can be fast with 10 values and hopeless with 10,000. The Growth tab measures that.", "Open Growth.", Action::Growth},
        {"measure", Tab::Growth, Do::Measure, "Measure a function",
         "count_pairs is chosen, and so is what to expect: n², four times the work when n doubles. heapRay runs it with bigger and bigger n.", "Press Measure."},
        {"results", Tab::Growth, Do::Read, "Did it grow as expected?",
         "The verdict is at the top. In the charts, the dashed line is what you expected and the points are what was measured. Change the code, measure again, and the old curve stays to compare.", "", {}, false, true},
        {"messages", Tab::Code, Do::Read, "The helper",
         "After each run, it looks for what cost time for nothing: needless copies, loops against memory order, memory never given back. It explains why, and can show you a fix. Compiler errors appear here too."},
        {"", Tab::Code, Do::Read, "That is heapRay",
         "Write or open a program, run it, and look where its data goes. The examples each show one idea. This tour is always in the Help menu."}};
    return steps;
}

namespace {

std::string with_keys(std::string text) {
    for (const auto& [name, action] : {std::pair{"{run}", Action::Run}, std::pair{"{next}", Action::StepOn}, std::pair{"{slow}", Action::NextSlow}})
        if (size_t p = text.find(name); p != std::string::npos) text.replace(p, std::string(name).size(), key(action));
    return text;
}

// The tour's program is there, and nobody changed it or added to it.
bool untouched(const fs::path& folder, const Example& e) {
    std::error_code ec;
    size_t files = 0;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) files += is_source_file(it->path()) || is_header_file(it->path());
    std::ifstream f(folder / e.files.front().name, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return !ec && files == 1 && text == e.files.front().text;
}

constexpr double kPause = 0.7;   // the reader sees what the click did, then the tour moves on
constexpr float kDimming = 0.6f;

}  // namespace

void Studio::start_tour() {
    if (busy()) stop();
    start_ = false;
    Tour t;
    std::error_code ec;
    if (!files_.empty() && fs::exists(project_.path(), ec)) t.before = project_.path();
    const Example& e = tour_program();
    std::string name = e.folder;
    for (int i = 2; fs::exists(fs::path(options_.folder) / name, ec) && !untouched(fs::path(options_.folder) / name, e); ++i) name = e.folder + std::to_string(i);
    open_example(e, name);
    if (project_.folder != fs::path(options_.folder) / name) return;   // it could not be opened: the status line says why
    if (t.before == project_.path()) t.before.clear();
    // What an earlier program left behind is not about this one.
    view_.reset();
    forget_advice();
    replay_.reset();
    study_.stop();
    study_symbol_.clear();
    show_explorer_ = true;
    say("The tour: follow the card.");
    tour_ = t;
    enter_step(0);
}

void Studio::leave_tour(bool go_back) {
    if (!tour_) return;
    const fs::path before = tour_->before;
    tour_.reset();
    if (view_) view_->all_keys();
    if (busy()) stop();
    std::string error;
    std::error_code ec;
    if (go_back && !before.empty() && fs::exists(before, ec) && !open_path(before, &error)) say(error, true);
    else if (before.empty() || !go_back) say("The tour is in the Help menu whenever you want it.");
}

bool Studio::can_show(const TourStep& s) const {
    if (s.needs_run) return view_ && !compile_failed_;
    if (s.needs_study) return !study_.busy() && !study_.failed() && !study_symbol_.empty() && !study_.points().empty();
    return true;
}

void Studio::enter_step(size_t i) {
    Tour& t = *tour_;
    const TourStep& s = tour_steps()[i];
    t.at = i;
    t.since = ImGui::GetTime();
    t.done_at = -1;
    t.was_busy = false;
    t.trouble.clear();
    tab_ = s.tab;
    if (s.tab == Tab::Map && !can_show(s) && s.what != Do::Growth) tab_ = Tab::Code;
    if (s.what == Do::Growth && !view_) tab_ = Tab::Code;
    if (std::string(s.place) == "messages") welcome_ = false, show_advice_ = true, open_finding_ = SIZE_MAX;
    if (s.what == Do::Measure) {
        choose_function("count_pairs");
        if (function_.empty()) wanted_ = "count_pairs";   // not compiled yet: update() chooses it then
        target_ = Growth::Quadratic;
        memory_target_.reset();
    }
    if (view_ && s.needs_run) {
        if (std::string(s.place) == "details") view_->show_details();
        if (std::string(s.place) == "variables") view_->show_variables();
        if (s.what == Do::Follow) view_->follow_nothing();
        if (s.what == Do::Slow && !view_->slow_ahead()) view_->go_to_start();
        if (std::string(s.place) == "map") view_->show_whole();
    }
    t.moves = view_ ? view_->moves() : 0;
    ImGui::SetWindowFocus(nullptr);   // not in the editor: no key writes in the program
}

void Studio::move_tour(bool forward) {
    const auto& steps = tour_steps();
    size_t i = tour_->at;
    do {
        if (!forward && i == 0) return;
        i = forward ? i + 1 : i - 1;
        if (i >= steps.size()) return leave_tour(false);
    } while (!can_show(steps[i]));
    enter_step(i);
}

bool Studio::step_done() {
    Tour& t = *tour_;
    const TourStep& s = tour_steps()[t.at];
    if (busy()) t.was_busy = true, t.trouble.clear();
    const bool ended = t.was_busy && !busy();
    switch (s.what) {
    case Do::Read: return false;
    case Do::Run:
        if (ended && !view_) t.trouble = status_;
        else if (!busy() && status_bad_) t.trouble = status_;   // it did not even start
        return ended && view_ && !compile_failed_;
    case Do::Step: return view_ && view_->moves() >= t.moves + 3;
    case Do::Follow: return view_ && view_->follows();
    case Do::Slow: return view_ && view_->moves() > t.moves;
    case Do::Inside: return view_ && view_->looks_inside();
    case Do::Growth: return tab_ == Tab::Growth;
    case Do::Measure: {
        const bool good = !study_.failed() && !study_.points().empty() && growth_error_.empty() && study_symbol_ == function_;
        if (ended && !good) t.trouble = growth_error_.empty() ? status_ : growth_error_;
        else if (!busy() && status_bad_) t.trouble = status_;
        return ended && good;
    }
    }
    return false;
}

// Between two frames: a step may change what the window shows.
void Studio::prepare_tour() {
    Tour& t = *tour_;
    if (t.done_at < 0) {
        if (step_done()) t.done_at = ImGui::GetTime();
    } else if (ImGui::GetTime() - t.done_at > kPause) {
        move_tour(true);
    }
    // In a small window the list shares its place with "This step": a click there must not hide it.
    if (view_ && tour_ && tour_steps()[tour_->at].what == Do::Follow) view_->show_variables();
    if (view_ && tour_) view_->only_key(tour_->done_at < 0 ? tour_steps()[tour_->at].key : std::nullopt);
}

void Studio::tour_keys() {
    const TourStep& s = tour_steps()[tour_->at];
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) return leave_tour(true);
    const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
    if (s.what == Do::Read && enter) {
        if (tour_->at + 1 == tour_steps().size()) leave_tour(true);
        else move_tour(true);
        return;
    }
    if (tour_->done_at >= 0 || !s.key) return;
    if (s.what == Do::Run && pressed(Action::Run) && !busy()) run();
    if (s.what == Do::Growth && pressed(Action::Growth)) tab_ = Tab::Growth;
}

void Studio::draw_tour() {
    Tour& t = *tour_;
    const auto& steps = tour_steps();
    const TourStep& s = steps[t.at];
    const float em = ImGui::GetFontSize();
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const ImVec2 middle(screen.x / 2, screen.y / 2);

    // The hole goes from one part to the next, rather than jumping.
    const std::optional<Marked> lit = *s.place ? marked(s.place) : std::nullopt;
    ImVec2 a = lit ? lit->a : middle, b = lit ? lit->b : middle;
    if (lit) {
        const float grow = em * 0.3f;
        a = ImVec2(std::max(a.x - grow, 0.0f), std::max(a.y - grow, 0.0f));
        b = ImVec2(std::min(b.x + grow, screen.x), std::min(b.y + grow, screen.y));
    }
    if (t.a.x < 0) t.a = ImVec2(0, 0), t.b = screen;   // from the whole window
    const float k = 1 - std::exp(-ImGui::GetIO().DeltaTime * 14);
    for (auto [now, wanted] : {std::pair{&t.a.x, a.x}, std::pair{&t.a.y, a.y}, std::pair{&t.b.x, b.x}, std::pair{&t.b.y, b.y}}) {
        *now += (wanted - *now) * k;
        if (std::abs(wanted - *now) < 1) *now = wanted;
    }
    const ImVec2 p = t.a, q = t.b;

    // What may be clicked: only while there is something to do there.
    const bool open = lit && s.what != Do::Read && t.done_at < 0 && !busy();
    // (Not NoBringToFrontOnFocus: ImGui puts such a window behind the others, under what it should dim.)
    const ImGuiWindowFlags plain = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing;
    auto cover = [&](const char* name, ImVec2 from, ImVec2 to, float dim) {
        if (to.x - from.x < 1 || to.y - from.y < 1) return;
        ImGui::SetNextWindowPos(from);
        ImGui::SetNextWindowSize(ImVec2(to.x - from.x, to.y - from.y));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, dim));
        ImGui::Begin(name, nullptr, plain);
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
    };
    cover("##tour above", ImVec2(0, 0), ImVec2(screen.x, p.y), kDimming);
    cover("##tour below", ImVec2(0, q.y), screen, kDimming);
    cover("##tour left", ImVec2(0, p.y), ImVec2(p.x, q.y), kDimming);
    cover("##tour right", ImVec2(q.x, p.y), ImVec2(screen.x, q.y), kDimming);
    if (!open) cover("##tour lit", p, q, 0);

    // Above the dimming, whichever of them was there first; below a menu or a dialog.
    auto to_front = [] {
        if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    };
    if (lit) {   // the outline: a window of its own, under the card
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(screen);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
        ImGui::Begin("##tour outline", nullptr, plain | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground);
        ImGui::GetWindowDrawList()->AddRect(p, q, kAccentInk, 0, 2.0f);
        to_front();
        ImGui::End();
        ImGui::PopStyleVar();
    }

    // The card: beside the lit part where there is room, else at the bottom of the side that hides least of it.
    const float w = std::min(em * 25, screen.x - em * 2), gap = em * 0.9f;
    const ImVec2 size(t.card.x > 0 ? t.card.x : w + em * 2.4f, t.card.y > 0 ? t.card.y : em * 16);
    ImVec2 at(middle.x - size.x / 2, middle.y - size.y / 2);
    if (lit) {
        const float x = std::clamp(a.x, gap, std::max(gap, screen.x - size.x - gap)), y = std::clamp(a.y, gap, std::max(gap, screen.y - size.y - gap));
        if (b.y + gap + size.y + gap < screen.y) at = ImVec2(x, b.y + gap);
        else if (b.x + gap + size.x + gap < screen.x) at = ImVec2(b.x + gap, y);
        else if (a.x - gap - size.x - gap > 0) at = ImVec2(a.x - gap - size.x, y);
        else if (a.y - gap - size.y - gap > 0) at = ImVec2(x, a.y - gap - size.y);
        else at = ImVec2(a.x > screen.x - b.x ? gap : screen.x - size.x - gap, std::min(b.y, screen.y) - size.y - gap);
    }
    ImGui::SetNextWindowPos(at);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 1.2f, em));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, v4(kRaised));
    ImGui::PushStyleColor(ImGuiCol_Border, v4(kAccentInk));
    ImGui::Begin("##tour card", nullptr, plain | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    to_front();
    const bool last = t.at + 1 == steps.size();
    if (!last) caption(std::to_string(t.at + 1) + " of " + std::to_string(steps.size() - 1));
    flow({{s.title, kText, true}}, 21, w);
    flow({{s.text, kSilver}}, kBody, w);
    if (t.done_at >= 0) {
        const ImVec2 c = ImGui::GetCursorScreenPos();
        draw_icon(ImGui::GetWindowDrawList(), Icon::Check, ImVec2(c.x + em * 0.5f, c.y + em * 0.65f), em * 0.8f, kAccentInk);
        ImGui::SetCursorScreenPos(ImVec2(c.x + em * 1.4f, c.y));
        flow({{"Done", kAccentInk, true}}, kBody, w - em * 1.4f);
    } else if (busy()) {
        flow({{status_, kAccentInk}}, kBody, w);
    } else if (*s.ask) {
        std::string ask = with_keys(s.ask);
        if (s.what == Do::Step && view_ && view_->moves() > t.moves) ask = std::to_string(3 - std::min<uint64_t>(view_->moves() - t.moves, 3)) + " more.";
        flow({{ask, kAccentInk, true}}, kBody, w);
    }
    if (!t.trouble.empty() && !busy()) flow({{t.trouble, kErrorText}, {" You can try again, skip this, or leave the tour.", kSilver}}, kBody, w);
    ImGui::Dummy(ImVec2(w, em * 0.2f));

    // One of these at most: they change the step.
    std::function<void()> then;
    if (last) {
        const bool other = !t.before.empty();
        if (button("Choose an example")) then = [this] { leave_tour(false), show_start(false); };
        ImGui::SameLine();
        const std::string back = other ? "Back to " + t.before.stem().string() : "Go to the editor";
        if (button((back + "###end").c_str(), {.look = Look::Primary, .key = "Enter"})) then = [this] { leave_tour(true); };
        mark("tour next");
    } else {
        if (button("Leave", {.look = Look::Quiet, .key = "Esc", .bold = false})) then = [this] { leave_tour(true); };
        mark("tour leave");
        const ButtonStyle next{.look = Look::Primary, .key = "Enter"}, skip{.bold = false};
        const bool reads = s.what == Do::Read;
        const float needed = button_width("Back", skip) + ImGui::GetStyle().ItemSpacing.x + (reads ? button_width("Next", next) : button_width("Skip this", skip));
        ImGui::SameLine(ImGui::GetStyle().WindowPadding.x + em * 0.5f + w - needed);
        ImGui::BeginDisabled(t.at == 0 || busy());
        if (button("Back", skip)) then = [this] { move_tour(false); };
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(!reads && (busy() || t.done_at >= 0));
        if (reads ? button("Next", next) : button("Skip this", skip)) then = [this] { move_tour(true); };
        ImGui::EndDisabled();
        mark("tour next");
    }
    t.card = ImGui::GetWindowSize();
    ImGui::End();

    if (then) then();
}

}  // namespace studio
