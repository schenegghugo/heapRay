// heapray-studio: the Growth tab. What happens to the steps and the memory of one function each
// time n doubles, against what the learner expected.
#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <system_error>
#include <utility>

#include "imgui.h"
#include "studio.hpp"

namespace studio {

using namespace heapray;
using namespace viewer;
namespace fs = std::filesystem;

namespace {

// What was measured is light, what was expected is yellow and dashed: neither is a colour of the map.
ImU32 grid_color() { return mix(kLine, kLineStrong, 0.4f); }
constexpr const char* kSnippet = "int n = 0;\nstd::cin >> n;      // #include <iostream>";
constexpr const char* kEnvSnippet = "int n = std::atoi(std::getenv(\"HEAPRAY_N\"));      // #include <cstdlib>";
constexpr size_t kSizes = 8;              // 100 to 12,800, doubling
constexpr double kRunSeconds = 15;        // no bigger size after one that took this long

std::string amount(double v, bool bytes) {
    char b[32];
    if (bytes && v >= 1 << 20) std::snprintf(b, sizeof b, "%.3g MiB", v / (1 << 20));
    else if (bytes && v >= 1024) std::snprintf(b, sizeof b, "%.3g KiB", v / 1024);
    else if (bytes) std::snprintf(b, sizeof b, "%.0f B", v);
    else if (v >= 1e6) std::snprintf(b, sizeof b, "%.3gM", v / 1e6);
    else if (v >= 1e4) std::snprintf(b, sizeof b, "%.3gK", v / 1e3);
    else std::snprintf(b, sizeof b, "%.0f", v);
    return b;
}

// 1, 2 or 5 times a power of ten (of two, for bytes), for about 4 grid lines.
double tick_step(double max, bool bytes) {
    double raw = std::max(max, 1.0) / 4;
    if (bytes) return std::exp2(std::ceil(std::log2(raw)));
    double p = std::pow(10, std::floor(std::log10(raw)));
    for (double m : {1.0, 2.0, 5.0})
        if (m * p >= raw) return m * p;
    return 10 * p;
}

// "4", "2.3"
std::string times(double r) {
    char b[24];
    std::snprintf(b, sizeof b, r >= 100 ? "%.0f" : "%.1f", r);
    std::string s = b;
    if (s.size() > 2 && s.substr(s.size() - 2) == ".0") s.resize(s.size() - 2);
    return s;
}

// What a doubling of n multiplies the steps by, if they grow like this.
double doubling(Growth g, double from, double to) {
    const double a = growth_value(g, from), b = growth_value(g, to);
    return a > 0 ? b / a : 1;
}

// The same over all the sizes: the usual factor for one doubling.
double usual(double first, double last, size_t doublings) { return first > 0 && doublings ? std::pow(last / first, 1.0 / double(doublings)) : 1; }
double usual(Growth g, const std::vector<double>& ns) { return usual(growth_value(g, ns.front()), growth_value(g, ns.back()), ns.size() - 1); }

void text_at(ImDrawList* dl, ImVec2 p, ImU32 color, const std::string& s, bool bold = false) {
    dl->AddText(bold ? fonts().bold : fonts().ui, ImGui::GetFontSize() * kSmall / kBody, p, color, s.c_str());
}

// A line of points, measured at sizes that double.
struct Series {
    const std::vector<double>* ns = nullptr;
    const std::vector<double>* ys = nullptr;
};

// What was measured at each size, against what was expected, and an earlier run faded. Sizes
// double, so they are evenly spaced: by log2(n). `example`: made up, faded, no title.
struct Chart {
    const char* id = "";
    std::string name;
    const char* about = "";
    bool bytes = false;
    Series now, before;
    std::string before_label;   // "before", or the other function's name
    std::optional<Growth> target;
    std::string stopped;
    bool example = false;
};

void size_chart(const Chart& c, ImVec2 size) {
    ImGui::BeginChild(c.id, size, c.example ? ImGuiChildFlags_None : ImGuiChildFlags_Borders);
    const float em = ImGui::GetFontSize(), small = em * kSmall / kBody;
    if (!c.example) {
        title(c.name);
        caption(c.about);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
    if (c.example) dashed_rect(dl, at, ImVec2(at.x + room.x - 1, at.y + room.y - 1), kLineStrong, 1);
    const ImVec2 p0(at.x + em * 5, at.y + em * 1.6f), p1(at.x + room.x - em * 1.5f, at.y + room.y - em * (c.stopped.empty() ? 1.8f : 3.1f));
    const std::vector<double> empty;
    const std::vector<double>& ns = c.now.ns ? *c.now.ns : empty;
    const std::vector<double>& ys = c.now.ys ? *c.now.ys : empty;
    const bool has_before = c.before.ns && c.before.ys && !c.before.ns->empty() && c.before.ns->size() == c.before.ys->size();
    if ((ns.empty() && !has_before) || p1.x - p0.x < em * 4 || p1.y - p0.y < em * 3) {
        ImGui::EndChild();
        return;
    }
    const ImU32 ink = c.example ? mix(kBg, kText, 0.45f) : kText, faded = mix(kBg, kText, 0.35f), expected_ink = c.example ? mix(kBg, kAccentInk, 0.57f) : kAccentInk;

    // Every size of either run, for the x axis.
    std::vector<double> sizes = ns;
    if (has_before) sizes.insert(sizes.end(), c.before.ns->begin(), c.before.ns->end());
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    const double lo = std::log2(std::max(sizes.front(), 1.0)), hi = std::log2(std::max(sizes.back(), 1.0));
    double max_y = 1;
    for (double y : ys) max_y = std::max(max_y, y);
    if (has_before)
        for (double y : *c.before.ys) max_y = std::max(max_y, y);
    max_y *= 1.08;
    auto x_of = [&](double n) { return p0.x + (hi > lo ? float((std::log2(std::max(n, 1.0)) - lo) / (hi - lo)) : 0.5f) * (p1.x - p0.x); };
    auto y_of = [&](double y) { return p1.y - float(y / max_y) * (p1.y - p0.y); };

    const double step = tick_step(max_y, c.bytes);
    for (double y = 0; y <= max_y; y += step) {
        const float sy = y_of(y);
        dl->AddLine(ImVec2(p0.x, sy), ImVec2(p1.x, sy), y == 0 ? kLineStrong : grid_color());
        const std::string text = amount(y, c.bytes);
        text_at(dl, ImVec2(p0.x - em * 0.7f - text_size(text, small).x, sy - small * 0.6f), kDim, text);
    }
    float free_to = FLT_MAX;   // labels from the biggest size, while they have room
    for (size_t i = sizes.size(); i-- > 0;) {
        const std::string text = (i + 1 == sizes.size() ? "n = " : "") + commas(uint64_t(sizes[i]));
        const float w = text_size(text, small).x, x = std::min(x_of(sizes[i]) - w / 2, p1.x + em - w);
        if (x + w + em * 0.6f > free_to) continue;
        text_at(dl, ImVec2(x, p1.y + em * 0.4f), kDim, text);
        free_to = x;
    }
    if (!c.stopped.empty()) text_at(dl, ImVec2(std::max(at.x, p1.x + em - text_size(c.stopped, small).x), p1.y + em * 1.7f), kSilver, c.stopped);

    std::vector<double> expected;   // from the first size measured, where that growth would go
    if (c.target && !ns.empty() && growth_value(*c.target, ns.front()) > 0)
        for (double n : ns) expected.push_back(ys.front() * growth_value(*c.target, n) / growth_value(*c.target, ns.front()));

    dl->PushClipRect(ImVec2(p0.x - 6, p0.y - 6), ImVec2(p1.x + 6, p1.y + 6), true);
    if (has_before) {   // under the rest
        const auto& bn = *c.before.ns;
        const auto& by = *c.before.ys;
        for (size_t i = 0; i + 1 < bn.size(); ++i) dl->AddLine(ImVec2(x_of(bn[i]), y_of(by[i])), ImVec2(x_of(bn[i + 1]), y_of(by[i + 1])), faded, 2);
        for (size_t i = 0; i < bn.size(); ++i) dl->AddCircleFilled(ImVec2(x_of(bn[i]), y_of(by[i])), 4, faded);
    }
    if (!expected.empty()) {
        std::vector<ImVec2> line;
        for (size_t i = 0; i < ns.size(); ++i) line.push_back(ImVec2(x_of(ns[i]), y_of(std::min(expected[i], max_y * 8))));
        dashed_line(dl, line, expected_ink, 2);
    }
    for (size_t i = 0; i + 1 < ns.size(); ++i) dl->AddLine(ImVec2(x_of(ns[i]), y_of(ys[i])), ImVec2(x_of(ns[i + 1]), y_of(ys[i + 1])), ink, 2);
    double hovered_n = -1;
    float nearest = em * 1.5f;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    auto near = [&](double n, double y) {
        const ImVec2 p(x_of(n), y_of(y));
        if (const float d = std::hypot(mouse.x - p.x, mouse.y - p.y); d < nearest) nearest = d, hovered_n = n;
    };
    for (size_t i = 0; i < ns.size(); ++i) {
        const ImVec2 p(x_of(ns[i]), y_of(ys[i]));
        draw_icon(dl, Icon::Square, p, 12, kPanel);
        draw_icon(dl, Icon::Square, p, 8, ink);
        near(ns[i], ys[i]);
    }
    if (has_before)
        for (size_t i = 0; i < c.before.ns->size(); ++i) near((*c.before.ns)[i], (*c.before.ys)[i]);
    dl->PopClipRect();

    // Values on the chart itself: the last one measured, where the expected line ends, and the
    // earlier run's name. Each keeps out of the way of the ones before it.
    std::vector<float> taken;
    auto label = [&](ImVec2 p, const std::string& text, ImU32 color, bool below) {
        const float w = text_size(text, small, true).x;
        float y = below ? p.y + em * 0.3f : p.y - small * 1.5f;
        for (int tries = 0; tries < 4; ++tries) {
            const bool clash = std::any_of(taken.begin(), taken.end(), [&](float t) { return std::abs(t - y) < small * 1.35f; });
            if (!clash) break;
            y += below ? small * 1.4f : -small * 1.4f;
        }
        y = std::clamp(y, p0.y - em * 1.2f, p1.y - small * 1.3f);
        const ImVec2 a(std::max(p0.x, p.x - w - em * 0.9f), y);
        dl->AddRectFilled(ImVec2(a.x - 2, a.y), ImVec2(a.x + w + 2, a.y + small * 1.25f), kPanel);
        text_at(dl, a, color, text, true);
        taken.push_back(y);
    };
    if (!ns.empty()) {
        const ImVec2 end(x_of(ns.back()), y_of(ys.back()));
        if (ns.size() > 1) label(end, c.example ? "measured" : c.bytes ? amount(ys.back(), true) : commas(uint64_t(ys.back())) + " steps", ink, false);
        if (!expected.empty() && ns.size() > 1) {
            size_t i = ns.size() - 1;   // the last place where it is still on the chart
            while (i > 0 && expected[i] > max_y) --i;
            label(ImVec2(x_of(ns[i]), y_of(std::min(expected[i], max_y))), std::string("expected, ") + growth_name(*c.target), expected_ink, expected[i] < ys[i]);
        }
    }
    if (has_before) {
        const double n = c.before.ns->back(), y = c.before.ys->back();
        const bool below = !ns.empty() && y < ys.back();
        label(ImVec2(x_of(n), y_of(y)), c.before_label, mix(kBg, kText, 0.6f), below);
    }
    if (hovered_n >= 0 && ImGui::IsWindowHovered()) {
        auto value_at = [&](const Series& s) -> std::string {
            if (!s.ns || !s.ys) return "";
            for (size_t i = 0; i < s.ns->size(); ++i)
                if ((*s.ns)[i] == hovered_n) return commas(uint64_t((*s.ys)[i])) + (c.bytes ? " bytes" : " steps");
            return "";
        };
        std::string tip = "n = " + commas(uint64_t(hovered_n));
        if (const std::string v = value_at(c.now); !v.empty()) tip += "\n" + std::string(has_before ? "now: " : "") + v;
        if (const std::string v = has_before ? value_at(c.before) : ""; !v.empty()) tip += "\n" + c.before_label + ": " + v;
        ImGui::SetTooltip("%s", tip.c_str());
    }
    ImGui::EndChild();
}

// "75% fewer steps", "×3.2 more memory", "the same memory"
std::string change(double before, double now, const char* what) {
    const bool steps = std::string(what) == "steps";
    if (before <= 0 || now <= 0 || std::abs(now - before) <= before * 0.01) return std::string("the same ") + what;
    if (now < before) return std::to_string(int(std::lround((1 - now / before) * 100))) + "% " + (steps ? "fewer " : "less ") + what;
    if (now >= before * 2) return "×" + times(now / before) + " more " + what;
    return std::to_string(int(std::lround((now / before - 1) * 100))) + "% more " + what;
}

// "bubble_sort(std::vector<int>&)" is bubble_sort.
std::string short_name(const std::string& name) { return name.substr(0, name.find('(')); }

// In a list of choices: the name, and what a doubling of n does.
std::string choice(Growth g) {
    const char* what[] = {"the same", "one step more", "twice", "just over ×2", "four times", "eight times"};
    return std::string(growth_name(g)) + " · " + what[size_t(g)];
}

void pick_growth(const char* id, std::optional<Growth>& g, bool memory) {
    ImGui::SetNextItemWidth(-1);
    if (!ImGui::BeginCombo(id, g ? choice(*g).c_str() : "don't check")) return;
    if (ImGui::Selectable("don't check", !g)) g.reset();
    for (Growth x : kAllGrowths) {
        if (ImGui::Selectable(choice(x).c_str(), g == x)) g = x;
        ImGui::SetItemTooltip("%s", growth_hint(x, memory));
    }
    ImGui::EndCombo();
}

void numbered(int number, const std::vector<Span>& text, float width) {
    const float em = ImGui::GetFontSize();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    number_box(ImGui::GetWindowDrawList(), p, em * 1.6f, std::to_string(number), kAccent, kOnAccent, em);
    ImGui::SetCursorScreenPos(ImVec2(p.x + em * 2.4f, p.y + em * 0.15f));
    flow(text, kBody, width - em * 2.4f);
}

void code_box(const char* code, float width) {
    const float em = ImGui::GetFontSize();
    const ImVec2 p = ImGui::GetCursorScreenPos(), t = ImGui::CalcTextSize(code);
    const float w = std::max(width, t.x + em * 2), h = t.y + em * 1.6f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kPanel);
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), kLineStrong);
    dl->AddText(ImVec2(p.x + em, p.y + em * 0.8f), kText, code);
    ImGui::Dummy(ImVec2(w, h));
}

}  // namespace

