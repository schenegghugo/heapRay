// heapray-studio: the window. See studio.hpp.
//
//   menu (File, Examples)                 the program
//   run bar (Run, Stop, compiler, flags, what to record)
//   ┌ Code ┬ Map ┬ Growth ┐                     (growth.cpp)
//   │ files │ editor, one tab per file             │   (files.cpp)
//   │ compiler messages │ output │ input           │
//   └──────────────────────────────────────────────┘
//   status: what is happening, in a sentence
#include "studio.hpp"

#include <algorithm>
#include <iterator>
#include <system_error>
#include <utility>

#include "imgui.h"

namespace studio {

using namespace heapray;
namespace fs = std::filesystem;

namespace {

int grow(ImGuiInputTextCallbackData* d) {
    if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(d->UserData);
        s->resize(size_t(d->BufTextLen));
        d->Buf = s->data();
    }
    return 0;
}

// What to show of the compiler's messages: the errors, or the warnings once there are none (next
// to an error, a warning is often only its consequence). All of it is in the full output.
std::vector<Diagnostic> worth_showing(const std::vector<Diagnostic>& all) {
    for (auto severity : {Diagnostic::Severity::Error, Diagnostic::Severity::Warning}) {
        std::vector<Diagnostic> some;
        std::copy_if(all.begin(), all.end(), std::back_inserter(some), [&](const Diagnostic& d) { return d.severity == severity; });
        if (!some.empty()) return some;
    }
    return {};
}

const char* record_name(Record r) {
    switch (r) {
    case Record::FromMain: return "from main";
    case Record::OnlyMine: return "only my code";
    case Record::Everything: return "everything";
    }
    return "";
}

const char* record_key(Record r) {
    return r == Record::OnlyMine ? "mine" : r == Record::Everything ? "everything" : "main";
}

}  // namespace

bool input_text(const char* id, const char* hint, std::string& s, int flags) {
    return ImGui::InputTextWithHint(id, hint, s.data(), s.capacity() + 1, flags | ImGuiInputTextFlags_CallbackResize, grow, &s);
}
bool input_lines(const char* id, std::string& s, ImVec2 size) {
    return ImGui::InputTextMultiline(id, s.data(), s.capacity() + 1, size, ImGuiInputTextFlags_CallbackResize, grow, &s);
}

Studio::Studio(Session& session, const StudioOptions& o, viewer::Fonts fonts)
    : session_(session), options_(o), fonts_(fonts), compilers_(find_compilers()), compiler_(o.settings.compiler),
      flags_(o.settings.flags), arguments_(o.settings.arguments), input_(o.settings.input), record_(o.settings.record), target_(o.target) {
    if (!o.settings_file.empty()) remembered_ = load_settings(o.settings_file);
    if (compiler_.empty()) compiler_ = remembered_.compiler;
    if (compiler_.empty()) compiler_ = compilers_.empty() ? "g++" : compilers_.front();
    if (flags_.empty()) flags_ = remembered_.flags.empty() ? RunSettings{}.flags : remembered_.flags;
    for (Record r : {Record::OnlyMine, Record::Everything})
        if (remembered_.record == record_key(r)) record_ = r;

    std::string error;
    std::error_code ec;
    fs::path p = o.open.empty() ? fs::path() : fs::absolute(o.open, ec).lexically_normal();
    if (!p.empty() && is_source_file(p) && !fs::exists(p, ec)) {   // a new file with that name
        project_.folder = p.parent_path();
        project_.single = p;
        add_file(p, examples().front().files.front().text).doc.saved_text.clear();
        say("New file: it is saved when you run it.");
    } else if (!p.empty()) {
        if (!open_path(p, &error)) say(error, true);
    } else if (!remembered_.last.empty() && !open_path(remembered_.last, &error)) {
        error.clear();   // moved or deleted since: start afresh
    }
    if (files_.empty()) {
        open_example(examples().front());
        if (!error.empty()) say(error, true);
    }
    if (!o.measure.empty()) select_code_ = false, select_growth_ = true;
    if (!o.settings.input.empty()) input_ = o.settings.input;   // an example set its own
    if (compilers_.empty() && o.settings.compiler.empty())
        say("No C++ compiler found (g++ or clang++). Install one, or start heapray-studio inside the dev box.", true);
}

