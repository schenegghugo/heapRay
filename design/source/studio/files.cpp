// heapray-studio: the program's files: opening, saving, the list, the tabs, the dialogs.
#include <algorithm>
#include <system_error>
#include <utility>

#include "imgui.h"
#include "studio.hpp"

namespace studio {

using namespace heapray;
namespace fs = std::filesystem;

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
    f.editor.SetLanguage(TextEditor::LookupLanguage("C++"));
    f.editor.SetTabSize(4);
    f.editor.SetInsertSpacesOnTabs(true);
    f.editor.SetShowWhitespacesEnabled(false);
    f.editor.SetText(text);
    f.doc.saved_text = f.editor.GetText();
    f.editor.SetTextContextMenuCallback([this, &f](const TextEditor::PopupData& data) {
        std::string name = f.editor.GetIdentifier(data.pos);
        std::string label = name.empty() ? "Follow a variable on the map" : "Follow '" + name + "' on the map";
        if (ImGui::MenuItem(label.c_str(), "F8", false, !name.empty() && view_)) follow_at(f, data.pos);
        if (!view_) ImGui::TextDisabled("(run the program first)");
        if (const auto* fn = function_named(name, f.doc.path.string(), int(data.pos.line) + 1)) {
            if (ImGui::MenuItem(("Measure how " + fn->name + " grows").c_str())) {
                function_ = fn->symbol;
                select_growth_ = true;
            }
        }
    });
    if (!current_) current_ = &f;
    return f;
}

bool Studio::load(OpenFile& f, std::string* error) {
    std::string text;
    if (!f.doc.load(text, error)) return false;
    f.editor.SetText(text);
    f.doc.saved_text = f.editor.GetText();   // as the editor gives it: line ends may differ
    return true;
}

void Studio::forget(OpenFile* f) {
    if (conflict_ == f) conflict_ = nullptr;
    if (to_front_ == f) to_front_ = nullptr;
    std::erase(asked_, f);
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
    select_code_ = true;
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
    project_ = std::move(p);
    times_ = project_.times();
    show_file(first);
    remember();
    size_t n = project_.sources.size();
    say(n > 1 ? "Run (F5) compiles the " + std::to_string(n) + " .cpp files of this folder together."
              : "Press Run (F5) to compile it, run it and see it on the map.");
    return true;
}

void Studio::open_example(const Example& e) {
    input_ = e.input;
    arguments_.clear();
    fs::path folder = fs::path(options_.folder) / e.folder;
    std::error_code ec;
    if (fs::exists(folder, ec)) {   // your version of it, from last time
        std::string error;
        if (open_path(folder, &error)) say(std::string(e.about) + " (Your saved copy.)");
        else say(error, true);
        return;
    }
    while (!files_.empty()) forget(files_.back().get());
    project_ = Project{};
    project_.folder = folder;
    times_.clear();
    for (const auto& f : e.files) add_file(folder / f.name, f.text);
    current_ = to_front_ = files_.front().get();
    select_code_ = true;
    say(std::string(e.about) + " Press Run (F5).");
}

void Studio::new_program(const std::string& name) {
    while (!files_.empty()) forget(files_.back().get());
    project_ = Project{};
    project_.folder = fs::path(options_.folder) / name;
    times_.clear();
    OpenFile& f = add_file(project_.folder / "main.cpp", "#include <iostream>\n\nint main() {\n    \n    return 0;\n}\n");
    f.editor.SetCursor(TextEditor::DocPos(3, 4));
    f.editor.SetFocus();
    to_front_ = &f;
    select_code_ = true;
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
    say("Cannot save " + f.doc.path.string() + ".", true);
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
    for (auto& f : files_) {
        if (!f->doc.on_disk() || !f->doc.changed_on_disk() || f->dirty()) continue;
        std::string error;
        if (load(*f, &error)) say(f->name() + " changed on disk: loaded again.");
    }
}

void Studio::mark_errors() {
    for (auto& f : files_) {
        f->editor.ClearMarkers();
        for (const auto& d : shown_) {
            if (d.line <= 0 || f->doc.path != fs::path(d.file).lexically_normal() || size_t(d.line) > f->editor.GetLineCount()) continue;
            ImU32 color = d.severity == Diagnostic::Severity::Error ? IM_COL32(190, 50, 50, 90) : IM_COL32(190, 150, 40, 70);
            std::string tip = d.message + (d.hint.empty() ? "" : "\n" + d.hint);
            f->editor.AddMarker(size_t(d.line - 1), color, color, tip, tip);
        }
    }
}

// ---- the list and the tabs ---------------------------------------------------------------------

