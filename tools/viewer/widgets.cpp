// heapRay's look and its own widgets. See widgets.hpp and style.hpp.
#include "widgets.hpp"
#include "keys.hpp"
#include "heapray/paths.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <utility>

#include "imgui_internal.h"

namespace viewer {

namespace {

float display_scale = 1, text_scale = 1, chosen_scale = 1;
std::map<std::string, float> panes;   // as dragged
bool panes_changed = false;

// What chosen_scale becomes in this window: everything fits from about 1060 x 660 on.
float fitting() {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    if (size.x <= 0 || size.y <= 0 || chosen_scale <= 1) return chosen_scale;
    const float room = std::min(size.x / 1060, size.y / 660) / display_scale;
    return std::clamp(std::floor(room * 20 + 0.01f) / 20, 1.0f, chosen_scale);
}

void apply_style() {
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    if (the_theme.light) ImGui::StyleColorsLight(&s);
    else ImGui::StyleColorsDark(&s);
    s.WindowRounding = s.ChildRounding = s.FrameRounding = s.PopupRounding = 0;
    s.ScrollbarRounding = s.GrabRounding = s.TabRounding = 0;
    s.WindowBorderSize = s.ChildBorderSize = s.PopupBorderSize = s.FrameBorderSize = s.TabBorderSize = 1;
    s.WindowPadding = ImVec2(12, 10);
    s.FramePadding = ImVec2(10, 6);
    s.ItemSpacing = ImVec2(8, 8);
    s.ScrollbarSize = 12;
    s.GrabMinSize = 12;
    s.FontSizeBase = kBody;

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = v4(kText);
    c[ImGuiCol_TextDisabled] = v4(kDim);
    c[ImGuiCol_WindowBg] = v4(kBg);
    c[ImGuiCol_ChildBg] = v4(kPanel);
    c[ImGuiCol_PopupBg] = v4(kPanel);
    c[ImGuiCol_Border] = v4(kLineStrong);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = v4(kRaised);
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_FrameBgActive] = v4(kRaisedHi);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = v4(kRaised);
    c[ImGuiCol_MenuBarBg] = v4(kBg);
    c[ImGuiCol_ScrollbarBg] = v4(kBg);
    c[ImGuiCol_ScrollbarGrab] = v4(kLineStrong);
    c[ImGuiCol_ScrollbarGrabHovered] = v4(kSilver);
    c[ImGuiCol_ScrollbarGrabActive] = v4(kAccentInk);
    c[ImGuiCol_CheckMark] = v4(kAccentInk);
    c[ImGuiCol_SliderGrab] = v4(kSilver);
    c[ImGuiCol_SliderGrabActive] = v4(kAccentInk);
    c[ImGuiCol_Button] = v4(kRaised);
    c[ImGuiCol_ButtonHovered] = v4(kRaisedHi);
    c[ImGuiCol_ButtonActive] = v4(kSelected);
    c[ImGuiCol_Header] = v4(kChosen);
    c[ImGuiCol_HeaderHovered] = v4(kRaisedHi);
    c[ImGuiCol_HeaderActive] = v4(kSelected);
    c[ImGuiCol_Separator] = v4(kLine);
    c[ImGuiCol_SeparatorHovered] = v4(kSilver);
    c[ImGuiCol_SeparatorActive] = v4(kAccentInk);
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ResizeGripHovered] = v4(kSilver);
    c[ImGuiCol_ResizeGripActive] = v4(kAccentInk);
    c[ImGuiCol_Tab] = v4(kPanel);
    c[ImGuiCol_TabHovered] = v4(kRaisedHi);
    c[ImGuiCol_TabSelected] = v4(kRaisedHi);   // the files' tabs; the three main ones are segments()
    c[ImGuiCol_TabSelectedOverline] = v4(kAccentInk);
    c[ImGuiCol_TabDimmed] = v4(kPanel);
    c[ImGuiCol_TabDimmedSelected] = v4(kRaised);
    c[ImGuiCol_TableHeaderBg] = v4(kRaised);
    c[ImGuiCol_TableBorderStrong] = v4(kLineStrong);
    c[ImGuiCol_TableBorderLight] = v4(kLine);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = v4(kText, 0.03f);
    c[ImGuiCol_TextSelectedBg] = v4(kAccent, 0.30f);
    c[ImGuiCol_NavCursor] = v4(kAccentInk);
    c[ImGuiCol_ModalWindowDimBg] = the_theme.light ? v4(kText, 0.35f) : v4(kBg, 0.75f);