// Keeps the settings for the next session, except those given on the command line.
void Studio::remember() {
    if (options_.settings_file.empty()) return;
    if (compiler_ != options_.settings.compiler) remembered_.compiler = compiler_;
    if (flags_ != options_.settings.flags) remembered_.flags = flags_;
    remembered_.record = record_key(record_);
    std::error_code ec;
    if (fs::exists(project_.path(), ec)) remembered_.last = project_.path();
    save_settings(remembered_, options_.settings_file);
}

// ---- running ---------------------------------------------------------------------------------

void Studio::run(bool to_the_end) { start(to_the_end, "", uint64_t(n_)); }
bool Studio::compile() { return start(false, "", uint64_t(n_)); }
void Studio::run_from(const std::string& symbol, uint64_t n) { start(true, symbol, n); }

bool Studio::start(bool run, const std::string& from, uint64_t n) {
    study_.stop();
    measure_pending_ = false;
    if (!save_all()) return false;
    shown_.clear();
    mark_errors();
    remember();
    run_times_ = times_;
    Program p;
    for (const auto& f : project_.sources) p.sources.push_back(f);
    p.folder = project_.folder;
    p.name = project_.name();
    RunSettings r{compiler_, flags_, arguments_, input_, record_, from, n};
    std::string error;
    if (!session_.start(p, r, run, &error)) {
        say(error, true);
        return false;
    }
    was_busy_ = true;
    say(session_.message());
    return true;
}

void Studio::update() {
    session_.update();
    update_growth();
    if (!was_busy_) return;
    say(session_.message(), session_.failed());
    if (session_.busy()) return;
    was_busy_ = false;
    if (!session_.program_path().empty()) list_functions();
    shown_ = worth_showing(session_.diagnostics());
    mark_errors();
    if (auto replay = session_.take_replay()) {
        view_.reset();   // it refers to the old replay
        replay_ = std::move(replay);
        viewer::UiOptions view = options_.view;
        if (session_.crashed() && !view.start_step) view.start_step = replay_->size() - 1;   // what it was doing
        view_ = std::make_unique<viewer::Ui>(*replay_, view, fonts_);
        map_times_ = run_times_;
        if (options_.show_map) select_map_ = true;
    } else if (session_.failed()) {
        select_code_ = true;   // the messages are there
        measure_pending_ = false;
    } else if (measure_pending_) {
        start_study();
    }
}

void Studio::follow_at_cursor() {
    if (!view_) {
        say("Run the program first (F5): then F8 follows the variable under the cursor on the map.");
        return;
    }
    if (!current_) return;
    TextEditor& editor = current_->editor;
    TextEditor::DocPos pos = editor.GetMainCursorPosition();
    // Just after the name counts too: that is where the cursor is once it has been typed.
    if (editor.GetIdentifier(pos).empty() && pos.index > 0) --pos.index;
    if (editor.GetIdentifier(pos).empty()) say("Put the cursor on a variable's name, then press F8 to follow it on the map.");
    else follow_at(*current_, pos);
}

void Studio::follow_at(const OpenFile& f, TextEditor::DocPos pos) {
    if (!view_) return;
    std::string name = f.editor.GetIdentifier(pos);
    uint32_t id = view_->find_variable(name, f.doc.path.string(), int(pos.line) + 1);
    if (id == kNone) {
        say("'" + name + "' was never read or written in memory during the last run: it is not a variable, "
            "its code did not run, or the compiler kept it in a register (-O0 avoids that).", true);
        return;
    }
    view_->follow(id);
    select_map_ = true;
}

// ---- the window --------------------------------------------------------------------------------

