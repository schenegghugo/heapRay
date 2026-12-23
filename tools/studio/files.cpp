// heapray-studio: the program's files: opening, saving, the list, the tabs, the dialogs.
#include <algorithm>
#include <iterator>
#include <system_error>
#include <utility>

#include "imgui.h"
#include "studio.hpp"

namespace studio {

using namespace heapray;
using namespace viewer;
namespace fs = std::filesystem;

namespace {

// The code in the colours of the window: yellow for the language's own words, the rest in greys.
TextEditor::Palette palette() {
    TextEditor::Palette q = the_theme.light ? TextEditor::GetLightPalette() : TextEditor::GetDarkPalette();
    using C = TextEditor::Color;
    auto set = [&](C c, ImU32 v) { q[size_t(c)] = v; };
    set(C::text, kText);
    set(C::keyword, the_theme.keyword);
    set(C::declaration, the_theme.keyword);
    set(C::number, kText);
    set(C::string, the_theme.string);
    set(C::punctuation, kText);
    set(C::preprocessor, the_theme.directive);
    set(C::identifier, kText);
    set(C::qualifiedSeparator, kText);
    set(C::comment, the_theme.comment);
    set(C::background, the_theme.code_bg);
    set(C::cursor, kAccentInk);
    set(C::selection, faded(kAccent, the_theme.light ? 0.5f : 0.27f));
    set(C::matchingBracketBackground, kSelected);
    for (C c : {C::matchingBracketActive, C::matchingBracketLevel1, C::matchingBracketLevel2, C::matchingBracketLevel3}) set(c, kText);
    set(C::matchingBracketError, kErrorText);
    set(C::lineNumber, kDim);
    set(C::currentLineNumber, kText);
    set(C::currentLineHighlight, the_theme.light ? kRaisedHi : kRaised);
    set(C::currentLineHighlightBorder, the_theme.light ? kRaisedHi : kRaised);
    return q;
}

}  // namespace

void Studio::apply_preferences(OpenFile& f) {
    f.editor.SetTabSize(size_t(used_.tab_width));
    f.editor.SetLineSpacing(float(used_.line_spacing) / 100);
    f.editor.SetCompletePairedGlyphs(used_.close_brackets);
    f.editor.SetPalette(palette());
    f.underlined = false;   // in the colours of before
    // The studio's keys first, then the editor's own.
    TextEditor::KeyMappings keys;
    keys.setDefaults();
    for (const auto& a : actions())
        if (a.action == Action::Suggest) {
            keys.deleteMapping(a.usual);
            keys.insertMapping(chord(a.action), false, TextEditor::Function::triggerAutoComplete);
        } else if (a.where != Where::Map) {
            keys.deleteMapping(chord(a.action));
        }
    f.editor.SetKeyMappings(keys);
    if (f.cpp) prepare_editor(f);
}

namespace {

// Words that are never the name of something to follow.
bool language_word(const std::string& s) {
    static const char* const words[] = {"int", "char", "bool", "void", "long", "short", "float", "double", "unsigned", "signed", "auto", "const", "return", "if", "else",
                                        "for", "while", "do", "new", "delete", "class", "struct", "public", "private", "using", "namespace", "std", "include", "true", "false", "nullptr"};
    return std::any_of(std::begin(words), std::end(words), [&](const char* w) { return s == w; });
}

const char* const kEmptyProgram = "#include <iostream>\n\nint main() {\n    \n    return 0;\n}\n";

std::string counted(size_t sources, size_t headers) {
    std::string text;
    if (sources) text = std::to_string(sources) + " .cpp";
    if (headers) text += (text.empty() ? "" : ", ") + std::to_string(headers) + (headers == 1 ? " header" : " headers");
    return text;
}

}  // namespace

// ---- opening and saving ---------------------------------------------------------------------

Studio::OpenFile* Studio::find(const fs::path& path) {
    for (auto& f : files_)
        if (f->doc.path == path) return f.get();
    return nullptr;
}

Studio::OpenFile& Studio::add_file(const fs::path& path, const std::string& text) {
    files_.push_back(std::make_unique<OpenFile>());
    OpenFile& f = *files_.back();
    f.doc.path = path;
    f.cpp = is_source_file(path) || is_header_file(path) || !path.has_extension() || is_system_source(path);
    if (f.cpp) f.editor.SetLanguage(TextEditor::LookupLanguage("C++"));
    f.editor.SetReadOnlyEnabled(is_system_source(path));   // a library's header: to read, not to change
    f.editor.SetInsertSpacesOnTabs(true);
    f.editor.SetShowWhitespacesEnabled(false);
    f.editor.SetText(text);
    f.doc.saved_text = f.editor.GetText();
    apply_preferences(f);
    f.editor.SetLineDecorator(3, [this, &f](TextEditor::Decorator& d) { gutter(f, d); });
    f.editor.SetTextContextMenuCallback([this, &f](const TextEditor::PopupData& data) {
        std::string name = f.editor.GetIdentifier(data.pos);
        if (language_word(name)) name.clear();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12, 10));   // the editor has none
        std::string label = name.empty() ? "Follow a name on the map" : "Follow " + name + " on the map";
        if (ImGui::MenuItem(label.c_str(), key_text(Action::Follow), false, !name.empty() && view_)) follow_at(f, data.pos);
        if (!view_) ImGui::TextDisabled("(run the program first)");
        const SourceFunction* in = nullptr;   // the function named here, else the one this line is in
        for (const auto& fn : f.functions)
            if (fn.line <= int(data.pos.line) + 1) in = &fn;
        for (const auto& fn : f.functions)
            if (fn.name == name) in = &fn;
        if (in && ImGui::MenuItem(("Measure how " + in->name + " grows   ").c_str(), key_text(Action::Measure))) measure_function(in->name, f.doc.path.string(), in->line);
        if (const auto* mark = std_mark_at(f, data.pos)) {   // a name from std, under its yellow line
            ImGui::Separator();
            if (ImGui::MenuItem(("Write std::" + mark->name).c_str())) write_std(f, mark);
            if (ImGui::MenuItem("Write std:: everywhere in this file, without using namespace std")) write_std(f, nullptr);
        }
        ImGui::Separator();
        if (ImGui::MenuItem(name.empty() ? "Go to its definition" : ("Go to where " + name + " is defined").c_str(), key_text(Action::Definition), false, !name.empty())) {
            f.editor.SetCursor(data.pos);
            go_to_definition();
        }
        if (ImGui::MenuItem("Fold or unfold the block here   ", key_text(Action::Fold)))  {
            f.editor.SetCursor(data.pos);
            fold_here();
        }
        if (ImGui::MenuItem("Fold all functions")) fold_all();
        if (ImGui::MenuItem("Unfold all", key_text(Action::UnfoldAll))) fold_all(false);
        ImGui::PopStyleVar();
    });
    if (!current_) current_ = &f;
    return f;
}