    // Larger text is a display that magnifies more: what is laid out by the scale follows.
    s.ScaleAllSizes(display_scale * text_scale);
    s.FontScaleDpi = display_scale * text_scale;
}

}  // namespace

void use(const heapray::Preferences& p) {
    the_theme = heapray::make_theme(p);
    chosen_scale = float(p.text_size) / 100;
    text_scale = fitting();
    set_keys(p.keys);
    panes = p.layout;
    apply_style();
}

// ---- panes the mouse resizes --------------------------------------------------------------------

float pane(const char* key, float usual) {
    auto it = panes.find(key);
    return it == panes.end() ? usual : it->second;
}

bool layout_changed() { return std::exchange(panes_changed, false); }
const std::map<std::string, float>& layout() { return panes; }
void forget_layout() {
    panes_changed = panes_changed || !panes.empty();
    panes.clear();
}

namespace {
std::map<std::string, std::pair<int, Marked>> marks;   // and the frame they are of
}
void mark(const char* name) { marks[name] = {ImGui::GetFrameCount(), {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()}}; }
std::optional<Marked> marked(const char* name) {
    auto it = marks.find(name);
    if (it == marks.end() || it->second.first != ImGui::GetFrameCount()) return std::nullopt;
    return it->second.second;
}

namespace {

// The handle over [a, b], grown a little so that it is easy to catch. `axes`: 1 across, 2 down.
void handle(const Side* across, const Side* down, ImVec2 a, ImVec2 b) {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImGuiID id = window->GetID((std::string(across ? across->key : "") + "|" + (down ? down->key : "")).c_str());
    const float grow = 3;
    const ImRect bb(ImVec2(a.x - (down && !across ? 0 : grow), a.y - (across && !down ? 0 : grow)), ImVec2(b.x + (down && !across ? 0 : grow), b.y + (across && !down ? 0 : grow)));
    if (!ImGui::ItemAdd(bb, id, nullptr, ImGuiItemFlags_NoNav)) return;
    bool hovered = false, held = false;
    ImGui::ButtonBehavior(bb, id, &hovered, &held, ImGuiButtonFlags_FlattenChildren | ImGuiButtonFlags_PressedOnClick);
    static ImVec2 from;   // the mouse, and the sizes, when the drag started
    static float start_x = 0, start_y = 0;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (ImGui::IsItemActivated()) {
        from = mouse;
        start_x = across ? across->now : 0;
        start_y = down ? down->now : 0;
    }
    if (hovered || held)
        ImGui::SetMouseCursor(across && down ? ImGuiMouseCursor_ResizeAll : across ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
    auto set = [](const Side& s, float start, float moved) {
        const float f = std::clamp(start + moved / s.room, s.lo, s.hi);
        if (std::abs(pane(s.key, -1) - f) > 1e-5f) panes[s.key] = f;
    };
    if (held && ImGui::IsMouseDragging(0, 1)) {   // not a click held still: a double-click must not set it again
        if (across && across->room != 0) set(*across, start_x, mouse.x - from.x);
        if (down && down->room != 0) set(*down, start_y, mouse.y - from.y);
    }
    if (ImGui::IsItemDeactivated()) panes_changed = true;
    if (hovered && ImGui::IsMouseDoubleClicked(0)) {
        for (const Side* s : {across, down})
            if (s) panes.erase(s->key);
        panes_changed = true;
    }
    if (hovered || held) {
        ImDrawList* dl = window->DrawList;
        if (across && down) dl->AddRectFilled(a, b, kAccentInk);
        else if (across) dl->AddLine(ImVec2((a.x + b.x) / 2, a.y), ImVec2((a.x + b.x) / 2, b.y), kAccentInk, 2);
        else dl->AddLine(ImVec2(a.x, (a.y + b.y) / 2), ImVec2(b.x, (a.y + b.y) / 2), kAccentInk, 2);
        if (hovered && !held) ImGui::SetItemTooltip("Drag to resize · double-click: the usual size");
    }
}

}  // namespace

void border(const Side& s, ImVec2 a, ImVec2 b, bool upright) { handle(upright ? &s : nullptr, upright ? nullptr : &s, a, b); }
void corner(const Side& across, const Side& down, ImVec2 a, ImVec2 b) { handle(&across, &down, a, b); }

void set_display_scale(float scale) {
    display_scale = scale;
    text_scale = fitting();
    apply_style();
}

void fit_text() {
    if (const float f = fitting(); f != text_scale) {
        text_scale = f;
        apply_style();
    }
}

int text_size_shown() { return int(std::lround(text_scale * 100)); }

// ---- fonts -----------------------------------------------------------------------------------

namespace {

Fonts the_fonts;

ImFont* try_font(const std::vector<std::string>& paths) {
    for (const auto& p : paths)
        if (std::filesystem::exists(p)) return ImGui::GetIO().Fonts->AddFontFromFileTTF(p.c_str(), kBody);
    return nullptr;
}

}  // namespace

Fonts load_fonts() {
    // The scale of the display is in the style (FontScaleDpi): sizes here are at scale 1.
    const std::string ours = heapray::installed("share/heapray/fonts", HEAPRAY_FONT_DIR);
    std::vector<std::string> regular = {ours + "/IBMPlexMono-Regular.ttf"}, bold = {ours + "/IBMPlexMono-SemiBold.ttf"};
    std::error_code ec;
    if (auto exe = std::filesystem::read_symlink("/proc/self/exe", ec); !ec) {   // installed next to the program
        const std::string beside = (exe.parent_path() / "../share/heapray/fonts").string();
        regular.push_back(beside + "/IBMPlexMono-Regular.ttf");
        bold.push_back(beside + "/IBMPlexMono-SemiBold.ttf");
    }
    for (const std::string r : {"/usr/share/fonts", "/run/host/usr/share/fonts"}) {
        for (const char* dir : {"/ibm-plex-mono-fonts", "/ibm-plex", "/truetype/ibm-plex"}) {
            regular.push_back(r + dir + "/IBMPlexMono-Regular.ttf");
            bold.push_back(r + dir + "/IBMPlexMono-SemiBold.ttf");
        }
        regular.push_back(r + "/adwaita-mono-fonts/AdwaitaMono-Regular.ttf");
        bold.push_back(r + "/adwaita-mono-fonts/AdwaitaMono-Bold.ttf");
        regular.push_back(r + "/google-noto/NotoSansMono-Regular.ttf");
        bold.push_back(r + "/google-noto/NotoSansMono-Bold.ttf");
        regular.push_back(r + "/dejavu-sans-mono-fonts/DejaVuSansMono.ttf");
        bold.push_back(r + "/dejavu-sans-mono-fonts/DejaVuSansMono-Bold.ttf");
    }
    Fonts f;
    f.ui = try_font(regular);
    if (!f.ui) f.ui = ImGui::GetIO().Fonts->AddFontDefault();
    f.bold = try_font(bold);
    if (!f.bold) f.bold = f.ui;
    ImGui::GetIO().FontDefault = f.ui;
    the_fonts = f;
    return f;
}

const Fonts& fonts() { return the_fonts; }

ImVec2 text_size(const std::string& s, float px, bool bold) {
    return (bold ? the_fonts.bold : the_fonts.ui)->CalcTextSizeA(px, FLT_MAX, 0, s.c_str());
}

// ---- icons and lines -------------------------------------------------------------------------

void draw_icon(ImDrawList* dl, Icon icon, ImVec2 c, float s, ImU32 color, ImU32 inside) {
    const float h = s / 2;
    switch (icon) {
    case Icon::None: break;
    case Icon::Play:
    case Icon::Right: dl->AddTriangleFilled(ImVec2(c.x - h * 0.7f, c.y - h), ImVec2(c.x + h, c.y), ImVec2(c.x - h * 0.7f, c.y + h), color); break;
    case Icon::Left: dl->AddTriangleFilled(ImVec2(c.x + h * 0.7f, c.y - h), ImVec2(c.x - h, c.y), ImVec2(c.x + h * 0.7f, c.y + h), color); break;
    case Icon::Down: dl->AddTriangleFilled(ImVec2(c.x - h, c.y - h * 0.6f), ImVec2(c.x + h, c.y - h * 0.6f), ImVec2(c.x, c.y + h * 0.8f), color); break;
    case Icon::Pause:
        dl->AddRectFilled(ImVec2(c.x - h, c.y - h), ImVec2(c.x - h * 0.25f, c.y + h), color);
        dl->AddRectFilled(ImVec2(c.x + h * 0.25f, c.y - h), ImVec2(c.x + h, c.y + h), color);
        break;
    case Icon::Cross:
        dl->AddLine(ImVec2(c.x - h, c.y - h), ImVec2(c.x + h, c.y + h), color, std::max(2.0f, s * 0.2f));
        dl->AddLine(ImVec2(c.x - h, c.y + h), ImVec2(c.x + h, c.y - h), color, std::max(2.0f, s * 0.2f));
        break;
    case Icon::Check: {
        const ImVec2 p[] = {ImVec2(c.x - h, c.y), ImVec2(c.x - h * 0.3f, c.y + h * 0.75f), ImVec2(c.x + h, c.y - h * 0.75f)};
        dl->AddLine(p[0], p[1], color, std::max(2.0f, s * 0.18f));
        dl->AddLine(p[1], p[2], color, std::max(2.0f, s * 0.18f));
        break;
    }
    case Icon::Warning:
        dl->AddTriangleFilled(ImVec2(c.x, c.y - h), ImVec2(c.x + h * 1.1f, c.y + h * 0.9f), ImVec2(c.x - h * 1.1f, c.y + h * 0.9f), color);
        dl->AddLine(ImVec2(c.x, c.y - h * 0.3f), ImVec2(c.x, c.y + h * 0.3f), inside, std::max(1.5f, s * 0.12f));
        dl->AddLine(ImVec2(c.x, c.y + h * 0.48f), ImVec2(c.x, c.y + h * 0.68f), inside, std::max(1.5f, s * 0.12f));
        break;
    case Icon::Square: dl->AddRectFilled(ImVec2(c.x - h, c.y - h), ImVec2(c.x + h, c.y + h), color); break;
    }
}

void dashed_line(ImDrawList* dl, const std::vector<ImVec2>& line, ImU32 color, float thickness, float dash) {
    const float period = dash * 1.6f;
    float along = 0;
    for (size_t i = 0; i + 1 < line.size(); ++i) {
        ImVec2 a = line[i], b = line[i + 1];
        const float len = std::hypot(b.x - a.x, b.y - a.y);
        if (len > 20000) continue;   // far outside the screen
        for (float t = 0; t < len;) {
            float phase = std::fmod(along + t, period), end = std::min(len, t + (phase < dash ? dash - phase : period - phase) + 0.01f);
            if (phase < dash)
                dl->AddLine(ImVec2(a.x + (b.x - a.x) * t / len, a.y + (b.y - a.y) * t / len),
                            ImVec2(a.x + (b.x - a.x) * end / len, a.y + (b.y - a.y) * end / len), color, thickness);
            t = end;
        }
        along += len;
    }
}

void dashed_rect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 color, float thickness, float dash) {
    // Zoomed in, the sides are far outside the screen: draw only what can be seen of them.
    const ImVec2 lo(dl->GetClipRectMin().x - 40, dl->GetClipRectMin().y - 40), hi(dl->GetClipRectMax().x + 40, dl->GetClipRectMax().y + 40);
    a = ImVec2(std::max(a.x, lo.x), std::max(a.y, lo.y));
    b = ImVec2(std::min(b.x, hi.x), std::min(b.y, hi.y));
    if (b.x <= a.x || b.y <= a.y) return;
    dashed_line(dl, {a, ImVec2(b.x, a.y), b, ImVec2(a.x, b.y), a}, color, thickness, dash);
}

