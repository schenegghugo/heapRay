// Every key of the windows, in one table: what it does, where, and the key itself, which the user
// may change (File > Settings). The texts on buttons and in messages are made from it.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "imgui.h"

namespace viewer {

enum class Action {
    Run, Check, Save, Open, Settings, Code, Map, Growth, Bigger, Smaller, UsualSize,
    Follow, Measure, Suggest, Definition, GoBack, Fold, UnfoldAll, Files,
    StepOn, StepBack, NextSlow, SlowBefore, Play, First, Last
};
enum class Where { Everywhere, Code, Map };   // Code and Map: only on that tab, so they may share a key

struct ActionInfo {
    Action action;
    const char* id;            // in studio.conf
    const char* what;
    Where where;
    ImGuiKeyChord usual;
    bool repeat = false;       // while the key is held
};
const std::vector<ActionInfo>& actions();

ImGuiKeyChord chord(Action a);
bool pressed(Action a);
std::string key(Action a);              // "Ctrl+S", "←"
const char* key_text(Action a);         // the same, for a ButtonStyle: valid until the keys change

std::string chord_text(ImGuiKeyChord c);
std::optional<ImGuiKeyChord> read_chord(const std::string& text);

// Why `a` cannot have this key; "" if it can.
std::string refused(Action a, ImGuiKeyChord c);
void set_key(Action a, ImGuiKeyChord c);
// As the preferences have them: only the keys that differ from the usual ones. Keys that cannot
// be read, or that clash, give the usual ones.
void set_keys(const std::map<std::string, std::string>& changed);
std::map<std::string, std::string> changed_keys();

}  // namespace viewer