// All the code of the program, as edited: to see how it gets n.
std::string Studio::program_text() {
    std::string all;
    for (auto& f : files_) all += f->editor.GetText();
    if (text_times_ != times_) {
        text_times_ = times_;
        closed_text_.clear();
        for (const auto& [path, time] : times_) {
            Document d;
            std::string text, error;
            d.path = path;
            if (d.load(text, &error)) closed_text_[path] = std::move(text);
        }
    }
    for (const auto& [path, text] : closed_text_)
        if (!find(path)) all += text;
    return all;
}

// How n reaches the program, in a sentence: "" if it does not.
std::string Studio::n_comes_from(const std::string& code) const {
    if (arguments_.find("{n}") != std::string::npos) return "n reaches the program through its arguments: {n} is replaced by each size.";
    if (input_.find("{n}") != std::string::npos) return "n reaches the program through its input: {n} is replaced by each size.";
    if (code.find("HEAPRAY_N") != std::string::npos) return "n reaches the program through HEAPRAY_N: it is set to each size.";
    return "";
}

void Studio::list_functions() {
    functions_ = Symbolizer::functions_of(session_.program_path(), project_.folder.string());
    bool still = std::any_of(functions_.begin(), functions_.end(), [&](const FunctionInfo& f) { return f.symbol == function_; });
    if (!still) function_.clear();
    if (!wanted_.empty()) {
        if (const auto* f = function_named(wanted_, "", 0)) function_ = f->symbol;
        wanted_.clear();
    }
    if (function_.empty() && functions_.size() == 2)   // main and one other: that one
        function_ = functions_[functions_[0].name == "main" ? 1 : 0].symbol;
}

