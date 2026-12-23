// heapray-studio: the explorer: the folders and files under a root folder. Run compiles the
// folder of the file in front, so the program changes with it.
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

// ---- which program -------------------------------------------------------------------------------

// The folder to show around a program: what is shown now, if it is in there; else your programs
// together, if it is one of them.
fs::path Studio::root_for(const fs::path& folder) const {
    if (inside(folder, root_)) return root_;
    return folder.parent_path() == options_.folder ? fs::path(options_.folder) : folder;
}

void Studio::reveal(const fs::path& path) {
    for (fs::path p = path; inside(p, root_) && p != root_; p = p.parent_path()) unfolded_.insert(p);
}

// A folder of small exercises has a main in each file: each is then a program of its own.
void Studio::one_main(Project& p, const fs::path& front) {
    if (!p.single.empty()) return;
    auto has_main = [&](const fs::path& f) {
        const auto all = find_functions(text_of(f));
        return std::any_of(all.begin(), all.end(), [](const SourceFunction& fn) { return fn.name == "main"; });
    };
    if (std::count_if(p.sources.begin(), p.sources.end(), has_main) < 2 || !is_source_file(front) || !has_main(front)) return;
    p.single = front;
    p.rescan();
}

void Studio::enter_program(Project p) {
    if (p.path() == project_.path()) return;
    given_[project_.folder] = {input_, arguments_};
    if (p.folder != project_.folder) {
        auto it = given_.find(p.folder);
        input_ = it == given_.end() ? "" : it->second.first;
        arguments_ = it == given_.end() ? "" : it->second.second;
        if (it == given_.end())
            for (const auto& e : examples())
                if (fs::path(options_.folder) / e.folder == p.folder) input_ = e.input;
    }
    shown_.clear();
    compile_failed_ = false;
    project_ = std::move(p);
    times_ = project_.times();
    reveal(project_.folder);
    mark_errors();
    remember();
}

void Studio::follow_front() {
    if (!current_ || busy() || !current_->cpp) return;
    const fs::path file = current_->doc.path, folder = file.parent_path();
    if (folder == project_.folder) {
        if (project_.single.empty() || file == project_.single || !is_source_file(file)) return;
        Project p = project_;   // one file at a time: now this one
        p.single = file;
        p.rescan();
        enter_program(std::move(p));
    } else if (inside(file, root_)) {
        Project p;
        std::string error;
        if (!Project::open(folder, p, &error)) p.folder = folder;   // nothing saved there yet
        if (p.sources.empty() && !is_source_file(file)) return;     // only headers: what uses them stays the program
        one_main(p, file);
        enter_program(std::move(p));
    } else {
        return;
    }
    const std::string what = project_.name();
    say("Run (" + key(Action::Run) + ") now compiles " + (project_.single.empty() ? what + "/" : project_.single.filename().string()) + ".", false, [this] { run(); });
}

std::vector<Studio::OpenFile*> Studio::unsaved_here() {
    std::vector<OpenFile*> out = unsaved();
    std::erase_if(out, [&](const OpenFile* f) {
        return !f->cpp || (is_source_file(f->doc.path) && (project_.single.empty() ? f->doc.path.parent_path() != project_.folder : f->doc.path != project_.single));
    });
    return out;
}

// ---- the tree ---------------------------------------------------------------------------------------

// What is in a folder: on the disk, and the files written here that were never saved.
std::vector<FolderEntry> Studio::children(const fs::path& folder) {
    auto [it, fresh] = listed_.try_emplace(folder);
    if (fresh) it->second = list_folder(folder);
    std::vector<FolderEntry> out = it->second;
    bool added = false;
    for (const auto& f : files_) {
        if (f->doc.on_disk() || !inside(f->doc.path, folder)) continue;
        const fs::path next = folder / *f->doc.path.lexically_relative(folder).begin();
        if (std::any_of(out.begin(), out.end(), [&](const FolderEntry& e) { return e.path == next; })) continue;
        out.push_back({next, next != f->doc.path});
        added = true;
    }
    if (added) std::sort(out.begin(), out.end(), [](const FolderEntry& a, const FolderEntry& b) { return a.folder != b.folder ? a.folder : a.path < b.path; });
    return out;
}

fs::path Studio::new_goes_to() const {
    if (!picked_.empty()) return picked_;
    return inside(project_.folder, root_) ? project_.folder : root_;
}

