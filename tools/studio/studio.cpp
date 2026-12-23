// heapray-studio: the window. See studio.hpp.
//
//   File, Examples, Help │ Run │ Check for errors │ Code Map Growth │ n │ Build settings
//   ┌ Code ───────────────────────────────────────┐   Map: the viewer's panels (tools/viewer)
//   │ files │ editor, one tab per file             │   Growth: growth.cpp; the files: files.cpp
//   │       │                                      │   explorer: explorer.cpp, completion: assist.cpp
//   │ welcome; then messages, or output and input │
//   └──────────────────────────────────────────────┘
//   status: what happened, and what to do next
#include "studio.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <optional>
#include <system_error>
#include <tuple>
#include <utility>

#include "imgui.h"

namespace studio {

using namespace heapray;
using namespace viewer;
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

const char* record_key(Record r) {
    return r == Record::OnlyMine ? "mine" : r == Record::Everything ? "everything" : "main";
}

// The optimisation among the compiler's options: what beginners look for there.
std::string optimisation(const std::string& flags) {
    std::string found;
    for (const auto& w : split_command(flags))
        if (w.rfind("-O", 0) == 0) found = w;
    return found.empty() ? "-O0" : found;
}
bool has_names(const std::string& flags) {
    auto words = split_command(flags);
    return std::any_of(words.begin(), words.end(), [](const std::string& w) { return w.rfind("-g", 0) == 0 && w != "-g0"; });
}

std::string plural(size_t n, const std::string& one) { return std::to_string(n) + " " + one + (n == 1 ? "" : "s"); }

bool reads_input(const std::string& code) { return code.find("cin") != std::string::npos || code.find("scanf") != std::string::npos || code.find("argv") != std::string::npos; }

}  // namespace

bool input_text(const char* id, const char* hint, std::string& s, int flags) {
    return ImGui::InputTextWithHint(id, hint, s.data(), s.capacity() + 1, flags | ImGuiInputTextFlags_CallbackResize, grow, &s);
}
bool input_lines(const char* id, std::string& s, ImVec2 size) {
    return ImGui::InputTextMultiline(id, s.data(), s.capacity() + 1, size, ImGuiInputTextFlags_CallbackResize, grow, &s);
}

static const char* const kNoCompiler = "There is no C++ compiler here. Install g++ or clang++, or start heapRay in its dev box (see README), then reopen it.";

Studio::Studio(Session& session, const StudioOptions& o)
    : session_(session), options_(o), compilers_(find_compilers()), compiler_(o.settings.compiler),
      flags_(o.settings.flags), arguments_(o.settings.arguments), input_(o.settings.input), record_(o.settings.record), target_(o.target), wanted_(o.measure) {
    if (!o.settings_file.empty()) remembered_ = load_settings(o.settings_file);
    preferences_ = o.settings_file.empty() ? o.preferences : read_preferences(remembered_.more);
    use_preferences();
    welcome_ = remembered_.welcomed.empty();
    if (o.start_menu && preferences_.start_menu) show_start(true);
    if (compiler_.empty()) compiler_ = remembered_.compiler;
    if (compiler_.empty()) compiler_ = compilers_.empty() ? "g++" : compilers_.front();
    if (flags_.empty()) flags_ = remembered_.flags.empty() ? RunSettings{}.flags : remembered_.flags;
    for (Record r : {Record::OnlyMine, Record::Everything})
        if (remembered_.record == record_key(r)) record_ = r;

    std::string error;
    std::error_code ec;
    const Settings before = remembered_;
    fs::path p = o.open.empty() ? fs::path() : fs::absolute(o.open, ec).lexically_normal();
    if (!p.empty() && is_source_file(p) && !fs::exists(p, ec)) {   // a new file with that name
        const auto& all = examples();
        auto hello = std::find_if(all.begin(), all.end(), [](const Example& e) { return std::string(e.folder) == "hello"; });
        project_.folder = p.parent_path();
        project_.single = p;
        root_ = root_for(project_.folder);
        reveal(project_.folder);
        add_file(p, (hello == all.end() ? all.front() : *hello).files.front().text).doc.saved_text.clear();
        say("A new file: Run (" + key(Action::Run) + ") saves it, compiles it and opens the Map.");
    } else if (!p.empty()) {
        if (!open_path(p, &error)) say(error, true);
    } else if (!before.last.empty()) {
        if (fs::is_directory(before.root, ec)) root_ = before.root;
        if (fs::is_directory(before.last, ec) && before.last == before.root ? open_root(before.last, &error) : open_path(before.last, &error)) {
            input_ = before.input;   // what it was given the last time
            arguments_ = before.arguments;
            remember();
        } else {
            error.clear();   // moved or deleted since: start afresh
        }
    }
    if (files_.empty() && root_.empty()) {
        open_example(examples().front());
        if (!error.empty()) say(error, true);
    }
    if (!o.measure.empty()) tab_ = Tab::Growth;
    if (!o.settings.input.empty()) input_ = o.settings.input;   // an example set its own
    if (!o.settings.arguments.empty()) arguments_ = o.settings.arguments;
    if (compilers_.empty() && compiler_.find('/') == std::string::npos) say(kNoCompiler, true);
}

// Keeps the settings for the next session, except those given on the command line.
void Studio::remember() {
    if (compiler_ != options_.settings.compiler) remembered_.compiler = compiler_;
    if (flags_ != options_.settings.flags) remembered_.flags = flags_;
    remembered_.record = record_key(record_);
    std::error_code ec;
    if (fs::is_directory(root_, ec)) remembered_.root = root_.string();
    if (fs::exists(project_.path(), ec)) {
        const std::string path = project_.path().string();
        remembered_.last = path;
        remembered_.input = input_;
        remembered_.arguments = arguments_;
        std::string recent = path + "\n";
        size_t kept = 1;
        for (size_t at = 0; at < remembered_.recent.size() && kept < 8;) {
            size_t end = std::min(remembered_.recent.find('\n', at), remembered_.recent.size());
            std::string one = remembered_.recent.substr(at, end - at);
            if (!one.empty() && one != path) recent += one + "\n", ++kept;
            at = end + 1;
        }
        remembered_.recent = recent;
    }
    if (!options_.settings_file.empty()) save_settings(remembered_, options_.settings_file);
}