const FunctionInfo* Studio::function_named(const std::string& name, const std::string& file, int line) const {
    const FunctionInfo* found = nullptr;
    for (const auto& f : functions_) {
        std::string plain = f.name.substr(0, f.name.find_first_of("(<"));
        if (size_t colon = plain.rfind("::"); colon != std::string::npos) plain.erase(0, colon + 2);
        if (plain != name) continue;
        if (!found || (f.decl.file == file && f.decl.line == line)) found = &f;
    }
    return found;
}

void Studio::measure_function(const std::string& name, const std::string& file, int line) {
    tab_ = Tab::Growth;
    if (const auto* f = function_named(name, file, line)) {
        function_ = f->symbol;
        say("Say how you expect the steps of " + name + " to grow, then Measure.");
    } else {
        wanted_ = name;   // it was written since: compile to know it
        if (!busy()) compile();
    }
}

bool Studio::choose_function(const std::string& name) {
    const auto* f = function_named(name, "", 0);
    if (f) function_ = f->symbol;
    return f;
}

// Compiles; update() then starts the runs.
void Studio::measure() {
    growth_error_.clear();
    study_.stop();
    for (const auto& f : functions_)
        if (f.symbol == function_) study_name_ = f.name;
    const bool started = compile();
    measure_pending_ = started;
}