bool Studio::load(OpenFile& f, std::string* error) {
    std::string text;
    if (!f.doc.load(text, error)) return false;
    f.editor.SetText(text);
    f.doc.saved_text = f.editor.GetText();   // as the editor gives it: line ends may differ
    f.told = false;
    return true;
}

void Studio::forget(OpenFile* f) {
    if (conflict_ == f) conflict_ = nullptr;
    if (menu_file_ == f) menu_file_ = nullptr;
    if (to_front_ == f) to_front_ = nullptr;
    std::erase(asked_, f);
    language_.close(f->doc.path);
    if (scrolled_for_ == f) scrolled_for_ = nullptr;
    if (picked_for_ == f) picked_for_ = nullptr, picked_.clear();
    auto it = std::find_if(files_.begin(), files_.end(), [&](const auto& p) { return p.get() == f; });
    if (it == files_.end()) return;
    size_t at = size_t(it - files_.begin());
    files_.erase(it);
    if (current_ == f) current_ = files_.empty() ? nullptr : files_[std::min(at, files_.size() - 1)].get();
}

bool Studio::show_file(const fs::path& path, int line) {
    OpenFile* f = find(path);
    if (!f) {
        std::string error;
        OpenFile& fresh = add_file(path, "");
        if (!load(fresh, &error)) {
            forget(&fresh);
            say(error, true);
            return false;
        }
        f = &fresh;
        mark_errors();
    }
    current_ = to_front_ = f;
    tab_ = Tab::Code;
    if (line > 0) {
        f->editor.SetCursor(TextEditor::DocPos(size_t(line - 1), 0));
        f->editor.SetFocus();
    }
    return true;
}

bool Studio::open_path(const fs::path& path, std::string* error) {
    Project p;
    if (!Project::open(path, p, error)) return false;
    // What to show first: the file with main, else the first one.
    fs::path first = !p.sources.empty() ? p.sources.front() : p.headers.front();
    for (const auto& s : p.sources)
        if (s.stem() == "main" || (p.sources.size() > 1 && s.stem() == p.folder.filename())) first = s;
    Document probe;
    probe.path = first;
    std::string text;
    if (!probe.load(text, error)) return false;

    while (!files_.empty()) forget(files_.back().get());
    one_main(p, first);
    if (p.path() != project_.path()) {   // what the last program was given is not for this one
        given_[project_.folder] = {input_, arguments_};
        auto it = given_.find(p.folder);
        input_ = it == given_.end() ? "" : it->second.first;
        arguments_ = it == given_.end() ? "" : it->second.second;
    }
    shown_.clear();
    compile_failed_ = false;
    project_ = std::move(p);
    root_ = root_for(project_.folder);
    listed_.clear();
    reveal(project_.folder);
    times_ = project_.times();
    show_file(first);
    remember();
    size_t n = project_.sources.size();
    say(!project_.single.empty() && project_.others ? "Run (" + key(Action::Run) + ") compiles " + project_.single.filename().string() + " alone: each file here is a program."
        : n > 1 ? "Run (" + key(Action::Run) + ") compiles the " + std::to_string(n) + " .cpp files of this folder together, and opens the Map."
                : "Press Run (" + key(Action::Run) + ") to record this program and open it on the Map.", false, [this] { run(); });
    return true;
}