// ---- running ---------------------------------------------------------------------------------

void Studio::run(bool to_the_end) { start(to_the_end, "", uint64_t(n_)); }
bool Studio::compile() { return start(false, "", uint64_t(n_)); }
void Studio::run_from(const std::string& symbol, uint64_t n) { start(true, symbol, n); }

bool Studio::start(bool run, const std::string& from, uint64_t n) {
    if (compilers_.empty() && compiler_.find('/') == std::string::npos) {
        say(kNoCompiler, true);
        return false;
    }
    study_.stop();
    measure_pending_ = false;
    if (!save_all()) return false;
    shown_.clear();
    compile_failed_ = false;
    mark_errors();
    welcome_ = false;
    remembered_.welcomed = "yes";
    remember();
    run_times_ = times_;
    run_program_ = project_.path();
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
    if (run) start_advice(from.empty());
    say(session_.message());
    return true;
}

void Studio::stop() {
    measure_pending_ = false;
    session_.stop();
    study_.stop();
    say("Stopped. Run (" + key(Action::Run) + ") starts it again.", false, [this] { run(); });
}

size_t Studio::errors() const {
    return size_t(std::count_if(shown_.begin(), shown_.end(), [](const Message& m) { return m.d.severity == Diagnostic::Severity::Error; }));
}

void Studio::update() {
    session_.update();
    update_growth();
    update_advice();
    if (!was_busy_) return;
    say(session_.message(), session_.failed());
    if (session_.busy()) return;
    was_busy_ = false;
    if (!session_.program_path().empty()) list_functions();
    shown_.clear();
    for (const auto& d : worth_showing(session_.diagnostics())) {
        Message m{d, {}, {d.line, d.column}, shown_.empty()};
        if (d.line > 0 && fs::path(d.file).is_absolute()) m.file = fs::path(d.file).lexically_normal();
        if (d.semicolon && !m.file.empty()) m.at = missing_semicolon(text_of(m.file), d.line, d.column);
        shown_.push_back(std::move(m));
    }
    mark_errors();
    compile_failed_ = session_.failed() && session_.program_path().empty();
    if (auto replay = session_.take_replay()) {
        view_.reset();   // it refers to the old replay
        forget_advice();
        map_texts_ = run_texts_;
        replay_ = std::move(replay);
        viewer::UiOptions view = options_.view;
        if (session_.crashed() && !view.start_step) view.start_step = replay_->size() - 1;   // what it was doing
        view_ = std::make_unique<viewer::Ui>(*replay_, view);
        view_->set_helper([this] { draw_helper(false); }, [this] { return helper_label(); }, [this](const std::string& file, int line) { show_finding_at(file, line); });
        map_times_ = run_times_;
        map_program_ = run_program_;
        if (options_.show_map) tab_ = Tab::Map;
        auto to_map = [this] { tab_ = Tab::Map; };
        if (session_.crashed()) {
            const uint32_t line = replay_->line_id(replay_->size() - 1);
            say("Your program crashed" + (line == kNone ? std::string() : " at line " + std::to_string(replay_->lines()[line].line)) +
                    (tab_ == Tab::Map ? ". Press " + key(Action::StepBack) + " to see how it got there." : ". Open the Map (" + key(Action::Map) + ") to see why."), true, to_map);
        } else if (session_.message() != "Your program ran to its end.")
            say(session_.message() + (tab_ == Tab::Map ? " Press " + key(Action::StepOn) + " for the next step." : " Open the Map (" + key(Action::Map) + ") to walk through it."), false, to_map);
        else say(recorded(tab_ == Tab::Map), false, to_map);
    } else if (compile_failed_) {
        tab_ = Tab::Code;   // the messages are there
        measure_pending_ = false;
        if (size_t n = errors()) {
            const Message first = shown_.front();
            say("It did not compile: " + plural(n, "error") + ". Fix " + (first.file.empty() ? "the first" : "line " + std::to_string(first.at.line)) + (n > 1 ? " first, then" : ", then") + " Run again (" + key(Action::Run) + ").", true,
                [this] { if (!shown_.empty()) go_to(shown_.front()); });
        } else {
            say("It did not compile. Read the compiler's message below, then Run again (" + key(Action::Run) + ").", true);
        }
    } else if (session_.failed()) {
        tab_ = Tab::Code;
        measure_pending_ = false;
    } else if (measure_pending_) {
        start_study();
    } else if (tab_ == Tab::Growth) {
        say("Compiled. Choose a function and what you expect, then Measure.");
    } else if (session_.message() == "It compiles.") {
        say(shown_.empty() ? "No errors. Run it (" + key(Action::Run) + ") to see it on the Map." : "It compiles, with " + plural(shown_.size(), "warning") + ". Run it (" + key(Action::Run) + ") to see it on the Map.", false, [this] { run(); });
    }
}

std::string Studio::recorded(bool on_map) const {
    const std::string n = commas(replay_ ? replay_->size() : 0);
    return on_map ? "The run is recorded: " + n + " steps. Press " + key(Action::StepOn) + " for the next one, or " + key(Action::Play) + " to play. " + (!used_.color_blind ? "Red" : the_theme.light ? "Dark red" : "Orange") + " on the timeline is where it waited for RAM."
                  : "Recorded " + n + " steps. Open the Map (" + key(Action::Map) + ") to walk through them.";
}

void Studio::follow_at_cursor() {
    if (!view_) {
        say("Run the program first (" + key(Action::Run) + "): then " + key(Action::Follow) + " follows the name under the cursor on the map.", false, [this] { run(); });
        return;
    }
    if (!current_) return;
    TextEditor::DocPos pos = current_->editor.GetMainCursorPosition();
    // Just after the name counts too: that is where the cursor is once it has been typed.
    if (current_->editor.GetIdentifier(pos).empty() && pos.index > 0) --pos.index;
    if (current_->editor.GetIdentifier(pos).empty()) say("Put the cursor on a name, then press " + key(Action::Follow) + " to follow it on the map.");
    else follow_at(*current_, pos);
}