void Studio::start_study() {
    measure_pending_ = false;
    if (function_.empty()) {
        growth_error_ = "Choose a function first.";
        say(growth_error_, true);
        return;
    }
    StudyRequest r;
    r.run.trace_tool = options_.trace_tool;
    r.run.function = function_;
    r.run.command = {session_.program_path()};
    for (auto& a : split_command(arguments_)) r.run.command.push_back(std::move(a));
    r.run.input = input_;
    r.run.folder = project_.folder.string();
    r.target = target_;
    // Smaller than on the command line, and up from a size that any shape allows: the answer
    // should come in seconds.
    for (uint64_t n = 100; r.sizes.size() < kSizes; n *= 2) r.sizes.push_back(n);
    r.step_budget = 20'000'000;
    r.run_seconds = kRunSeconds;
    study_times_ = times_;
    for (const auto& f : functions_)
        if (f.symbol == function_) study_name_ = f.name;
    study_symbol_ = function_;
    if (!study_.start(r, &growth_error_)) return;
    say("Measuring " + study_name_ + "...");
}

void Studio::update_growth() {
    if (!study_.busy()) return;
    study_.update();
    if (study_.busy()) {
        say("Measuring " + study_name_ + " at n = " + commas(study_.measuring()) + "...");
        return;
    }
    if (study_.failed()) {
        growth_error_ = study_.error();
        if (growth_error_.find("never ran") != std::string::npos) growth_error_ = study_name_ + " was never called. Call it from main(), then measure again.";
        say(growth_error_, growth_error_ != "Stopped.");
    } else {
        GrowthRun run{study_name_, study_symbol_, {}, {}, {}, study_times_};
        for (const auto& p : study_.sorted()) {
            run.ns.push_back(double(p.n));
            run.steps.push_back(double(p.s.steps));
            run.memory.push_back(double(p.s.memory()));
        }
        if (!reference_kept_ && latest_) reference_ = std::move(latest_);
        latest_ = std::move(run);
        std::string other;   // something to compare it with
        for (const auto& f : functions_)
            if (f.symbol != study_symbol_ && f.name != "main" && other.empty()) other = f.name;
        if (reference_)
            say("Measured " + study_name_ + " at " + std::to_string(study_.points().size()) + " sizes, against " +
                (reference_->symbol == study_symbol_ ? "the measurement before" : short_name(reference_->name)) + ", faded.");
        else
            say("Measured " + study_name_ + " at " + std::to_string(study_.points().size()) + " sizes." +
                (other.empty() ? " Change the code and measure again to see what it saves." : " Try " + other + " with the same expectation to compare."));
    }
}

void Studio::draw_growth() {
    const float em = ImGui::GetFontSize(), gap = ImGui::GetStyle().ItemSpacing.x;
    const std::string code = program_text(), from = n_comes_from(code);
    const ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
    const Side left{"growth.choices", 0, room.x, std::min(0.3f, em * 14 / room.x), 0.45f};
    const float choices_w = std::clamp(pane(left.key, em * 20 / room.x), left.lo, left.hi) * room.x;
    ImGui::BeginChild("choices", ImVec2(choices_w, 0), ImGuiChildFlags_Borders);
    draw_choices(from, code);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em, em * 0.4f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, v4(kBg));
    ImGui::BeginChild("results", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (measure_pending_ || study_.busy() || !study_.points().empty()) draw_results();
    else draw_nothing_measured(!from.empty(), code);
    ImGui::EndChild();
    mark("results");
    Side s = left;
    s.now = choices_w / room.x;
    border(s, ImVec2(at.x + choices_w, at.y), ImVec2(at.x + choices_w + gap, at.y + room.y), true);
}

