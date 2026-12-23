// The few widgets of heapRay's look that Dear ImGui does not have. The icons are drawn, not typed:
// they do not depend on what a font has.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "imgui.h"
#include "style.hpp"
#include "ui.hpp"

namespace viewer {

const Fonts& fonts();              // as load_fonts() made them
// Text sizes at scale 1, as ImGui counts them: the height of a line. The letters are 1.3 times
// smaller, so these are 13, 11.5 and 18 in a web page or a design tool.
inline constexpr float kBody = 17, kSmall = 15, kTitle = 24;

enum class Icon { None, Play, Pause, Left, Right, Down, Cross, Check, Warning, Square };
void draw_icon(ImDrawList* dl, Icon icon, ImVec2 center, float size, ImU32 color, ImU32 inside = kBg);

enum class Look { Normal, Primary, Danger, Quiet };
struct ButtonStyle {
    Look look = Look::Normal;
    const char* key = nullptr;     // shown in a small box: "F5"
    Icon icon = Icon::None, after = Icon::None;
    ImVec2 size{0, 0};             // 0: what it needs
    bool bold = true;
};
// `label` may hold "##id". The keyboard never lands on these: their keys do the same.
bool button(const char* label, const ButtonStyle& s = {});
float button_width(const char* label, const ButtonStyle& s = {});

// One choice among a few, side by side. Returns the clicked one, or -1.
struct Segment {
    const char* label;
    bool cross = false;            // something is wrong there
};
int segments(const char* id, const std::vector<Segment>& all, int current, float height, bool primary);
float segments_width(const std::vector<Segment>& all);

// Text in several colours and weights, wrapped at words. `size` at scale 1; width 0 = the rest of the line.
struct Span {
    std::string text;
    ImU32 color = kText;
    bool bold = false;
};
void flow(const std::vector<Span>& spans, float size = kBody, float width = 0);
float flow_height(const std::vector<Span>& spans, float size, float width);

void caption(const char* text, ImU32 color = kDim);       // small, wrapped
inline void caption(const std::string& text, ImU32 color = kDim) { caption(text.c_str(), color); }
void title(const std::string& text, float size = kBody);  // bold, wrapped
void section(const char* upper);                          // a yellow square and a small title
bool row(const char* label, bool chosen, const std::string& right = "", ImU32 right_color = kDim);   // in a list
bool fold(const char* label, const std::string& note = "", bool open_at_first = false);   // a line that opens; its own ID
void number_box(ImDrawList* dl, ImVec2 at, float side, const std::string& number, ImU32 fill, ImU32 ink, float size);
void dashed_rect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 color, float thickness, float dash = 6);
void dashed_line(ImDrawList* dl, const std::vector<ImVec2>& line, ImU32 color, float thickness, float dash = 7);
ImVec2 text_size(const std::string& s, float px, bool bold = false);   // px: on screen

// ---- panes the mouse resizes --------------------------------------------------------------------
// A pane's size is a fraction of the room it shares with its neighbours, by name ("map.source"):
// the one dragged, else `usual`. Kept in the preferences (Preferences::layout).
float pane(const char* key, float usual);
// One side of a border, for border() and corner(): the name of its size, the size now, and the
// room it is a fraction of, in pixels. `room` < 0: the pane measured is the one after the border
// (right or below), so the size shrinks as the border moves on. lo, hi: what the size is held to.
struct Side {
    const char* key;
    float now, room, lo, hi;
};
// After the panes are drawn: the gap between two of them, from a to b. `upright`: a gap between
// panes side by side, dragged left and right. A double-click gives back the usual size.
void border(const Side& s, ImVec2 a, ImVec2 b, bool upright);
// Where two borders meet: drags both. Before the borders themselves, so that it comes first.
void corner(const Side& across, const Side& down, ImVec2 a, ImVec2 b);
// True once, when a size was changed or given back: layout() is what to keep.
bool layout_changed();
const std::map<std::string, float>& layout();
void forget_layout();   // all the usual sizes

// ---- places the guided tour points at -----------------------------------------------------------
// Remembers where the last item (or child window) is, by name, for the frame being drawn.
void mark(const char* name);
struct Marked { ImVec2 a, b; };
std::optional<Marked> marked(const char* name);   // nothing if it was not drawn in this frame

}  // namespace viewer