// A folder for the explorer, whatever it holds; or one file.
bool Studio::open_root(const fs::path& path, std::string* error) {
    std::error_code ec;
    fs::path folder = fs::absolute(path, ec).lexically_normal();
    if (!folder.has_filename()) folder = folder.parent_path();
    const fs::path before = std::exchange(root_, fs::path());
    if (fs::is_directory(folder, ec) && folder.parent_path() != options_.folder) root_ = folder;
    if (open_path(path, error)) return true;
    root_ = before;
    if (!fs::is_directory(folder, ec)) return false;
    error->clear();
    while (!files_.empty()) forget(files_.back().get());
    shown_.clear();
    compile_failed_ = false;
    project_ = {};
    project_.folder = root_ = folder;
    times_.clear();
    listed_.clear();
    tab_ = Tab::Code;
    remember();
    say("Choose a file on the left, or add one with + File.");
    return true;
}

void Studio::open_example(const Example& e, const std::string& as) {
    fs::path folder = fs::path(options_.folder) / (as.empty() ? e.folder : as);
    std::error_code ec;
    given_[project_.folder] = {input_, arguments_};
    if (fs::exists(folder, ec)) {   // your version of it, from last time
        std::string error;
        if (!open_path(folder, &error)) {
            say(error, true);
            return;
        }
        input_ = e.input;
        arguments_.clear();
        say("Your saved copy of this example. Press Run (" + key(Action::Run) + "). Then: " + std::string(e.where) + ".", false, [this] { run(); });
        return;
    }
    while (!files_.empty()) forget(files_.back().get());
    input_ = e.input;
    arguments_.clear();
    shown_.clear();
    compile_failed_ = false;
    project_ = Project{};
    project_.folder = folder;
    root_ = root_for(folder);
    listed_.clear();
    reveal(folder);
    times_.clear();
    for (const auto& f : e.files) add_file(folder / f.name, f.text);
    current_ = to_front_ = files_.front().get();
    tab_ = Tab::Code;
    say("Press Run (" + key(Action::Run) + ") to record this program. Then: " + std::string(e.where) + ".", false, [this] { run(); });
}

void Studio::new_program(const std::string& name) {
    while (!files_.empty()) forget(files_.back().get());
    given_[project_.folder] = {input_, arguments_};
    project_ = Project{};
    project_.folder = fs::path(options_.folder) / name;
    root_ = root_for(project_.folder);
    listed_.clear();
    reveal(project_.folder);
    input_.clear();
    arguments_.clear();
    shown_.clear();
    compile_failed_ = false;
    times_.clear();
    OpenFile& f = add_file(project_.folder / "main.cpp", kEmptyProgram);
    f.editor.SetCursor(TextEditor::DocPos(3, 4));
    f.editor.SetFocus();
    to_front_ = &f;
    tab_ = Tab::Code;
    say("A new program. It is saved in " + project_.folder.string() + " when you run it.");
}

std::vector<Studio::OpenFile*> Studio::unsaved() {
    std::vector<OpenFile*> out;
    for (auto& f : files_)
        if (f->dirty()) out.push_back(f.get());
    return out;
}

bool Studio::save(OpenFile& f, bool overwrite) {
    switch (f.doc.save(f.editor.GetText(), overwrite)) {
    case Document::Saved::Yes: return true;
    case Document::Saved::Conflict:
        conflict_ = &f;
        open_conflict_ = true;
        return false;
    case Document::Saved::Failed: break;
    }
    say("Cannot save " + f.doc.path.string() + ". Is its folder still there, and yours to write in?", true);
    return false;
}

bool Studio::save_all() {
    for (auto& f : files_)
        if (!save(*f)) return false;
    project_.rescan();
    times_ = project_.times();
    return true;
}

// Other programs may change, add or remove files: show what is there, except over changes made
// here (saving then asks).
void Studio::check_disk(bool now) {
    if (!now && ImGui::GetTime() < next_disk_check_) return;
    next_disk_check_ = ImGui::GetTime() + 1;
    project_.rescan();
    times_ = project_.times();
    listed_.clear();
    for (auto& f : files_) {
        if (!f->doc.on_disk() || !f->doc.changed_on_disk() || f->dirty()) continue;
        std::string error;
        if (load(*f, &error)) say(f->name() + " changed on disk: loaded again.");
    }
}

