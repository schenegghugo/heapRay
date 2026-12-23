// heapray-view: colours and small text helpers shared by the screens (ui.cpp, map.cpp).
#pragma once

#include <cinttypes>
#include <cstdio>
#include <string>

#include "heapray/cachesim.hpp"
#include "imgui.h"

namespace viewer {

using heapray::Level;

// Colours: one per level, used everywhere (map, timeline, text).
inline ImU32 level_color(Level l, int alpha = 255) {
    switch (l) {
    case Level::L1: return IM_COL32(72, 190, 112, alpha);
    case Level::L2: return IM_COL32(178, 204, 64, alpha);
    case Level::L3: return IM_COL32(242, 162, 48, alpha);
    case Level::OtherCore: return IM_COL32(176, 120, 240, alpha);
    case Level::Ram: return IM_COL32(232, 72, 72, alpha);
    case Level::None: break;
    }
    return IM_COL32(120, 120, 120, alpha);
}
inline ImVec4 level_color4(Level l) { return ImGui::ColorConvertU32ToFloat4(level_color(l)); }

inline const ImU32 kText = IM_COL32(225, 228, 235, 255);
inline const ImU32 kDim = IM_COL32(140, 146, 158, 255);
inline const ImU32 kFollow = IM_COL32(80, 190, 255, 255);

inline std::string hex(uint64_t v) {
    char b[24];
    std::snprintf(b, sizeof b, "0x%" PRIx64, v);
    return b;
}

inline std::string commas(uint64_t v) {
    std::string s = std::to_string(v);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}

inline std::string base_name(const std::string& path) { return path.substr(path.rfind('/') + 1); }

inline void help_marker(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

}  // namespace viewer
