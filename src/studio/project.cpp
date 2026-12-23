// heapRay: the files of a program. See heapray/project.hpp.
#include "heapray/project.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>

namespace heapray {

namespace fs = std::filesystem;

namespace {
bool one_of(const std::string& s, std::initializer_list<const char*> list) {
    return std::any_of(list.begin(), list.end(), [&](const char* x) { return s == x; });
}
}  // namespace

bool is_source_file(const fs::path& p) { return one_of(p.extension(), {".cpp", ".cc", ".cxx"}); }
bool is_header_file(const fs::path& p) { return one_of(p.extension(), {".h", ".hpp", ".hh", ".hxx"}); }

std::string check_name(const std::string& name) {
    if (name.empty()) return "Give it a name.";
    if (name[0] == '.' || name[0] == '-' || name[0] == ' ' || name.back() == ' ') return "A name cannot start with '.', '-' or a space.";
    for (unsigned char c : name)
        if (c == '/' || c < 32) return "A name cannot contain '/'.";
    return name.size() > 200 ? "This name is too long." : "";
}

bool Project::open(const fs::path& given, Project& out, std::string* error) {
    std::error_code ec;
    fs::path path = fs::absolute(given, ec).lexically_normal();
    if (!path.has_filename()) path = path.parent_path();   // "dir/"
    Project p;
    if (fs::is_directory(path, ec)) {
        p.folder = path;
        p.rescan();
        if (p.sources.empty() && p.headers.empty()) {
            *error = "There is no C++ file directly in " + path.string() + ".";
            return false;
        }
    } else if (fs::is_regular_file(path, ec)) {
        if (!is_source_file(path) && !is_header_file(path)) {
            *error = path.filename().string() + " is not a C++ file (.cpp, .h).";
            return false;
        }
        p.folder = path.parent_path();
        p.single = path;
        p.rescan();
    } else {
        *error = "There is no " + path.string() + ".";
        return false;
    }
    out = std::move(p);
    return true;
}

void Project::rescan() {
    sources.clear();
    headers.clear();
    others = 0;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& f = it->path();
        std::error_code file_error;
        if (f.filename().string()[0] == '.' || !it->is_regular_file(file_error)) continue;
        bool source = is_source_file(f);
        if (!source && !is_header_file(f)) continue;
        if (!single.empty() && f != single) ++others;
        else (source ? sources : headers).push_back(f);
    }
    std::sort(sources.begin(), sources.end());
    std::sort(headers.begin(), headers.end());
}

std::string Project::name() const { return single.empty() ? folder.filename() : single.stem(); }

std::map<fs::path, fs::file_time_type> Project::times() const {
    std::map<fs::path, fs::file_time_type> out;
    std::error_code ec;
    for (const auto* list : {&sources, &headers})
        for (const auto& f : *list) out[f] = fs::last_write_time(f, ec);
    return out;
}

// ---- folders --------------------------------------------------------------------------------

std::vector<FolderEntry> list_folder(const fs::path& folder) {
    std::vector<FolderEntry> out;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end && out.size() < 2000; it.increment(ec)) {
        std::error_code e;
        const std::string name = it->path().filename();
        if (name[0] == '.') continue;
        const bool dir = it->is_directory(e);
        if (dir) {
            if (one_of(name, {"build", "node_modules", "__pycache__"}) || name.rfind("build-", 0) == 0 || name.rfind("cmake-build-", 0) == 0 || fs::exists(it->path() / "CMakeCache.txt", e)) continue;
        } else {
            if (!it->is_regular_file(e) || one_of(it->path().extension(), {".o", ".so", ".a", ".out"})) continue;
            const bool runs = (it->status(e).permissions() & fs::perms::owner_exec) != fs::perms::none;
            if (runs && !it->path().has_extension()) continue;   // a compiled program
        }
        out.push_back({it->path(), dir});
    }
    std::sort(out.begin(), out.end(), [](const FolderEntry& a, const FolderEntry& b) { return a.folder != b.folder ? a.folder : a.path < b.path; });
    return out;
}

bool inside(const fs::path& path, const fs::path& folder) {
    if (folder.empty()) return false;
    auto p = path.begin();
    for (const auto& part : folder) {
        if (part.empty()) continue;   // "dir/"
        if (p == path.end() || *p != part) return false;
        ++p;
    }
    return std::none_of(p, path.end(), [](const fs::path& part) { return part == ".."; });
}

