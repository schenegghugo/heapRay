// heapray-studio: the Settings window: the look, the editor, the keys. Each change counts at once,
// and is kept in studio.conf.
#include <algorithm>
#include <utility>

#include "imgui.h"
#include "imgui_internal.h"
#include "studio.hpp"

namespace studio {

using namespace heapray;
using namespace viewer;

namespace {

using Base = Preferences::Base;

// A choice, with its name on the left. The same width for all the names.
void name_of(const char* name, float height) {
    const float em = ImGui::GetFontSize();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddText(ImVec2(p.x, p.y + (height - em) / 2 - 1), kText, name);
    ImGui::Dummy(ImVec2(em * 11, height));
    ImGui::SameLine(0, 0);
}

bool yes_or_no(const char* name, bool& value) {
    const float h = ImGui::GetFontSize() * 2;
    name_of(name, h);
    const int c = segments(name, {{"On"}, {"Off"}}, value ? 0 : 1, h, false);
    if (c < 0) return false;
    value = c == 0;
    return true;
}

// What a key does in the editor itself.
const char* editor_does(TextEditor::Function f) {
    using F = TextEditor::Function;
    switch (f) {
    case F::cut: return "cut";
    case F::copy: return "copy";
    case F::paste: return "paste";
    case F::undo: return "undo";
    case F::redo: return "redo";
    case F::selectAll: return "select all";
    case F::openFindReplace: return "find and replace";
    case F::findAll: return "find all";
    case F::toggleComments: return "make the line a comment";
    case F::addNextOccurrence: return "select the next same word";
    case F::indentLines: return "move the lines to the right";
    case F::deindentLines: return "move the lines to the left";
    default: return "move or edit in the code";
    }
}

}  // namespace

// Between two frames: the look of a window being drawn cannot change.
void Studio::use_preferences() {
    used_ = preferences_;
    use(used_);
    for (auto& f : files_) {
        apply_preferences(*f);
        f->changed_at = 0;   // underline again at once
    }
    mark_errors();           // the marks keep the colours they were made with
    const ConfLines before = remembered_.more;
    write_preferences(used_, remembered_.more);
    if (remembered_.more != before && !options_.settings_file.empty()) save_settings(remembered_, options_.settings_file);
}

std::string Studio::key_problem(Action a, ImGuiKeyChord c) const {
    if (std::string why = refused(a, c); !why.empty()) return why;
    if (c == actions()[size_t(a)].usual) return "";
    const Where where = actions()[size_t(a)].where;
    if (where == Where::Map) return "";
    TextEditor::KeyMappings keys;
    keys.setDefaults();
    for (const auto& k : keys) {
        if (k.keychord != c) continue;
        // A key of the editor that the studio has taken by default is free again.
        for (const auto& i : actions())
            if (i.usual == c) return "";
        return chord_text(c) + " is taken: in the editor, " + editor_does(k.function) + ".";
    }
    return "";
}

void Studio::take_key(Action a, ImGuiKeyChord c) {
    key_refused_ = key_problem(a, c);
    if (!key_refused_.empty()) return;
    set_key(a, c);
    preferences_.keys = changed_keys();
    asking_.reset();
}

void Studio::draw_settings() {
    const float em = ImGui::GetFontSize();
    if (std::exchange(open_settings_, false)) {
        asking_.reset();
        key_refused_.clear();
        ImGui::OpenPopup("###settings");
    }
    const ImVec2 screen = ImGui::GetMainViewport()->Size;
    const ImVec2 size(std::min(em * 50, screen.x - em * 2), std::min(em * 36, screen.y - em * 2));
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size);
    // Little dimming: the window behind shows what each choice does.
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0.15f));
    const bool open = ImGui::BeginPopupModal("###settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    if (!open) return;

    // Escape first leaves what is inside: the wait for a key, the choice of a colour, a field.
    const bool escape_closes = !asking_ && !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    const float foot = em * 2.15f + ImGui::GetStyle().ItemSpacing.y;
    const float h = em * 2.1f;
    title("Settings", 19);
    ImGui::SameLine(em * 8);
    if (int c = segments("part", {{"Look"}, {"Editor"}, {"Keys"}}, int(part_), h, true); c >= 0) {
        part_ = SettingsPart(c);
        asking_.reset();
        key_refused_.clear();
    }
    ImGui::BeginChild(part_ == SettingsPart::Look ? "look" : part_ == SettingsPart::Editor ? "editor settings" : "keys", ImVec2(0, -foot), ImGuiChildFlags_Borders);
    if (part_ == SettingsPart::Look) draw_look();
    else if (part_ == SettingsPart::Editor) draw_editor_settings();
    else draw_keys();
    ImGui::EndChild();

    // Back to the defaults, for this part only.
    const Preferences usual;
    Preferences back = preferences_;
    if (part_ == SettingsPart::Look) back.theme = usual.theme, back.color_blind = usual.color_blind, back.text_size = usual.text_size, back.own = usual.own, back.start_menu = usual.start_menu;
    else if (part_ == SettingsPart::Editor) back.tab_width = usual.tab_width, back.suggest = usual.suggest, back.folding = usual.folding, back.close_brackets = usual.close_brackets, back.line_spacing = usual.line_spacing, back.std_names = usual.std_names;
    else back.keys = usual.keys;
    ImGui::BeginDisabled(back == preferences_);
    const char* label = part_ == SettingsPart::Look ? "Usual look" : part_ == SettingsPart::Editor ? "Usual editor" : "Usual keys";
    if (button(label)) {
        preferences_ = back;
        asking_.reset();
        key_refused_.clear();
    }
    ImGui::EndDisabled();
    if (part_ == SettingsPart::Look) {   // the panes, as dragged
        ImGui::SameLine();
        ImGui::BeginDisabled(preferences_.layout.empty());
        if (button("Usual sizes")) preferences_.layout.clear();
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("The panes of every view as they were at first. A double-click on one border does it for that one.");
    }
    const ButtonStyle close{.look = Look::Primary, .key = "Esc"};
    ImGui::SameLine(ImGui::GetContentRegionMax().x - button_width("Close", close));
    if (button("Close", close) || (escape_closes && ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void Studio::draw_look() {
    const float em = ImGui::GetFontSize(), h = em * 2;
    name_of("Theme", h);
    if (int c = segments("theme", {{"Dark"}, {"Light"}, {"High contrast"}}, int(preferences_.theme), h, false); c >= 0) preferences_.theme = Base(c);

    name_of("Text size", h);
    const ButtonStyle step{.size = {h, h}};
    ImGui::BeginDisabled(preferences_.text_size <= kSmallestText);
    if (button("-##text", step)) preferences_.text_size = std::max(kSmallestText, preferences_.text_size - 10);
    ImGui::EndDisabled();
    ImGui::SameLine();
    const std::string now = std::to_string(preferences_.text_size) + "%";
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddText(fonts().bold, em, ImVec2(p.x + (em * 3 - text_size(now, em, true).x) / 2, p.y + (h - em) / 2 - 1), kText, now.c_str());
    ImGui::Dummy(ImVec2(em * 3, h));
    ImGui::SameLine();
    ImGui::BeginDisabled(preferences_.text_size >= kLargestText);
    if (button("+##text", step)) preferences_.text_size = std::min(kLargestText, preferences_.text_size + 10);
    ImGui::EndDisabled();
    ImGui::SameLine(0, em);
    ImGui::AlignTextToFramePadding();
    if (text_size_shown() < preferences_.text_size) ImGui::TextDisabled("%d%% for now: the window has no room for more", text_size_shown());
    else ImGui::TextDisabled("%s and %s, anywhere", key_text(Action::Bigger), key_text(Action::Smaller));

    name_of("Memory levels", h);
    if (int c = segments("levels", {{"Usual"}, {"Colour-blind"}}, preferences_.color_blind ? 1 : 0, h, false); c >= 0) preferences_.color_blind = c == 1;
    ImGui::SameLine(0, em);
    const std::pair<const char*, Level> levels[] = {{"L1", Level::L1}, {"L2", Level::L2}, {"L3", Level::L3}, {"core", Level::OtherCore}, {"RAM", Level::Ram}};
    for (const auto& [name, level] : levels) {
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float w = text_size(name, em, true).x;
        ImGui::GetWindowDrawList()->AddText(fonts().bold, em, ImVec2(at.x, at.y + (h - em) / 2 - 3), level_color(level), name);
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x, at.y + h * 0.78f), ImVec2(at.x + w, at.y + h * 0.78f + 4), level_color(level));
        ImGui::Dummy(ImVec2(w, h));
        ImGui::SameLine(0, em * 0.7f);
    }
    ImGui::NewLine();
    caption("One colour for each level, on the map, the timeline and in the text. They keep their meaning in every theme.");

    yes_or_no("Start menu", preferences_.start_menu);
    ImGui::SameLine(0, em);
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("when heapRay opens; always in Help");

    ImGui::Dummy(ImVec2(0, em * 0.2f));
    const char* const names[] = {"dark", "light", "high contrast"};
    title("Your own colours, for the " + std::string(names[int(preferences_.theme)]) + " theme");
    auto& own = preferences_.own[preferences_.theme];
    const Theme t = make_theme(preferences_);
    const float column = (ImGui::GetContentRegionAvail().x - em) / 2;
    int i = 0;
    for (const auto& c : own_colors()) {
        if (i++ % 2) ImGui::SameLine(column + em);
        ImGui::BeginGroup();
        const float row_h = ImGui::GetFrameHeight();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddText(ImVec2(at.x, at.y + (row_h - em) / 2 - 1), kText, c.name);
        ImGui::Dummy(ImVec2(em * 8.6f, row_h));
        ImGui::SameLine(0, 0);
        ImVec4 v = v4(t.*c.where);
        ImGui::PushID(c.id);
        ImGui::SetNextItemWidth(em * 6.5f);
        if (ImGui::ColorEdit3("##color", &v.x, ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_InputRGB | ImGuiColorEditFlags_NoOptions | ImGuiColorEditFlags_NoDragDrop))
            own[c.id] = ImGui::ColorConvertFloat4ToU32(v) | 0xff000000u;
        if (own.count(c.id)) {
            ImGui::SameLine(0, em * 0.3f);
            if (button("##back", {.look = Look::Quiet, .icon = Icon::Cross, .size = {em * 1.6f, row_h}})) own.erase(c.id);
            ImGui::SetItemTooltip("The theme's own colour again");
        }
        ImGui::PopID();
        ImGui::EndGroup();
    }
    if (own.empty()) preferences_.own.erase(preferences_.theme);
    if (const auto hard = hard_to_read(t); !hard.empty()) {
        std::vector<Span> s = {{"Hard to read: ", kErrorText, true}};
        for (size_t k = 0; k < hard.size(); ++k) s.push_back({hard[k] + (k + 1 < hard.size() ? ". " : "."), kText});
        flow(s, kSmall);
    } else {
        caption("The shades in between follow from these. It says here when something becomes hard to read.");
    }
}

void Studio::draw_editor_settings() {
    const float em = ImGui::GetFontSize(), h = em * 2;
    yes_or_no("Suggestions", preferences_.suggest);
    caption("The names that fit, while you type. Without it, " + key(Action::Suggest) + " still asks for them.");
    yes_or_no("Close brackets", preferences_.close_brackets);
    caption("Typing ( [ { or \" writes the closing one too.");
    yes_or_no("Folding", preferences_.folding);
    caption("The arrows beside the line numbers, which fold functions, loops and blocks.");
    yes_or_no("Names from std", preferences_.std_names);
    caption("With using namespace std;, a yellow line under cout, vector... says that their full name is std::cout, std::vector.");

    name_of("Tab", h);
    const int widths[] = {2, 4, 8};
    const int tab = int(std::find(std::begin(widths), std::end(widths), preferences_.tab_width) - std::begin(widths));
    if (int c = segments("tab", {{"2 spaces"}, {"4"}, {"8"}}, tab, h, false); c >= 0) preferences_.tab_width = widths[c];

    name_of("Lines", h);
    const int spacings[] = {100, 120, 150};
    const int spacing = int(std::find(std::begin(spacings), std::end(spacings), preferences_.line_spacing) - std::begin(spacings));
    if (int c = segments("spacing", {{"Close together"}, {"Usual"}, {"Far apart"}}, spacing, h, false); c >= 0) preferences_.line_spacing = spacings[c];
}

void Studio::draw_keys() {
    const float em = ImGui::GetFontSize(), h = em * 1.9f;
    if (asking_) {
        // The next key is the answer, whatever it usually does here.
        const ImGuiIO& io = ImGui::GetIO();
        for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_GamepadStart; ++k) {
            if (k >= ImGuiKey_LeftCtrl && k <= ImGuiKey_RightSuper) continue;
            ImGui::SetKeyOwner(ImGuiKey(k), ImGui::GetID("asking"));
            if (!asking_ || !ImGui::IsKeyPressed(ImGuiKey(k), false)) continue;
            if (k == ImGuiKey_Escape) {
                asking_.reset();
                key_refused_.clear();
                ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("asking"));
            } else {
                take_key(*asking_, io.KeyMods | k);
            }
        }
    }
    const std::optional<Action> was_asking = asking_;
    if (key_refused_.empty()) caption("Click a key, then press the new one. Enter and Esc are kept for the dialogs; Esc on the Map goes back to the whole computer.");
    else flow({{key_refused_, kErrorText, true}, {" Press another key, or Esc to leave it as it is.", kSilver}}, kSmall);
    ImGui::BeginChild("list");
    const std::pair<Where, const char*> parts[] = {{Where::Everywhere, "Everywhere"}, {Where::Code, "On the Code tab"}, {Where::Map, "On the Map tab"}};
    for (const auto& [where, name] : parts) {
        title(name);
        for (const auto& a : actions()) {
            if (a.where != where) continue;
            ImGui::PushID(a.id);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + em * 0.6f, p.y + (h - em) / 2 - 1), kSilver, a.what);
            ImGui::Dummy(ImVec2(em * 25, h));
            ImGui::SameLine(0, 0);
            const bool asked = was_asking == a.action;
            const std::string shown = (asked ? std::string("press a key") : key(a.action)) + "##key";
            if (button(shown.c_str(), {.look = asked ? Look::Primary : Look::Normal, .size = {em * 10, h}, .bold = asked})) {
                asking_ = asked ? std::nullopt : std::optional(a.action);
                key_refused_.clear();
            }
            if (chord(a.action) != a.usual) {
                ImGui::SameLine(0, em * 0.3f);
                if (button("##usual", {.look = Look::Quiet, .icon = Icon::Cross, .size = {em * 1.6f, h}})) take_key(a.action, a.usual);
                ImGui::SetItemTooltip("%s again", chord_text(a.usual).c_str());
            }
            ImGui::PopID();
        }
        ImGui::Dummy(ImVec2(0, em * 0.4f));
    }
    ImGui::EndChild();
}

}  // namespace studio