void Studio::draw_folder(const fs::path& folder, int depth, fs::path& clicked) {
    const float em = ImGui::GetFontSize(), small = em * kSmall / kBody, h = em * 1.6f;
    for (const FolderEntry& e : children(folder)) {
        OpenFile* f = e.folder ? nullptr : find(e.path);
        const bool cpp = is_source_file(e.path) || is_header_file(e.path), open = e.folder && unfolded_.count(e.path);
        const bool runs = !e.folder && is_source_file(e.path) && (project_.single.empty() ? e.path.parent_path() == project_.folder : e.path == project_.single);
        const bool program = e.folder && e.path == project_.folder, chosen = e.folder ? picked_ == e.path : f && f == current_;
        const auto wrong = std::count_if(shown_.begin(), shown_.end(), [&](const Message& m) {
            return m.d.severity == Diagnostic::Severity::Error && (e.folder ? !open && inside(m.file, e.path) : m.file == e.path);
        });
        ImGui::PushID(e.path.c_str());
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.y;
        const bool click = ImGui::Selectable("##entry", chosen, ImGuiSelectableFlags_AllowOverlap, ImVec2(w, h - gap));
        const bool hot = ImGui::IsItemHovered();
        if (e.folder) ImGui::SetItemTooltip("%s", program ? "Run compiles the .cpp files of this folder" : open ? "Close it" : "Open it");
        else if (runs) ImGui::SetItemTooltip("Run compiles it%s", project_.single.empty() && project_.sources.size() > 1 ? ", with the other .cpp files of its folder" : "");
        else if (is_header_file(e.path)) ImGui::SetItemTooltip("A header: compiled where a .cpp file includes it");
        if (ImGui::BeginPopupContextItem("menu")) {
            ImGui::BeginDisabled(busy());
            if (e.folder) {
                if (ImGui::MenuItem("New file here...")) ask_name(Naming::File, "", e.path);
                if (ImGui::MenuItem("New folder here...")) ask_name(Naming::Folder, "", e.path);
                ImGui::Separator();
            } else if (is_source_file(e.path) && e.path.parent_path() == project_.folder) {
                if (project_.single.empty() ? project_.sources.size() > 1 && ImGui::MenuItem("Run only this file") : ImGui::MenuItem("Run the whole folder")) {
                    Project next = project_;
                    next.single = project_.single.empty() ? e.path : fs::path();
                    next.rescan();
                    if (project_.single.empty()) clicked = e.path;
                    enter_program(std::move(next));
                }
            }
            if (ImGui::MenuItem("Rename...")) {
                ask_name(Naming::Rename, e.path.filename(), e.path);
                subject_folder_ = e.folder;
            }
            if (ImGui::MenuItem("Delete...")) {
                subject_ = e.path;
                subject_folder_ = e.folder;
                subject_holds_ = 0;
                for_good_ = false;
                dialog_error_.clear();
                std::error_code ec;
                if (e.folder)
                    for (fs::recursive_directory_iterator it(e.path, ec), end; !ec && it != end && subject_holds_ < 100000; it.increment(ec)) subject_holds_ += !it->is_directory(ec);
                open_delete_ = true;
            }
            ImGui::EndDisabled();
            ImGui::EndPopup();
        }
        ImGui::PopID();
        if (f && f == current_ && std::exchange(scrolled_for_, f) != f) ImGui::SetScrollHereY(0.5f);

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float top = p.y - gap / 2;
        if (chosen) dl->AddRectFilled(ImVec2(p.x, top), ImVec2(p.x + 3, top + h), kAccentInk);
        for (int d = 1; d <= depth; ++d) dl->AddLine(ImVec2(p.x + em * (float(d) - 0.1f), top), ImVec2(p.x + em * (float(d) - 0.1f), top + h), kLine);
        float x = p.x + em * (0.5f + float(depth)), right = p.x + w;
        if (wrong) {
            const std::string count = std::to_string(wrong) + (wrong == 1 ? " error" : " errors");
            right -= text_size(count, small).x + em * 0.3f;
            dl->AddText(fonts().ui, small, ImVec2(right, top + (h - small) / 2 - 1), kErrorText, count.c_str());
            draw_icon(dl, Icon::Cross, ImVec2(right - em * 0.6f, top + h / 2), em * 0.5f, kErrorText);
            right -= em * 1.2f;
        }
        if (e.folder) draw_icon(dl, open ? Icon::Down : Icon::Right, ImVec2(x + em * 0.3f, top + h / 2), em * 0.5f, hot ? kAccentInk : kSilver);
        else if (runs) dl->AddRectFilled(ImVec2(x + em * 0.1f, top + h / 2 - em * 0.2f), ImVec2(x + em * 0.5f, top + h / 2 + em * 0.2f), kAccentInk);
        x += em * 0.95f;
        dl->PushClipRect(ImVec2(x, top), ImVec2(right - em * 0.2f, top + h), true);
        const std::string name = e.path.filename().string() + (e.folder ? "/" : "") + (f && f->dirty() ? " •" : "");
        dl->AddText(program || (f && f == current_) ? fonts().bold : fonts().ui, em, ImVec2(x, top + (h - em) / 2 - 1), e.folder || cpp ? kText : kDim, name.c_str());
        dl->PopClipRect();

        if (click && e.folder) {
            picked_ = e.path;
            picked_for_ = current_;
            if (!unfolded_.insert(e.path).second) unfolded_.erase(e.path);
        } else if (click) {
            clicked = e.path;
        }
        if (e.folder && unfolded_.count(e.path) && depth < 30) draw_folder(e.path, depth + 1, clicked);
    }
}