void Studio::draw_file_list() {
    ImGui::TextUnformatted(project_.name().c_str());
    ImGui::SetItemTooltip("%s", project_.path().string().c_str());
    ImGui::Separator();

    std::vector<fs::path> sources = project_.sources, headers = project_.headers;
    for (const auto& f : files_) {   // not saved yet, or (a system header) from elsewhere
        if (f->doc.path.parent_path() != project_.folder) continue;
        auto& list = is_header_file(f->doc.path) ? headers : sources;
        if (std::find(list.begin(), list.end(), f->doc.path) == list.end()) list.push_back(f->doc.path);
    }
    std::sort(sources.begin(), sources.end());
    std::sort(headers.begin(), headers.end());

    fs::path clicked;
    auto group = [&](const char* title, const std::vector<fs::path>& list) {
        if (list.empty()) return;
        ImGui::TextDisabled("%s", title);
        for (const auto& path : list) {
            OpenFile* f = find(path);
            bool error = std::any_of(shown_.begin(), shown_.end(), [&](const Diagnostic& d) {
                return d.severity == Diagnostic::Severity::Error && fs::path(d.file).lexically_normal() == path;
            });
            std::string label = path.filename().string() + (f && (f->dirty() || !f->doc.on_disk()) ? " *" : "");
            if (error) ImGui::PushStyleColor(ImGuiCol_Text, kRed);
            if (ImGui::Selectable((label + "##" + path.string()).c_str(), f && f == current_)) clicked = path;
            if (error) ImGui::PopStyleColor();
            if (ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem("Rename...")) ask_name(Naming::Rename, path.filename(), path);
                if (ImGui::MenuItem("Delete...")) {
                    subject_ = path;
                    open_delete_ = true;
                }
                ImGui::EndPopup();
            }
        }
    };
    group("compiled together", sources);
    group("headers", headers);
    if (!clicked.empty()) show_file(clicked);

    ImGui::Spacing();
    if (project_.single.empty()) {
        if (ImGui::SmallButton("New file...")) ask_name(Naming::File, "");
        ImGui::SetItemTooltip("A .cpp file is compiled with the others; a .h file is for what they share.\n"
                              "Files in folders inside this one are not compiled.");
    } else if (project_.others) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%zu other C++ file%s in its folder, not used.", project_.others, project_.others == 1 ? "" : "s");
        ImGui::PopTextWrapPos();
        if (ImGui::SmallButton("Open the whole folder")) {
            fs::path folder = project_.folder;
            unless_unsaved(unsaved(), [this, folder] {
                std::string error;
                if (!open_path(folder, &error)) say(error, true);
            });
        }
    } else if (ImGui::SmallButton("New file...")) {   // alone in its folder: the folder is the program
        project_.single.clear();
        project_.rescan();
        remember();
        ask_name(Naming::File, "");
    }
}

