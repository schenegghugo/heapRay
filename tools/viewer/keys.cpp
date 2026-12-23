// The keys of the windows. See keys.hpp.
#include "keys.hpp"

#include <algorithm>
#include <utility>

#include "imgui_internal.h"

namespace viewer {

namespace {

constexpr int kCtrl = ImGuiMod_Ctrl, kShift = ImGuiMod_Shift, kAlt = ImGuiMod_Alt;

struct Bound {
    ImGuiKeyChord chord;
    std::string text;
};
std::vector<Bound>& bound() {
    static std::vector<Bound> all = [] {
        std::vector<Bound> b;
        for (const auto& i : actions()) b.push_back({i.usual, chord_text(i.usual)});
        return b;
    }();
    return all;
}
Bound& bound(Action a) { return bound()[size_t(a)]; }
const ActionInfo& info(Action a) { return actions()[size_t(a)]; }

// How a key is written. ImGui's own names, but for those better known by what is on them.
const std::pair<ImGuiKey, const char*> kNames[] = {
    {ImGuiKey_LeftArrow, "←"}, {ImGuiKey_RightArrow, "→"}, {ImGuiKey_UpArrow, "↑"}, {ImGuiKey_DownArrow, "↓"},
    {ImGuiKey_Comma, ","}, {ImGuiKey_Period, "."}, {ImGuiKey_Semicolon, ";"}, {ImGuiKey_Apostrophe, "'"}, {ImGuiKey_Slash, "/"}, {ImGuiKey_Backslash, "\\"},
    {ImGuiKey_LeftBracket, "["}, {ImGuiKey_RightBracket, "]"}, {ImGuiKey_Minus, "-"}, {ImGuiKey_Equal, "="}, {ImGuiKey_GraveAccent, "`"}};

bool keyboard_key(int k) { return k >= ImGuiKey_NamedKey_BEGIN && k < ImGuiKey_GamepadStart && !(k >= ImGuiKey_LeftCtrl && k <= ImGuiKey_RightSuper); }
bool function_key(ImGuiKey k) { return k >= ImGuiKey_F1 && k <= ImGuiKey_F24; }

bool overlap(Where a, Where b) { return a == b || a == Where::Everywhere || b == Where::Everywhere; }

std::string clash(Action a, ImGuiKeyChord c) {
    for (const auto& other : actions())
        if (other.action != a && overlap(other.where, info(a).where) && bound(other.action).chord == c) return chord_text(c) + " is taken: " + other.what + ".";
    return "";
}

}  // namespace

const std::vector<ActionInfo>& actions() {
    static const std::vector<ActionInfo> all = {
        {Action::Run, "run", "run, and open the Map", Where::Everywhere, ImGuiKey_F5},
        {Action::Check, "check", "check for errors", Where::Everywhere, ImGuiKey_F7},
        {Action::Save, "save", "save", Where::Everywhere, kCtrl | ImGuiKey_S},
        {Action::Open, "open", "open a folder", Where::Everywhere, kCtrl | ImGuiKey_O},
        {Action::Settings, "settings", "settings", Where::Everywhere, kCtrl | ImGuiKey_Comma},
        {Action::Code, "code", "the Code tab", Where::Everywhere, kCtrl | ImGuiKey_1},
        {Action::Map, "map", "the Map tab", Where::Everywhere, kCtrl | ImGuiKey_2},
        {Action::Growth, "growth", "the Growth tab", Where::Everywhere, kCtrl | ImGuiKey_3},
        {Action::Bigger, "bigger", "larger text", Where::Everywhere, kCtrl | ImGuiKey_Equal},
        {Action::Smaller, "smaller", "smaller text", Where::Everywhere, kCtrl | ImGuiKey_Minus},
        {Action::UsualSize, "usual-size", "text at its usual size", Where::Everywhere, kCtrl | ImGuiKey_0},
        {Action::Follow, "follow", "follow the name under the cursor on the Map", Where::Code, ImGuiKey_F8},
        {Action::Measure, "measure", "measure the function under the cursor", Where::Code, kCtrl | ImGuiKey_G},
        {Action::Suggest, "suggest", "what can be written here", Where::Code, kCtrl | ImGuiKey_Space},
        {Action::Definition, "definition", "go to where a name is defined", Where::Code, ImGuiKey_F12},
        {Action::GoBack, "back", "go back from there", Where::Code, kAlt | ImGuiKey_LeftArrow},
        {Action::Fold, "fold", "fold or unfold the block here", Where::Code, kCtrl | kShift | ImGuiKey_LeftBracket},
        {Action::UnfoldAll, "unfold-all", "unfold all", Where::Code, kCtrl | kShift | ImGuiKey_RightBracket},
        {Action::Files, "files", "show or hide the files", Where::Code, kCtrl | ImGuiKey_B},
        {Action::StepOn, "step-on", "the next step", Where::Map, ImGuiKey_RightArrow, true},
        {Action::StepBack, "step-back", "the step before", Where::Map, ImGuiKey_LeftArrow, true},
        {Action::NextSlow, "next-slow", "the next slow access", Where::Map, ImGuiKey_Tab, true},
        {Action::SlowBefore, "slow-before", "the slow access before", Where::Map, kShift | ImGuiKey_Tab, true},
        {Action::Play, "play", "play, pause", Where::Map, ImGuiKey_Space},
        {Action::First, "first", "the first step", Where::Map, ImGuiKey_Home},
        {Action::Last, "last", "the last step", Where::Map, ImGuiKey_End}};
    return all;
}

ImGuiKeyChord chord(Action a) { return bound(a).chord; }
std::string key(Action a) { return bound(a).text; }
const char* key_text(Action a) { return bound(a).text.c_str(); }

bool pressed(Action a) {
    const ImGuiInputFlags flags = info(a).repeat ? ImGuiInputFlags_Repeat : ImGuiInputFlags_None;
    auto hit = [&](ImGuiKeyChord c) { return ImGui::IsKeyChordPressed(c, flags, ImGuiKeyOwner_Any); };
    if (hit(chord(a))) return true;
    // + is written with Shift on some keyboards, and there is one among the digits.
    if (a == Action::Bigger && chord(a) == info(a).usual) return hit(kCtrl | kShift | ImGuiKey_Equal) || hit(kCtrl | ImGuiKey_KeypadAdd);
    if (a == Action::Smaller && chord(a) == info(a).usual) return hit(kCtrl | ImGuiKey_KeypadSubtract);
    return false;
}

std::string chord_text(ImGuiKeyChord c) {
    std::string s;
    if (c & kCtrl) s += "Ctrl+";
    if (c & kShift) s += "Shift+";
    if (c & kAlt) s += "Alt+";
    const ImGuiKey k = ImGuiKey(c & ~ImGuiMod_Mask_);
    for (const auto& [named, name] : kNames)
        if (named == k) return s + name;
    return s + ImGui::GetKeyName(k);
}

std::optional<ImGuiKeyChord> read_chord(const std::string& text) {
    std::string rest = text;
    int mods = 0;
    for (const auto& [name, mod] : {std::pair{"Ctrl+", kCtrl}, std::pair{"Shift+", kShift}, std::pair{"Alt+", kAlt}})
        if (rest.rfind(name, 0) == 0) {
            mods |= mod;
            rest.erase(0, std::string(name).size());
        }
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_GamepadStart; ++k)
        if (keyboard_key(k) && chord_text(k) == rest) return mods | k;
    return std::nullopt;
}

