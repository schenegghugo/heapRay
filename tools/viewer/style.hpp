// The look shared by heapray-view and heapray-studio: near-black, squared, one typeface, and three
// working colours (yellow for the next action, red for errors, silver). design/TOKENS.md explains
// what each one means. The colours of the memory levels belong to the levels only.
#pragma once

#include <cinttypes>
#include <cstdio>
#include <string>

#include "heapray/cachesim.hpp"
#include "heapray/preferences.hpp"
#include "imgui.h"

namespace viewer {

using heapray::Level;

// The theme in use. The names below are its colours: they change with it, so never keep a copy
// of one from frame to frame.
inline heapray::Theme the_theme;

// One per level, used everywhere (map, timeline, text), and for nothing else.
inline ImU32 level_color(Level l, int alpha = 255) {
    const int i = l == Level::L1 ? 0 : l == Level::L2 ? 1 : l == Level::L3 ? 2 : l == Level::OtherCore ? 3 : l == Level::Ram ? 4 : -1;
    const ImU32 c = i < 0 ? heapray::mix(the_theme.bg, the_theme.text, 0.46f) : the_theme.levels[size_t(i)];
    return (c & 0x00ffffffu) | ImU32(alpha) << 24;
}
inline const ImU32& kFollow = the_theme.follow;   // the followed variable

inline const ImU32& kBg = the_theme.bg;
inline const ImU32& kPanel = the_theme.panel;
inline const ImU32& kRaised = the_theme.raised;
inline const ImU32& kRaisedHi = the_theme.raised_hi;
inline const ImU32& kLine = the_theme.line;
inline const ImU32& kLineStrong = the_theme.line_strong;
inline const ImU32& kSelected = the_theme.selected;      // behind text; a line is kLineStrong
inline const ImU32& kText = the_theme.text;
inline const ImU32& kSilver = the_theme.silver;
inline const ImU32& kDim = the_theme.dim;
inline const ImU32& kAccent = the_theme.accent;          // only to fill something, with kOnAccent on it
inline const ImU32& kAccentInk = the_theme.accent_ink;   // for text, icons and lines
inline const ImU32& kOnAccent = the_theme.on_accent;
inline const ImU32& kChosen = the_theme.chosen;          // the row or line that is current
inline const ImU32& kError = the_theme.error;
inline const ImU32& kErrorText = the_theme.error_text;   // the same red, readable as small text
inline const ImU32& kGood = the_theme.text;              // said with a check mark, not with a colour

using heapray::mix;
inline ImU32 faded(ImU32 c, float alpha) { return (c & 0x00ffffffu) | ImU32(alpha * 255.0f + 0.5f) << 24; }

inline ImVec4 v4(ImU32 c, float alpha = 1) {
    ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
    v.w *= alpha;
    return v;
}

// The look that follows from the preferences: theme, text size, keys. Between two frames only: the
// style of a window being drawn must not change.
void use(const heapray::Preferences& p);
void set_display_scale(float scale);
void fit_text();         // each frame, first: text never gets so large that the window has no room for the rest
int text_size_shown();   // %: as chosen, or what the window has room for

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

}  // namespace viewer
