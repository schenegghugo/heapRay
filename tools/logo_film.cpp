// The animated logo as files, for a README or a post: design/motion/heapray-logo.{svg,mp4,gif}.
//
//   logo_film svg > heapray-logo.svg
//   logo_film frames SIDE FPS OUT     one PNG after the other in OUT, for ffmpeg (-f image2pipe):
//                                     the whole film, from an empty square back to it
//   logo_film sheet OUT.png           a contact sheet, to look at the motion at once
//
// packaging/make-motion.sh does all of it. The picture itself is tools/viewer/logo.cpp's.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

#include "gfx.hpp"
#include "heapray/preferences.hpp"
#include "logo.hpp"
#include "widgets.hpp"

using namespace viewer;

namespace {

constexpr double kOutro = 0.7;   // the intro backwards, faster: the film can then start again

std::string num(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3f", v);
    std::string s = b;
    while (s.back() == '0') s.pop_back();
    if (s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}

// CSS keyframes for some properties over [from, from + length), sampled from logo_at(). A sample
// that lies on the line between its neighbours is left out.
using Values = std::vector<double>;
struct Track {
    std::function<Values(const LogoState&)> values;
    std::function<std::string(const Values&)> css;
};
std::string keyframes(const std::string& name, const Track& track, double from, double length) {
    const int n = int(std::lround(length * 50));
    std::vector<std::pair<double, Values>> all, kept;
    for (int i = 0; i <= n; ++i) {
        // The end belongs to this part, not to the start of the next.
        const double at = std::min(double(i) / n, 1 - 1e-7);
        all.emplace_back(double(i) / n * 100, track.values(logo_at(from + at * length)));
    }
    kept.push_back(all.front());
    size_t last = 0;
    for (size_t i = 1; i + 1 < all.size(); ++i) {
        bool straight = true;   // from the last one kept to the next one
        for (size_t k = last + 1; k <= i && straight; ++k)
            for (size_t v = 0; v < all[k].second.size(); ++v) {
                const double u = (all[k].first - all[last].first) / (all[i + 1].first - all[last].first);
                const double line = all[last].second[v] + (all[i + 1].second[v] - all[last].second[v]) * u;
                straight = straight && std::abs(line - all[k].second[v]) < 0.006;
            }
        if (!straight) kept.push_back(all[i]), last = i;
    }
    kept.push_back(all.back());
    std::string out = "@keyframes " + name + "{";
    for (const auto& [at, v] : kept) out += num(at) + "%{" + track.css(v) + "}";
    return out + "}\n";
}

int write_svg() {
    std::string css, shapes;
    auto animate = [&](const std::string& id, const Track& t) {
        css += keyframes("i-" + id, t, 0, kLogoIntro) + keyframes("l-" + id, t, kLogoIntro, kLogoLoop);
        css += "#" + id + "{animation:i-" + id + " " + num(kLogoIntro) + "s linear both,l-" + id + " " + num(kLogoLoop) + "s linear " + num(kLogoIntro) + "s infinite}\n";
    };
    auto rect = [](const std::string& id, const LogoCell& c, const std::string& more) {
        return "  <rect id=\"" + id + "\" x=\"" + num(c.x) + "\" y=\"" + num(c.y) + "\" width=\"" + num(c.w) + "\" height=\"" + num(c.h) + "\" " + more + "/>\n";
    };
    const LogoState still = logo_at(kLogoIntro);
    auto cell = [&](size_t i) {
        const std::string id = "c" + std::to_string(i);
        animate(id, {[i](const LogoState& s) {
                         const ImU32 c = logo_cell_color(s, i);
                         return Values{s.size[i], double(c & 255) / 255, double(c >> 8 & 255) / 255, double(c >> 16 & 255) / 255};
                     },
                     [](const Values& v) {
                         return "transform:scale(" + num(v[0]) + ");fill:" + heapray::color_text(heapray::rgb(uint32_t(std::lround(v[1] * 255)), uint32_t(std::lround(v[2] * 255)), uint32_t(std::lround(v[3] * 255))));
                     }});
        shapes += rect(id, kLogoCells[i], "rx=\"2\" class=\"o\" fill=\"" + heapray::color_text(logo_cell_color(still, i)) + "\"");
    };
    const size_t found = size_t(kLogoRays[0].cell);
    for (size_t i = 0; i < kLogoCells.size(); ++i)
        if (i != found) cell(i);
    for (size_t i = 0; i < kLogoRays.size(); ++i) {
        const std::string id = "r" + std::to_string(i);
        animate(id, {[i](const LogoState& s) { return Values{1 - s.ray[i], s.ray[i] > 0.01 ? 1.0 : 0.0}; },
                     [](const Values& v) { return "stroke-dashoffset:" + num(v[0]) + ";opacity:" + num(v[1]); }});
        shapes += "  <path id=\"" + id + "\" d=\"M" + num(kLogoDot.x) + " " + num(kLogoDot.y) + "L" + num(kLogoRays[i].tip.x) + " " + num(kLogoRays[i].tip.y) +
                  "\" pathLength=\"1\" stroke-dasharray=\"1 3\" stroke=\"#ffe500\" stroke-width=\"6\" stroke-linecap=\"round\"" + (i ? " opacity=\"0\"" : "") + "/>\n";
    }
    cell(found);
    animate("ring", {[](const LogoState& s) {
                         const double x = s.ring, grown = 1 + 1.4 * (1 - std::pow(1 - x, 3));
                         return Values{grown, x > 0 ? 0.75 * (1 - x) : 0};
                     },
                     [](const Values& v) { return "transform:scale(" + num(v[0]) + ");stroke-width:" + num(2 / v[0]) + ";opacity:" + num(v[1]); }});
    shapes += rect("ring", kLogoCells[found], "rx=\"2\" class=\"o\" stroke=\"#ffe500\" stroke-width=\"2\" fill=\"none\" opacity=\"0\"");
    animate("dot", {[](const LogoState& s) { return Values{s.dot}; }, [](const Values& v) { return "transform:scale(" + num(v[0]) + ")"; }});
    shapes += "  <circle id=\"dot\" cx=\"24\" cy=\"20\" r=\"6\" class=\"o\" fill=\"#ffe500\"/>\n";
    std::printf("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"256\" height=\"256\" viewBox=\"0 0 128 128\" role=\"img\" aria-label=\"heapRay\">\n"
                "  <!-- Made by tools/logo_film.cpp. Without animation, this is the icon. -->\n"
                "  <style>\n.o{transform-box:fill-box;transform-origin:center}\n%s@media (prefers-reduced-motion:reduce){*{animation:none!important}}\n  </style>\n"
                "  <rect x=\"8\" y=\"8\" width=\"112\" height=\"112\" rx=\"22\" fill=\"#0f0f0f\"/>\n%s</svg>\n", css.c_str(), shapes.c_str());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    if (what == "svg") return write_svg();
    const bool sheet = what == "sheet" && argc == 3;
    if (!sheet && !(what == "frames" && argc == 5)) {
        std::fputs("usage: logo_film svg | frames SIDE FPS OUT | sheet OUT.png\n", stderr);
        return 2;
    }
    const int side = sheet ? 200 : std::atoi(argv[2]), fps = sheet ? 0 : std::atoi(argv[3]);
    constexpr int kAcross = 8, kDown = 6;
    if (side < 16 || (!sheet && fps < 1)) return 2;
    GfxOptions o;
    o.headless = true;
    o.width = sheet ? side * kAcross : side;
    o.height = sheet ? side * kDown : side;
    Gfx g;
    std::string error;
    auto fail = [&] {
        std::fprintf(stderr, "logo_film: %s\n", error.c_str());
        return 1;
    };
    if (!g.init(o, &error)) return fail();
    load_fonts();
    const double end = kLogoIntro + kLogoLoop;
    if (sheet) {
        auto draw = [&] {
            ImDrawList* dl = ImGui::GetBackgroundDrawList();
            dl->AddRectFilled(ImVec2(0, 0), ImVec2(float(o.width), float(o.height)), heapray::rgb(90, 90, 90));
            for (int i = 0; i < kAcross * kDown; ++i) {   // the intro on the first two rows, closer together
                const int first = kAcross * 2;
                const double t = i < first ? kLogoIntro * i / (first - 1) : kLogoIntro + kLogoLoop * (i - first) / (kAcross * kDown - first - 1);
                const ImVec2 at(float(i % kAcross * side), float(i / kAcross * side));
                char label[16];
                std::snprintf(label, sizeof label, "%.2f", t);
                draw_logo(dl, at, float(side), i == first - 1 ? kLogoIntro - 1e-6 : t);
                dl->AddText(ImVec2(at.x + 4, at.y), heapray::rgb(255, 255, 255), label);
            }
        };
        return g.screenshot(draw, 3, argv[2], &error) ? 0 : fail();
    }
    const std::string one = std::string(argv[4]) + ".frame";
    std::ofstream out(argv[4], std::ios::binary);
    const int frames = int(std::lround((end + kOutro) * fps));
    for (int i = 0; i < frames; ++i) {
        const double at = double(i) / fps, t = at < end ? at : kLogoIntro * std::max(0.0, 1 - (at - end) / kOutro);
        if (!g.screenshot([&] {
                ImDrawList* dl = ImGui::GetBackgroundDrawList();
                dl->AddRectFilled(ImVec2(0, 0), ImVec2(float(side), float(side)), heapray::rgb(15, 15, 15));
                draw_logo(dl, ImVec2(0, 0), float(side), t);
            }, 1, one, &error)) return fail();
        std::ifstream in(one, std::ios::binary);
        out << in.rdbuf();
    }
    std::error_code ec;
    std::filesystem::remove(one, ec);
    std::fprintf(stderr, "logo_film: %d frames, %.2f s\n", frames, double(frames) / fps);
    return out ? 0 : 1;
}
