// The user's preferences, the colours they give, and the file that keeps them. See preferences.hpp.
#include "heapray/preferences.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>

namespace heapray {

namespace fs = std::filesystem;

// ---- colours ---------------------------------------------------------------------------------

namespace {

int channel(Color c, int i) { return int(c >> (8 * i) & 0xff); }

double luminance(Color c) {
    auto linear = [&](int i) {
        const double v = channel(c, i) / 255.0;
        return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(0) + 0.7152 * linear(1) + 0.0722 * linear(2);
}

// `c`, moved towards white or black until it can be read on all of these.
Color readable_on(Color c, std::initializer_list<Color> backgrounds, bool light) {
    auto worst = [&](Color x) {
        double least = 21;
        for (Color b : backgrounds) least = std::min(least, contrast(x, b));
        return least;
    };
    const Color end = light ? rgb(0, 0, 0) : rgb(255, 255, 255);
    for (float t = 0; t < 1; t += 0.04f)
        if (const Color x = mix(c, end, t); worst(x) >= kReadable) return x;
    return end;
}

Theme light_theme() {
    Theme t;
    t.light = true;
    t.bg = rgb(240, 240, 237), t.panel = rgb(250, 250, 248), t.raised = rgb(255, 255, 255), t.raised_hi = rgb(232, 232, 228);
    t.line = rgb(214, 214, 209), t.line_strong = rgb(166, 166, 160), t.selected = rgb(200, 200, 194);
    t.text = rgb(20, 20, 20), t.silver = rgb(60, 60, 58), t.dim = rgb(95, 95, 92);
    t.accent_ink = rgb(122, 98, 0);        // the yellow itself cannot be read on white
    t.accent_hi = rgb(255, 238, 77), t.accent_lo = rgb(230, 206, 0);
    t.chosen = rgb(255, 245, 178);
    t.error = rgb(196, 22, 22), t.error_text = rgb(190, 20, 20);
    t.code_bg = rgb(253, 253, 252), t.keyword = rgb(122, 98, 0), t.string = rgb(72, 72, 70), t.directive = rgb(84, 84, 81), t.comment = rgb(106, 106, 102);
    return t;
}

Theme contrast_theme() {
    Theme t;
    t.bg = t.panel = t.code_bg = rgb(0, 0, 0), t.raised = rgb(14, 14, 14), t.raised_hi = rgb(34, 34, 34);
    t.line = rgb(120, 120, 120), t.line_strong = rgb(190, 190, 190), t.selected = rgb(82, 82, 82);
    t.text = rgb(255, 255, 255), t.silver = rgb(240, 240, 240), t.dim = rgb(208, 208, 208);
    t.on_accent = rgb(0, 0, 0), t.chosen = rgb(64, 58, 0);
    t.error = rgb(255, 96, 96), t.error_text = rgb(255, 130, 130);
    t.string = rgb(225, 225, 225), t.directive = rgb(210, 210, 210), t.comment = rgb(190, 190, 190);
    return t;
}

// The levels keep their meaning in every theme: only the shades change, dark ones on a light
// background. The second sets stay apart for who does not see red or green well: chosen by
// computing the distances as such an eye has them (the accent's included).
void set_levels(Theme& t, bool strong, bool color_blind) {
    if (t.light) {
        t.levels = {rgb(29, 119, 71), rgb(75, 86, 0), rgb(153, 89, 7), rgb(108, 4, 164), rgb(170, 17, 28)};
        t.follow = rgb(34, 90, 155);
        t.parts = {rgb(76, 96, 176), rgb(58, 122, 58), rgb(150, 96, 64), rgb(96, 106, 126)};
        if (color_blind) {
            t.levels = {rgb(15, 104, 192), rgb(20, 74, 68), rgb(123, 55, 2), rgb(198, 5, 128), rgb(103, 1, 8)};
            t.follow = rgb(74, 32, 102);
        }
        return;
    }
    const Theme dark;
    t.levels = dark.levels, t.follow = dark.follow, t.parts = dark.parts;
    if (strong) t.levels = {rgb(90, 224, 136), rgb(196, 224, 80), rgb(255, 178, 64), rgb(204, 160, 255), rgb(255, 116, 116)};
    if (color_blind) {
        t.levels = {rgb(29, 144, 247), rgb(116, 240, 225), rgb(235, 176, 132), rgb(255, 53, 176), rgb(246, 91, 23)};
        t.follow = rgb(193, 176, 255);
    }
}

}  // namespace

Color mix(Color a, Color b, float t) {
    auto one = [&](int i) { return uint32_t(std::lround(float(channel(a, i)) + (float(channel(b, i)) - float(channel(a, i))) * std::clamp(t, 0.0f, 1.0f))); };
    return rgb(one(0), one(1), one(2));
}

double contrast(Color a, Color b) {
    const double x = luminance(a), y = luminance(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

std::string color_text(Color c) {
    char b[8];
    std::snprintf(b, sizeof b, "#%02x%02x%02x", unsigned(channel(c, 0)), unsigned(channel(c, 1)), unsigned(channel(c, 2)));
    return b;
}

std::optional<Color> read_color(const std::string& text) {
    if (text.size() != 7 || text[0] != '#' || text.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos) return std::nullopt;
    const unsigned long v = std::strtoul(text.c_str() + 1, nullptr, 16);
    return rgb(v >> 16 & 0xff, v >> 8 & 0xff, v & 0xff);
}

const std::vector<OwnColor>& own_colors() {
    static const std::vector<OwnColor> all = {{"accent", "Accent", &Theme::accent},   {"background", "Background", &Theme::bg}, {"text", "Text", &Theme::text},
                                              {"keyword", "Code: keywords", &Theme::keyword}, {"string", "Code: strings", &Theme::string}, {"comment", "Code: comments", &Theme::comment}};
    return all;
}

Theme make_theme(const Preferences& p) {
    const bool strong = p.theme == Preferences::Base::Contrast;
    Theme t = p.theme == Preferences::Base::Light ? light_theme() : strong ? contrast_theme() : Theme{};
    auto own = [&](const char* id) -> std::optional<Color> {
        const auto of_theme = p.own.find(p.theme);
        if (of_theme == p.own.end()) return std::nullopt;
        const auto it = of_theme->second.find(id);
        return it == of_theme->second.end() ? std::nullopt : std::optional<Color>(it->second);
    };
    const auto accent = own("accent"), background = own("background"), text = own("text");
    if (background || text) {   // the shades between the two follow
        if (background) t.bg = *background;
        if (text) t.text = *text;
        t.light = luminance(t.bg) > 0.18;   // the middle, as the eye has it
        const Color far = t.light ? rgb(0, 0, 0) : rgb(255, 255, 255);
        if (background) {
            t.panel = mix(t.bg, far, 0.03f), t.raised = mix(t.bg, far, 0.06f), t.raised_hi = mix(t.bg, far, 0.1f), t.code_bg = mix(t.bg, far, 0.012f);
            t.line = mix(t.bg, far, 0.16f), t.line_strong = mix(t.bg, far, strong ? 0.6f : 0.26f), t.selected = mix(t.bg, far, 0.24f);
            t.error_text = readable_on(t.error_text, {t.bg, t.panel, t.raised}, t.light);
        }
        t.silver = mix(t.text, t.bg, 0.17f), t.dim = mix(t.text, t.bg, 0.38f);
        t.string = mix(t.text, t.bg, 0.23f), t.directive = mix(t.text, t.bg, 0.33f), t.comment = mix(t.text, t.bg, 0.42f);
    }
    if (accent) {
        t.accent = *accent;
        t.accent_hi = mix(t.accent, rgb(255, 255, 255), 0.3f), t.accent_lo = mix(t.accent, rgb(0, 0, 0), 0.1f);
        t.on_accent = contrast(t.accent, rgb(15, 15, 15)) >= contrast(t.accent, rgb(255, 255, 255)) ? rgb(15, 15, 15) : rgb(255, 255, 255);
    }
    if (accent || background) {
        t.accent_ink = readable_on(t.accent, {t.bg, t.panel, t.raised, t.raised_hi}, t.light);
        t.keyword = t.accent_ink;
        t.chosen = mix(t.bg, t.accent, t.light ? 0.3f : 0.14f);
    }
    if (auto c = own("keyword")) t.keyword = *c;
    if (auto c = own("string")) t.string = *c;
    if (auto c = own("comment")) t.comment = *c;
    set_levels(t, strong, p.color_blind);
    return t;
}

std::vector<std::string> hard_to_read(const Theme& t) {
    std::vector<std::string> out;
    auto check = [&](const std::string& what, Color ink, std::initializer_list<Color> on, double least = kReadable) {
        double worst = 21;
        for (Color b : on) worst = std::min(worst, contrast(ink, b));
        if (worst >= least) return;
        char b[16];
        std::snprintf(b, sizeof b, "%.1f", worst);
        out.push_back(what + " (contrast " + b + ", " + (least >= kReadable ? "4.5" : "3") + " is the least)");
    };
    check("The text", t.text, {t.bg, t.panel, t.raised});
    check("The text of what is chosen", t.text, {t.selected, t.chosen});
    check("The quieter text", t.dim, {t.bg, t.panel, t.raised});
    check("The keywords in the code", t.keyword, {t.code_bg});
    check("The strings in the code", t.string, {t.code_bg});
    check("The comments in the code", t.comment, {t.code_bg});
    check("What is written on the accent", t.on_accent, {t.accent});
    Color faintest = t.levels[0];
    for (Color c : t.levels)
        if (contrast(c, t.panel) < contrast(faintest, t.panel)) faintest = c;
    check("The colours of the memory levels", faintest, {t.panel, t.raised}, 3);
    return out;
}

// ---- in the file -------------------------------------------------------------------------------

namespace {

const std::pair<Preferences::Base, const char*> kBases[] = {{Preferences::Base::Dark, "dark"}, {Preferences::Base::Light, "light"}, {Preferences::Base::Contrast, "contrast"}};

bool ours(const std::string& key) {
    for (const char* start : {"look.", "editor.", "key.", "layout.", "start."})
        if (key.rfind(start, 0) == 0) return true;
    return false;
}

}  // namespace

Preferences read_preferences(const ConfLines& lines) {
    Preferences p;
    auto text = [&](const std::string& key) {
        auto it = lines.find(key);
        return it == lines.end() ? std::string() : it->second;
    };
    auto yes = [&](const char* key, bool& value) {
        const std::string s = text(key);
        if (s == "yes" || s == "no") value = s == "yes";
    };
    auto number = [&](const char* key, int& value, auto allowed) {
        const std::string s = text(key);
        if (s.empty() || s.size() > 4 || s.find_first_not_of("0123456789") != std::string::npos) return;
        if (const int n = std::atoi(s.c_str()); allowed(n)) value = n;
    };
    for (const auto& [base, name] : kBases)
        if (text("look.theme") == name) p.theme = base;
    yes("look.color-blind", p.color_blind);
    number("look.text-size", p.text_size, [](int n) { return n >= kSmallestText && n <= kLargestText; });
    for (const auto& [base, name] : kBases)
        for (const auto& c : own_colors())
            if (auto color = read_color(text(std::string("look.own.") + name + "." + c.id))) p.own[base][c.id] = *color;
    number("editor.tab-width", p.tab_width, [](int n) { return n == 2 || n == 4 || n == 8; });
    number("editor.line-spacing", p.line_spacing, [](int n) { return n >= 100 && n <= 200; });
    yes("editor.suggest", p.suggest);
    yes("start.menu", p.start_menu);
    yes("editor.folding", p.folding);
    yes("editor.close-brackets", p.close_brackets);
    yes("editor.std-names", p.std_names);
    for (const auto& [key, value] : lines) {
        if (key.rfind("key.", 0) == 0) p.keys[key.substr(4)] = value;
        if (key.rfind("layout.", 0) == 0) {
            char* end = nullptr;
            const float f = std::strtof(value.c_str(), &end);
            if (end && *end == 0 && f > 0.02f && f < 0.98f) p.layout[key.substr(7)] = f;
        }
    }
    return p;
}

void write_preferences(const Preferences& p, ConfLines& lines) {
    std::erase_if(lines, [](const auto& l) { return ours(l.first); });
    const Preferences usual;
    if (p.theme != usual.theme)
        for (const auto& [base, name] : kBases)
            if (p.theme == base) lines["look.theme"] = name;
    auto yes = [&](const char* key, bool value, bool usually) {
        if (value != usually) lines[key] = value ? "yes" : "no";
    };
    auto number = [&](const char* key, int value, int usually) {
        if (value != usually) lines[key] = std::to_string(value);
    };
    yes("look.color-blind", p.color_blind, usual.color_blind);
    number("look.text-size", p.text_size, usual.text_size);
    for (const auto& [base, name] : kBases)
        if (auto it = p.own.find(base); it != p.own.end())
            for (const auto& [id, color] : it->second) lines[std::string("look.own.") + name + "." + id] = color_text(color);
    number("editor.tab-width", p.tab_width, usual.tab_width);
    number("editor.line-spacing", p.line_spacing, usual.line_spacing);
    yes("editor.suggest", p.suggest, usual.suggest);
    yes("start.menu", p.start_menu, usual.start_menu);
    yes("editor.folding", p.folding, usual.folding);
    yes("editor.close-brackets", p.close_brackets, usual.close_brackets);
    yes("editor.std-names", p.std_names, usual.std_names);
    for (const auto& [id, chord] : p.keys) lines["key." + id] = chord;
    for (const auto& [id, f] : p.layout) {
        char b[16];
        std::snprintf(b, sizeof b, "%.4f", double(f));
        lines["layout." + id] = b;
    }
}

fs::path settings_path() {
    const char* config = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    if (config && *config) return fs::path(config) / "heapray" / "studio.conf";
    return home && *home ? fs::path(home) / ".config" / "heapray" / "studio.conf" : fs::path();
}

namespace {
template <class S, class F>
void each_setting(S& s, F f) {
    f("compiler", s.compiler);
    f("flags", s.flags);
    f("record", s.record);
    f("last", s.last);
    f("input", s.input);
    f("arguments", s.arguments);
    f("root", s.root);
    f("recent", s.recent);
    f("welcomed", s.welcomed);
    f("dismissed", s.dismissed);
}

// One line per setting: a line end inside a value is written \\n.
std::string one_line(const std::string& v) {
    std::string out;
    for (char c : v) out += c == '\n' ? "\\n" : c == '\\' ? "\\\\" : std::string(1, c);
    return out;
}
std::string several_lines(const std::string& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == '\\' && i + 1 < v.size() && (v[i + 1] == 'n' || v[i + 1] == '\\')) out += v[++i] == 'n' ? '\n' : '\\';
        else out += v[i];
    }
    return out;
}
}  // namespace

Settings load_settings(const fs::path& path) {
    Settings s;
    std::ifstream f(path);
    for (std::string line; std::getline(f, line);) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#') continue;
        if (line.substr(0, eq).find('.') != std::string::npos) {
            s.more[line.substr(0, eq)] = several_lines(line.substr(eq + 1));
            continue;
        }
        each_setting(s, [&](const char* key, std::string& value) {
            if (line.compare(0, eq, key) == 0) value = several_lines(line.substr(eq + 1));
        });
    }
    return s;
}

bool save_settings(const Settings& s, const fs::path& path) {
    if (path.empty()) return false;
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    // Through a second file: two studios closing together never leave half of one.
    fs::path fresh = path;
    fresh += ".new";
    std::ofstream f(fresh, std::ios::trunc);
    f << "# heapray-studio\n";
    each_setting(s, [&](const char* key, const std::string& value) {
        f << key << "=" << one_line(value) << "\n";
    });
    for (const auto& [key, value] : s.more) f << key << "=" << one_line(value) << "\n";
    f.close();
    if (!f) return false;
    fs::rename(fresh, path, ec);
    return !ec;
}

}  // namespace heapray
