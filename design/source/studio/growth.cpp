// heapray-studio: the Growth tab. How the steps and the memory of one function grow with n,
// against the shape the learner expected.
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
namespace fs = std::filesystem;

namespace {

// Two series: what was measured (points, and the curve fitted to them) and the target (dashed).
const ImU32 kMeasured = IM_COL32(0x33, 0x8c, 0xed, 255), kTarget = IM_COL32(0xe7, 0x66, 0x24, 255);
const ImU32 kGrid = IM_COL32(255, 255, 255, 22), kInk = IM_COL32(225, 228, 235, 255), kMuted = IM_COL32(150, 156, 168, 255);
constexpr const char* kSnippet = "int n = std::atoi(std::getenv(\"HEAPRAY_N\"));   // #include <cstdlib>";

std::string with_commas(uint64_t v) {
    std::string s = std::to_string(v);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}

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

void dashed(ImDrawList* dl, const std::vector<ImVec2>& line, ImU32 color) {
    float along = 0;
    for (size_t i = 0; i + 1 < line.size(); ++i) {
        ImVec2 a = line[i], b = line[i + 1];
        float len = std::hypot(b.x - a.x, b.y - a.y);
        for (float t = 0; t < len;) {
            float phase = std::fmod(along + t, 11.0f), end = std::min(len, t + (phase < 7 ? 7 - phase : 11 - phase) + 0.01f);
            if (phase < 7)
                dl->AddLine(ImVec2(a.x + (b.x - a.x) * t / len, a.y + (b.y - a.y) * t / len),
                            ImVec2(a.x + (b.x - a.x) * end / len, a.y + (b.y - a.y) * end / len), color, 2);
            t = end;
        }
        along += len;
    }
}

void chart(const char* id, const char* title, bool bytes, const std::vector<double>& ns, const std::vector<double>& ys,
           const Verdict* v, std::optional<Growth> target, ImVec2 size) {
    ImGui::BeginChild(id, size, ImGuiChildFlags_Borders);
    const float em = ImGui::GetFontSize();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::TextUnformatted(title);
    // Legend: the marks carry the colours, the words stay in the text's colour.
    ImVec2 p = ImGui::GetCursorScreenPos();
    float mid = p.y + em * 0.6f;
    dl->AddLine(ImVec2(p.x, mid), ImVec2(p.x + em * 1.6f, mid), kMeasured, 2);
    dl->AddCircleFilled(ImVec2(p.x + em * 0.8f, mid), 4, kMeasured);
    std::string measured = v ? std::string("measured, with the closest curve: ") + growth_name(v->fit.best) : "measured";
    dl->AddText(ImVec2(p.x + em * 2, p.y), kMuted, measured.c_str());
    if (target) {
        float x = p.x + em * 3 + ImGui::CalcTextSize(measured.c_str()).x;
        dashed(dl, {ImVec2(x, mid), ImVec2(x + em * 1.6f, mid)}, kTarget);
        dl->AddText(ImVec2(x + em * 2, p.y), kMuted, (std::string("target: ") + growth_name(*target)).c_str());
    }
    ImGui::Dummy(ImVec2(0, em * 1.5f));

    ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
    ImVec2 p0(at.x + em * 4.5f, at.y + em * 0.5f), p1(at.x + room.x - em, at.y + room.y - em * 1.8f);
    if (p1.x - p0.x < em * 4 || p1.y - p0.y < em * 3 || ns.empty()) {
        ImGui::EndChild();
        return;
    }
    const double max_n = ns.back() * 1.04, max_y = std::max(*std::max_element(ys.begin(), ys.end()), 1.0) * 1.12;
    auto to = [&](double n, double y) {
        return ImVec2(p0.x + float(n / max_n) * (p1.x - p0.x), p1.y - float(y / max_y) * (p1.y - p0.y));
    };
    double step = tick_step(max_y, bytes);
    for (double y = 0; y <= max_y; y += step) {
        float sy = to(0, y).y;
        dl->AddLine(ImVec2(p0.x, sy), ImVec2(p1.x, sy), kGrid);
        std::string text = amount(y, bytes);
        dl->AddText(ImVec2(p0.x - 8 - ImGui::CalcTextSize(text.c_str()).x, sy - em * 0.5f), kMuted, text.c_str());
    }
    // The sizes measured are the ticks, from the biggest, while their labels have room.
    float free_to = p1.x + em;
    for (size_t i = ns.size(); i-- > 0;) {
        std::string text = (i + 1 == ns.size() ? "n = " : "") + with_commas(uint64_t(ns[i]));
        float w = ImGui::CalcTextSize(text.c_str()).x, x = std::min(to(ns[i], 0).x - w / 2, p1.x + em - w);
        if (x + w + em * 0.6f > free_to + (i + 1 == ns.size() ? em : 0) || x < p0.x) continue;
        dl->AddText(ImVec2(x, p1.y + em * 0.4f), kMuted, text.c_str());
        free_to = x;
    }
    dl->PushClipRect(ImVec2(p0.x, p0.y - 6), ImVec2(p1.x + 6, p1.y + 6), true);
    auto curve = [&](auto f) {
        std::vector<ImVec2> line;
        for (int i = 0; i <= 96; ++i) {
            double n = ns.front() + (ns.back() - ns.front()) * i / 96, y = f(n);
            line.push_back(to(n, std::clamp(y, 0.0, max_y * 1.5)));
            if (y > max_y * 1.5) break;
        }
        return line;
    };
    // The target, from the first measured point: where a function of that shape would go.
    if (target) {
        double f0 = growth_value(*target, ns.front());
        dashed(dl, curve([&](double n) { return f0 > 0 ? ys.front() * growth_value(*target, n) / f0 : ys.front(); }), kTarget);
    }
    if (v) {
        auto line = curve([&](double n) { return v->best.a + v->best.b * growth_value(v->best.growth, n); });
        dl->AddPolyline(line.data(), int(line.size()), kMeasured, 2.0f, ImDrawFlags_None);
    }
    int hovered = -1;
    float nearest = em * 1.5f;
    ImVec2 mouse = ImGui::GetIO().MousePos;
    for (size_t i = 0; i < ns.size(); ++i) {
        ImVec2 c = to(ns[i], ys[i]);
        dl->AddCircleFilled(c, 6, ImGui::GetColorU32(ImGuiCol_ChildBg, 1) | IM_COL32_A_MASK);
        dl->AddCircleFilled(c, 4.5f, kMeasured);
        float d = std::hypot(mouse.x - c.x, mouse.y - c.y);
        if (d < nearest) {
            nearest = d;
            hovered = int(i);
        }
    }
    dl->PopClipRect();
    if (hovered >= 0 && ImGui::IsWindowHovered()) {
        dl->AddCircle(to(ns[size_t(hovered)], ys[size_t(hovered)]), 8, kInk, 0, 1.5f);
        ImGui::SetTooltip("n = %s\n%s %s", with_commas(uint64_t(ns[size_t(hovered)])).c_str(),
                          with_commas(uint64_t(ys[size_t(hovered)])).c_str(), bytes ? "bytes" : "steps");
    }
    ImGui::EndChild();
}

void verdict(const char* what, const Verdict& v) {
    ImGui::TextUnformatted(what);
    ImGui::SameLine(0, 0);
    ImGui::TextWrapped(" %s.", v.growth.c_str());
    ImGui::Indent();
    if (!v.expected.empty()) ImGui::TextWrapped("%s.", v.expected.c_str());
    const char* mark = v.result == Verdict::Result::Worse ? "Over: " : v.result == Verdict::Result::NoTarget ? "" : "Good: ";
    ImVec4 color = v.result == Verdict::Result::Worse ? kRed : v.result == Verdict::Result::NoTarget ? ImVec4(0.88f, 0.89f, 0.92f, 1) : kGreen;
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s%s", mark, v.summary.c_str());
    ImGui::PopStyleColor();
    ImGui::TextDisabled("%s", v.formula.c_str());
    ImGui::Unindent();
}

bool pick_growth(const char* id, std::optional<Growth>& g) {
    bool changed = false;
    if (ImGui::BeginCombo(id, g ? growth_name(*g) : "none")) {
        if (ImGui::Selectable("none", !g)) g.reset(), changed = true;
        for (Growth x : kAllGrowths) {
            if (ImGui::Selectable(growth_name(x), g == x)) g = x, changed = true;
            ImGui::SetItemTooltip("%s", growth_hint(x));
        }
        ImGui::EndCombo();
    }
    return changed;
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

// How n reaches the program: "" if it does not.
std::string Studio::n_comes_from(const std::string& code) const {
    if (arguments_.find("{n}") != std::string::npos) return "its arguments ({n})";
    if (input_.find("{n}") != std::string::npos) return "what it reads ({n} in the input box)";
    if (code.find("HEAPRAY_N") != std::string::npos) return "HEAPRAY_N";
    return "";
}

void Studio::list_functions() {
    functions_ = Symbolizer::functions_of(session_.program_path(), project_.folder.string());
    bool still = std::any_of(functions_.begin(), functions_.end(), [&](const FunctionInfo& f) { return f.symbol == function_; });
    if (!still) function_.clear();
    if (!options_.measure.empty() && function_.empty())
        for (const auto& f : functions_)
            if (f.name == options_.measure) function_ = f.symbol;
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

// Compiles; update() then starts the runs.
void Studio::measure() {
    growth_error_.clear();
    study_.stop();
    measure_pending_ = compile();
}

void Studio::start_study() {
    measure_pending_ = false;
    if (function_.empty()) {
        growth_error_ = "Choose a function first.";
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
    for (uint64_t n = 100; n <= 12800; n *= 2) r.sizes.push_back(n);
    r.step_budget = 20'000'000;
    r.run_seconds = 15;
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
        say("Measuring " + study_name_ + " at n = " + with_commas(study_.measuring()) + "...");
        return;
    }
    if (study_.failed()) {
        growth_error_ = study_.error();
        if (growth_error_.find("never ran") != std::string::npos) growth_error_ = study_name_ + " was never called.";
        say(growth_error_, growth_error_ != "Stopped.");
    } else {
        say("Measured " + study_name_ + " at " + std::to_string(study_.points().size()) + " sizes.");
    }
}

void Studio::draw_growth() {
    const float em = ImGui::GetFontSize();
    bool working = busy();
    ImGui::BeginChild("choices", ImVec2(em * 19, 0), ImGuiChildFlags_Borders);
    ImGui::TextWrapped("When n doubles, how much more work is it? Choose a function and what you expect.");
    ImGui::Spacing();
    ImGui::TextDisabled("function");
    if (functions_.empty()) {
        ImGui::BeginDisabled(working);
        if (ImGui::Button("Compile to list them")) compile();
        ImGui::EndDisabled();
    } else {
        ImGui::BeginChild("functions", ImVec2(0, em * 12), ImGuiChildFlags_Borders);
        for (const auto& f : functions_) {
            if (ImGui::Selectable((f.name + "##" + f.symbol).c_str(), f.symbol == function_)) function_ = f.symbol;
            ImGui::SetItemTooltip("%s, line %d", fs::path(f.decl.file).filename().c_str(), f.decl.line);
        }
        ImGui::EndChild();
    }
    ImGui::TextDisabled("expected steps (time)");
    ImGui::SetNextItemWidth(-1);
    pick_growth("##target", target_);
    ImGui::TextDisabled("expected extra memory");
    ImGui::SetNextItemWidth(-1);
    pick_growth("##memory", memory_target_);

    ImGui::Spacing();
    std::string code = program_text(), from = n_comes_from(code);
    if (!from.empty()) {
        ImGui::TextWrapped("The program gets n from %s.", from.c_str());
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, kYellow);
        ImGui::TextWrapped("The program does not get n yet: it would do the same work every time.");
        ImGui::PopStyleColor();
        bool reads = code.find("cin") != std::string::npos || code.find("scanf") != std::string::npos;
        bool argv = code.find("argv") != std::string::npos;
        if (reads && ImGui::Button("It reads n: type {n} in its input")) input_ = input_.empty() ? "{n}\n" : input_ + "\n{n}\n";
        if (argv && ImGui::Button("It is an argument: add {n}")) arguments_ += arguments_.empty() ? "{n}" : " {n}";
        if (!reads && !argv) {
            ImGui::TextWrapped("Put this in main, and use n as the size:");
            ImGui::PushFont(fonts_.mono, 0);
            ImGui::TextWrapped("%s", kSnippet);
            ImGui::PopFont();
            if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(kSnippet);
        }
    }
    ImGui::Spacing();
    if (study_.busy()) {
        if (ImGui::Button("Stop", ImVec2(-1, 0))) study_.stop();
    } else {
        ImGui::BeginDisabled(working || from.empty() || (function_.empty() && !functions_.empty()));
        if (ImGui::Button("Measure", ImVec2(-1, 0))) measure();
        ImGui::EndDisabled();
    }
    if (!growth_error_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kRed);
        ImGui::TextWrapped("%s", growth_error_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("results", ImVec2(0, 0), ImGuiChildFlags_Borders);
    const auto points = study_.sorted();
    if (points.empty()) {
        ImGui::TextDisabled(study_.busy() ? "The first run is going..." : "The curves appear here.");
        ImGui::EndChild();
        return;
    }
    std::vector<double> ns, steps, memory;
    for (const auto& p : points) {
        ns.push_back(double(p.n));
        steps.push_back(double(p.s.steps));
        memory.push_back(double(p.s.memory()));
    }
    ImGui::Text("%s", study_name_.c_str());
    if (study_times_ != times_ || !unsaved().empty()) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "  the code has changed since: measure again");
    }
    bool judged = points.size() >= 3 && !study_.busy();
    Verdict time, extra;
    if (judged) {
        time = judge(false, ns, steps, target_);
        extra = judge(true, ns, memory, memory_target_);
        if (study_.same_every_time()) {
            ImGui::PushStyleColor(ImGuiCol_Text, kYellow);
            ImGui::TextWrapped("Exactly the same steps at every size. Either it does not depend on n at all, or n never reaches it: check that its data has n elements.");
            ImGui::PopStyleColor();
        }
        verdict("Time", time);
        verdict("Memory", extra);
    } else {
        ImGui::TextDisabled("%s", study_.busy() ? "Measuring bigger and bigger sizes..." : "Too few sizes for a verdict.");
    }
    if (study_.stopped_early()) ImGui::TextDisabled("Bigger sizes would take long: it stopped there.");
    for (const auto& n : study_.notes()) ImGui::TextColored(kYellow, "%s", n.c_str());
    ImGui::Spacing();

    float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2;
    float table_h = ImGui::GetTextLineHeightWithSpacing() * (float(points.size()) + 1.6f);
    float h = std::max(ImGui::GetContentRegionAvail().y - table_h - ImGui::GetFrameHeightWithSpacing() * 1.5f, em * 13);
    chart("steps", "Steps: instructions run by the function and what it calls", false, ns, steps, judged ? &time : nullptr, target_, ImVec2(w, h));
    ImGui::SameLine();
    chart("memory", "Extra memory: heap it holds at most, plus its stack", true, ns, memory, judged ? &extra : nullptr, memory_target_, ImVec2(w, h));

    if (ImGui::BeginTable("table", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame)) {
        for (const char* c : {"n", "steps", "times the one before", "extra memory", "times the one before##m"}) ImGui::TableSetupColumn(c);
        ImGui::TableHeadersRow();
        auto ratio = [](const std::vector<double>& ys, size_t i) {
            if (i > 0 && ys[i - 1] > 0) ImGui::Text("× %.2f", ys[i] / ys[i - 1]);
        };
        for (size_t i = 0; i < points.size(); ++i) {
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(with_commas(points[i].n).c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(with_commas(points[i].s.steps).c_str());
            ImGui::TableNextColumn();
            ratio(steps, i);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(amount(memory[i], true).c_str());
            ImGui::TableNextColumn();
            ratio(memory, i);
        }
        ImGui::EndTable();
    }
    if (!study_.busy()) {
        ImGui::BeginDisabled(working);
        if (ImGui::Button("See it on the map")) run_from(study_symbol_, uint64_t(map_n_));
        ImGui::SetItemTooltip("Run it once at this size and open the map at the start of the function");
        ImGui::SameLine();
        ImGui::TextUnformatted("with n =");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(em * 7);
        if (ImGui::InputInt("##mapn", &map_n_)) map_n_ = std::clamp(map_n_, 1, 100000);
        ImGui::EndDisabled();
    }
    ImGui::EndChild();
}

}  // namespace studio