void Studio::draw_choices(const std::string& n_from, const std::string& code) {
    const float em = ImGui::GetFontSize();
    const bool measuring = measure_pending_ || study_.busy(), working = busy();
    title("When n doubles, how much more work is it?", 19);
    ImGui::BeginDisabled(measuring);
    caption("Function");
    if (functions_.empty()) {
        ImGui::BeginDisabled(working);
        if (button("List them", {.key = key_text(Action::Check)})) compile();
        ImGui::SetItemTooltip("Compile the program to know its functions");
        ImGui::EndDisabled();
    } else {
        const float rows = float(std::clamp<size_t>(functions_.size(), 3, 8));
        ImGui::BeginChild("functions", ImVec2(0, rows * em * 1.75f + ImGui::GetStyle().WindowPadding.y * 2), ImGuiChildFlags_Borders);
        for (const auto& f : functions_) {
            if (f.name == "main") ImGui::PushStyleColor(ImGuiCol_Text, v4(kDim));
            if (row((f.name + "##" + f.symbol).c_str(), f.symbol == function_)) function_ = f.symbol;
            if (f.name == "main") ImGui::PopStyleColor();
            ImGui::SetItemTooltip("%s, line %d", fs::path(f.decl.file).filename().c_str(), f.decl.line);
        }
        ImGui::EndChild();
    }
    caption("You expect the steps to grow like");
    pick_growth("##target", target_, false);
    caption("and the extra memory");
    pick_growth("##memory", memory_target_, true);
    ImGui::Spacing();
    if (!n_from.empty()) caption(n_from.c_str(), kSilver);
    if (n_from.empty()) {
        if ((code.find("cin") != std::string::npos || code.find("scanf") != std::string::npos) && button("Use {n} as the input")) input_ = input_.empty() ? "{n}\n" : input_ + "\n{n}\n";
        if (code.find("argv") != std::string::npos && button("Use {n} as an argument")) arguments_ += arguments_.empty() ? "{n}" : " {n}";
    }
    ImGui::EndDisabled();

    const float w = ImGui::GetContentRegionAvail().x;
    if (measuring) {
        if (button("Stop", {.look = Look::Danger, .icon = Icon::Square, .size = {w, em * 2.9f}})) stop();
        mark("measure");
        if (study_.busy()) {
            const std::string now = "Size " + std::to_string(study_.points().size() + 1) + " · n = " + commas(study_.measuring()) + " · stops by itself when a size takes over " + std::to_string(int(kRunSeconds)) + " s";
            caption(now.c_str(), kSilver);
        }
    } else {
        std::string why;   // not now
        if (session_.busy()) why = "The program is running: wait, or stop it.";
        else if (n_from.empty()) why = "Choose how the program gets n first.";
        else if (function_.empty() && !functions_.empty()) why = "Choose a function first.";
        ImGui::BeginDisabled(!why.empty());
        const bool again = study_symbol_ == function_ && !study_.points().empty();
        if (button(again ? "Measure again##measure" : "Measure##measure", {.look = why.empty() ? Look::Primary : Look::Normal, .size = {w, em * 2.9f}})) measure();
        mark("measure");
        ImGui::EndDisabled();
        if (!why.empty()) caption(why.c_str(), kSilver);
        else caption(("Sizes 100 to " + commas(100ull << (kSizes - 1)) + ", doubling; it stops before a size that would take long.").c_str());
    }
    if (!growth_error_.empty()) flow({{growth_error_, kErrorText}});
}

// n becomes something the program reads, so that its size can change.
void Studio::insert_n() {
    OpenFile* in = nullptr;
    const SourceFunction* at = nullptr;
    auto look = [&](OpenFile& f) {
        place_marks(f);
        for (const auto& fn : f.functions)
            if (fn.name == "main") in = &f, at = &fn;
    };
    for (auto& f : files_) look(*f);
    for (const auto& path : project_.sources) {
        if (in || find(path) || !show_file(path)) continue;
        look(*find(path));
    }
    if (!in || !at) {
        say("There is no main() to put it in: write one first.", true);
        return;
    }
    const std::string text = in->editor.GetText();
    size_t pos = 0, line = 0;
    for (; int(line) + 1 < at->line && pos < text.size(); ++pos) line += text[pos] == '\n';
    const size_t brace = text.find('{', pos);
    if (brace == std::string::npos) return;
    size_t start = pos;
    for (size_t i = pos; i < brace; ++i)
        if (text[i] == '\n') ++line, start = i + 1;
    in->editor.InsertSectionText(TextEditor::DocPos(line, brace + 1 - start), "\n    int n = 0;\n    std::cin >> n;   // the size of the data");
    size_t to = line + 2;
    if (text.find("<iostream>") == std::string::npos) in->editor.InsertSectionText(TextEditor::DocPos(0, 0), "#include <iostream>\n"), ++to;
    input_ = "{n}\n";
    show_file(in->doc.path, int(to) + 1);
    say("Now use n as the size of your data, then measure on the Growth tab (" + key(Action::Growth) + ").", false, [this] { tab_ = Tab::Growth; });
}