void Studio::frame() {
    update();
    check_disk();
    bool dialog = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (!dialog) {
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S) && save_all()) say("Saved.");
        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_O)) unless_unsaved(unsaved(), [this] { ask_open(); });
        if (ImGui::IsKeyPressed(ImGuiKey_F5, false) && !busy()) run();
        if (ImGui::IsKeyPressed(ImGuiKey_F8, false) && !map_shown_) follow_at_cursor();
        if (ImGui::IsKeyPressed(ImGuiKey_F7, false) && !busy()) run(false);
    }

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::Begin("heapRay studio", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_MenuBar);
    ImGui::PopStyleVar();
    draw_menu();
    draw_run_bar();

    float status_h = ImGui::GetFrameHeightWithSpacing();
    map_shown_ = false;
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Code", nullptr, select_code_ ? ImGuiTabItemFlags_SetSelected : 0)) {
            ImGui::BeginChild("code", ImVec2(0, -status_h));
            draw_code();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        select_code_ = false;
        ImGui::BeginDisabled(!view_);
        if (ImGui::BeginTabItem("Map", nullptr, select_map_ ? ImGuiTabItemFlags_SetSelected : 0)) {
            map_shown_ = true;
            ImGui::BeginChild("run", ImVec2(0, -status_h));
            if (view_) view_->draw();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndDisabled();
        select_map_ = false;
        if (ImGui::BeginTabItem("Growth", nullptr, select_growth_ ? ImGuiTabItemFlags_SetSelected : 0)) {
            ImGui::BeginChild("growth", ImVec2(0, -status_h));
            draw_growth();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::SetItemTooltip("How the work of one function grows with the size of its data");
        select_growth_ = false;
        ImGui::EndTabBar();
    }

    ImGui::AlignTextToFramePadding();
    if (busy()) {
        ImGui::Text("%c", "|/-\\"[int(ImGui::GetTime() * 8) & 3]);
        ImGui::SameLine();
    }
    if (map_shown_ && !session_.busy() && (map_times_ != times_ || !unsaved().empty()))
        ImGui::TextColored(kYellow, "You changed the code since this run: the map shows the old version. Run again (F5) to update it.");
    else if (status_bad_) ImGui::TextColored(kRed, "%s", status_.c_str());
    else ImGui::TextUnformatted(status_.c_str());
    if (session_.phase() == Session::Phase::Running && session_.trace_bytes()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%.1f MB recorded", double(session_.trace_bytes()) / (1 << 20));
    }
    draw_dialogs();
    ImGui::End();
}

void Studio::draw_menu() {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New program..."))
            unless_unsaved(unsaved(), [this] {
                std::error_code ec;
                std::string name = "program";
                for (int i = 2; fs::exists(fs::path(options_.folder) / name, ec); ++i) name = "program" + std::to_string(i);
                ask_name(Naming::Program, name);
            });
        if (ImGui::MenuItem("Open...", "Ctrl+O")) unless_unsaved(unsaved(), [this] { ask_open(); });
        if (ImGui::MenuItem("Save", "Ctrl+S") && save_all()) say("Saved.");
        ImGui::Separator();
        if (ImGui::MenuItem("Quit")) unless_unsaved(unsaved(), [this] { close_ = true; });
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Examples")) {
        for (const auto& e : examples()) {
            if (ImGui::MenuItem(e.title)) unless_unsaved(unsaved(), [this, &e] { open_example(e); });
            ImGui::SetItemTooltip("%s", e.about);
        }
        ImGui::EndMenu();
    }
    ImGui::TextDisabled("   %s%s", project_.path().string().c_str(), unsaved().empty() ? "" : "  (not saved)");
    ImGui::EndMenuBar();
}

