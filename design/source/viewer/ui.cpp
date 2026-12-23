// heapray-view: the screens. Layout of the window:
//
//   toolbar (step buttons, play, step by ..., position)
//   timeline (one column per pixel, coloured by the slowest access in it)
//   ┌ source ──────┬ map of the machine ───────────────┬ this step ─────┐
//   │ your code,   │ cores, caches, RAM; the access    │ what happened  │
//   │ current line │ travels from where it was found   ├ follow ────────┤
//   │              │ to the core; zoom in for the sets │ variables      │
//   └──────────────┴───────────────────────────────────┴────────────────┘
//   status (loads and stores so far, by level, and the waiting they cost)
#include "ui.hpp"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <utility>

#include "style.hpp"

namespace viewer {

using namespace heapray;

namespace {

// A header of the compiler or of an installed library, not of the program.
bool is_system_file(const std::string& path) {
    return path.rfind("/usr/", 0) == 0 || path.find("/include/c++/") != std::string::npos || path.find("/lib/gcc/") != std::string::npos;
}

const char* step_by_name(StepBy s) {
    switch (s) {
    case StepBy::Instruction: return "instruction";
    case StepBy::Access: return "load or store";
    case StepBy::Line: return "source line";
    case StepBy::Miss: return "cache miss";
    case StepBy::Ram: return "RAM access";
    case StepBy::Walk: return "page walk";
    }
    return "";
}

ImFont* try_font(const std::vector<std::string>& paths, float size) {
    for (const auto& p : paths)
        if (std::filesystem::exists(p)) return ImGui::GetIO().Fonts->AddFontFromFileTTF(p.c_str(), size);
    return nullptr;
}

}  // namespace

Fonts load_fonts(float scale) {
    Fonts f;
    float size = 16 * scale;
    for (const char* root : {"/usr/share/fonts", "/run/host/usr/share/fonts"}) {
        std::string r = root;
        if (!f.ui)
            f.ui = try_font({r + "/adwaita-sans-fonts/AdwaitaSans-Regular.ttf", r + "/google-noto/NotoSans-Regular.ttf",
                             r + "/dejavu-sans-fonts/DejaVuSans.ttf"},
                            size);
        if (!f.mono)
            f.mono = try_font({r + "/adwaita-mono-fonts/AdwaitaMono-Regular.ttf", r + "/google-noto/NotoSansMono-Regular.ttf",
                               r + "/dejavu-sans-mono-fonts/DejaVuSansMono.ttf"},
                              size * 0.95f);
    }
    if (!f.ui) f.ui = ImGui::GetIO().Fonts->AddFontDefault();
    if (!f.mono) f.mono = f.ui;
    ImGui::GetIO().FontDefault = f.ui;
    return f;
}

Ui::Ui(Replay& replay, const UiOptions& o, Fonts fonts)
    : r_(replay), layout_(layout_machine(replay.machine())), ui_font_(fonts.ui), mono_font_(fonts.mono) {
    // Read the sources now: the map shows the code that ran, even if the file is edited later.
    for (const auto& f : r_.files()) source(f);
    latencies_measured_ = o.latencies_measured;
    focus_ = o.focus;
    if (!o.follow.empty())
        for (uint32_t i = 0; i < r_.followed().size(); ++i)
            if (r_.followed()[i].name == o.follow) { follow_ = i; break; }
    // Start on the program's own code: the first instruction with a source line.
    uint64_t start = o.start_step;
    if (start == 0 && r_.size() && r_.line_id(0) == kNone)
        if (auto first = r_.find(0, Replay::Find::NextLine)) start = *first;
    go_to(std::min<uint64_t>(start, r_.size() ? r_.size() - 1 : 0));
}

// ---- stepping --------------------------------------------------------------------------------

void Ui::go_to(uint64_t step) {
    if (r_.size() == 0) return;
    cur_ = std::min<uint64_t>(step, r_.size() - 1);
    r_.seek(cur_ + 1);   // the caches as just after this step
    changed_at_ = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0;
}

void Ui::step(bool forward) {
    std::optional<uint64_t> next;
    switch (step_by_) {
    case StepBy::Instruction:
        if (forward ? cur_ + 1 < r_.size() : cur_ > 0) next = forward ? cur_ + 1 : cur_ - 1;
        break;
    case StepBy::Access: next = r_.find(cur_, Replay::Find::Access, forward); break;
    case StepBy::Line: next = r_.find(cur_, Replay::Find::NextLine, forward); break;
    case StepBy::Miss: next = r_.find(cur_, Replay::Find::Miss, forward); break;
    case StepBy::Ram: next = r_.find(cur_, Replay::Find::Ram, forward); break;
    case StepBy::Walk: next = r_.find(cur_, Replay::Find::Walk, forward); break;
    }
    if (next) go_to(*next);
    else playing_ = false;
}

// ---- the window ------------------------------------------------------------------------------

void Ui::frame() {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::Begin("heapRay", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar();
    draw();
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
    if (!io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) step(true);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) step(false);
        if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) playing_ = !playing_;
        if (ImGui::IsKeyPressed(ImGuiKey_Home)) go_to(0);
        if (ImGui::IsKeyPressed(ImGuiKey_End)) go_to(r_.size());
    }

    draw_toolbar();
    draw_timeline();

    float status_h = ImGui::GetFrameHeightWithSpacing() * 2.2f;
    ImVec2 avail = ImGui::GetContentRegionAvail();
    float h = avail.y - status_h;
    float left_w = std::max(260.0f, avail.x * 0.25f), right_w = std::max(280.0f, avail.x * 0.22f);
    float map_w = avail.x - left_w - right_w - 2 * ImGui::GetStyle().ItemSpacing.x;

    ImGui::BeginChild("source", ImVec2(left_w, h), ImGuiChildFlags_Borders);
    draw_source();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("map", ImVec2(map_w, h), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    draw_map();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::BeginChild("details", ImVec2(right_w, h * 0.58f), ImGuiChildFlags_Borders);
    draw_details();
    ImGui::EndChild();
    // Not "the rest of the window": the status lines below need their room.
    ImGui::BeginChild("follow", ImVec2(right_w, h - h * 0.58f - ImGui::GetStyle().ItemSpacing.y), ImGuiChildFlags_Borders);
    draw_follow();
    ImGui::EndChild();
    ImGui::EndGroup();
    draw_status();
}