void Studio::draw_nothing_measured(bool has_n, const std::string& code) {
    const float em = ImGui::GetFontSize(), w = std::min(ImGui::GetContentRegionAvail().x, em * 48);
    ImGui::Dummy(ImVec2(0, em * 0.5f));
    if (has_n || code.find("cin") != std::string::npos || code.find("argv") != std::string::npos || code.find("scanf") != std::string::npos) {
        title("Does your function slow down the way you think?", kTitle);
        flow({{"heapRay runs one function at bigger and bigger sizes, doubling n each time, and counts its steps.", kSilver}}, kBody, w);
        ImGui::Spacing();
        numbered(1, {{"Choose a function", kText, true}, {functions_.empty() ? " on the left. Check for errors (" + key(Action::Check) + ") lists them." : " on the left.", kSilver}}, w);
        numbered(2, {{"Say what you expect", kText, true}, {", for example O(n log n): a bit more than twice the work when n doubles.", kSilver}}, w);
        numbered(3, {{"Measure.", kText, true}, {" The answer looks like this (an example):", kSilver}}, w);
        ImGui::Spacing();
        static const std::vector<double> ns = {100, 200, 400, 800, 1600}, ys = {700, 1600, 3700, 8300, 18500};
        Chart c;
        c.id = "example";
        c.now = {&ns, &ys};
        c.target = Growth::NLogN;
        c.example = true;
        size_chart(c, ImVec2(w, std::min(em * 17, std::max(ImGui::GetContentRegionAvail().y - em, em * 8))));
        return;
    }
    title("This program has no size to change yet", kTitle);
    flow({{"It would do the same work every time, so there is no growth to measure. Give it an n, then use n as the size of its data.", kSilver}}, kBody, w);
    ImGui::Spacing();
    title("Easiest: read it from the input");
    code_box(kSnippet, w);
    if (button("Copy")) ImGui::SetClipboardText("int n = 0;\nstd::cin >> n;\n");
    ImGui::SameLine();
    if (button("Insert at the start of main()", {.look = Look::Primary})) insert_n();
    flow({{"heapRay then types each size into the input for you, as {n}.", kSilver}}, kBody, w);
    ImGui::Spacing();
    if (fold("Without input: read it from HEAPRAY_N")) {
        flow({{"heapRay sets this environment variable to each size.", kSilver}}, kBody, w);
        code_box(kEnvSnippet, w);
        if (button("Copy##env")) ImGui::SetClipboardText("int n = std::atoi(std::getenv(\"HEAPRAY_N\"));\n");
    }
}

// The run the charts show faded: while measuring, the one this will be compared with.
const Studio::GrowthRun* Studio::compared_with() const {
    const bool measuring = measure_pending_ || study_.busy();
    if (measuring || study_.failed()) return reference_kept_ && reference_ ? &*reference_ : latest_ ? &*latest_ : nullptr;
    return reference_ ? &*reference_ : nullptr;
}

// "Compared with before: 75% fewer steps and the same memory at n = 1,600", with what to do with it.
void Studio::draw_comparison(const GrowthRun& before, const std::string& label, const std::vector<double>& ns, const std::vector<double>& steps, const std::vector<double>& memory) {
    const float em = ImGui::GetFontSize(), all = ImGui::GetContentRegionAvail().x;
    size_t i = ns.size(), j = 0;   // the biggest size both measured
    for (size_t a = ns.size(); a-- > 0 && i == ns.size();)
        for (size_t b = 0; b < before.ns.size(); ++b)
            if (before.ns[b] == ns[a]) i = a, j = b;
    std::vector<Span> text = {{"Compared with " + std::string(label == "before" ? "before" : label) + ": ", kText, true}};
    if (i == ns.size()) {
        text.push_back({"no size was measured in both.", kSilver});
    } else {
        const std::string s = change(before.steps[j], steps[i], "steps"), m = change(before.memory[j], memory[i], "memory");
        text.push_back({s, steps[i] < before.steps[j] * 0.99 ? kText : steps[i] > before.steps[j] * 1.01 ? kAccentInk : kSilver, true});
        text.push_back({" (" + amount(before.steps[j], false) + " → " + amount(steps[i], false) + ") and ", kSilver});
        text.push_back({m, memory[i] < before.memory[j] * 0.99 ? kText : memory[i] > before.memory[j] * 1.01 ? kAccentInk : kSilver, true});
        text.push_back({" at n = " + commas(uint64_t(ns[i])) + ".", kSilver});
    }
    const ButtonStyle quiet{.look = Look::Quiet, .bold = false};
    const char* keep = reference_kept_ ? "Kept · let go##keep" : "Keep it to compare##keep";
    const float bw = button_width(keep, quiet) + button_width("Forget##forget", quiet) + em;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + em * 0.45f));
    flow(text, kBody, all - bw - em);
    const ImVec2 after = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(p.x + all - bw, p.y));
    if (button(keep, quiet)) reference_kept_ = !reference_kept_;
    ImGui::SetItemTooltip(reference_kept_ ? "New measurements are compared with this one until you let it go." : "Keep comparing with this one, while you try several changes.");
    ImGui::SameLine();
    if (button("Forget##forget", quiet)) reference_.reset(), reference_kept_ = false;
    ImGui::SetItemTooltip("Stop comparing: the charts show only the last measurement.");
    ImGui::SetCursorScreenPos(ImVec2(p.x, std::max(after.y, p.y + em * 2.2f)));
}

