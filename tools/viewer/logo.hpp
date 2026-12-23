// The icon (packaging/*.svg) in motion: memory as a grid of cells, and a ray that finds one of
// them. The start menu draws it; tools/logo_film.cpp makes files of it. Everything follows from
// logo_at(): a picture depends on the time only.
#pragma once

#include <array>

#include "imgui.h"

namespace viewer {

// Seconds. The cells appear, then the ray finds its cell: this ends as the still icon. Then a
// loop, from the icon to the icon, in which the ray tries two wrong cells first.
inline constexpr double kLogoIntro = 1.8, kLogoLoop = 5.0;

// In the icon's own units: a square of 128.
struct LogoCell { float x, y, w, h; };
inline constexpr float kLogoSide = 128;
inline constexpr std::array<LogoCell, 12> kLogoCells = {{
    {30, 58, 16, 16}, {50, 58, 16, 16}, {70, 58, 16, 16}, {90, 58, 16, 16},
    {30, 78, 16, 16}, {50, 78, 16, 16}, {70, 78, 16, 16}, {90, 78, 16, 16},
    {30, 98, 16, 10}, {50, 98, 16, 10}, {70, 98, 16, 10}, {90, 98, 16, 10}}};
inline constexpr ImVec2 kLogoDot = {24, 20};
// The rays: the one of the icon, then the two that find nothing.
struct LogoRay { int cell; ImVec2 tip; };
inline constexpr std::array<LogoRay, 3> kLogoRays = {{{6, {74, 80}}, {3, {94, 60}}, {8, {35, 100}}}};

struct LogoState {
    float dot = 1;                                  // its size, 1 = the icon's
    std::array<float, 3> ray = {1, 0, 0};           // how far each one reaches, 0 to 1
    std::array<float, 12> size, light;              // of each cell; light: 0 = its grey, 1 = almost white
    float found = 1;                                // the yellow of the found cell
    float ring = 0;                                 // around it, once found: 0 = none, then growing to 1
};
LogoState logo_at(double t);                        // t < 0 counts as 0
ImU32 logo_cell_color(const LogoState& s, size_t cell);

// `side`: of the whole square, in pixels.
void draw_logo(ImDrawList* dl, ImVec2 at, float side, double t);

}  // namespace viewer
