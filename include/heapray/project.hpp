// heapRay: the files of a program, as the studio sees them (M8). No GUI here.
//
// A program is a folder: every C++ source directly in it is compiled together. One loose file
// can also be a program by itself.
#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "heapray/preferences.hpp"   // Settings

namespace heapray {

bool is_source_file(const std::filesystem::path& p);   // .cpp .cc .cxx
bool is_header_file(const std::filesystem::path& p);   // .h .hpp .hh .hxx
// "" if `name` can name a new file or folder, else why not.
std::string check_name(const std::string& name);

struct Project {
    std::filesystem::path folder;
    std::filesystem::path single;   // only this file; "" = the whole folder
    std::vector<std::filesystem::path> sources, headers;   // on disk, sorted by name
    size_t others = 0;              // single: how many other C++ files the folder holds

    // A folder, or a source or header file. False, with a message, if it cannot be a program.
    static bool open(const std::filesystem::path& path, Project& out, std::string* error);
    void rescan();
    std::string name() const;       // the folder's, or the file's without its extension
    std::filesystem::path path() const { return single.empty() ? folder : single; }
    // When each file was last written: differs once anything was saved, added or removed.
    std::map<std::filesystem::path, std::filesystem::file_time_type> times() const;
};

// What the explorer shows of a folder: folders first, by name. Without hidden files, what a build
// leaves (build/, cmake-build-*/) and programs.
struct FolderEntry {
    std::filesystem::path path;
    bool folder = false;
    bool operator==(const FolderEntry&) const = default;
};
std::vector<FolderEntry> list_folder(const std::filesystem::path& folder);
bool inside(const std::filesystem::path& path, const std::filesystem::path& folder);   // or the folder itself
// To the desktop's trash, from where it can be taken back. False, with a message, if it cannot.
bool move_to_trash(const std::filesystem::path& path, std::string* error);

// One file being edited: what is on disk, to never lose a change made here or elsewhere.
class Document {
public:
    enum class Saved { Yes, Conflict, Failed };

    std::filesystem::path path;
    std::string saved_text;   // what is on disk, as the editor gives it back

    bool on_disk() const { return on_disk_; }
    bool load(std::string& text, std::string* error);
    // Conflict: another program changed the file (or created it), and `overwrite` is not set.
    Saved save(const std::string& text, bool overwrite = false);
    bool changed_on_disk() const;
    bool rename(const std::filesystem::path& to, std::string* error);

private:
    bool on_disk_ = false;
    std::filesystem::file_time_type time_{};
};

}  // namespace heapray