void Studio::follow_at(const OpenFile& f, TextEditor::DocPos pos) {
    if (!view_) return;
    std::string name = f.editor.GetIdentifier(pos);
    uint32_t id = view_->find_variable(name, f.doc.path.string(), int(pos.line) + 1);
    if (id != kNone) {
        view_->follow(id);
        tab_ = Tab::Map;
    } else if (view_->go_to_function(name)) {
        tab_ = Tab::Map;
    } else {
        say("'" + name + "' is not on the map: its code did not run, it is not a variable, or the compiler kept it in a register "
            "(-O0 in the build settings avoids that).", true);
    }
}

void Studio::follow_function(const std::string& name) {
    if (!view_) return;
    if (view_->go_to_function(name)) tab_ = Tab::Map;
    else say("'" + name + "' did not run the last time. Call it from main(), then Run again (" + key(Action::Run) + ").", true);
}

// ---- the window --------------------------------------------------------------------------------

void Studio::frame() {
    if (layout_changed()) preferences_.layout = layout();   // a pane was resized: keep it
    if (preferences_ != used_) use_preferences();   // before anything is drawn with them
    fit_text();
    update();
    check_disk();
    follow_front();
    update_language();
    if (start_) {
        text_size_keys();
        draw_start();
        return;
    }
    bool dialog = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) && !completing();
    if (tour_) {
        text_size_keys();
        if (!dialog) tour_keys();
    } else if (!dialog) {
        if (pressed(Action::Save) && save_all()) say("Saved. Run it (" + key(Action::Run) + ") to see it on the Map.", false, [this] { run(); });
        if (pressed(Action::Open)) unless_unsaved(unsaved(), [this] { ask_open(); });
        if (pressed(Action::Run) && !busy()) run();
        if (pressed(Action::Check) && !busy()) run(false);
        if (pressed(Action::Settings)) open_settings();
        if (tab_ == Tab::Code) {
            if (pressed(Action::Follow)) follow_at_cursor();
            if (pressed(Action::Measure)) measure_at_cursor();
            if (pressed(Action::Definition)) go_to_definition();
            if (pressed(Action::GoBack)) go_back();
            if (pressed(Action::Fold)) fold_here();
            if (pressed(Action::UnfoldAll)) fold_all(false);
            if (pressed(Action::Files)) show_explorer_ = !show_explorer_;
        }
        if (pressed(Action::Code)) tab_ = Tab::Code;
        if (pressed(Action::Map)) tab_ = Tab::Map;
        if (pressed(Action::Growth)) tab_ = Tab::Growth;
        text_size_keys();
    }

    if (tour_) prepare_tour();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("heapRay studio", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar();
    draw_top();

    const float status_h = ImGui::GetFontSize() * 1.6f + ImGui::GetStyle().ItemSpacing.y;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, v4(kBg));
    ImGui::BeginChild(tab_ == Tab::Code ? "code" : tab_ == Tab::Map ? "run" : "growth", ImVec2(0, -status_h));
    ImGui::PopStyleColor();
    switch (tab_) {
    case Tab::Code: draw_code(); break;
    case Tab::Map:
        if (view_ && !compile_failed_) {
            if (map_program_ != project_.path()) view_->set_stale(!session_.busy(), [this] { run(); }, map_program_.filename().string(), project_.name());
            else view_->set_stale(!session_.busy() && (map_times_ != times_ || !unsaved_here().empty()), [this] { run(); });
            view_->draw();
        } else {
            draw_no_map();
        }
        break;
    case Tab::Growth: draw_growth(); break;
    }
    ImGui::EndChild();
    draw_status();
    draw_dialogs();
    draw_settings();
    ImGui::End();
    if (tour_) draw_tour();
}

void Studio::text_size_keys() {
    const int size = preferences_.text_size;
    const int wanted = pressed(Action::UsualSize) ? 100 : size + (pressed(Action::Bigger) ? 10 : 0) - (pressed(Action::Smaller) ? 10 : 0);
    if (wanted == size) return;
    preferences_.text_size = std::clamp(wanted, kSmallestText, kLargestText);
    say("The text is at " + std::to_string(preferences_.text_size) + "%" + (text_size_shown() < preferences_.text_size ? ", but this window only has room for " + std::to_string(text_size_shown()) + "%" : "") + ". " + key(Action::UsualSize) + " gives the usual size.");
}

void Studio::draw_status() {
    const float em = ImGui::GetFontSize();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (tab_ == Tab::Map && view_ && !busy() && !status_bad_ && !compile_failed_ && view_->moves() > 0) {
        view_->draw_status();   // the reader has moved: the waiting so far is what matters now
        return;
    }
    // The same news reads differently beside the code and on the map.
    if (view_ && status_.rfind(recorded(tab_ != Tab::Map), 0) == 0)
        say(recorded(tab_ == Tab::Map) + status_.substr(recorded(tab_ != Tab::Map).size()), false, status_action_);
    float x = p.x;
    if (busy()) {   // something moves while it works
        const float t = float(std::fmod(ImGui::GetTime() * 1.5, 1.0));
        dl->AddRect(ImVec2(x, p.y + em * 0.2f), ImVec2(x + em * 2.4f, p.y + em), kLineStrong);
        dl->AddRectFilled(ImVec2(x + 2 + t * em * 1.7f, p.y + em * 0.2f + 2), ImVec2(x + t * em * 1.7f + em * 0.6f, p.y + em - 2), kAccentInk);
        x += em * 3;
    } else if (status_bad_) {
        draw_icon(dl, Icon::Cross, ImVec2(x + em * 0.4f, p.y + em * 0.62f), em * 0.55f, kErrorText);
        x += em * 1.3f;
    }
    std::string text = status_;
    if (session_.phase() == Session::Phase::Running && session_.trace_bytes()) {
        char mb[48];
        std::snprintf(mb, sizeof mb, " %.1f MB recorded", double(session_.trace_bytes()) / (1 << 20));
        text += mb;
    }
    const float w = text_size(text, em).x, right = p.x + ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorScreenPos(ImVec2(x, p.y));
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    const bool click = ImGui::InvisibleButton("status", ImVec2(std::max(w, 1.0f), em * 1.3f));
    ImGui::PopItemFlag();
    const bool hot = status_action_ && ImGui::IsItemHovered();
    if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (w > right - x) ImGui::SetItemTooltip("%s", text.c_str());
    dl->PushClipRect(ImVec2(x, p.y), ImVec2(right, p.y + em * 1.6f), true);
    dl->AddText(ImVec2(x, p.y), status_bad_ ? kErrorText : kText, text.c_str());
    if (hot) dl->AddLine(ImVec2(x, p.y + em * 1.25f), ImVec2(x + w, p.y + em * 1.25f), kAccentInk);
    dl->PopClipRect();
    if (click && status_action_) {
        auto action = status_action_;   // it may say something else
        action();
    }

    // On the right: what can be done with the name under the cursor.
    if (std::string name = tab_ == Tab::Code && !busy() ? name_at_cursor() : ""; !name.empty()) {
        const bool known = view_ != nullptr;
        const std::vector<Span> hint = {{key_text(Action::Follow), kText, true}, {" follows ", kDim}, {name, kAccentInk}, {known ? " on the map · right click for more" : " on the map, after a run · right click for more", kDim}};
        float hw = 0;
        for (const Span& s : hint) hw += text_size(s.text, em, s.bold).x;
        if (x + w + em * 2 + hw < right) {
            ImGui::SetCursorScreenPos(ImVec2(right - hw - 2, p.y));
            flow(hint, kBody, hw + 2);
        }
    }
}