// The text of a file of the program: as edited, or as on disk. "" if it cannot be read.
std::string Studio::text_of(const fs::path& path) {
    if (OpenFile* f = find(path)) return f->editor.GetText();
    Document d;
    d.path = path;
    std::string text, error;
    return d.load(text, &error) ? text : "";
}

void Studio::go_to(const Message& m) {
    if (!m.file.empty() && show_file(m.file, m.at.line) && m.at.column > 0)
        current_->editor.SetCursor(TextEditor::DocPos(size_t(m.at.line - 1), size_t(m.at.column - 1)));
}

// Puts the compiler's messages on their lines. They are numbered as in the list.
void Studio::mark_errors() {
    for (auto& f : files_) {
        f->marks.clear();
        for (size_t i = 0; i < shown_.size(); ++i) {
            const Message& m = shown_[i];
            if (m.at.line <= 0 || f->doc.path != m.file || size_t(m.at.line) > f->editor.GetLineCount()) continue;
            f->marks.push_back({size_t(m.at.line - 1), f->editor.GetLineText(size_t(m.at.line - 1)), i, m.d.severity == Diagnostic::Severity::Error, m.d.semicolon, m.at.column});
        }
        f->advice.clear();
        for (size_t i = 0; i < findings_.size(); ++i) {
            const Finding& a = findings_[i];
            if (f->doc.path.string() != a.file || a.line <= 0 || size_t(a.line) > f->editor.GetLineCount()) continue;
            f->advice.push_back({size_t(a.line - 1), f->editor.GetLineText(size_t(a.line - 1)), i, a.judgement == Judgement::Avoidable, false, 0});
        }
        f->seen = "\1";   // whatever it holds, look at it again
        place_marks(*f);
    }
}

void Studio::place_marks(OpenFile& f) {
    std::string text = f.editor.GetText();
    if (text == f.seen) return;
    f.seen = std::move(text);
    f.functions = f.cpp ? find_functions(f.seen) : std::vector<SourceFunction>{};
    f.changed_at = ImGui::GetTime();
    f.underlined = false;
    f.editor.ClearMarkers();
    const size_t lines = f.editor.GetLineCount();
    auto follow_line = [&](OpenFile::Mark& mark) {
        // Lines added or removed above move it: it stays with the nearest line that reads the same.
        for (size_t away = 0; away < lines; ++away) {
            if (mark.line + away < lines && f.editor.GetLineText(mark.line + away) == mark.text) { mark.line += away; break; }
            if (away <= mark.line && mark.line - away < lines && f.editor.GetLineText(mark.line - away) == mark.text) { mark.line -= away; break; }
        }
    };
    for (auto& mark : f.advice) follow_line(mark);
    for (auto& mark : f.marks) {
        follow_line(mark);
        if (mark.line >= lines || mark.message >= shown_.size()) continue;
        const Diagnostic& d = shown_[mark.message].d;
        const ImU32 tint = mark.error ? faded(kError, 0.16f) : faded(kAccent, the_theme.light ? 0.25f : 0.1f);
        const std::string tip = (d.hint.empty() ? "" : d.hint + "\n") + "The compiler says: " + d.message;
        f.editor.AddMarker(mark.line, 0, tint, tip, tip);
    }
}

// Beside the line numbers: the number of a message, or the mark of a function.
void Studio::gutter(OpenFile& f, TextEditor::Decorator& d) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float side = std::min(d.height, d.width) - 2, x = p.x + (d.width - side) / 2, y = p.y + (d.height - side) / 2;
    const OpenFile::Mark* mark = nullptr;
    for (const auto& m : f.marks)
        if (m.line == d.line && (!mark || m.message < mark->message)) mark = &m;
    if (mark) {
        number_box(dl, ImVec2(x, y), side, std::to_string(mark->message + 1), mark->error ? kError : kAccentInk, kBg, d.glyphSize.y * 0.85f);
        return;
    }
    for (const auto& m : f.advice) {
        if (m.line != d.line || m.message >= findings_.size()) continue;
        ImGui::PushID(int(d.line));
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        const bool clicked = ImGui::InvisibleButton("advice", ImVec2(d.width, d.height));
        ImGui::PopItemFlag();
        ImGui::PopID();
        if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetItemTooltip("%s", findings_[m.message].headline.c_str());
        helper_mark(dl, ImVec2(x, y), side, m.error, d.glyphSize.y * 0.85f);
        if (clicked) show_finding(m.message);
        return;
    }
    for (const auto& fn : f.functions) {
        if (size_t(fn.line) != d.line + 1) continue;
        ImGui::PushID(int(d.line));
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        const bool clicked = ImGui::InvisibleButton("fn", ImVec2(d.width, d.height));
        ImGui::PopItemFlag();
        ImGui::PopID();
        const bool hot = ImGui::IsItemHovered();
        if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetItemTooltip("Follow %s on the map, or measure how it grows", fn.name.c_str());
        const ImVec2 c(p.x + d.width / 2, p.y + d.height / 2);
        const float r = side * 0.3f;
        if (hot) dl->AddRectFilled(ImVec2(c.x - r - 3, c.y - r - 3), ImVec2(c.x + r + 3, c.y + r + 3), kRaisedHi);
        dl->AddRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), kAccentInk, 0, 2.0f);
        dl->AddRectFilled(ImVec2(c.x - 1.5f, c.y - 1.5f), ImVec2(c.x + 1.5f, c.y + 1.5f), kAccentInk);
        if (clicked) {
            menu_file_ = &f;
            menu_function_ = fn;
            menu_at_ = ImVec2(p.x + d.width, p.y + d.height + 2);
            open_menu_ = true;
        }
        return;
    }
}