void number_box(ImDrawList* dl, ImVec2 at, float side, const std::string& number, ImU32 fill, ImU32 ink, float size) {
    dl->AddRectFilled(at, ImVec2(at.x + side, at.y + side), fill);
    ImVec2 t = text_size(number, size, true);
    dl->AddText(the_fonts.bold, size, ImVec2(at.x + (side - t.x) / 2, at.y + (side - t.y) / 2), ink, number.c_str());
}

// ---- text ------------------------------------------------------------------------------------

namespace {

float layout_flow(const std::vector<Span>& spans, float size, float width, ImDrawList* dl, ImVec2 at) {
    const float px = size * ImGui::GetStyle().FontScaleDpi, line = px * 1.35f;
    struct Piece {
        std::string text;
        const Span* span;
    };
    float x = 0, y = 0;
    std::vector<Piece> word;
    float word_w = 0;
    auto flush = [&] {
        if (word.empty()) return;
        if (x > 0 && x + word_w > width) x = 0, y += line;
        for (const Piece& p : word) {
            ImFont* font = p.span->bold ? the_fonts.bold : the_fonts.ui;
            if (dl) dl->AddText(font, px, ImVec2(at.x + x, at.y + y), ImGui::GetColorU32(p.span->color), p.text.c_str());
            x += font->CalcTextSizeA(px, FLT_MAX, 0, p.text.c_str()).x;
        }
        word.clear();
        word_w = 0;
    };
    const float space = the_fonts.ui->CalcTextSizeA(px, FLT_MAX, 0, " ").x;
    for (const Span& s : spans)
        for (size_t i = 0; i < s.text.size();) {
            if (s.text[i] == ' ') {
                flush();
                if (x > 0) x += space;
                ++i;
            } else if (s.text[i] == '\n') {
                flush();
                x = 0, y += line;
                ++i;
            } else {
                size_t e = std::min(s.text.find_first_of(" \n", i), s.text.size());
                word.push_back({s.text.substr(i, e - i), &s});
                word_w += text_size(word.back().text, px, s.bold).x;
                i = e;
            }
        }
    flush();
    return y + line;
}

}  // namespace