// Everything that is always there, in one row: the program, running it, where to look.
void Studio::draw_top() {
    const float em = ImGui::GetFontSize(), h = em * 2.3f, gap = ImGui::GetStyle().ItemSpacing.x;
    const float left = ImGui::GetCursorPosX(), right = left + ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ButtonStyle quiet{.look = Look::Quiet, .size = {0, h}, .bold = false};

    ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddText(fonts().bold, em, ImVec2(p.x, p.y + (h - em) / 2 - 1), kText, "heapRay");
    ImGui::Dummy(ImVec2(text_size("heapRay", em, true).x, h));
    ImGui::SameLine(0, em * 0.3f);
    auto menu = [&](const char* label, const char* popup) {
        ImVec2 at = ImGui::GetCursorScreenPos();
        if (button(label, quiet)) ImGui::OpenPopup(popup);
        ImGui::SetNextWindowPos(ImVec2(at.x, at.y + h));
        ImGui::SameLine(0, 0);
        return ImGui::BeginPopup(popup);
    };
    bool show_examples = false;
    if (menu("File", "file menu")) {
        if (ImGui::MenuItem("New program..."))
            unless_unsaved(unsaved(), [this] { ask_program(); });
        if (ImGui::MenuItem("Open folder...", key_text(Action::Open))) unless_unsaved(unsaved(), [this] { ask_open(); });
        show_examples = ImGui::MenuItem("Examples...");
        if (ImGui::MenuItem("Save", key_text(Action::Save)) && save_all()) say("Saved. Run it (" + key(Action::Run) + ") to see it on the Map.", false, [this] { run(); });
        ImGui::Separator();
        if (ImGui::MenuItem("Settings...", key_text(Action::Settings))) open_settings();
        if (ImGui::MenuItem("Quit")) unless_unsaved(unsaved(), [this] { close_ = true; });
        ImGui::EndPopup();
    }
    const ImVec2 examples_at = ImGui::GetCursorScreenPos();
    if (button("Examples", quiet) || show_examples) ImGui::OpenPopup("examples");
    ImGui::SameLine(0, 0);
    ImGui::SetNextWindowPos(ImVec2(examples_at.x, examples_at.y + h));
    if (ImGui::BeginPopup("examples")) {
        for (const auto& e : examples()) {   // what it shows, and on which tab
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float w = em * 40;
            if (ImGui::Selectable((std::string("##") + e.folder).c_str(), false, 0, ImVec2(w, em * 3.2f))) unless_unsaved(unsaved(), [this, &e] { open_example(e); });
            ImDrawList* pl = ImGui::GetWindowDrawList();
            const float small = em * kSmall / kBody;
            pl->AddText(fonts().bold, em, ImVec2(at.x + em * 0.6f, at.y + em * 0.3f), kText, e.title);
            pl->AddText(fonts().ui, small, ImVec2(at.x + w - text_size(e.where, small).x - em * 0.6f, at.y + em * 0.4f), kAccentInk, e.where);
            ImGui::PushClipRect(at, ImVec2(at.x + w, at.y + em * 3.2f), true);
            const ImVec2 after = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(at.x + em * 0.6f, at.y + em * 1.7f));
            flow({{e.about, kSilver}}, kSmall, w - em * 1.2f);
            ImGui::SetCursorScreenPos(after);
            ImGui::PopClipRect();
        }
        ImGui::Dummy(ImVec2(0, 0));
        ImGui::EndPopup();
    }
    if (menu("Help", "help menu")) {
        if (ImGui::MenuItem("Take the tour", "each part in turn, on a small program")) unless_unsaved(unsaved(), [this] { start_tour(); });
        if (ImGui::MenuItem("Start menu")) show_start(false);
        if (ImGui::MenuItem("What heapRay does", "the first steps, under the code")) {
            welcome_ = true;
            tab_ = Tab::Code;
        }
        ImGui::SeparatorText("keys");
        for (const auto& a : actions()) {
            ImGui::TextUnformatted(key_text(a.action));
            ImGui::SameLine(em * 10);
            ImGui::TextDisabled("%s%s", a.where == Where::Map ? "on the Map: " : "", a.what);
        }
        ImGui::TextUnformatted("Esc");
        ImGui::SameLine(em * 10);
        ImGui::TextDisabled("on the Map: back to the whole computer");
        ImGui::Separator();
        if (ImGui::MenuItem("Change the keys...")) open_settings(SettingsPart::Keys);
        ImGui::EndPopup();
    }

    // Widths first: what is least needed goes when the window is small.
    const bool running = session_.busy() && !measure_pending_;
    const ButtonStyle go{.look = running ? Look::Danger : Look::Primary, .key = running ? nullptr : key_text(Action::Run), .icon = running ? Icon::Square : Icon::Play, .size = {button_width("Run", {.key = key_text(Action::Run), .icon = Icon::Play}) + em, h}};
    ButtonStyle check = quiet;
    check.key = key_text(Action::Check);
    const std::vector<Segment> tabs = {{"Code"}, {"Map", compile_failed_}, {"Growth"}};
    const bool uses_n = !n_comes_from(program_text()).empty();
    std::string build = "Build settings: " + compiler_.substr(compiler_.rfind('/') + 1) + " · " + optimisation(flags_);
    const ButtonStyle settings{.icon = has_names(flags_) ? Icon::None : Icon::Warning, .after = Icon::Down, .size = {0, h}, .bold = false};
    const char* n_label = "n for Run";
    const char* check_label = "Check for errors";
    float n_field = em * 5.5f;
    auto n_width = [&] { return uses_n ? text_size(n_label, em).x + n_field + 2 * gap : 0; };
    auto room = [&] { return right - ImGui::GetCursorPosX() - go.size.x - button_width(check_label, check) - segments_width(tabs) - n_width() - button_width(build.c_str(), settings) - 3.5f * em; };
    if (room() < 2.5f * em) build = "Build settings";
    if (room() < 0) n_label = "n", n_field = em * 4;
    if (room() < 0) check_label = "Check";
    if (room() < 0) build = "Build";
    const float n_w = n_width();
    const std::string name = project_.name();
    const float name_w = text_size(name, em, true).x;
    if (room() > name_w + 2.5f * em) {
        ImGui::SameLine(0, em * 0.6f);
        p = ImGui::GetCursorScreenPos();
        dl->AddText(fonts().bold, em, ImVec2(p.x, p.y + (h - em) / 2 - 1), kText, name.c_str());
        ImGui::Dummy(ImVec2(name_w, h));
        ImGui::SetItemTooltip("%s", project_.path().string().c_str());
    }
    ImGui::SameLine(0, em * 1.2f);
    ImGui::BeginDisabled(busy() && !running);
    if (button(running ? "Stop##run" : "Run##run", go)) running ? stop() : run();
    ImGui::EndDisabled();
    ImGui::SetItemTooltip(running ? "End the program" : "Save, compile, run while recording every step, and open the Map");
    mark("run");
    ImGui::SameLine(0, em * 0.5f);
    ImGui::BeginDisabled(busy());
    if (button(check_label, check)) run(false);
    ImGui::SetItemTooltip("Compile it, without running it");
    ImGui::EndDisabled();
    ImGui::SameLine(0, em * 1.2f);
    if (int t = segments("tabs", tabs, int(tab_), h, true); t >= 0) tab_ = Tab(t);
    mark("tabs");
    ImGui::SetItemTooltip("Code (%s): write the program\nMap (%s): step through its last run\nGrowth (%s): how the work of a function grows with its data", key_text(Action::Code), key_text(Action::Map), key_text(Action::Growth));

    const float bw = button_width(build.c_str(), settings);
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right - bw - n_w));
    if (uses_n) {
        p = ImGui::GetCursorScreenPos();
        dl->AddText(ImVec2(p.x, p.y + (h - em) / 2 - 1), kDim, n_label);
        ImGui::Dummy(ImVec2(text_size(n_label, em).x, h));
        ImGui::SameLine();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, (h - em) / 2));
        ImGui::SetNextItemWidth(n_field);
        if (ImGui::InputInt("##n", &n_, 0)) n_ = std::clamp(n_, 0, 100'000'000);
        ImGui::PopStyleVar();
        ImGui::SetItemTooltip("The size for Run, and for one run on the map from the Growth tab");
        ImGui::SameLine();
    }
    p = ImGui::GetCursorScreenPos();
    if (button((build + "##build").c_str(), settings)) ImGui::OpenPopup("build settings");
    ImGui::SetNextWindowPos(ImVec2(p.x + bw, p.y + h), ImGuiCond_Always, ImVec2(1, 0));
    if (ImGui::BeginPopup("build settings")) {
        draw_build_settings();
        ImGui::EndPopup();
    }
    ImVec2 line = ImGui::GetCursorScreenPos();
    dl->AddLine(ImVec2(0, line.y - 2), ImVec2(ImGui::GetIO().DisplaySize.x, line.y - 2), kLine);
}