void Studio::draw_run_bar() {
    float em = ImGui::GetFontSize();
    if (busy()) {
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(150, 50, 50, 255));
        if (ImGui::Button("Stop", ImVec2(em * 5, 0))) {
            measure_pending_ = false;
            session_.stop();
            study_.stop();
            say("Stopped.");
        }
        ImGui::PopStyleColor();
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(40, 120, 70, 255));
        if (ImGui::Button("Run", ImVec2(em * 5, 0))) run();
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("Save, compile, run while recording every step, and open the map (F5)");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(busy());
    if (ImGui::Button("Compile")) run(false);
    ImGui::SetItemTooltip("Only check that it compiles (F7)");

    ImGui::SameLine();
    ImGui::SetNextItemWidth(em * 7);
    input_text("##compiler", "compiler", compiler_);
    ImGui::SetItemTooltip("The compiler: a name, or the path of another one");
    ImGui::SameLine(0, 0);
    if (ImGui::BeginCombo("##compilers", "", ImGuiComboFlags_NoPreview)) {
        for (const auto& c : compilers_)
            if (ImGui::Selectable(c.c_str(), c == compiler_)) compiler_ = c;
        if (compilers_.empty()) ImGui::TextDisabled("none found");
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(em * 20);
    input_text("##flags", "compiler options", flags_);
    ImGui::SetItemTooltip("Compiler options.\n"
                          "-g: keep the names and lines, so the map can show them\n"
                          "-O0: do what the code says, step by step; try -O2 to see what the optimiser changes\n"
                          "-Wall -Wextra: warn about likely mistakes\n"
                          "Every .cpp file of the program is compiled with them.");
    ImGui::SameLine();
    ImGui::TextUnformatted("record");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(em * 8);
    if (ImGui::BeginCombo("##record", record_name(record_))) {
        const std::pair<Record, const char*> choices[] = {
            {Record::FromMain, "From the first line of main, with the library code it calls."},
            {Record::OnlyMine, "Only the instructions of your program: shorter, for long runs."},
            {Record::Everything, "Also everything that happens before main: the loader, the C library's start-up."}};
        for (const auto& [r, about] : choices) {
            if (ImGui::Selectable(record_name(r), r == record_)) record_ = r;
            ImGui::SetItemTooltip("%s", about);
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(em * 10);
    input_text("##args", "program arguments", arguments_);
    ImGui::SetItemTooltip("What the program gets in argv");
    if (!n_comes_from(program_text()).empty()) {
        ImGui::SameLine();
        ImGui::TextUnformatted("n =");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(em * 4);
        if (ImGui::InputInt("##n", &n_, 0)) n_ = std::clamp(n_, 0, 100'000'000);
        ImGui::SetItemTooltip("Replaces {n} when you press Run");
    }
    ImGui::EndDisabled();
    auto words = split_command(flags_);
    if (std::none_of(words.begin(), words.end(), [](const std::string& w) { return w.rfind("-g", 0) == 0 && w != "-g0"; })) {
        ImGui::SameLine();
        ImGui::TextColored(kYellow, "without -g: no names, no lines");
    }
}

void Studio::draw_code() {
    float h = ImGui::GetContentRegionAvail().y;
    float bottom = std::max(h * 0.3f, ImGui::GetFontSize() * 8);
    float top = h - bottom - ImGui::GetStyle().ItemSpacing.y;
    ImGui::BeginChild("list", ImVec2(ImGui::GetFontSize() * 12, top), ImGuiChildFlags_Borders);
    draw_file_list();
    ImGui::EndChild();
    ImGui::SameLine();
    draw_editors(top);
    draw_messages();
}

void Studio::draw_messages() {
    float w = ImGui::GetContentRegionAvail().x - 2 * ImGui::GetStyle().ItemSpacing.x;
    ImGui::BeginChild("messages", ImVec2(w * 0.5f, 0), ImGuiChildFlags_Borders);
    ImGui::TextDisabled("What the compiler says");
    int id = 0;
    fs::path go;
    int go_line = 0;
    for (const auto& d : shown_) {
        ImGui::PushID(id++);
        bool error = d.severity == Diagnostic::Severity::Error;
        bool here = d.line > 0 && fs::path(d.file).is_absolute();
        std::string place = d.line <= 0 ? "" : fs::path(d.file).filename().string() + ", line " + std::to_string(d.line) + ": ";
        ImGui::PushStyleColor(ImGuiCol_Text, error ? kRed : kYellow);
        ImGui::TextWrapped("%s%s%s", place.c_str(), error ? "" : "warning: ", d.message.c_str());
        ImGui::PopStyleColor();
        if (here) {
            if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetItemTooltip("Click to go there");
            if (ImGui::IsItemClicked()) {
                go = fs::path(d.file).lexically_normal();
                go_line = d.line;
            }
        }
        if (!d.hint.empty()) {
            ImGui::Indent();
            ImGui::TextWrapped("%s", d.hint.c_str());
            ImGui::Unindent();
        }
        ImGui::PopID();
    }
    if (!go.empty()) show_file(go, go_line);
    if (!session_.compiler_output().empty()) {
        if (ImGui::CollapsingHeader("its full output", shown_.empty() ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            ImGui::PushFont(fonts_.mono, 0);
            ImGui::TextUnformatted(session_.compiler_output().c_str());
            ImGui::PopFont();
        }
    } else if (session_.started() && session_.phase() != Session::Phase::Compiling) {
        ImGui::TextColored(kGreen, "Nothing to report.");
    }
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("output", ImVec2(w * 0.3f, 0), ImGuiChildFlags_Borders);
    ImGui::TextDisabled("What the program prints");
    ImGui::PushFont(fonts_.mono, 0);
    ImGui::TextUnformatted(session_.program_output().data(), session_.program_output().data() + session_.program_output().size());
    ImGui::PopFont();
    if (session_.busy() && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1) ImGui::SetScrollHereY(1);
    ImGui::EndChild();

    ImGui::SameLine();
    ImGui::BeginChild("input", ImVec2(0, 0), ImGuiChildFlags_Borders);
    ImGui::TextDisabled("What it reads (std::cin)");
    ImGui::PushFont(fonts_.mono, 0);
    input_lines("##stdin", input_, ImGui::GetContentRegionAvail());
    ImGui::PopFont();
    ImGui::EndChild();
}

}  // namespace studio