// The freedesktop.org trash: files/NAME, and info/NAME.trashinfo to bring it back.
bool move_to_trash(const fs::path& path, std::string* error) {
    // In a Flatpak, XDG_DATA_HOME is the app's own folder: the desktop's trash is the usual one.
    const char* data = std::getenv("FLATPAK_ID") ? nullptr : std::getenv("XDG_DATA_HOME");
    const char* home = std::getenv("HOME");
    if (!(data && *data) && !(home && *home)) {
        *error = "There is no trash here.";
        return false;
    }
    const fs::path trash = (data && *data ? fs::path(data) : fs::path(home) / ".local" / "share") / "Trash";
    std::error_code ec;
    fs::create_directories(trash / "files", ec);
    fs::create_directories(trash / "info", ec);
    const std::string name = path.filename();
    fs::path info;
    std::FILE* f = nullptr;
    std::string kept;
    for (int i = 1; i < 1000 && !f; ++i) {   // "x": only if nothing has this name yet
        kept = i == 1 ? name : name + "." + std::to_string(i);
        info = trash / "info" / (kept + ".trashinfo");
        f = std::fopen(info.c_str(), "wx");
        if (!f && errno != EEXIST) break;
    }
    if (!f) {
        *error = "The trash cannot be used: " + std::string(std::strerror(errno)) + ".";
        return false;
    }
    std::string escaped;
    for (unsigned char c : path.string()) {
        char b[4];
        std::snprintf(b, sizeof b, "%%%02X", c);
        escaped += std::isalnum(c) || std::strchr("/-_.~", c) ? std::string(1, char(c)) : b;
    }
    const std::time_t now = std::time(nullptr);
    char when[32] = "";
    if (std::tm t; ::localtime_r(&now, &t)) std::strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", &t);
    std::fprintf(f, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", escaped.c_str(), when);
    const bool written = std::fclose(f) == 0;
    if (written && !fs::exists(trash / "files" / kept, ec)) {
        fs::rename(path, trash / "files" / kept, ec);
        if (!ec) return true;
    }
    fs::remove(info);
    *error = "It cannot go to the trash" + (ec ? ": " + ec.message() : std::string()) + ".";
    return false;
}

// ---- one file -------------------------------------------------------------------------------

bool Document::load(std::string& text, std::string* error) {
    std::error_code ec;
    std::ifstream f(path, std::ios::binary);
    if (!fs::is_regular_file(path, ec) || !f) {
        *error = "Cannot read " + path.string() + ".";
        return false;
    }
    if (fs::file_size(path, ec) > (4u << 20)) {
        *error = path.filename().string() + " is too big to edit here.";
        return false;
    }
    auto time = fs::last_write_time(path, ec);   // before reading: a later change is then noticed
    std::string read{std::istreambuf_iterator<char>(f), {}};
    if (read.find('\0') != std::string::npos) {
        *error = path.filename().string() + " is not a text file.";
        return false;
    }
    text = std::move(read);
    saved_text = text;
    on_disk_ = true;
    time_ = time;
    return true;
}

bool Document::changed_on_disk() const {
    std::error_code ec;
    auto time = fs::last_write_time(path, ec);
    return !ec && (!on_disk_ || time != time_);   // ec: the file is gone, saving makes it again
}

Document::Saved Document::save(const std::string& text, bool overwrite) {
    std::error_code ec;
    if (!overwrite && changed_on_disk())
        return on_disk_ && text == saved_text ? Saved::Yes   // nothing to save: the newer one stays
                                              : Saved::Conflict;
    if (on_disk_ && text == saved_text && !overwrite && fs::exists(path, ec)) return Saved::Yes;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << text;
    f.close();
    if (!f) return Saved::Failed;
    saved_text = text;
    on_disk_ = true;
    time_ = fs::last_write_time(path, ec);
    return Saved::Yes;
}

bool Document::rename(const fs::path& to, std::string* error) {
    std::error_code ec;
    if (fs::exists(to, ec)) {
        *error = "There is already a " + to.filename().string() + ".";
        return false;
    }
    if (on_disk_) {
        fs::rename(path, to, ec);
        if (ec) {
            *error = "Cannot rename it: " + ec.message() + ".";
            return false;
        }
    }
    path = to;
    return true;
}

}  // namespace heapray