void Studio::draw_results() {
    const float em = ImGui::GetFontSize(), gap = ImGui::GetStyle().ItemSpacing.x;
    const bool measuring = measure_pending_ || study_.busy();
    const auto points = measure_pending_ ? std::vector<StudyPoint>{} : study_.sorted();
    std::vector<double> ns, steps, memory;
    for (const auto& p : points) {
        ns.push_back(double(p.n));
        steps.push_back(double(p.s.steps));
        memory.push_back(double(p.s.memory()));
    }
    const float all = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const GrowthRun* before = compared_with();
    const std::string& now_symbol = measure_pending_ ? function_ : study_symbol_;   // not chosen as the study yet while compiling
    const std::string before_label = !before ? "" : before->symbol == now_symbol ? "before" : short_name(before->name);
    auto charts = [&](float h, const std::string& stopped) {
        Chart c;
        c.id = "steps";
        c.name = "Steps at each size";
        c.about = "instructions run by the function and what it calls";
        c.now = {&ns, &steps};
        if (before) c.before = {&before->ns, &before->steps};
        c.before_label = before_label;
        c.target = target_;
        c.stopped = stopped;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const Side split{"growth.charts", std::clamp(pane("growth.charts", 0.5f), 0.25f, 0.75f), all - gap, 0.25f, 0.75f};
        const float first = split.now * (all - gap);
        size_chart(c, ImVec2(first, h));
        ImGui::SameLine();
        c.id = "memory";
        c.name = "Extra memory at each size";
        c.about = "heap it holds at most, plus its stack";
        c.bytes = true;
        c.now = {&ns, &memory};
        if (before) c.before = {&before->ns, &before->memory};
        c.target = memory_target_;
        c.stopped.clear();
        size_chart(c, ImVec2(0, h));
        border(split, ImVec2(at.x + first, at.y), ImVec2(at.x + first + gap, at.y + h), true);
    };
    if (measuring) {
        title("Measuring " + study_name_ + "…", kTitle);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(p, ImVec2(p.x + all, p.y + em * 0.6f), kRaisedHi);
        dl->AddRectFilled(p, ImVec2(p.x + all * std::min(1.0f, float(points.size()) / float(kSizes)), p.y + em * 0.6f), kAccentInk);
        ImGui::Dummy(ImVec2(all, em * 0.6f));
        if (measure_pending_) flow({{"Compiling the program first.", kSilver}});
        else flow({{"Size " + std::to_string(points.size() + 1) + " of at most " + std::to_string(kSizes) + ", n = " + commas(study_.measuring()) + " now. It stops by itself when one size takes more than about " + std::to_string(int(kRunSeconds)) + " seconds.", kSilver}});
        if (before) flow({{"The faded line is " + std::string(before_label == "before" ? "the measurement before this one" : before_label) + ": the new points land under it or over it.", kSilver}});
        charts(std::min(ImGui::GetContentRegionAvail().y, em * 30), "");
        return;
    }
    if (study_times_ != times_ || !unsaved_here().empty()) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        draw_icon(dl, Icon::Warning, ImVec2(p.x + em * 0.6f, p.y + em * 0.6f), em, kAccentInk);
        ImGui::SetCursorScreenPos(ImVec2(p.x + em * 1.8f, p.y));
        flow({{"These are from older code: measure again.", kAccentInk, true}});
    }
    const bool judged = points.size() >= 3;
    Verdict time, extra;
    if (judged) {
        time = judge(false, ns, steps, target_);
        extra = judge(true, ns, memory, memory_target_);
    }

    // The answer, in three lines: the steps, what that shape usually means, the memory.
    std::vector<std::vector<Span>> lines;
    Icon icon = Icon::None;
    const std::string name = study_name_, shape = judged ? growth_name(time.fit.best) : "";
    if (!judged) {
        lines = {{{"Too few sizes to say how " + name + " grows.", kText, true}}, {{"Already small sizes take many steps. Lower what it does for each n, or measure a smaller function.", kSilver}}};
    } else if (study_.same_every_time()) {
        icon = Icon::Warning;
        lines = {{{"The steps are exactly the same at every size.", kText, true}},
                 {{"Either " + name + " does not depend on n at all, or n never reaches it: check that its data has n elements.", kSilver}}};
    } else {
        icon = time.result == Verdict::Result::Worse ? Icon::Warning : time.result == Verdict::Result::NoTarget ? Icon::None : Icon::Check;
        const char* start = time.result == Verdict::Result::Worse    ? "Slower than you expected: "
                            : time.result == Verdict::Result::Better ? "Better than you expected: "
                            : time.result == Verdict::Result::OnTarget ? "As expected: "
                                                                        : "";
        lines.push_back({{start + name + " grows like " + shape + ".", kText, true}});
        std::vector<Span> means = {{shape + " usually means " + growth_hint(time.fit.best) + ".", kSilver}};
        if (target_ && time.result == Verdict::Result::Worse)
            means.push_back({std::string(" Each time n doubled, the steps were multiplied by about ") + times(usual(steps.front(), steps.back(), steps.size() - 1)) + "; for " + growth_name(*target_) + " it would be about " + times(usual(*target_, ns)) + ".", kSilver});
        lines.push_back(means);
        const bool flat = extra.fit.best == Growth::Constant;
        std::string memory_text = flat ? "Memory stays at about " + amount(memory.back(), true) + ", whatever n: O(1)." : "Memory grows like " + std::string(growth_name(extra.fit.best)) + ": usually " + growth_hint(extra.fit.best, true) + ".";
        if (extra.result == Verdict::Result::Worse) memory_text += std::string(" More than the ") + growth_name(*memory_target_) + " you expected.";
        lines.push_back({{memory_text, extra.result == Verdict::Result::Worse ? kAccentInk : kSilver}});
    }
    {
        const ButtonStyle see{.after = Icon::Right};
        const std::string label = "See one run on the map · n = " + std::to_string(n_);
        const float bw = button_width(label.c_str(), see), pad = em * 1.1f, icon_w = icon == Icon::None ? 0 : em * 2.8f;
        const bool beside = all - bw > em * 45;
        const float text_w = all - 2 * pad - icon_w - (beside ? bw + em : 0);
        float h = 2 * pad + (beside ? 0 : em * 2.7f);
        for (size_t i = 0; i < lines.size(); ++i) h += flow_height(lines[i], i ? kBody : kTitle, text_w) + (i ? em * 0.3f : 0);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        dl->AddRectFilled(p, ImVec2(p.x + all, p.y + h), kPanel);
        dl->AddRect(p, ImVec2(p.x + all, p.y + h), icon == Icon::Warning ? kAccentInk : kSilver, 0, icon == Icon::None ? 1.0f : 2.0f);
        draw_icon(dl, icon, ImVec2(p.x + pad + em * 0.9f, p.y + pad + em * 0.95f), em * 1.7f, icon == Icon::Warning ? kAccentInk : kText, kPanel);
        float y = p.y + pad;
        for (size_t i = 0; i < lines.size(); ++i) {
            ImGui::SetCursorScreenPos(ImVec2(p.x + pad + icon_w, y));
            flow(lines[i], i ? kBody : kTitle, text_w);
            y += flow_height(lines[i], i ? kBody : kTitle, text_w) + em * 0.3f;
        }
        ImGui::SetCursorScreenPos(beside ? ImVec2(p.x + all - pad - bw, p.y + pad) : ImVec2(p.x + pad + icon_w, y + em * 0.2f));
        ImGui::BeginDisabled(busy());
        if (button((label + "##map").c_str(), see)) run_from(study_symbol_, uint64_t(n_));
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Run it once at this size, and open the Map where the function starts. The size is \"n for Run\", at the top.");
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(all, h));
    }
    if (before && !ns.empty()) draw_comparison(*before, before_label, ns, steps, memory);
    for (const auto& n : study_.notes()) caption(n.c_str(), kAccentInk);
    draw_helper_notes(study_name_);

    const float h = std::clamp(ImGui::GetContentRegionAvail().y - em * 3, em * 15, em * 30);
    charts(h, study_.stopped_early() && !ns.empty() ? "stopped at n = " + commas(uint64_t(ns.back())) + ": bigger would take long" : "");
    const std::string sizes = ns.empty() ? "" : commas(uint64_t(ns.front())) + " to " + commas(uint64_t(ns.back()));
    const std::string formula = judged ? "closest curve: " + time.formula : "";
    if (!fold(("All measurements (" + std::to_string(ns.size()) + " sizes, " + sizes + ")###table").c_str(), formula)) return;

    if (ImGui::BeginTable("table", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerH)) {
        auto right = [&](const std::string& s, ImU32 color = kText, bool mark = false) {
            ImGui::TableNextColumn();
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x - em, t = text_size(s, em).x;
            ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + w - t, p.y), color, s.c_str());
            if (mark) draw_icon(ImGui::GetWindowDrawList(), Icon::Warning, ImVec2(p.x + w - t - em * 0.9f, p.y + em * 0.6f), em * 0.8f, kAccentInk, kBg);
            ImGui::Dummy(ImVec2(0, em * 1.2f));
        };
        for (const char* c : {"n", "steps", "× previous", "expected ×", "memory", "memory × previous"}) right(c, kDim);
        auto ratio = [](const std::vector<double>& ys, size_t i) {
            char b[24] = "";
            if (i > 0 && ys[i - 1] > 0) std::snprintf(b, sizeof b, "×%.2f", ys[i] / ys[i - 1]);
            return std::string(b);
        };
        for (size_t i = 0; i < points.size(); ++i) {
            const double expected = target_ && i > 0 ? doubling(*target_, ns[i - 1], ns[i]) : 0;
            char b[24] = "";
            if (expected > 0) std::snprintf(b, sizeof b, "×%.2f", expected);
            right(commas(points[i].n));
            right(commas(points[i].s.steps));
            right(ratio(steps, i), kText, expected > 0 && steps[i - 1] > 0 && steps[i] / steps[i - 1] > expected * 1.25);
            right(b, kAccentInk);
            right(amount(memory[i], true));
            right(ratio(memory, i));
        }
        ImGui::EndTable();
    }
}

}  // namespace studio