void Studio::draw_editors(float height) {
    ImGui::BeginChild("editors", ImVec2(0, height));
    OpenFile* close = nullptr;
    if (ImGui::BeginTabBar("files", ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_FittingPolicyScroll)) {
        OpenFile* bring = to_front_;
        for (auto& f : files_) {
            bool open = true;
            ImGuiTabItemFlags flags = (f->dirty() ? ImGuiTabItemFlags_UnsavedDocument : 0) | (f.get() == bring ? ImGuiTabItemFlags_SetSelected : 0);
            if (ImGui::BeginTabItem((f->name() + "###" + f->doc.path.string()).c_str(), files_.size() > 1 ? &open : nullptr, flags)) {
                // A tab asked for is in front one frame later: until then this is not a choice.
                if (!bring) current_ = f.get();
                ImGui::PushFont(fonts_.mono, 0);
                f->editor.Render("text", ImVec2(0, 0), ImGuiChildFlags_Borders);
                ImGui::PopFont();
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
    fs::path path = project_.folder / field_;
    if (!path.has_extension()) path += naming_ == Naming::Rename ? subject_.extension() : fs::path(".cpp");
    if (!is_source_file(path) && !is_header_file(path)) {
        *error = "A C++ file ends in .cpp or .h.";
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
        if (is_header_file(path)) text = "#pragma once\n\n";
        else if (fs::exists(header, ec) || find(header)) text = "#include \"" + header.filename().string() + "\"\n\n";
        OpenFile& f = add_file(path, text);
        f.editor.SetCursor(TextEditor::DocPos(f.editor.GetLineCount(), 0));
        f.editor.SetFocus();
        current_ = to_front_ = &f;
        say(path.filename().string() + " is saved when you run the program.");
        return true;
    }
    OpenFile* f = find(subject_);
    Document closed;
    closed.path = subject_;
    std::string text;
    if (!f && !closed.load(text, error)) return false;
    if (!(f ? f->doc : closed).rename(path, error)) return false;
    if (project_.single == subject_) project_.single = path;
    if (f) to_front_ = f;
    check_disk(true);
    remember();
    say("Renamed. If other files include it, change their #include too.");
    return true;
}

void Studio::browse(const fs::path& folder) {
    browse_ = folder;
    browse_folders_.clear();
    browse_files_.clear();
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        if (it->path().filename().string()[0] == '.') continue;
        if (it->is_directory(one)) browse_folders_.push_back(it->path());
        else if (is_source_file(it->path()) || is_header_file(it->path())) browse_files_.push_back(it->path());
    }
    std::sort(browse_folders_.begin(), browse_folders_.end());
    std::sort(browse_files_.begin(), browse_files_.end());
    field_ = folder.string();
}

void Studio::ask_open() {
    std::error_code ec;
    fs::path at = project_.folder.parent_path();
    while (!fs::is_directory(at, ec) && at.has_relative_path()) at = at.parent_path();
    browse(at);
    dialog_error_.clear();
    open_browse_ = true;
}

void Studio::draw_dialogs() {
    const ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
    const float em = ImGui::GetFontSize();
    bool appearing = false;
    auto begin = [&](const char* title, bool& open) {
        appearing = std::exchange(open, false);
        if (appearing) ImGui::OpenPopup(title);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        return ImGui::BeginPopupModal(title, nullptr, flags);
    };
    auto cancel = [] { return ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape); };

    if (begin("Unsaved changes", open_unsaved_)) {
        ImGui::TextUnformatted("These files have changes that are not saved:");
        for (const auto* f : asked_) ImGui::BulletText("%s", f->name().c_str());
        bool go = false;
        if (ImGui::Button("Save")) {
            go = true;
            for (auto* f : asked_) go = go && save(*f);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Don't save")) {
            go = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (cancel()) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        if (go && then_) std::exchange(then_, nullptr)();
    }

    if (begin("Changed elsewhere", open_conflict_)) {
        if (!conflict_) ImGui::CloseCurrentPopup();
        else {
            ImGui::Text("%s was changed by another program.", conflict_->doc.path.string().c_str());
            if (ImGui::Button("Keep mine (overwrite it)")) {
                if (save(*conflict_, true)) say("Saved.");
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Load the other one")) {
                std::string error;
                if (!load(*conflict_, &error)) say(error, true);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (cancel()) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (begin("Delete a file", open_delete_)) {
        ImGui::Text("Delete %s? This cannot be undone.", subject_.string().c_str());
        if (ImGui::Button("Delete")) {
            std::error_code ec;
            OpenFile* f = find(subject_);
            bool there = fs::exists(subject_, ec);
            if (there && !fs::remove(subject_, ec)) say("Cannot delete it: " + ec.message() + ".", true);
            else {
                if (f) forget(f);
                say("Deleted " + subject_.filename().string() + ".");
                check_disk(true);
                // Something to show, if there is something left.
                if (files_.empty() && !project_.sources.empty()) show_file(project_.sources.front());
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (cancel()) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (begin("Name", open_naming_)) {
        ImGui::TextUnformatted(naming_ == Naming::Program ? "A new program, in its own folder. Its name:"
                               : naming_ == Naming::File  ? "A new file of this program, such as stack.h or stack.cpp:"
                                                          : "Its new name:");
        if (appearing) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(em * 24);
        bool go = input_text("##name", "name", field_, ImGuiInputTextFlags_EnterReturnsTrue);
        if (!dialog_error_.empty()) ImGui::TextColored(kRed, "%s", dialog_error_.c_str());
        go |= ImGui::Button("OK");
        ImGui::SameLine();
        if (cancel() || (go && named(&dialog_error_))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (begin("Open a program", open_browse_)) {
        ImGui::TextDisabled("A program is a folder: its .cpp files are compiled together. Or open one file alone.");
        fs::path open, enter;
        ImGui::BeginChild("browse", ImVec2(em * 38, em * 16), ImGuiChildFlags_Borders);
        const ImGuiSelectableFlags stay = ImGuiSelectableFlags_NoAutoClosePopups;
        if (browse_.has_relative_path() && ImGui::Selectable("..", false, stay)) enter = browse_.parent_path();
        for (const auto& d : browse_folders_)
            if (ImGui::Selectable((d.filename().string() + "/").c_str(), false, stay)) enter = d;
        for (const auto& f : browse_files_)
            if (ImGui::Selectable(f.filename().c_str(), false, stay)) open = f;
        ImGui::EndChild();
        ImGui::BeginDisabled(browse_files_.empty());
        std::string label = "Open this folder (" + std::to_string(browse_files_.size()) + " C++ file" + (browse_files_.size() == 1 ? ")" : "s)");
        if (ImGui::Button(label.c_str())) open = browse_;
        ImGui::EndDisabled();
        ImGui::SetNextItemWidth(em * 38);
        if (input_text("##path", "or type a path, then Enter", field_, ImGuiInputTextFlags_EnterReturnsTrue)) open = field_;
        if (!dialog_error_.empty()) ImGui::TextColored(kRed, "%s", dialog_error_.c_str());
        if (!enter.empty()) {
            dialog_error_.clear();
            browse(enter);
        }
        if (cancel() || (!open.empty() && open_path(open, &dialog_error_))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

}  // namespace studio