float flow_height(const std::vector<Span>& spans, float size, float width) { return layout_flow(spans, size, width, nullptr, ImVec2()); }

void flow(const std::vector<Span>& spans, float size, float width) {
    if (width <= 0) width = ImGui::GetContentRegionAvail().x;
    float h = layout_flow(spans, size, width, ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos());
    ImGui::Dummy(ImVec2(width, h));
}

void caption(const char* text, ImU32 color) { flow({{text, color}}, kSmall); }
void title(const std::string& text, float size) { flow({{text, kText, true}}, size); }

void section(const char* upper) {
    const float px = kSmall * ImGui::GetStyle().FontScaleDpi;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    draw_icon(dl, Icon::Square, ImVec2(p.x + px * 0.35f, p.y + px * 0.62f), px * 0.6f, kAccentInk);
    dl->AddText(the_fonts.bold, px, ImVec2(p.x + px * 1.1f, p.y), kSilver, upper);
    ImGui::Dummy(ImVec2(px * 1.1f + text_size(upper, px, true).x, px * 1.25f));
}

// ---- buttons and rows --------------------------------------------------------------------------

namespace {

std::string shown(const char* label) {
    std::string s = label;
    return s.substr(0, s.find("##"));
}

}  // namespace

float button_width(const char* label, const ButtonStyle& s) {
    const float em = ImGui::GetFontSize(), px = em * kSmall / kBody;
    float w = text_size(shown(label), em, s.bold).x + em * 1.5f;
    if (s.icon != Icon::None) w += em * 1.2f;
    if (s.after != Icon::None) w += em * 1.1f;
    if (s.key) w += text_size(s.key, px).x + em * 1.1f;
    return w;
}

