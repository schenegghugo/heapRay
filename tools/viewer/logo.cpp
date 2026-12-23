// The icon in motion. See logo.hpp.
#include "logo.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>

#include "heapray/preferences.hpp"
#include "style.hpp"

namespace viewer {

namespace {

// When a ray leaves the dot, reaches its cell, starts to come back, and is gone.
struct Shot {
    int ray;
    double leaves, hits, back, gone;
};
constexpr double kNever = 1e9;
constexpr Shot kIntroShots[] = {{0, 0.95, 1.22, kNever, kNever}};
constexpr Shot kLoopShots[] = {{0, -2, -1, 0.95, 1.25}, {1, 1.40, 1.66, 1.98, 2.22}, {2, 2.36, 2.62, 2.94, 3.18}, {0, 3.36, 3.62, kNever, kNever}};
constexpr double kRipple = 0.56;   // after the right cell is hit

// The icon's own colours, whatever the theme: it is a picture. Yellow and greys only, as the
// other colours belong to the levels of memory.
constexpr ImU32 kPlate = heapray::rgb(15, 15, 15), kCell = heapray::rgb(58, 58, 58), kLit = heapray::rgb(214, 214, 214), kYellow = heapray::rgb(255, 229, 0);

float part(double t, double from, double to) { return float(std::clamp((t - from) / (to - from), 0.0, 1.0)); }
float ease_out(float x) { return 1 - (1 - x) * (1 - x) * (1 - x); }
float ease_in(float x) { return x * x * x; }
float overshoot(float x) {   // past its size, then back
    const float c = 1.9f, y = x - 1;
    return 1 + (c + 1) * y * y * y + c * y * y;
}

}  // namespace

LogoState logo_at(double t) {
    LogoState s;
    s.size.fill(1);
    s.light.fill(0);
    t = std::max(t, 0.0);
    const bool intro = t < kLogoIntro;
    if (!intro) t = std::fmod(t - kLogoIntro, kLogoLoop);
    if (intro) {
        for (size_t i = 0; i < kLogoCells.size(); ++i) {
            const double from = 0.05 + 0.075 * double(i % 4 + i / 4);   // along the diagonal
            const float x = part(t, from, from + 0.38);
            s.size[i] = x <= 0 ? 0 : overshoot(x);
        }
        const float x = part(t, 0.62, 0.92);
        s.dot = x <= 0 ? 0 : overshoot(x);
    }
    s.ray.fill(0);
    s.found = 0;
    const Shot* first = intro ? std::begin(kIntroShots) : std::begin(kLoopShots);
    const Shot* last = intro ? std::end(kIntroShots) : std::end(kLoopShots);
    for (const Shot* shot = first; shot != last; ++shot) {
        const Shot& a = *shot;
        float& reach = s.ray[size_t(a.ray)];
        reach = std::max(reach, ease_in(part(t, a.leaves, a.hits)) * (1 - ease_out(part(t, a.back, a.gone))));
        const float lit = part(t, a.hits, a.hits + 0.07) * (1 - part(t, a.back, a.back + 0.4));
        const size_t cell = size_t(kLogoRays[size_t(a.ray)].cell);
        if (a.ray != 0) {
            s.light[cell] = std::max(s.light[cell], lit * 0.55f);
            continue;
        }
        s.found = std::max(s.found, lit);
        if (t < a.hits || t >= a.hits + kRipple) continue;
        const float x = part(t, a.hits, a.hits + kRipple);
        s.ring = x;
        s.size[cell] = 1 + 0.24f * std::sin(x * 3.14159265f) * (1 - x);
        // A wave of light through the others, weaker with the distance.
        for (size_t i = 0; i < kLogoCells.size(); ++i) {
            if (i == cell) continue;
            const float dx = float(i % 4) - float(cell % 4), dy = float(i / 4) - float(cell / 4), far = std::hypot(dx, dy);
            const float wave = part(x, far * 0.17, far * 0.17 + 0.4);
            s.light[i] = std::max(s.light[i], std::sin(wave * 3.14159265f) * 0.5f / (0.6f + 0.4f * far));
        }
    }
    return s;
}

ImU32 logo_cell_color(const LogoState& s, size_t cell) {
    const ImU32 grey = heapray::mix(kCell, kLit, s.light[cell]);
    return cell == size_t(kLogoRays[0].cell) ? heapray::mix(grey, kYellow, s.found) : grey;
}

void draw_logo(ImDrawList* dl, ImVec2 at, float side, double t) {
    const LogoState s = logo_at(t);
    const float u = side / kLogoSide;
    auto p = [&](float x, float y) { return ImVec2(at.x + x * u, at.y + y * u); };
    dl->AddRectFilled(p(8, 8), p(120, 120), kPlate, 22 * u);
    for (size_t i = 0; i < kLogoCells.size(); ++i) {
        const LogoCell& c = kLogoCells[i];
        const float w = c.w * s.size[i] / 2, h = c.h * s.size[i] / 2, cx = c.x + c.w / 2, cy = c.y + c.h / 2;
        if (w > 0.05f && int(i) != kLogoRays[0].cell) dl->AddRectFilled(p(cx - w, cy - h), p(cx + w, cy + h), logo_cell_color(s, i), 2 * u);
    }
    for (size_t i = 0; i < kLogoRays.size(); ++i) {
        const float r = s.ray[i];
        if (r <= 0.01f) continue;
        const ImVec2 tip(kLogoDot.x + (kLogoRays[i].tip.x - kLogoDot.x) * r, kLogoDot.y + (kLogoRays[i].tip.y - kLogoDot.y) * r);
        dl->AddLine(p(kLogoDot.x, kLogoDot.y), p(tip.x, tip.y), kYellow, 6 * u);
        dl->AddCircleFilled(p(tip.x, tip.y), 3 * u, kYellow);
    }
    const size_t found = size_t(kLogoRays[0].cell);
    const LogoCell& c = kLogoCells[found];
    const float w = c.w * s.size[found] / 2, h = c.h * s.size[found] / 2, cx = c.x + c.w / 2, cy = c.y + c.h / 2;
    if (w > 0.05f) dl->AddRectFilled(p(cx - w, cy - h), p(cx + w, cy + h), logo_cell_color(s, found), 2 * u);
    if (s.ring > 0) {
        const float r = c.w / 2 * (1 + 1.4f * ease_out(s.ring));
        dl->AddRect(p(cx - r, cy - r), p(cx + r, cy + r), faded(kYellow, 0.75f * (1 - s.ring)), 3 * u, 2 * u);
    }
    if (s.dot > 0.01f) dl->AddCircleFilled(p(kLogoDot.x, kLogoDot.y), 6 * s.dot * u, kYellow);
}

}  // namespace viewer