void Ui::draw_toolbar() {
    if (ImGui::Button("|<")) go_to(0);
    ImGui::SetItemTooltip("Back to the start (Home)");
    ImGui::SameLine();
    if (ImGui::ArrowButton("back", ImGuiDir_Left)) step(false);
    ImGui::SetItemTooltip("Previous step (Left arrow)");
    ImGui::SameLine();
    if (ImGui::Button(playing_ ? "Pause" : "Play", ImVec2(ImGui::GetFontSize() * 4, 0))) playing_ = !playing_;
    ImGui::SetItemTooltip("Play or pause (Space)");
    ImGui::SameLine();
    if (ImGui::ArrowButton("fwd", ImGuiDir_Right)) step(true);
    ImGui::SetItemTooltip("Next step (Right arrow)");
    ImGui::SameLine();
    if (ImGui::Button(">|")) go_to(r_.size());
    ImGui::SetItemTooltip("To the end (End)");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
    ImGui::SliderFloat("##speed", &speed_, 1, 500, "%.0f steps/s", ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    ImGui::TextUnformatted("  step by");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
    if (ImGui::BeginCombo("##stepby", step_by_name(step_by_))) {
        for (StepBy s : {StepBy::Line, StepBy::Instruction, StepBy::Access, StepBy::Miss, StepBy::Ram, StepBy::Walk})
            if (ImGui::Selectable(step_by_name(s), s == step_by_)) {
                step_by_ = s;
                if (s == StepBy::Walk) show_walk_ = true;
            }
        ImGui::EndCombo();
    }
    help_marker("Source line: one line of your code at a time.\n"
                "Instruction: one machine instruction.\n"
                "Load or store: the next time memory is read or written.\n"
                "Cache miss: the next load or store not found in L1.\n"
                "RAM access: the next one that had to go all the way to RAM.\n"
                "Page walk: the next time the CPU had to look up where a page is in RAM.");
    ImGui::SameLine();
    ImGui::Text("   step %s of %s", commas(cur_ + 1).c_str(), commas(r_.size()).c_str());
}

void Ui::draw_timeline() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, h = ImGui::GetFontSize() * 1.4f;
    ImGui::InvisibleButton("timeline", ImVec2(w, h));
    uint64_t n = r_.size();
    if (n == 0) return;
    int cols = std::max(1, int(w));
    if (cols != timeline_width_) {
        // The slowest load or store in each column: a red column means RAM somewhere in there.
        timeline_.assign(size_t(cols), 0xff);
        for (uint64_t i = 0; i < n; ++i) {
            if (r_.trace().refs[i].kind == RefKind::Instr) continue;
            size_t c = size_t(i * uint64_t(cols) / n);
            uint8_t l = uint8_t(r_.outcome(i).level);
            if (timeline_[c] == 0xff || (l < 5 && l > timeline_[c])) timeline_[c] = l;
        }
        timeline_width_ = cols;
    }
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(30, 33, 40, 255), 3);
    for (int c = 0; c < cols; ++c) {
        uint8_t l = timeline_[size_t(c)];
        if (l == 0xff) continue;
        float top = l == 0 ? p0.y + h * 0.65f : l == 1 ? p0.y + h * 0.45f : l == 2 ? p0.y + h * 0.25f : p0.y;
        dl->AddLine(ImVec2(p0.x + float(c) + 0.5f, top), ImVec2(p0.x + float(c) + 0.5f, p0.y + h), level_color(Level(l), 200));
    }
    for (const auto& s : r_.trace().syscalls) {
        float x = p0.x + float(double(s.ref_index) / double(n) * w);
        dl->AddLine(ImVec2(x, p0.y), ImVec2(x, p0.y + h * 0.3f), IM_COL32(255, 255, 255, 160));
    }
    if (follow_ != kNone)
        for (uint64_t i : r_.followed()[follow_].refs) {
            float x = p0.x + float(double(i) / double(n) * w);
            dl->AddLine(ImVec2(x, p0.y + h * 0.75f), ImVec2(x, p0.y + h), kFollow);
        }
    float x = p0.x + float(double(cur_) / double(n) * w);
    dl->AddTriangleFilled(ImVec2(x - 5, p0.y), ImVec2(x + 5, p0.y), ImVec2(x, p0.y + 6), IM_COL32(255, 255, 255, 255));
    dl->AddLine(ImVec2(x, p0.y), ImVec2(x, p0.y + h), IM_COL32(255, 255, 255, 255), 2);
    if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        float fx = std::clamp((ImGui::GetIO().MousePos.x - p0.x) / w, 0.0f, 1.0f);
        uint64_t target = uint64_t(double(fx) * double(n - 1));
        if (target != cur_) go_to(target);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The whole run, left to right. Taller and redder: slower accesses (L1 green, L2, L3, RAM red).\n"
                          "White ticks at the top: system calls. Click or drag to jump.");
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
    // Follow the current line's file.
    if (cur_line)
        for (size_t i = 0; i < files.size(); ++i)
            if (files[i] == cur_line->file && i != file_ && scrolled_to_line_ != line_id) file_ = i;
    if (files.empty()) {
        ImGui::TextWrapped("No source lines: compile your program with -g.");
        return;
    }
    // The program's own files first in the menu; library and header files after.
    ImGui::SetNextItemWidth(-1);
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
    const std::string& path = files[file_];
    const auto& text = source(path);
    // Instructions run per line of this file.
    std::vector<uint64_t> counts(text.size() + 1, 0);
    std::vector<uint32_t> ids(text.size() + 1, kNone);
    for (uint32_t i = 0; i < r_.lines().size(); ++i) {
        const LineInfo& l = r_.lines()[i];
        if (l.file == path && l.line > 0 && size_t(l.line) <= text.size()) {
            counts[size_t(l.line)] += l.count;
            ids[size_t(l.line)] = i;
        }
    }
    ImGui::BeginChild("text", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    if (text.empty()) {
        ImGui::TextWrapped("Cannot read %s (moved, or compiled elsewhere).", path.c_str());
        ImGui::EndChild();
        return;
    }
    ImGui::PushFont(mono_font_, 0);
    float lh = ImGui::GetTextLineHeightWithSpacing();
    if (cur_line && cur_line->file == path && scrolled_to_line_ != line_id) {
        float y = float(cur_line->line - 1) * lh;
        float view = ImGui::GetWindowHeight();
        if (y < ImGui::GetScrollY() + lh || y > ImGui::GetScrollY() + view - 2 * lh) ImGui::SetScrollY(y - view * 0.35f);
        scrolled_to_line_ = line_id;
    }
    ImGuiListClipper clip;
    clip.Begin(int(text.size()), lh);
    while (clip.Step())
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
            int line = i + 1;
            bool current = cur_line && cur_line->file == path && cur_line->line == line;
            char label[64];
            if (counts[size_t(line)]) std::snprintf(label, sizeof label, "%4d %7s ", line, commas(counts[size_t(line)]).c_str());
            else std::snprintf(label, sizeof label, "%4d %7s ", line, "");
            ImGui::PushID(i);
            if (current) ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32(60, 90, 150, 255));
            bool clicked = ImGui::Selectable("##line", current, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, 0));
            if (current) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered() && counts[size_t(line)])
                ImGui::SetTooltip("%s instructions ran on this line. Click: go to the next time it runs.",
                                  commas(counts[size_t(line)]).c_str());
            ImGui::SameLine(0, 0);
            ImGui::TextColored(ImVec4(0.45f, 0.48f, 0.55f, 1), "%s", label);
            ImGui::SameLine(0, 0);
            ImGui::TextUnformatted(text[size_t(i)].c_str());
            ImGui::PopID();
            if (clicked && ids[size_t(line)] != kNone) {
                // The next time this line runs, after the current step (else the first time).
                std::optional<uint64_t> to;
                for (uint64_t k = cur_ + 1; k < r_.size() && !to; ++k)
                    if (r_.line_id(k) == ids[size_t(line)] && r_.trace().refs[k].kind == RefKind::Instr) to = k;
                if (!to) to = r_.first_of_line(ids[size_t(line)]);
                if (to) go_to(*to);
            }
        }
    ImGui::PopFont();
    ImGui::EndChild();
}