void Studio::draw_build_settings() {
    const float em = ImGui::GetFontSize(), w = em * 36;
    ImGui::BeginDisabled(busy());
    title("Compiler");
    ImGui::SetNextItemWidth(w * 0.5f);
    input_text("##compiler", "a name, or a path", compiler_);
    for (const auto& c : compilers_) {
        ImGui::SameLine();
        if (button(c.c_str(), {.size = {0, ImGui::GetFrameHeight()}, .bold = c == compiler_})) compiler_ = c;
    }
    title("Options");
    ImGui::SetNextItemWidth(w);
    input_text("##flags", "compiler options", flags_);
    if (!has_names(flags_)) flow({{"Without -g the map has no names and no lines: ", kAccentInk, true}, {"add it.", kAccentInk, true}}, kSmall, w);
    flow({{"-g", kSilver, true}, {" keeps the names and lines, so the map can show them.\n"},
          {"-O0", kSilver, true}, {" does what the code says, step by step; try -O2 to see what the compiler changes.\n"},
          {"-Wall -Wextra", kSilver, true}, {" warn about likely mistakes."}}, kSmall, w);
    title("Record steps");
    const std::tuple<Record, const char*, const char*> choices[] = {
        {Record::FromMain, "from main()", "Your code and the library code it calls, from the first line of main."},
        {Record::OnlyMine, "only my code", "Only the instructions of your program: shorter, for long runs."},
        {Record::Everything, "everything", "Also what happens before main: the loader, and the C library's start."}};
    for (const auto& [r, label, about] : choices) {
        if (ImGui::RadioButton(label, r == record_)) record_ = r;
        ImGui::SameLine(em * 10);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", about);
    }
    ImGui::EndDisabled();
}