void Studio::draw_explorer() {
    const float em = ImGui::GetFontSize();
    if (picked_for_ != current_) picked_.clear();   // another file came in front since
    std::error_code ec;
    if (!picked_.empty() && !inside(picked_, root_)) picked_.clear();

    title(root_.filename().empty() ? root_.string() : root_.filename().string());
    ImGui::SetItemTooltip("%s\nFile > Open folder (%s) shows another one", root_.c_str(), key_text(Action::Open));
    const bool nothing = project_.sources.empty() && std::none_of(files_.begin(), files_.end(), [&](const auto& f) { return is_source_file(f->doc.path) && f->doc.path.parent_path() == project_.folder; });
    std::vector<Span> what = {{"Run compiles: ", kDim}};
    if (nothing) what = {{"Open or add a .cpp file to run.", kDim}};
    else what.push_back({project_.single.empty() ? project_.folder.filename().string() + "/" : project_.single.filename().string(), kAccentInk, true});
    if (!nothing && !project_.single.empty() && project_.others) what.push_back({" only", kDim});
    flow(what, kSmall);
    ImGui::Spacing();

    const float below = em * 2.6f;
    fs::path clicked;
    ImGui::BeginChild("tree", ImVec2(0, -below));
    draw_folder(root_, 0, clicked);
    if (children(root_).empty()) caption("This folder is empty.");
    if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(0) && !ImGui::IsAnyItemHovered()) {
        picked_ = root_;   // beside the names: the root itself
        picked_for_ = current_;
    }
    ImGui::EndChild();
    if (!clicked.empty()) show_file(clicked);

    const ButtonStyle plain{.bold = false};
    const fs::path to = new_goes_to();
    const std::string where = to == root_ ? root_.filename().string() : to.lexically_relative(root_).string();
    ImGui::BeginDisabled(busy());
    if (button("+ File", plain)) ask_name(Naming::File, "", to);
    ImGui::SetItemTooltip("In %s/. A .cpp file is compiled with the others of its folder;\na .h file is for what they share.", where.c_str());
    ImGui::SameLine();
    if (button("+ Folder", plain)) ask_name(Naming::Folder, "", picked_.empty() ? root_ : to);
    ImGui::SetItemTooltip("In %s/. Each folder with a main is a program.", (picked_.empty() ? root_.filename().string() : where).c_str());
    ImGui::EndDisabled();
}

// ---- changing it ----------------------------------------------------------------------------------------

bool Studio::create_folder(const fs::path& path, std::string* error) {
    std::error_code ec;
    fs::create_directories(path, ec);
    if (ec) {
        *error = "Cannot make it: " + ec.message() + ".";
        return false;
    }
    listed_.clear();
    reveal(path);
    picked_ = path;
    picked_for_ = current_;
    say("New files now go in " + path.filename().string() + "/: use + File.");
    return true;
}

// subject_ is a folder: it, and all that is open in it, get a new path.
bool Studio::rename_folder(const fs::path& to, std::string* error) {
    const fs::path from = subject_;
    std::error_code ec;
    if (fs::exists(from, ec)) {
        fs::rename(from, to, ec);
        if (ec) {
            *error = "Cannot rename it: " + ec.message() + ".";
            return false;
        }
    }
    auto moved = [&](const fs::path& p) { return p == from ? to : to / p.lexically_relative(from); };
    for (auto& f : files_)
        if (inside(f->doc.path, from)) {
            language_.close(f->doc.path);
            f->doc.path = moved(f->doc.path);
            f->told = false;
        }
    for (fs::path* p : {&project_.folder, &project_.single})
        if (!p->empty() && inside(*p, from)) *p = moved(*p);
    std::set<fs::path> unfolded;
    for (const auto& p : unfolded_) unfolded.insert(inside(p, from) ? moved(p) : p);
    unfolded_ = std::move(unfolded);
    picked_.clear();
    to_front_ = current_;
    check_disk(true);
    remember();
    say("Renamed.");
    return true;
}

// Deletes subject_, and closes what was open of it. False, with a message for the dialog.
bool Studio::remove_subject(bool for_good) {
    std::error_code ec;
    if (subject_ == root_ || !inside(subject_, root_)) {
        dialog_error_ = "It is not in the folder shown.";
        return false;
    }
    if (fs::exists(subject_, ec)) {
        if (for_good ? !fs::remove(subject_, ec) : !move_to_trash(subject_, &dialog_error_)) {
            if (for_good) dialog_error_ = "Cannot delete it: " + ec.message() + ".";
            else for_good_ = !subject_folder_ || subject_holds_ == 0;   // the next click deletes it, but never a whole folder
            return false;
        }
    }
    for (size_t i = files_.size(); i-- > 0;)
        if (inside(files_[i]->doc.path, subject_)) forget(files_[i].get());
    if (inside(project_.folder, subject_) || project_.single == subject_) {
        project_ = {};
        project_.folder = current_ ? current_->doc.path.parent_path() : root_;
    }
    say((for_good ? "Deleted " : "Moved to the trash: ") + subject_.filename().string() + ".");
    picked_.clear();
    check_disk(true);
    if (files_.empty() && !project_.sources.empty()) show_file(project_.sources.front());   // something to show, if there is something left
    remember();
    return true;
}

}  // namespace studio