bool button(const char* label, const ButtonStyle& s) {
    const float em = ImGui::GetFontSize(), px = em * kSmall / kBody;
    ImVec2 size(s.size.x > 0 ? s.size.x : button_width(label, s), s.size.y > 0 ? s.size.y : em * 2.15f);
    const bool primary = s.look == Look::Primary;
    ImU32 ink = primary ? kOnAccent : s.look == Look::Danger ? kErrorText : s.look == Look::Quiet ? kSilver : kText;
    ImGui::PushStyleColor(ImGuiCol_Button, primary ? v4(kAccent) : s.look == Look::Quiet ? ImVec4(0, 0, 0, 0) : v4(kRaised));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, primary ? v4(the_theme.accent_hi) : v4(kRaisedHi));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, primary ? v4(the_theme.accent_lo) : v4(kSelected));
    ImGui::PushStyleColor(ImGuiCol_Border, primary ? v4(kAccentInk) : s.look == Look::Danger ? v4(kError) : s.look == Look::Quiet ? ImVec4(0, 0, 0, 0) : v4(kLineStrong));
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    ImGui::PushID(label);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    bool pressed = ImGui::Button("##b", size);
    ImGui::PopID();
    ImGui::PopItemFlag();
    ImGui::PopStyleColor(4);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ink = ImGui::GetColorU32(ink);   // dimmed when disabled
    float x = at.x + std::max(em * 0.3f, (size.x - button_width(label, s)) / 2 + em * 0.75f);
    const float mid = at.y + size.y / 2;
    dl->PushClipRect(at, ImVec2(at.x + size.x, at.y + size.y), true);
    if (s.icon != Icon::None) {
        draw_icon(dl, s.icon, ImVec2(x + em * 0.4f, mid), em * 0.75f, ink);
        x += em * 1.2f;
    }
    const std::string text = shown(label);
    ImVec2 t = text_size(text, em, s.bold);
    dl->AddText(s.bold ? the_fonts.bold : the_fonts.ui, em, ImVec2(x, mid - t.y / 2), ink, text.c_str());
    x += t.x;
    if (s.key) {
        ImVec2 k = text_size(s.key, px);
        x += em * 0.6f;
        dl->AddRect(ImVec2(x, mid - k.y * 0.62f), ImVec2(x + k.x + em * 0.5f, mid + k.y * 0.62f), ImGui::GetColorU32(primary ? kOnAccent : kDim));
        dl->AddText(the_fonts.ui, px, ImVec2(x + em * 0.25f, mid - k.y / 2), ImGui::GetColorU32(primary ? kOnAccent : kDim), s.key);
        x += k.x + em * 0.5f;
    }
    if (s.after != Icon::None) draw_icon(dl, s.after, ImVec2(x + em * 0.75f, mid), em * 0.6f, ink);
    dl->PopClipRect();
    return pressed;
}

