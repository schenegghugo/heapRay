// heapRay: where its own files are in an installed copy. The programs are in PREFIX/bin, the
// tracer's client in PREFIX/lib/heapray, the fonts in PREFIX/share/heapray, wherever PREFIX is
// (/usr, /app in a Flatpak, a folder in your home). In the build tree none of these exist, and
// the paths CMake gave at build time are used instead.
#pragma once

#include <unistd.h>

#include <string>
#include <system_error>

#include <filesystem>

namespace heapray {

// PREFIX/relative, if this program is in PREFIX/bin and that exists; else `otherwise`.
inline std::string installed(const std::string& relative, const std::string& otherwise) {
    std::error_code ec;
    const std::filesystem::path self = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec || self.parent_path().filename() != "bin") return otherwise;
    const std::filesystem::path there = self.parent_path().parent_path() / relative;
    return std::filesystem::exists(there, ec) ? there.string() : otherwise;
}

}  // namespace heapray