std::string refused(Action a, ImGuiKeyChord c) {
    const ImGuiKey k = ImGuiKey(c & ~ImGuiMod_Mask_);
    const std::string name = chord_text(c);
    if (!keyboard_key(k) || (c & ImGuiMod_Super)) return name + " cannot be used.";
    if (k == ImGuiKey_Escape || k == ImGuiKey_Enter || k == ImGuiKey_KeypadEnter) return name + " is kept for the dialogs.";
    if (info(a).where != Where::Map && !function_key(k)) {
        if (!(c & (kCtrl | kAlt))) return name + " is for writing the program: add Ctrl or Alt.";
        if ((c & kCtrl) && (c & kAlt)) return "Ctrl+Alt writes special characters on many keyboards: take one of the two.";
    }
    return clash(a, c);
}

void set_key(Action a, ImGuiKeyChord c) { bound(a) = {c, chord_text(c)}; }

void set_keys(const std::map<std::string, std::string>& changed) {
    auto usual = [] {
        for (const auto& i : actions()) set_key(i.action, i.usual);
    };
    usual();
    // All of them first: two actions may have exchanged their keys.
    for (const auto& i : actions())
        if (auto it = changed.find(i.id); it != changed.end())
            if (auto c = read_chord(it->second)) set_key(i.action, *c);
    for (const auto& i : actions())
        if (chord(i.action) != i.usual && !refused(i.action, chord(i.action)).empty()) return usual();
}

std::map<std::string, std::string> changed_keys() {
    std::map<std::string, std::string> out;
    for (const auto& i : actions())
        if (chord(i.action) != i.usual) out[i.id] = key(i.action);
    return out;
}

}  // namespace viewer