float segments_width(const std::vector<Segment>& all) {
    const float em = ImGui::GetFontSize();
    float w = 0;
    for (const auto& s : all) w += text_size(s.label, em, true).x + em * 1.5f + (s.cross ? em : 0);
    return w;
}

int segments(const char* id, const std::vector<Segment>& all, int current, float height, bool primary) {
    const float em = ImGui::GetFontSize();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + segments_width(all), p.y + height), kBg);
    dl->AddRect(p, ImVec2(p.x + segments_width(all), p.y + height), kLine);
    int clicked = -1;
    ImGui::PushID(id);
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    ImGui::BeginGroup();
    for (int i = 0; i < int(all.size()); ++i) {
        const Segment& s = all[size_t(i)];
        float w = text_size(s.label, em, true).x + em * 1.5f + (s.cross ? em : 0);
        if (i) ImGui::SameLine(0, 0);
        ImVec2 a = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton(s.label, ImVec2(w, height))) clicked = i;
        bool on = i == current;
        if (on) dl->AddRectFilled(ImVec2(a.x + 3, a.y + 3), ImVec2(a.x + w - 3, a.y + height - 3), primary ? kAccent : kSelected);
        else if (ImGui::IsItemHovered()) dl->AddRectFilled(ImVec2(a.x + 3, a.y + 3), ImVec2(a.x + w - 3, a.y + height - 3), kRaisedHi);
        ImVec2 t = text_size(s.label, em, on);
        dl->AddText(on ? the_fonts.bold : the_fonts.ui, em, ImVec2(a.x + em * 0.75f, a.y + (height - t.y) / 2),
                    ImGui::GetColorU32(on ? (primary ? kOnAccent : kText) : kSilver), s.label);
        if (s.cross) draw_icon(dl, Icon::Cross, ImVec2(a.x + w - em * 0.9f, a.y + height / 2), em * 0.5f, on && primary ? kOnAccent : kError);
    }
    ImGui::EndGroup();
    ImGui::PopItemFlag();
    ImGui::PopID();
    return clicked;
}