void Studio::draw_code() {
    const ImVec2 at = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
    const float h = room.y, w = room.x, em = ImGui::GetFontSize(), gx = ImGui::GetStyle().ItemSpacing.x, gy = ImGui::GetStyle().ItemSpacing.y;
    const bool failed = errors() > 0 && !session_.busy();
    // The bottom panel: as dragged, else a height that suits what it shows.
    const float usual = welcome_ ? std::min(std::max(h * 0.36f, em * 21), h * 0.5f) : failed ? std::max(h * 0.34f, em * 15) : show_advice_ && open_finding_ < findings_.size() ? std::max(h * 0.46f, em * 18) : std::max(h * 0.28f, em * 13);
    const Side below{"code.bottom", 0, -h, std::min(0.4f, em * 6 / h), std::max(0.6f, 1 - em * 8 / h)};
    const float bottom = std::clamp(pane(below.key, usual / h), below.lo, below.hi) * h;
    const float top = h - bottom - gy;
    const Side left{"code.explorer", 0, w, std::min(0.3f, em * 9 / w), 0.5f};
    const float explorer_w = std::clamp(pane(left.key, em * 15 / w), left.lo, left.hi) * w;
    if (show_explorer_) {
        ImGui::BeginChild("explorer", ImVec2(explorer_w, top), ImGuiChildFlags_Borders);
        draw_explorer();
        ImGui::EndChild();
        ImGui::SameLine();
    }
    draw_editors(top);
    bottom_gaps_.clear();
    if (welcome_) draw_welcome(bottom);
    else draw_messages();

    // The borders, to drag; first where they meet.
    const float gap_y = at.y + top;
    Side down = below;
    down.now = bottom / h;
    std::vector<std::pair<Side, float>> uprights = bottom_gaps_;   // and their x, from the left
    for (const auto& [side, x] : uprights) corner(side, down, ImVec2(x, gap_y), ImVec2(x + gx, gap_y + gy));
    if (show_explorer_) {
        Side s = left;
        s.now = explorer_w / w;
        corner(s, down, ImVec2(at.x + explorer_w, gap_y), ImVec2(at.x + explorer_w + gx, gap_y + gy));
        border(s, ImVec2(at.x + explorer_w, at.y), ImVec2(at.x + explorer_w + gx, gap_y), true);
    }
    for (const auto& [side, x] : uprights) border(side, ImVec2(x, gap_y + gy), ImVec2(x + gx, at.y + h), true);
    border(down, ImVec2(at.x, gap_y), ImVec2(at.x + w, gap_y + gy), false);
}

// Until the first run: what this program is for, and where to start.
void Studio::draw_welcome(float height) {
    const float em = ImGui::GetFontSize();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 1.4f, em));
    ImGui::BeginChild("welcome", ImVec2(0, height), ImGuiChildFlags_Borders);
    ImGui::PopStyleVar();
    const float all = ImGui::GetContentRegionAvail().x, left = all * 0.37f;
    const bool small = all < 1440 * ImGui::GetStyle().FontScaleDpi;
    ImGui::BeginChild("what", ImVec2(left, 0));
    title("heapRay runs your C++ program and shows, step by step, where each variable lives in your computer, and how long each access waited.", small ? 19 : 23);
    const bool variables = project_.name() == "variables";
    const std::vector<Span> steps[] = {
        {{"Run", kText, true}, {" (" + key(Action::Run) + ") compiles this program, runs it and records every step.", kSilver}},
        {{"On the ", kSilver}, {"Map", kText, true}, {", step through it and watch ", kSilver}, {variables ? "x" : "a variable", variables ? kAccentInk : kSilver}, {" travel between RAM, the caches and the core.", kSilver}},
        {{"On ", kSilver}, {"Growth", kText, true}, {", check how a function slows down as its input grows.", kSilver}}};
    for (int i = 0; i < 3; ++i) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        number_box(ImGui::GetWindowDrawList(), p, em * 1.5f, std::to_string(i + 1), kAccent, kOnAccent, em);
        ImGui::SetCursorScreenPos(ImVec2(p.x + em * 2.2f, p.y + em * 0.15f));
        flow(steps[i], small ? kSmall : kBody);
    }
    ImGui::EndChild();
    ImGui::SameLine(0, em * 2);

    ImGui::BeginChild("examples", ImVec2(0, 0));
    title("Or open an example");
    ImGui::SameLine();
    const char* more = "all of them in Examples, above";
    if (float x = ImGui::GetContentRegionMax().x - text_size(more, em * kSmall / kBody).x; x > em * 14) {
        ImVec2 p = ImGui::GetWindowPos();
        ImGui::GetWindowDrawList()->AddText(fonts().ui, em * kSmall / kBody, ImVec2(p.x + x, p.y + 2), kDim, more);
    }
    ImGui::NewLine();
    ImGui::SetCursorPosY(em * 1.9f);
    const float gap = em, w = (ImGui::GetContentRegionAvail().x - 2 * gap) / 3;
    const char* const names[3] = {"grid", "sorting", "stack"};
    const Example* cards[3] = {};
    for (const auto& e : examples())
        for (int i = 0; i < 3; ++i)
            if (std::string(e.folder) == names[i]) cards[i] = &e;
    float card_h = 0;
    for (const Example* e : cards)
        if (e) card_h = std::max(card_h, flow_height({Span{e->title, kText, true}}, kBody, w - 2 * em) + flow_height({Span{e->about}}, kSmall, w - 2 * em) + flow_height({Span{e->where}}, kSmall, w - 2 * em) + em * 2.6f);
    const ImVec2 from = ImGui::GetCursorScreenPos();
    for (int i = 0; i < 3; ++i) {
        const Example* e = cards[i];
        if (!e) continue;
        const ImVec2 a(from.x + float(i) * (w + gap), from.y);
        ImGui::SetCursorScreenPos(a);
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        bool open = ImGui::InvisibleButton(e->folder, ImVec2(w, card_h));
        ImGui::PopItemFlag();
        const bool hot = ImGui::IsItemHovered();
        if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(a, ImVec2(a.x + w, a.y + card_h), hot ? kRaisedHi : kRaised);
        dl->AddRect(a, ImVec2(a.x + w, a.y + card_h), hot ? kAccentInk : kLineStrong);
        ImGui::SetCursorScreenPos(ImVec2(a.x + em, a.y + em * 0.8f));
        ImGui::BeginGroup();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, em * 0.4f));
        flow({{e->title, kText, true}}, kBody, w - 2 * em);
        flow({{e->about, kSilver}}, kSmall, w - 2 * em);
        flow({{e->where, kAccentInk}}, kSmall, w - 2 * em);
        ImGui::PopStyleVar();
        ImGui::EndGroup();
        if (open) unless_unsaved(unsaved(), [this, e] { open_example(*e); });
    }
    ImGui::SetCursorScreenPos(ImVec2(from.x, from.y + card_h + em * 0.8f));
    caption("This panel becomes the compiler's messages and the program's output after the first Run.");
    if (reads_input(program_text()) && button("This program reads input: see it", {.bold = false})) {
        welcome_ = false;
        remembered_.welcomed = "yes";
    }
    ImGui::EndChild();
    ImGui::EndChild();
}