std::string Studio::name_at_cursor() {
    if (!current_) return "";
    TextEditor::DocPos pos = current_->editor.GetMainCursorPosition();
    std::string name = current_->editor.GetIdentifier(pos);
    if (name.empty() && pos.index > 0) --pos.index, name = current_->editor.GetIdentifier(pos);
    return language_word(name) ? "" : name;
}

void Studio::measure_at_cursor() {
    if (!current_) return;
    const std::string name = name_at_cursor();
    const int line = int(current_->editor.GetMainCursorPosition().line) + 1;
    const SourceFunction* in = nullptr;   // the one named there, else the one the cursor is in
    for (const auto& fn : current_->functions)
        if (fn.line <= line) in = &fn;
    for (const auto& fn : current_->functions)
        if (fn.name == name) in = &fn;
    if (in) measure_function(in->name, current_->doc.path.string(), in->line);
    else say("Put the cursor in a function, then " + key(Action::Measure) + " measures how its work grows.");
}

// ---- the tabs ---------------------------------------------------------------------

void Studio::draw_editors(float height) {
    ImGui::BeginChild("editors", ImVec2(0, height));
    OpenFile* close = nullptr;
    if (files_.empty()) caption("No file is open. Choose one on the left, or add one with + File.");
    // Two main.cpp, from two folders: say which.
    auto tab_name = [&](const OpenFile& f) {
        const bool twice = std::count_if(files_.begin(), files_.end(), [&](const auto& o) { return o->name() == f.name(); }) > 1;
        return f.name() + (twice ? " · " + f.doc.path.parent_path().filename().string() : "");
    };
    if (!files_.empty() && ImGui::BeginTabBar("files", ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_FittingPolicyScroll)) {
        OpenFile* bring = to_front_;
        for (auto& f : files_) {
            bool open = true;
            ImGuiTabItemFlags flags = (f->dirty() ? ImGuiTabItemFlags_UnsavedDocument : 0) | (f.get() == bring ? ImGuiTabItemFlags_SetSelected : 0);
            if (ImGui::BeginTabItem((tab_name(*f) + "###" + f->doc.path.string()).c_str(), files_.size() > 1 ? &open : nullptr, flags)) {
                // A tab asked for is in front one frame later: until then this is not a choice.
                if (!bring) current_ = f.get();
                place_marks(*f);
                if (f->cpp) underline(*f), mark_std_names(*f);
                f->editor.Render("text", ImVec2(0, 0), ImGuiChildFlags_Borders);
                // The missing ; itself, where it belongs, until the line is edited.
                const ImVec2 a = ImGui::GetItemRectMin(), z = ImGui::GetItemRectMax();
                ImDrawList* dl = ImGui::GetForegroundDrawList();
                const bool covered = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
                if (f->cpp) draw_assist(*f, a, z);
                for (const auto& m : f->marks) {
                    if (covered || !m.semicolon || m.column <= 0 || f->editor.GetLineText(m.line) != m.text || !f->editor.IsDocPosVisible(TextEditor::DocPos(m.line, 0))) continue;
                    const float em = ImGui::GetFontSize();
                    const ImVec2 at = f->editor.DocPos2ScreenPos(TextEditor::DocPos(m.line, size_t(m.column - 1)));
                    dl->PushClipRect(ImVec2(a.x + em * 5, a.y), z, true);
                    dl->AddRectFilled(ImVec2(at.x, at.y + 1), ImVec2(at.x + 2, at.y + em * 1.2f), kErrorText);
                    dl->AddText(fonts().bold, em, ImVec2(at.x + 3, at.y), kErrorText, ";");
                    dl->AddText(fonts().ui, em * kSmall / kBody, ImVec2(at.x + em * 2, at.y + em * 0.1f), kErrorText, "← missing here");
                    dl->PopClipRect();
                }
                ImGui::EndTabItem();
            }
            if (!open) close = f.get();
        }
        if (bring) {
            current_ = bring;
            to_front_ = nullptr;
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
    mark("editor");
    if (std::exchange(open_menu_, false)) ImGui::OpenPopup("function");
    ImGui::SetNextWindowPos(menu_at_);   // below the line: the code it is about stays in view
    if (ImGui::BeginPopup("function")) {
        if (ImGui::MenuItem(("Follow " + menu_function_.name + " on the map").c_str(), key_text(Action::Follow), false, view_ != nullptr)) follow_function(menu_function_.name);
        if (!view_) ImGui::TextDisabled("(run the program first: %s)", key_text(Action::Run));
        if (ImGui::MenuItem(("Measure how " + menu_function_.name + " grows").c_str(), key_text(Action::Measure)) && menu_file_) measure_function(menu_function_.name, menu_file_->doc.path.string(), menu_function_.line);
        ImGui::EndPopup();
    }
    if (close) unless_unsaved(close->dirty() ? std::vector{close} : std::vector<OpenFile*>{}, [this, close] { forget(close); });
}

// ---- dialogs ---------------------------------------------------------------------------------

void Studio::unless_unsaved(std::vector<OpenFile*> about, std::function<void()> then) {
    if (about.empty()) { then(); return; }
    asked_ = std::move(about);
    then_ = std::move(then);
    open_unsaved_ = true;
}

bool Studio::may_close() {
    if (close_ || unsaved().empty()) return true;
    unless_unsaved(unsaved(), [this] { close_ = true; });
    return false;
}

void Studio::ask_name(Naming what, const std::string& suggestion, fs::path subject) {
    naming_ = what;
    field_ = suggestion;
    subject_ = std::move(subject);
    dialog_error_.clear();
    open_naming_ = true;
}

// The name was given: do it. False, with a message, if it cannot be.
bool Studio::named(std::string* error) {
    *error = check_name(field_);
    if (!error->empty()) return false;
    std::error_code ec;
    if (naming_ == Naming::Program) {
        if (fs::exists(fs::path(options_.folder) / field_, ec)) {
            *error = "There is already a program with this name.";
            return false;
        }
        new_program(field_);
        return true;
    }
    const bool rename = naming_ == Naming::Rename;
    const fs::path to = rename ? subject_.parent_path() : subject_;
    if (!inside(to, root_)) {
        *error = "It is not in the folder shown.";
        return false;
    }
    fs::path path = to / field_;
    if (naming_ == Naming::Folder || (rename && subject_folder_)) {
        if (path == subject_) return true;
        if (fs::exists(path, ec)) {
            *error = "There is already a " + field_ + ".";
            return false;
        }
        return rename ? rename_folder(path, error) : create_folder(path, error);
    }
    if (!path.has_extension()) path += rename ? subject_.extension() : fs::path(".cpp");
    const bool text_file = path.extension() == ".txt" || path.extension() == ".md" || path.extension() == ".csv" || (rename && path.extension() == subject_.extension());
    if (!is_source_file(path) && !is_header_file(path) && !text_file) {
        *error = "A C++ file ends in .cpp or .h, and a file of data in .txt.";
        return false;
    }
    if (path == subject_) return true;
    if (fs::exists(path, ec) || find(path)) {
        *error = "There is already a " + path.filename().string() + ".";
        return false;
    }
    if (naming_ == Naming::File) {
        std::string text;
        fs::path header = path;
        header.replace_extension(".h");
        const auto others = children(to);
        const bool first = std::none_of(others.begin(), others.end(), [](const FolderEntry& e) { return !e.folder && is_source_file(e.path); });
        if (is_header_file(path)) text = "#pragma once\n\n";
        else if (is_source_file(path) && (fs::exists(header, ec) || find(header))) text = "#include \"" + header.filename().string() + "\"\n\n";
        else if (is_source_file(path) && first) text = kEmptyProgram;
        OpenFile& f = add_file(path, text);
        f.editor.SetCursor(text == kEmptyProgram ? TextEditor::DocPos(3, 4) : TextEditor::DocPos(f.editor.GetLineCount(), 0));
        f.editor.SetFocus();
        current_ = to_front_ = &f;
        reveal(to);
        say(path.filename().string() + " is saved when you run the program, or with " + key(Action::Save) + ".");
        return true;
    }
    OpenFile* f = find(subject_);
    Document closed;
    closed.path = subject_;
    std::string text;
    if (!f && !closed.load(text, error)) return false;
    if (!(f ? f->doc : closed).rename(path, error)) return false;
    if (project_.single == subject_) project_.single = path;
    language_.close(subject_);
    if (f) to_front_ = f, f->told = false;
    check_disk(true);
    remember();
    say("Renamed. If other files include it, change their #include too.");
    return true;
}

void Studio::browse(const fs::path& folder) {
    browse_ = folder;
    entries_.clear();
    chosen_.clear();
    auto look = [](const fs::path& at, auto&& each) {
        std::error_code ec;
        size_t seen = 0;
        for (fs::directory_iterator it(at, ec), end; !ec && it != end && ++seen < 5000; it.increment(ec))
            if (it->path().filename().string()[0] != '.') each(it->path());
    };
    auto count = [](Entry& e, const fs::path& p) { e.sources += is_source_file(p), e.headers += is_header_file(p); };
    here_ = {folder, 0, 0, true};
    look(folder, [&](const fs::path& p) {
        std::error_code ec;
        Entry e{p, 0, 0, fs::is_directory(p, ec)};
        if (e.folder) look(p, [&](const fs::path& in) { count(e, in); });
        else if (!is_source_file(p) && !is_header_file(p)) return;
        else count(here_, p);
        entries_.push_back(std::move(e));
    });
    std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.folder != b.folder ? a.folder : a.path < b.path; });
    field_ = folder.string();
}

