// What the user chose of the look and the keys (the Settings window), and the colours that follow
// from it. No GUI here: heapray-view and heapray-studio read the same choices, from studio.conf.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace heapray {

using Color = uint32_t;   // red in the low byte, then green, blue, alpha: as Dear ImGui has them
constexpr Color rgb(uint32_t r, uint32_t g, uint32_t b) { return 0xff000000u | b << 16 | g << 8 | r; }
Color mix(Color a, Color b, float t);      // t = 0: a, 1: b
double contrast(Color a, Color b);         // 1 to 21, as WCAG counts it
constexpr double kReadable = 4.5;          // the least contrast for text
std::string color_text(Color c);           // "#ffe500"
std::optional<Color> read_color(const std::string& text);

// Every colour the windows use. The values here are the dark theme.
struct Theme {
    Color bg = rgb(15, 15, 15), panel = rgb(22, 22, 22), raised = rgb(30, 30, 30), raised_hi = rgb(38, 38, 38);
    Color line = rgb(51, 51, 51), line_strong = rgb(74, 74, 74);
    Color selected = rgb(74, 74, 74);      // behind the text of what is chosen or pressed, in grey
    Color text = rgb(242, 242, 242), silver = rgb(204, 204, 204), dim = rgb(143, 143, 143);
    Color accent = rgb(255, 229, 0);       // filled, with on_accent written on it
    Color accent_ink = rgb(255, 229, 0);   // the same, for text and thin lines: readable on the background
    Color accent_hi = rgb(255, 238, 77), accent_lo = rgb(230, 206, 0), on_accent = rgb(15, 15, 15);
    Color chosen = rgb(46, 42, 0);         // the row or line that is current
    Color error = rgb(255, 45, 45), error_text = rgb(255, 92, 92);
    Color follow = rgb(80, 190, 255);      // the followed variable
    std::array<Color, 5> levels = {rgb(72, 190, 112), rgb(178, 204, 64), rgb(242, 162, 48), rgb(176, 120, 240), rgb(240, 82, 82)};   // L1, L2, L3, another core, RAM
    std::array<Color, 4> parts = {rgb(104, 124, 200), rgb(104, 168, 104), rgb(176, 128, 100), rgb(112, 124, 146)};                  // stack, heap, code, the rest
    Color code_bg = rgb(18, 18, 18), keyword = rgb(255, 229, 0), string = rgb(190, 190, 190), directive = rgb(168, 168, 168), comment = rgb(134, 134, 134);
    bool light = false;
};

struct Preferences {
    enum class Base { Dark, Light, Contrast };
    Base theme = Base::Dark;
    bool color_blind = false;              // the level colours that stay apart without red or green
    int text_size = 100;                   // %, 80 to 200
    // The user's own colours, in place of the theme's: each theme has its own. Which ones there
    // are: own_colors().
    std::map<Base, std::map<std::string, Color>> own;

    int tab_width = 4;                     // 2, 4 or 8
    bool suggest = true, folding = true, close_brackets = true;
    bool std_names = true;                 // with using namespace std, mark the names that come from it
    int line_spacing = 120;                // %, 100 to 200

    // The sizes of the panes, as dragged: a fraction of the room they share, by name ("map.source").
    // Only those dragged; the others keep their usual size.
    std::map<std::string, float> layout;

    bool start_menu = true;                // heapray-studio opens on it

    std::map<std::string, std::string> keys;   // "run" = "F5": only those changed (tools/viewer/keys.hpp)

    bool operator==(const Preferences&) const = default;
};
constexpr int kSmallestText = 80, kLargestText = 200;

struct OwnColor {
    const char* id;
    const char* name;      // as the window says it
    Color Theme::*where;
};
const std::vector<OwnColor>& own_colors();

Theme make_theme(const Preferences& p);

// What cannot be read well in it, in words; empty: all is fine.
std::vector<std::string> hard_to_read(const Theme& t);

// Their place in studio.conf: lines such as look.theme=light. A value that makes no sense counts
// as not given. write_preferences() leaves the other lines as they are, and writes what differs
// from the defaults.
using ConfLines = std::map<std::string, std::string>;
Preferences read_preferences(const ConfLines& lines);
void write_preferences(const Preferences& p, ConfLines& lines);

// What the studio remembers between sessions.
struct Settings {
    std::string compiler, flags, record, last;   // "" = not set
    std::string input, arguments;                // what the last program was given
    std::string root;                            // the folder of the explorer
    std::string recent;                          // the programs opened before, the last one first, one per line
    std::string welcomed;                        // "yes" once something was run: no introduction any more
    std::string dismissed;                       // what the helper must not say again: Finding::key(), one per line
    ConfLines more;                              // the lines whose name has a dot: the preferences
};
std::filesystem::path settings_path();   // $XDG_CONFIG_HOME/heapray/studio.conf
Settings load_settings(const std::filesystem::path& path);
bool save_settings(const Settings& s, const std::filesystem::path& path);

}  // namespace heapray