// One message of the compiler: its number, as in the gutter; its line; what it means in plain
// words; then the compiler's own.
bool Studio::draw_message(size_t i) {
    Message& m = shown_[i];
    const float em = ImGui::GetFontSize(), small = em * kSmall / kBody;
    const bool error = m.d.severity == Diagnostic::Severity::Error;
    const ImU32 color = error ? kError : kAccentInk;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushID(int(i));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, pad = em * 0.8f;
    std::string headline = m.d.hint.empty() ? m.d.message : m.d.hint;
    const bool moved = m.d.semicolon && m.at.line > 0 && m.at.line != m.d.line;
    if (moved) headline = "A semicolon is missing at the end of this line.";
    if (!headline.empty()) headline[0] = char(std::toupper(static_cast<unsigned char>(headline[0])));
    std::string place;
    if (!m.file.empty()) place = (project_.sources.size() + project_.headers.size() > 1 ? m.file.filename().string() + ", " : "") + "line " + std::to_string(m.at.line);
    const std::string says = (m.file.empty() ? "" : m.file.filename().string() + ":" + std::to_string(m.d.line) + ": ") + m.d.message;
    const float side = em * 1.5f, place_w = place.empty() ? 0 : text_size(place, em, true).x + em * 0.7f;
    const float text_x = p.x + pad + side + em * 0.8f;
    bool clicked = false;

    const float head_w = w - (text_x - p.x) - place_w - pad;
    const std::vector<Span> head = {Span{headline, kText, m.open}};
    std::vector<Span> then, theirs;
    if (m.open) {
        if (moved) then = {Span{"The compiler only noticed later, so it names line " + std::to_string(m.d.line) + ". Each statement ends with a semicolon.", kSilver}};
        if (!m.d.hint.empty()) theirs = {Span{"The compiler says: " + says, kDim}};
    }
    const float words_w = text_size(m.d.message, small).x;
    const bool beside = !m.open && !m.d.hint.empty() && text_size(headline, em).x + words_w + em * 2 < head_w;
    float h = std::max(flow_height(head, kBody, head_w), side);
    if (!then.empty()) h += flow_height(then, kBody, head_w + place_w) + em * 0.2f;
    if (!theirs.empty()) h += flow_height(theirs, kSmall, head_w + place_w) + em * 0.3f;
    h += 2 * (m.open ? pad : em * 0.35f);

    if (m.open) dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kRaised);
    ImGui::SetNextItemAllowOverlap();
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    if (ImGui::InvisibleButton("all", ImVec2(w, h))) clicked = true;
    ImGui::PopItemFlag();
    const bool hot = ImGui::IsItemHovered();
    if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (hot && !m.open) dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kRaised);
    const ImVec2 after = ImGui::GetCursorScreenPos();
    if (m.open) dl->AddRect(p, ImVec2(p.x + w, p.y + h), color);
    else dl->AddLine(ImVec2(p.x, p.y + h), ImVec2(p.x + w, p.y + h), kLine);
    float y = p.y + (m.open ? pad : em * 0.35f);
    number_box(dl, ImVec2(p.x + pad, y), side, std::to_string(i + 1), color, kBg, em);
    if (!place.empty()) {
        dl->AddText(fonts().bold, em, ImVec2(text_x, y), kAccentInk, place.c_str());
        dl->AddLine(ImVec2(text_x, y + em * 1.3f), ImVec2(text_x + place_w - em * 0.7f, y + em * 1.3f), kAccentInk);
    }
    ImGui::SetCursorScreenPos(ImVec2(text_x + place_w, y));
    flow(head, kBody, head_w);
    if (beside) dl->AddText(fonts().ui, small, ImVec2(p.x + w - pad - words_w, y + em * 0.15f), kDim, m.d.message.c_str());
    y += std::max(flow_height(head, kBody, head_w), side);
    for (const auto& [spans, size] : {std::pair{&then, kBody}, std::pair{&theirs, kSmall}}) {
        if (spans->empty()) continue;
        ImGui::SetCursorScreenPos(ImVec2(text_x, y));
        flow(*spans, size, head_w + place_w);
        y += flow_height(*spans, size, head_w + place_w) + em * 0.2f;
    }
    ImGui::SetCursorScreenPos(after);
    ImGui::Dummy(ImVec2(0, 0));
    ImGui::PopID();
    return clicked;
}