bool row(const char* label, bool chosen, const std::string& right, ImU32 right_color) {
    const float em = ImGui::GetFontSize(), px = em * kSmall / kBody;
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = em * 1.75f;
    ImGui::PushID(label);
    bool clicked = ImGui::Selectable("##row", chosen, ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_NoAutoClosePopups, ImVec2(w, h - ImGui::GetStyle().ItemSpacing.y));
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float top = p.y - ImGui::GetStyle().ItemSpacing.y / 2;
    if (chosen) dl->AddRectFilled(ImVec2(p.x, top), ImVec2(p.x + 3, top + h), kAccentInk);
    const std::string text = shown(label);
    float rw = right.empty() ? 0 : text_size(right, px).x + em * 0.4f;
    dl->PushClipRect(ImVec2(p.x, top), ImVec2(p.x + w - rw - em * 0.4f, top + h), true);
    dl->AddText(the_fonts.ui, em, ImVec2(p.x + em * 0.6f, top + (h - em) / 2 - 1), ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
    dl->PopClipRect();
    if (!right.empty()) dl->AddText(the_fonts.ui, px, ImVec2(p.x + w - rw, top + (h - px) / 2 - 1), ImGui::GetColorU32(right_color), right.c_str());
    return clicked;
}

bool fold(const char* label, const std::string& note, bool open_at_first) {
    const float em = ImGui::GetFontSize(), px = em * kSmall / kBody;
    ImGuiStorage* store = ImGui::GetStateStorage();
    const ImGuiID id = ImGui::GetID(label);
    bool open = store->GetBool(id, open_at_first);
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, h = em * 1.9f;
    ImGui::PushID(label);
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    if (ImGui::InvisibleButton("##fold", ImVec2(std::max(w, 1.0f), h))) store->SetBool(id, open = !open);
    ImGui::PopItemFlag();
    ImGui::PopID();
    const bool hot = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddLine(p, ImVec2(p.x + w, p.y), kLine);
    draw_icon(dl, open ? Icon::Down : Icon::Right, ImVec2(p.x + em * 0.4f, p.y + h / 2), em * 0.5f, hot ? kAccentInk : kSilver);
    const std::string text = shown(label);
    dl->AddText(the_fonts.ui, em, ImVec2(p.x + em * 1.1f, p.y + (h - em) / 2 - 1), hot ? kText : kSilver, text.c_str());
    if (!note.empty()) {
        float nw = text_size(note, px).x;
        if (em * 1.5f + text_size(text, em).x + nw < w) dl->AddText(the_fonts.ui, px, ImVec2(p.x + w - nw, p.y + (h - px) / 2 - 1), kDim, note.c_str());
    }
    return open;
}

}  // namespace viewer