// ---- the step, in words ------------------------------------------------------------------

void Ui::draw_details() {
    if (r_.size() == 0) {
        ImGui::TextUnformatted("Empty trace.");
        return;
    }
    const TraceRef& ref = r_.trace().refs[cur_];
    bool refused = refused_here();   // the access that crashed
    Outcome out = refused ? Outcome{} : r_.outcome(cur_);
    auto lat = r_.latencies();
    int core = r_.sim().core_of(ref.tid);

    ImGui::TextDisabled("Step %s, thread %u on core %d", commas(cur_ + 1).c_str(), ref.tid, core);
    const std::string& fn = r_.function(cur_);
    uint32_t lid = r_.line_id(cur_);
    ImGui::Text("in %s", fn.empty() ? "(unknown function)" : fn.c_str());
    if (lid != kNone) ImGui::TextDisabled("%s:%d", base_name(r_.lines()[lid].file).c_str(), r_.lines()[lid].line);
    else ImGui::TextDisabled("no source line (library code without -g)");
    ImGui::Separator();

    const char* kind = ref.kind == RefKind::Instr ? "Instruction fetch" : ref.kind == RefKind::Read ? "Load" : "Store";
    ImGui::PushTextWrapPos(0);
    if (ref.kind == RefKind::Instr) {
        ImGui::Text("%s: the CPU reads the next instruction (%u byte%s at %s).", kind, ref.size, ref.size == 1 ? "" : "s",
                    hex(ref.addr).c_str());
    } else {
        ImGui::Text("%s of %u bytes at %s", kind, ref.size, hex(ref.addr).c_str());
        const std::string& what = r_.what(cur_);
        if (!what.empty() && what != "?") ImGui::TextColored(ImVec4(0.6f, 0.85f, 1, 1), "%s", what.c_str());
    }
    ImGui::Spacing();
    if (refused) {
        ImGui::TextColored(level_color4(Level::Ram), "%s", r_.refused().c_str());
        ImGui::TextWrapped("The CPU cannot do this, so it calls the kernel, and the kernel ends the program: "
                           "a 'segmentation fault'. Step back to see where the address came from.");
    }
    if (out.level != Level::None) {
        ImGui::PushStyleColor(ImGuiCol_Text, level_color4(out.level));
        const char* l1 = ref.kind == RefKind::Instr ? "L1i" : "L1d";
        switch (out.level) {
        case Level::L1: ImGui::Text("Found in %s, the closest cache: about %.0f cycles.", l1, lat[0]); break;
        case Level::L2: ImGui::Text("Not in %s; found in L2: about %.0f cycles.", l1, lat[1]); break;
        case Level::L3: ImGui::Text("Not in %s or L2; found in L3: about %.0f cycles.", l1, lat[2]); break;
        case Level::OtherCore: ImGui::Text("Not in this core's caches; copied from another core's cache."); break;
        case Level::Ram:
            ImGui::Text("In no cache: fetched from RAM, about %.0f cycles, %.0f times slower than L1.", lat[4], lat[4] / std::max(lat[0], 1.0));
            break;
        case Level::None: break;
        }
        ImGui::PopStyleColor();
        if (out.level != Level::L1)
            ImGui::TextDisabled("The whole 64-byte line containing it is copied into every cache on the way, "
                                "so the next accesses close to it are fast.");
        if (ref.kind == RefKind::Write)
            ImGui::TextDisabled("A store needs the line too: it is brought into L1d, then changed there. It stays "
                                "'dirty' (purple in the cache view) until it is written back further down.");
        if (out.split) ImGui::TextDisabled("It straddles two cache lines: both are needed.");
        ImGui::Text("Address translation: %s", out.tlb == TlbResult::L1   ? "found in the L1 TLB"
                                               : out.tlb == TlbResult::L2 ? "found in the L2 TLB"
                                                                          : "page walk (the TLBs did not have this page)");
        if (out.tlb == TlbResult::Walk)
            ImGui::TextDisabled("Programs use virtual addresses. The TLB remembers where recent pages really are in RAM; "
                                "for a page it does not know, the CPU reads the page tables: extra memory accesses.");
        if (!show_walk_ && ImGui::SmallButton(out.tlb == TlbResult::Walk ? "show the page walk" : "show the translation")) show_walk_ = true;
    }
    auto ev = r_.evictions_at(cur_);
    if (!ev.empty()) {
        ImGui::Spacing();
        ImGui::TextUnformatted("To make room, it pushed out:");
        const auto& descs = r_.sim().caches();
        for (const auto& e : ev) {
            std::string where = e.cache < descs.size() ? descs[e.cache].label : "?";
            std::string name = name_of_line(e.vline, 64);
            ImGui::BulletText("from %s: the line at %s%s%s", where.c_str(), hex(e.vline).c_str(), name.empty() ? "" : (", " + name).c_str(),
                              e.flags & Eviction::kDirty ? " (changed: written back)" : "");
        }
    }
    // A system call right here.
    for (const auto& s : r_.trace().syscalls)
        if (s.ref_index == cur_ + 1) {
            ImGui::Spacing();
            ImGui::Text("System call: %s", syscall_name(s.enter.number));
            if (!s.enter.data.empty()) {
                std::string text(s.enter.data.begin(), s.enter.data.end());
                for (auto& c : text)
                    if (c == '\n') c = ' ';
                ImGui::TextColored(ImVec4(1, 0.9f, 0.6f, 1), "\"%s\"", text.c_str());
                ImGui::TextDisabled("The bytes leave the program here: the kernel takes them (not traced).");
            }
        }
    ImGui::PopTextWrapPos();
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
        own_[i] = exe && exe->contains(r_.pc(f.refs.front()));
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

void Ui::draw_follow() {
    ImGui::TextUnformatted("Follow a variable");
    help_marker("Pick a variable or heap block: the timeline marks its loads and stores in blue, the map "
                "outlines every cache that holds it, and the buttons jump between its accesses.");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "filter", filter_, sizeof filter_);
    if (follow_ != kNone) {
        const Followed& f = r_.followed()[follow_];
        ImGui::TextColored(ImVec4(0.4f, 0.75f, 1, 1), "%s", f.name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s, %s", f.type.c_str(), f.scope.c_str());
        if (ImGui::ArrowButton("prev", ImGuiDir_Left))
            if (auto p = r_.find_followed(cur_, follow_, false)) go_to(*p);
        ImGui::SameLine();
        if (ImGui::ArrowButton("next", ImGuiDir_Right))
            if (auto p = r_.find_followed(cur_, follow_, true)) go_to(*p);
        ImGui::SameLine();
        ImGui::Text("%zu accesses", f.refs.size());
        ImGui::SameLine();
        if (ImGui::SmallButton("stop")) follow_ = kNone;
    }
    ImGui::Separator();
    ImGui::BeginChild("list");
    std::string filter = filter_;
    // The program's own variables first; the rest (the C library, the loader, GOT slots) in a
    // closed group.
    find_own();
    for (int group = 0; group < 2; ++group) {
        if (group == 1 && !ImGui::CollapsingHeader("in libraries and the loader")) break;
    for (uint32_t i = 0; i < r_.followed().size(); ++i) {
        const Followed& f = r_.followed()[i];
        if (own_[i] != (group == 0)) continue;
        if (!filter.empty() && f.name.find(filter) == std::string::npos && f.scope.find(filter) == std::string::npos) continue;
        char label[256];
        std::snprintf(label, sizeof label, "%s##%u", f.name.c_str(), i);
        if (ImGui::Selectable(label, follow_ == i)) {
            follow_ = i;
            if (auto p = r_.find_followed(cur_, i, true)) go_to(*p);
            else if (!f.refs.empty()) go_to(f.refs.front());
        }
        ImGui::SameLine(ImGui::GetWindowWidth() * 0.45f);
        ImGui::TextDisabled("%s · %zu", f.scope.c_str(), f.refs.size());
    }
    }
    ImGui::EndChild();
}

void Ui::draw_status() {
    auto served = r_.served_before(cur_ + 1);
    auto lat = r_.latencies();
    uint64_t total = 0;
    double cycles = 0;
    for (int l = 0; l < 5; ++l) {
        total += served[size_t(l)];
        cycles += double(served[size_t(l)]) * lat[size_t(l)];
    }
    ImGui::TextUnformatted("So far, loads and stores were served by:");
    for (Level l : {Level::L1, Level::L2, Level::L3, Level::OtherCore, Level::Ram}) {
        uint64_t n = served[uint8_t(l)];
        if (!n && l == Level::OtherCore) continue;
        ImGui::SameLine();
        ImGui::TextColored(level_color4(l), "  %s %s", level_name(l), commas(n).c_str());
        if (total) {
            ImGui::SameLine(0, 2);
            ImGui::TextDisabled("(%.1f%%)", 100.0 * double(n) / double(total));
        }
    }
    double ram = double(served[4]) * lat[4];
    ImGui::Text("Waiting for memory: about %s cycles", commas(uint64_t(cycles)).c_str());
    if (cycles > 0) {
        ImGui::SameLine();
        ImGui::TextDisabled("(RAM: %.0f%% of it; %s latencies; real CPUs overlap much of this waiting)", 100 * ram / cycles,
                            latencies_measured_ ? "measured" : "typical");
    }
}

}  // namespace viewer