void Studio::draw_messages() {
    const float em = ImGui::GetFontSize(), gap = ImGui::GetStyle().ItemSpacing.x;
    const bool working = session_.busy();
    auto full_output = [&] {
        if (!session_.compiler_output().empty() && fold("The compiler's full message", "", shown_.empty()))
            ImGui::TextUnformatted(session_.compiler_output().c_str());
    };
    std::optional<size_t> go;
    if (compile_failed_ && !working) {   // nothing ran: only this matters
        ImGui::BeginChild("messages", ImVec2(0, 0), ImGuiChildFlags_Borders);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p, ImVec2(p.x + em * 1.3f, p.y + em * 1.3f), kError);
        draw_icon(dl, Icon::Cross, ImVec2(p.x + em * 0.65f, p.y + em * 0.65f), em * 0.6f, kBg);
        ImGui::SetCursorScreenPos(ImVec2(p.x + em * 2, p.y));
        const size_t n = errors();
        flow({{n ? "It did not compile: " + plural(n, "error") + "." : "It did not compile.", kText, true}, {n > 1 ? "  Start with the first: the others often come from it." : "", kSilver}});
        for (size_t i = 0; i < shown_.size(); ++i) {
            if (i == 1) caption((std::to_string(shown_.size() - 1) + " more, which often come from the first").c_str());
            if (draw_message(i)) go = i;
        }
        full_output();
        ImGui::EndChild();
    } else {
        const float w = ImGui::GetContentRegionAvail().x - 2 * gap, x0 = ImGui::GetCursorScreenPos().x;
        // Three panes side by side; each keeps room for what it shows.
        const float least = std::min(0.2f, em * 8 / w), most_said = std::min(0.4f, em * 12 / w);
        const float out_f = std::clamp(pane("code.output", 0.3f), least, 1 - least - most_said);
        const float in_f = std::clamp(pane("code.input", 0.24f), least, 1 - out_f - most_said);
        bottom_gaps_ = {{Side{"code.output", out_f, w, least, 1 - in_f - most_said}, x0 + w * out_f},
                        {Side{"code.input", in_f, w, least, 1 - out_f - most_said}, x0 + w * (out_f + in_f) + gap}};
        ImGui::BeginChild("output", ImVec2(w * out_f, 0), ImGuiChildFlags_Borders);
        title("What the program prints");
        if (session_.program_output().empty()) caption(working ? "It is running." : session_.started() && view_ ? "It printed nothing." : "Run it (" + key(Action::Run) + "), and it appears here.");
        ImGui::TextUnformatted(session_.program_output().data(), session_.program_output().data() + session_.program_output().size());
        if (working && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1) ImGui::SetScrollHereY(1);
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::BeginChild("input", ImVec2(w * in_f, 0), ImGuiChildFlags_Borders);
        title("What it is given");
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("arguments");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        input_text("##args", "what main gets in argv", arguments_);
        const bool sized = input_.find("{n}") != std::string::npos || arguments_.find("{n}") != std::string::npos;
        const std::string note = sized ? "{n} is replaced by the size: " + std::to_string(n_) + " now, and each size on the Growth tab." : "The input, typed before Run: std::cin reads it line by line.";
        caption(note.c_str());
        const ImVec2 at = ImGui::GetCursorScreenPos();
        input_lines("##stdin", input_, ImVec2(-1, std::max(ImGui::GetContentRegionAvail().y, em * 2.5f)));
        if (input_.empty() && !ImGui::IsItemActive())
            ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + ImGui::GetStyle().FramePadding.x, at.y + ImGui::GetStyle().FramePadding.y), kDim, "nothing");
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::BeginChild("messages", ImVec2(0, 0), ImGuiChildFlags_Borders);
        const std::string helper = helper_label(), compiler = shown_.empty() ? "Compiler" : "Compiler · " + std::to_string(shown_.size());
        if (int t = segments("who", {{helper.c_str()}, {compiler.c_str()}}, show_advice_ ? 0 : 1, em * 2, false); t >= 0) show_advice_ = t == 0;
        ImGui::BeginChild("says");
        if (show_advice_) {
            draw_helper(true);
            ImGui::EndChild();
            ImGui::EndChild();
            mark("messages");
            return;
        }
        if (session_.phase() == Session::Phase::Compiling) caption("Compiling...");
        else if (shown_.empty() && session_.started()) caption("No errors, no warnings.");
        else if (!session_.started()) caption("Check for errors (" + key(Action::Check) + ") asks it, without running the program.");
        for (size_t i = 0; i < shown_.size(); ++i)
            if (draw_message(i)) go = i;
        full_output();
        ImGui::EndChild();
        ImGui::EndChild();
    }
    if (go) {
        for (auto& m : shown_) m.open = false;
        shown_[*go].open = true;
        go_to(shown_[*go]);
    }
}

// The Map tab without a run to show: why, and what to do.
void Studio::draw_no_map() {
    const float em = ImGui::GetFontSize();
    const ImVec2 p = ImGui::GetCursorScreenPos(), room = ImGui::GetContentRegionAvail();
    const bool working = session_.busy();
    const std::string head = working ? "Recording..." : compile_failed_ ? "The code did not compile" : "Nothing recorded yet";
    const std::string text = working ? "The map opens by itself when the run is over."
                             : compile_failed_ ? "There is no run to show until it does. The messages under the code say what to fix."
                                               : "Run records every step of your program and opens it here, on a map of your computer.";
    const float w = std::min(em * 40, room.x), x = p.x + (room.x - w) / 2;
    float y = p.y + room.y * 0.32f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(p.x + room.x / 2, y - em * 2.6f);   // a computer
    dl->AddRect(ImVec2(c.x - em * 1.8f, c.y - em * 1.2f), ImVec2(c.x + em * 1.8f, c.y + em), kDim, 0, 3.0f);
    dl->AddRect(ImVec2(c.x - em, c.y + em * 1.3f), ImVec2(c.x + em, c.y + em * 1.9f), kDim, 0, 3.0f);
    const float big = em * kTitle / kBody;
    dl->AddText(fonts().bold, big, ImVec2(c.x - text_size(head, big, true).x / 2, y), kText, head.c_str());
    ImGui::SetCursorScreenPos(ImVec2(x + std::max(0.0f, (w - text_size(text, em).x) / 2), y + em * 2.2f));
    flow({{text, kSilver}}, kBody, w);
    if (working) return;
    const char* label = compile_failed_ ? (shown_.empty() ? "Back to the code" : "Go to the first error") : "Run##here";
    ButtonStyle s{.look = Look::Primary};
    if (!compile_failed_) s.key = key_text(Action::Run), s.icon = Icon::Play;
    ImGui::SetCursorScreenPos(ImVec2(c.x - button_width(label, s) / 2, ImGui::GetCursorScreenPos().y + em * 0.6f));
    if (button(label, s)) {
        if (!compile_failed_) run();
        else if (shown_.empty()) tab_ = Tab::Code;
        else go_to(shown_.front());
    }
}

}  // namespace studio