// The name of a new program: one that is free.
void Studio::ask_program() {
    std::error_code ec;
    std::string name = "program";
    for (int i = 2; fs::exists(fs::path(options_.folder) / name, ec); ++i) name = "program" + std::to_string(i);
    ask_name(Naming::Program, name);
}

void Studio::ask_open() {
    std::error_code ec;
    fs::path at = root_.parent_path();
    while (!fs::is_directory(at, ec) && at.has_relative_path()) at = at.parent_path();
    browse(at);
    dialog_error_.clear();
    open_browse_ = true;
}

void Studio::draw_dialogs() {
    const ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar;
    const float em = ImGui::GetFontSize();
    bool appearing = false;
    auto begin = [&](const char* title, bool& open) {
        appearing = std::exchange(open, false);
        if (appearing) ImGui::OpenPopup(title);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        return ImGui::BeginPopupModal(title, nullptr, flags);
    };
    auto cancel = [](const char* label = "Cancel") { return button(label, {.key = "Esc"}) || ImGui::IsKeyPressed(ImGuiKey_Escape, false); };
    auto enter_key = [&] { return !appearing && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)); };
    const ButtonStyle yes{.look = Look::Primary, .key = "Enter"};
    // Puts what follows at the right end of a dialog `w` wide.
    auto to_right = [](float w, float needed) { ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetStyle().WindowPadding.x + w - needed)); };
    const float gap = ImGui::GetStyle().ItemSpacing.x, cancel_w = button_width("Cancel", {.key = "Esc"});

    if (begin("###unsaved", open_unsaved_)) {
        const float w = em * 34;
        title(asked_.size() == 1 ? "Save " + asked_.front()->name() + " before closing?" : "Save " + std::to_string(asked_.size()) + " files before closing?", 19);
        if (asked_.size() > 1)
            for (const auto* f : asked_) ImGui::BulletText("%s", f->name().c_str());
        flow({{"Your changes since the last save will be lost otherwise.", kSilver}}, kBody, w);
        bool go = false;
        if (button("Don't save", {.look = Look::Danger})) {
            go = true;
            ImGui::CloseCurrentPopup();
        }
        to_right(w, cancel_w + gap + button_width("Save", yes));
        if (cancel()) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (button("Save", yes) || enter_key()) {
            go = true;
            for (auto* f : asked_) go = go && save(*f);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
        if (go && then_) std::exchange(then_, nullptr)();
    }

    if (begin("###conflict", open_conflict_)) {
        if (!conflict_) ImGui::CloseCurrentPopup();
        else {
            const float w = em * 38;
            title("Another program changed " + conflict_->name(), 19);
            flow({{"Keep what is here, or what that program wrote? The other one is lost.", kSilver}}, kBody, w);
            if (button("Keep mine: overwrite it", {.look = Look::Danger})) {
                if (save(*conflict_, true)) say("Saved. Run it (" + key(Action::Run) + ") to see it on the Map.", false, [this] { run(); });
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (button("Load the other one")) {
                std::string error;
                if (!load(*conflict_, &error)) say(error, true);
                ImGui::CloseCurrentPopup();
            }
            to_right(w, cancel_w);
            if (cancel()) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (begin("###delete", open_delete_)) {
        const float w = em * 32;
        title("Delete " + subject_.filename().string() + (subject_folder_ ? "/?" : "?"), 19);
        const std::string holds = subject_folder_ ? subject_holds_ ? "With the " + (subject_holds_ == 1 ? "file" : std::to_string(subject_holds_) + " files") + " in it. " : "It is empty. " : "";
        flow({{holds + (for_good_ ? "This cannot be undone." : "It goes to the trash, from where you can take it back."), kSilver}}, kBody, w);
        if (!dialog_error_.empty()) flow({{dialog_error_, kErrorText}}, kBody, w);
        if (button(for_good_ ? "Delete it for good" : "Move to the trash", {.look = Look::Danger})) {
            dialog_error_.clear();
            if (remove_subject(for_good_)) ImGui::CloseCurrentPopup();
        }
        to_right(w, cancel_w);
        if (cancel()) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (begin("###name", open_naming_)) {
        const float w = em * 30;
        const char* what = naming_ == Naming::Program ? "Create" : naming_ == Naming::Rename ? "Rename" : "Add";
        const std::string in = naming_ == Naming::File || naming_ == Naming::Folder ? " in " + subject_.filename().string() + "/" : "";
        title(naming_ == Naming::Program ? "A new program" : naming_ == Naming::File ? "A new file" + in : naming_ == Naming::Folder ? "A new folder" + in : "Rename " + subject_.filename().string(), 19);
        flow({{naming_ == Naming::Program ? "It gets its own folder. Its name:" : naming_ == Naming::Folder ? "A folder with its own main is a program of its own. Its name:" : naming_ == Naming::File ? "Such as stack.cpp, compiled with the others of its folder, or stack.h, for what they share:" : "Its new name:", kSilver}}, kBody, w);
        if (appearing) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(w);
        bool go = input_text("##name", "name", field_, ImGuiInputTextFlags_EnterReturnsTrue);
        if (!dialog_error_.empty()) flow({{dialog_error_, kErrorText}}, kBody, w);
        ImGui::Dummy(ImVec2(0, 0));
        to_right(w, cancel_w + gap + button_width(what, yes));
        const bool leave = cancel();
        ImGui::SameLine();
        go |= button(what, yes);
        if (leave || (go && named(&dialog_error_))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (begin("###open", open_browse_)) {
        const float w = em * 46, side = em * 12;
        title("Open a folder", 19);
        flow({{"It is shown on the left, with its files and folders. Each folder with .cpp files is a program; one file alone can be one too.", kSilver}}, kSmall, w);
        fs::path open, enter;
        ImGui::BeginChild("recent", ImVec2(side, em * 20));
        caption("RECENT");
        for (size_t at = 0; at < remembered_.recent.size();) {
            size_t end = std::min(remembered_.recent.find('\n', at), remembered_.recent.size());
            const fs::path p = remembered_.recent.substr(at, end - at);
            at = end + 1;
            std::error_code ec;
            if (p.empty() || !fs::exists(p, ec)) continue;
            if (row((p.filename().string() + "##" + p.string()).c_str(), chosen_ == p)) chosen_ = p;
            ImGui::SetItemTooltip("%s", p.c_str());
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) open = p;
        }
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::SetNextItemWidth(w - side - gap);
        if (input_text("##path", "a path, then Enter", field_, ImGuiInputTextFlags_EnterReturnsTrue)) {
            std::error_code ec;
            if (fs::path typed = field_; fs::is_directory(typed, ec) && typed != browse_) enter = typed;
            else open = field_;
        }
        ImGui::BeginChild("browse", ImVec2(w - side - gap, em * 20 - ImGui::GetFrameHeightWithSpacing()), ImGuiChildFlags_Borders);
        if (browse_.has_relative_path() && row("..", false, "up")) enter = browse_.parent_path();
        for (const auto& e : entries_) {
            const std::string name = e.path.filename().string() + (e.folder ? "/" : ""), holds = e.folder ? counted(e.sources, e.headers) : "";
            const bool empty = e.folder && holds.empty();
            if (empty) ImGui::PushStyleColor(ImGuiCol_Text, v4(kDim));
            if (row(name.c_str(), chosen_ == e.path, empty ? "no C++ files" : holds)) chosen_ = e.path;
            if (empty) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) (empty ? enter : open) = e.path;
        }
        ImGui::EndChild();
        ImGui::EndGroup();
        if (!dialog_error_.empty()) flow({{dialog_error_, kErrorText}}, kBody, w);

        // What the buttons are about: the selection; without one, the folder shown.
        const auto chosen = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) { return e.path == chosen_; });
        const bool nothing = chosen_.empty();
        ImGui::Dummy(ImVec2(0, 0));
        const std::string this_one = "Open " + (here_.path.filename().empty() ? std::string("this folder") : here_.path.filename().string()) + " itself";
        if (chosen_.empty() && button((this_one + "##here").c_str(), {.bold = false})) open = browse_;
        if (chosen != entries_.end() && chosen->folder && button("Look inside", {.bold = false})) enter = chosen_;
        const std::string label = "Open " + (chosen_.empty() ? std::string("...") : chosen_.filename().string()) + "##open";
        ButtonStyle main = yes;
        main.key = nullptr;
        to_right(w, cancel_w + gap + button_width(label.c_str(), main));
        const bool leave = cancel();
        ImGui::SameLine();
        ImGui::BeginDisabled(nothing);
        if (button(label.c_str(), main) || (!nothing && !ImGui::GetIO().WantTextInput && enter_key())) open = chosen_;
        ImGui::EndDisabled();
        if (!enter.empty()) {
            dialog_error_.clear();
            browse(enter);
        }
        if (leave || (!open.empty() && open_root(open, &dialog_error_))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

}  // namespace studio
