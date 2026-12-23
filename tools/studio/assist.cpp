// heapray-studio: help while typing, from clangd (heapray/language.hpp): what fits here, the
// parameters of a call, what a name is, the errors, where it is defined. And folding.
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <utility>

#include "imgui.h"
#include "imgui_internal.h"
#include "studio.hpp"

namespace studio {

using namespace heapray;
using namespace viewer;
namespace fs = std::filesystem;
using DocPos = TextEditor::DocPos;

namespace {

constexpr size_t kListWidth = 62;     // of the suggestions, in characters
constexpr size_t kLabel = kListWidth - 5;   // less its margins and the scrollbar
constexpr size_t kErrorLine = 1;      // the kinds of underlining
constexpr size_t kStdLine = 2;

bool starts(char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }
size_t length(const std::string& s) { return size_t(std::count_if(s.begin(), s.end(), starts)); }
std::string cut(const std::string& s, size_t most) {
    if (length(s) <= most) return s;
    size_t i = 0;
    for (size_t n = 0; i < s.size(); ++i)
        if (starts(s[i]) && n++ == most - 1) break;
    return s.substr(0, i) + "…";
}

// The library names its parameters __x, to stay out of your way: here, x reads better.
std::string plain(std::string s) {
    for (size_t at = 0; (at = s.find("__", at)) != std::string::npos;) {
        const bool name = (at == 0 || !(std::isalnum(static_cast<unsigned char>(s[at - 1])) || s[at - 1] == '_')) && at + 2 < s.size() && std::isalpha(static_cast<unsigned char>(s[at + 2]));
        if (name) s.erase(at, 2);
        else at += 2;
    }
    return s;
}

std::string label_of(const Suggestion& s) {
    const std::string type = cut(plain(s.type), 24), left = cut(s.name + plain(s.parameters), kLabel - (type.empty() ? 0 : length(type) + 2));
    return type.empty() ? left : left + std::string(kLabel - length(left) - length(type), ' ') + type;
}

TextPlace place(DocPos p) { return {p.line, p.index}; }

// What clangd says of a name, in fewer words: how it is written, what it is, its size.
struct About {
    std::string code, notes;
};
About read_about(const std::string& text) {
    About a;
    std::vector<std::string> parts;
    for (size_t at = 0; at <= text.size();) {
        const size_t end = std::min(text.find("\n\n", at), text.size());
        parts.push_back(text.substr(at, end - at));
        at = end + 2;
    }
    if (parts.empty() || parts[0].empty()) return a;
    auto note = [&](const std::string& s) { a.notes += (a.notes.empty() ? "" : "\n") + s; };
    std::string first = parts[0].substr(0, parts[0].find('\n'));
    for (const auto& [theirs, ours] : {std::pair{"instance-method ", "member function "}, std::pair{"static-method ", "static member function "}, std::pair{"param ", "parameter "}, std::pair{"field ", "member "}})
        if (first.rfind(theirs, 0) == 0) first = ours + first.substr(std::string(theirs).size());
    note(plain(first));
    for (size_t i = 1; i + 1 < parts.size(); ++i)
        for (size_t at = 0; at < parts[i].size();) {
            const size_t end = std::min(parts[i].find('\n', at), parts[i].size());
            const std::string line = parts[i].substr(at, end - at);
            at = end + 1;
            if (line.rfind("Size: ", 0) == 0 || line.rfind("Value = ", 0) == 0 || line.rfind("provided by ", 0) == 0) note(line.substr(0, 90));
        }
    if (parts.size() > 1) {
        int lines = 0;
        const std::string& code = parts.back();
        for (size_t at = 0; at < code.size() && lines < 4;) {
            const size_t end = std::min(code.find('\n', at), code.size());
            std::string line = code.substr(at, end - at);
            at = end + 1;
            if (line.rfind("// In ", 0) == 0) continue;
            if (line.rfind("public: ", 0) == 0) line.erase(0, 8);
            a.code += (a.code.empty() ? "" : "\n") + plain(line);
            ++lines;
        }
    }
    return a;
}

// A small window beside the text, which never takes the mouse or the keyboard.
bool begin_note(const char* id, ImVec2 at, ImVec2 pivot) {
    ImGui::SetNextWindowPos(at, ImGuiCond_Always, pivot);
    ImGui::SetNextWindowBgAlpha(1);
    return ImGui::Begin(id, nullptr, ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize |
                                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
}

// As wide as its text needs, up to `most`.
float width_of(const std::vector<Span>& spans, float size, float most) {
    const float px = ImGui::GetFontSize() * size / kBody;
    float line = 0, widest = 0;
    for (const Span& s : spans)
        for (size_t at = 0; at <= s.text.size();) {
            const size_t end = std::min(s.text.find('\n', at), s.text.size());
            line += text_size(s.text.substr(at, end - at), px, s.bold).x;
            widest = std::max(widest, line);
            if (end < s.text.size()) line = 0;
            at = end + 1;
        }
    return std::min(widest + 4, most);
}

}  // namespace

// ---- the language server --------------------------------------------------------------------------

void Studio::update_language() {
    if (tab_ != Tab::Code) return;   // what it says can wait until the code is shown
    if (language_.state() == LanguageServer::State::Off && current_ && current_->cpp) language_.start();
    language_.update();
    for (auto& f : files_) {
        if (!f->cpp || (f->told && f.get() != current_)) continue;
        language_.set_text(f->doc.path.string(), f->editor.GetText(), flags_);
        f->told = true;
    }
    // The headers are read now: the list that could not be given before.
    if (ask_again_ && current_ && current_->doc.path == suggested_for_ && language_.knows(suggested_for_.string())) {
        ask_again_ = false;
        OpenFile* f = current_;
        if (completing())
            language_.suggest(f->doc.path.string(), place(f->editor.GetMainCursorPosition()), [this, path = suggested_for_, word = suggested_word_](std::vector<Suggestion> all) {
                if (OpenFile* g = find(path)) {
                    suggestions_ = std::move(all);
                    offer(*g, nullptr, word);
                }
            });
    }
}

// ---- completion ----------------------------------------------------------------------------------------

static TextEditor::AutoCompleteConfig completion_config(bool while_typing, std::function<void(TextEditor::AutoCompleteState&)> callback) {
    TextEditor::AutoCompleteConfig c;
    c.triggerOnTyping = while_typing;
    c.triggerInStrings = true;             // #include "..."; complete() looks closer
    c.triggerCodePoints = ".>:<\"/";
    c.triggerDelay = std::chrono::milliseconds(120);
    c.noSuggestionsLabel = "Reading the headers...";
    c.suggestionWidth = kListWidth;
    c.callback = std::move(callback);
    return c;
}

void Studio::prepare_editor(OpenFile& f) {
    if (!used_.folding) f.editor.UnfoldAll();
    f.editor.SetLineFoldingEnabled(used_.folding);
    const auto c = completion_config(used_.suggest, [this, &f](TextEditor::AutoCompleteState& s) { complete(f, s); });
    f.editor.SetAutoCompleteConfig(&c);
}

bool Studio::completing() const {
    const auto& open = ImGui::GetCurrentContext()->OpenPopupStack;
    return completion_popup_ && open.Size == 1 && open[0].PopupId == completion_popup_;
}

// Called by the editor when a word begins, or goes on.
void Studio::complete(OpenFile& f, TextEditor::AutoCompleteState& state) {
    completion_popup_ = ImGui::GetID("AutoCompleteContextMenu");
    state.suggestions.clear();
    state.suggestionsPromise = false;
    if (state.inNumber || state.inComment) return;
    const std::string before = f.editor.GetSectionText(DocPos(state.searchTermStart.line, 0), state.searchTermStart), &word = state.searchTerm;
    auto ends = [&](const char* s) { return before.size() >= std::string(s).size() && before.compare(before.size() - std::string(s).size(), std::string::npos, s) == 0; };
    const size_t first = before.find_first_not_of(" \t");
    const bool include = first != std::string::npos && before[first] == '#' && before.find("include", first) != std::string::npos;
    if (include ? before.find_first_of("<\"", first) == std::string::npos : state.inString || (first != std::string::npos && before[first] == '#')) return;
    const bool member = ends(".") || ends("->") || ends("::");
    if (!include && word.empty()) {
        if (ends(".") && before.size() > 1 && std::isdigit(static_cast<unsigned char>(before[before.size() - 2]))) {   // 3.
            size_t i = before.size() - 1;
            while (i > 0 && (std::isalnum(static_cast<unsigned char>(before[i - 1])) || before[i - 1] == '_')) --i;
            if (std::isdigit(static_cast<unsigned char>(before[i]))) return;
        }
        if (!member && !before.empty() && std::string_view(".>:<\"/").find(before.back()) != std::string_view::npos) return;   // a < b
    }
    if (!word.empty() && std::isdigit(static_cast<unsigned char>(word[0]))) return;

    const std::string path = f.doc.path.string();
    if (suggested_for_ != f.doc.path || suggested_at_ != state.searchTermStart) suggestions_.clear();   // another word
    suggested_for_ = f.doc.path;
    suggested_at_ = state.searchTermStart;
    suggested_word_ = word;
    ask_again_ = false;

    const auto s = language_.state();
    const bool works = s == LanguageServer::State::Ready || s == LanguageServer::State::Busy;
    auto words = [this] {
        std::vector<std::string> texts;
        for (const auto& o : files_) texts.push_back(o->editor.GetText());
        return words_of(texts);
    };
    if (suggestions_.empty() && !member && !include && (!works || !language_.knows(path))) suggestions_ = words();
    if (!works && !std::exchange(told_missing_, true))
        say(s == LanguageServer::State::Missing ? "clangd is not installed (the package clang-tools-extra): only words already in your files are suggested."
                                                : "clangd stopped twice: only words already in your files are suggested. Reopen the studio to try again.");
    if (works) {
        language_.set_text(path, f.editor.GetText(), flags_);
        state.suggestionsPromise = true;   // what it answers comes later: see below
        language_.suggest(path, place(state.searchTermEnd), [this, path, word](std::vector<Suggestion> all) {
            OpenFile* g = find(path);
            if (!g) return;
            if (all.empty() && !language_.knows(path)) {
                ask_again_ = true;
                return;
            }
            suggestions_ = std::move(all);
            offer(*g, nullptr, word);
        });
    }
    offer(f, &state, word);
}

// Shows the suggestions that fit `word`. With a state: from within the editor's callback.
void Studio::offer(OpenFile& f, TextEditor::AutoCompleteState* state, const std::string& word) {
    std::vector<Suggestion> fit = choose(suggestions_, word);
    // The word is complete: no list, so that Enter starts a new line and does not choose from it.
    const bool done = !word.empty() && std::any_of(fit.begin(), fit.end(), [&](const Suggestion& s) { return s.name == word; });
    std::vector<std::string> names, labels;
    if (!done)
        for (const auto& s : fit) {
            std::string name = s.name;
            if (!name.empty() && (name.back() == '>' || name.back() == '"') && name.find('<') == std::string::npos) {   // a header: is it closed already?
                const DocPos end = f.editor.FindWordEnd(f.editor.GetMainCursorPosition());
                if (f.editor.GetCodePoint(f.editor.GetMainCursorPosition()) == ImWchar(name.back()) || f.editor.GetCodePoint(end) == ImWchar(name.back())) name.pop_back();
            }
            names.push_back(name);
            labels.push_back(label_of(s));
        }
    if (state) {
        if (done) state->suggestionsPromise = false;
        state->suggestions = names;
        state->labels = labels;
        if (done && language_.state() == LanguageServer::State::Ready) language_.suggest(f.doc.path.string(), place(f.editor.GetMainCursorPosition()), [](auto) {});   // the answer is not wanted any more
    } else if (!names.empty()) {
        f.editor.SetAutoCompleteSuggestions(names, labels);
    } else {
        const auto c = completion_config(used_.suggest, [this, &f](TextEditor::AutoCompleteState& s) { complete(f, s); });
        f.editor.SetAutoCompleteConfig(&c);   // the editor has no other way to close its list
    }
}

// ---- errors, calls, names ---------------------------------------------------------------------------------

// The errors, underlined once the typing pauses: half a line is always wrong.
void Studio::underline(OpenFile& f) {
    if (f.underlined || ImGui::GetTime() - f.changed_at < 0.8) return;
    const auto* problems = language_.problems(f.doc.path.string());
    if (!problems) return;
    f.underlined = true;
    f.editor.ClearSquiggles(kErrorLine);
    for (const CodeProblem& p : *problems) {
        DocPos a(p.from.line, p.from.column), z(p.to.line, p.to.column);
        if (a.line >= f.editor.GetLineCount()) continue;
        const size_t end = f.editor.GetLineCodePoints(a.line).size();
        if (z.line != a.line) z = DocPos(a.line, end);
        z.index = std::min(z.index, end);
        if (a.index >= z.index) {   // after the last character: what is missing has no place of its own
            if (end == 0) continue;
            a.index = std::min(a.index, end) ? std::min(a.index, end) - 1 : 0;
            z.index = a.index + 1;
        }
        const std::string hint = hint_for(p.message);
        f.editor.AddSquiggle(a, z, kErrorLine, kErrorText, (hint.empty() ? "" : hint + "\n") + p.message);
    }
}

// The names that only `using namespace std;` makes known (heapray/std_names.hpp), once the typing
// pauses: a yellow line says their full name.
void Studio::mark_std_names(OpenFile& f) {
    if (std_file_ == &f) {
        std_check_.update();
        if (std_check_.state() == StdNameCheck::State::Busy) return;
        std_file_ = nullptr;
        if (std_check_.state() == StdNameCheck::State::Done && std_check_.text() == f.editor.GetText() && preferences_.std_names) {
            f.std_marks.clear();
            f.editor.ClearSquiggles(kStdLine);
            const auto* problems = language_.problems(f.doc.path.string());
            for (const StdName& n : std_check_.names()) {
                const size_t line = size_t(n.line - 1);
                if (line >= f.editor.GetLineCount()) continue;
                const std::string text = f.editor.GetLineText(line);
                const size_t bytes = std::min(text.size(), size_t(n.column - 1));
                const size_t from = length(text.substr(0, bytes)), to = from + length(n.name);
                const bool wrong = problems && std::any_of(problems->begin(), problems->end(), [&](const CodeProblem& p) {
                    return size_t(p.from.line) == line && size_t(p.from.column) < to && size_t(p.to.column) > from;
                });
                if (wrong) continue;   // a real mistake: its red line says more
                f.std_marks.push_back({line, from, to, n.column, n.name});
                f.editor.AddSquiggle(DocPos(line, from), DocPos(line, to), kStdLine, kAccentInk,
                                     n.name + " comes from the standard library: its full name is std::" + n.name +
                                         ".\nusing namespace std; lets you leave out std::. Handy, but in bigger programs it can clash with your own names.\nRight-click to write std::" + n.name + ".");
            }
        }
    }
    const bool wanted = preferences_.std_names && !f.editor.IsReadOnlyEnabled();
    if (!wanted) {
        if (!f.std_marks.empty() || !f.std_text.empty()) f.editor.ClearSquiggles(kStdLine), f.std_marks.clear(), f.std_text.clear();
        return;
    }
    if (std_file_ || ImGui::GetTime() - f.changed_at < 0.8) return;
    const std::string text = f.editor.GetText();
    if (text == f.std_text) return;
    f.std_text = text;
    f.std_marks.clear();
    f.editor.ClearSquiggles(kStdLine);   // they would sit on the wrong letters meanwhile
    if (find_using_std(text).empty()) return;
    if (tidy_dir_.empty()) {
        std::string name = (fs::temp_directory_path() / "heapray-tidy-XXXXXX").string();
        if (::mkdtemp(name.data())) tidy_dir_ = name;
    }
    if (tidy_dir_.empty()) return;
    const std::string extension = f.doc.path.extension() == ".c" ? ".c" : ".cpp";
    std_check_.start(text, extension, flags_, f.doc.path.parent_path().string(), tidy_dir_);
    if (std_check_.state() == StdNameCheck::State::Busy) std_file_ = &f;
}

const Studio::OpenFile::StdMark* Studio::std_mark_at(OpenFile& f, DocPos at) {
    if (f.std_marks.empty() || f.editor.GetText() != f.std_text) return nullptr;
    for (const auto& m : f.std_marks)
        if (m.line == at.line && at.index >= m.from && at.index <= m.to) return &m;
    return nullptr;
}

// std:: before one name, or before all of them and without the directive: one step for Ctrl+Z.
void Studio::write_std(OpenFile& f, const OpenFile::StdMark* only) {
    if (only) {
        const std::string name = only->name;
        f.editor.InsertSectionText(DocPos(only->line, only->from), "std::");
        say("Now it says where " + name + " comes from: std::" + name + ".");
        return;
    }
    std::vector<StdName> names;
    for (const auto& m : f.std_marks) names.push_back({int(m.line) + 1, m.column, m.name});
    const std::string text = f.editor.GetText(), fixed = write_std_everywhere(text, names);
    if (fixed == text) return;
    // Only the lines that change, as the helper's fixes do.
    std::vector<std::string> a(1), b(1);
    for (auto [from, to] : {std::pair{&text, &a}, std::pair{&fixed, &b}})
        for (char c : *from)
            if (c == '\n') to->emplace_back();
            else to->back().push_back(c);
    size_t first = 0, tail = 0;
    while (first < a.size() && first < b.size() && a[first] == b[first]) ++first;
    while (tail < a.size() - first && tail < b.size() - first && a[a.size() - 1 - tail] == b[b.size() - 1 - tail]) ++tail;
    std::string put;
    for (size_t i = first; i < b.size() - tail; ++i) put += (i > first ? "\n" : "") + b[i];
    const size_t last = a.size() - tail;   // one after the last line that changes
    if (last == first) f.editor.InsertSectionText(DocPos(first, 0), put + "\n");
    else if (b.size() - tail == first) f.editor.ReplaceSectionText(DocPos(first, 0), DocPos(last, 0), "");   // lines only go
    else f.editor.ReplaceSectionText(DocPos(first, 0), DocPos(last - 1, f.editor.GetLineText(last - 1).size()), put);
    say("std:: is written everywhere, and using namespace std; is gone. Ctrl+Z undoes it.");
}

// After the editor is drawn, in the rectangle a, z.
void Studio::draw_assist(OpenFile& f, ImVec2 a, ImVec2 z) {
    const float em = ImGui::GetFontSize();
    const std::string path = f.doc.path.string();
    const DocPos cursor = f.editor.GetMainCursorPosition();
    const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) && !completing();
    ImGuiWindow* focused = ImGui::GetCurrentContext()->NavWindow;
    const bool here = focused && focused->ParentWindow == ImGui::GetCurrentWindow();

    // The parameters of the call being written: from its ( or , until the cursor leaves it.
    const std::string line = f.editor.GetLineText(cursor.line);
    if (!here || popup || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        in_call_ = false;
        call_ = {};
    } else if (cursor != call_cursor_ || line != call_before_) {
        const std::string left = f.editor.GetSectionText(DocPos(cursor.line, 0), cursor);
        const bool typed = line != call_before_ && cursor.line == call_cursor_.line && cursor.index > call_cursor_.index && !left.empty() && (left.back() == '(' || left.back() == ',' || (left.size() > 1 && left.compare(left.size() - 2, 2, ", ") == 0));
        if (typed && !in_call_) {
            in_call_ = true;
            call_at_ = cursor;
        }
        if (in_call_) {
            language_.set_text(path, f.editor.GetText(), flags_);
            language_.call_help(path, place(cursor), [this](CallHelp h) {
                in_call_ = !h.text.empty();
                call_ = std::move(h);
            });
        }
        call_cursor_ = cursor;
        call_before_ = line;
    }
    if (in_call_ && !call_.text.empty() && f.editor.IsDocPosVisible(cursor)) {
        const std::string text = call_.text;
        std::vector<Span> spans = {{plain(text.substr(0, call_.from)), kSilver}, {plain(text.substr(call_.from, call_.to - call_.from)), kAccentInk, true}, {plain(text.substr(call_.to)), kSilver}};
        if (call_.others) spans.push_back({"  or " + std::to_string(call_.others) + (call_.others == 1 ? " other way" : " other ways"), kDim});
        ImVec2 at = f.editor.DocPos2ScreenPos(call_at_.line == cursor.line ? call_at_ : DocPos(cursor.line, 0));
        const float w = width_of(spans, kBody, em * 46);
        at.x = std::clamp(at.x, a.x, std::max(a.x, z.x - w - em * 2));
        at.y = f.editor.DocPos2ScreenPos(cursor).y - em * 0.2f;
        if (begin_note("##call", at, ImVec2(0, 1))) {
            flow(spans, kBody, w);
            if (!call_.about.empty()) flow({{call_.about, kDim}}, kSmall, std::max(w, em * 24));
        }
        ImGui::End();
    }

    // What a name is, when the mouse stays on it. Not over an error: that has its own text.
    const ImVec2 mouse = ImGui::GetMousePos();
    const ImGuiWindow* under = ImGui::GetCurrentContext()->HoveredWindow;
    const bool over = under && under->ParentWindow == ImGui::GetCurrentWindow() && mouse.x > a.x && mouse.x < z.x && !popup && !completing() && !ImGui::IsMouseDown(0) && f.editor.IsMousePosOverGlyph(mouse);
    const DocPos on = over ? f.editor.GetDocPosAtMousePos(mouse) : DocPos(SIZE_MAX, 0);
    const bool name = over && !f.editor.GetIdentifier(on).empty();
    const DocPos word = name ? f.editor.FindWordStart(on) : DocPos(SIZE_MAX, 0);
    if (word != hover_at_) {
        hover_at_ = word;
        hover_since_ = ImGui::GetTime();
        hover_asked_ = false;
        hover_text_.clear();
    }
    if (!name || ImGui::GetTime() - hover_since_ < 0.45) return;
    if (std::any_of(f.marks.begin(), f.marks.end(), [&](const OpenFile::Mark& m) { return m.line == word.line; })) return;
    if (std_mark_at(f, on)) return;   // its yellow line's text says more
    if (const auto* problems = language_.problems(path))
        for (const CodeProblem& p : *problems)
            if (p.from.line == word.line && p.from.column <= on.index && on.index <= p.to.column) return;
    if (!std::exchange(hover_asked_, true)) language_.about(path, place(word), [this, word](std::string text) { if (word == hover_at_) hover_text_ = std::move(text); });
    if (hover_text_.empty()) return;
    const About said = read_about(hover_text_);
    const std::vector<Span> code = {{said.code, kText, true}}, notes = {{said.notes, kDim}};
    const float w = std::max(width_of(code, kBody, em * 46), width_of(notes, kSmall, em * 46));
    ImVec2 at = f.editor.DocPos2ScreenPos(word);
    at.x = std::clamp(at.x, a.x, std::max(a.x, z.x - w - em * 2));
    if (begin_note("##about", ImVec2(at.x, at.y - em * 0.2f), ImVec2(0, 1))) {
        if (!said.code.empty()) flow(code, kBody, w);
        flow(notes, kSmall, w);
    }
    ImGui::End();
}

void Studio::go_to_definition() {
    if (!current_) return;
    const std::string name = name_at_cursor();
    if (name.empty()) {
        say("Put the cursor on a name: " + key(Action::Definition) + " goes to where it is defined.");
        return;
    }
    const auto s = language_.state();
    if (s != LanguageServer::State::Ready && s != LanguageServer::State::Busy) {
        say("This needs clangd: install the package clang-tools-extra, then reopen the studio.", true);
        return;
    }
    const fs::path path = current_->doc.path;
    const DocPos from = current_->editor.GetMainCursorPosition();
    language_.set_text(path.string(), current_->editor.GetText(), flags_);
    language_.find_definition(path.string(), place(from), [this, name, path, from](std::vector<Definition> all) {
        if (all.empty()) {
            say(language_.knows(path.string()) ? "No definition of " + name + " was found." : "Still reading the headers: try " + key(Action::Definition) + " again in a moment.");
            return;
        }
        const Definition& d = all.front();
        if (d.file == path.string() && d.at.line == from.line) {
            say("This is where " + name + " is defined.");
            return;
        }
        if (!show_file(d.file)) return;
        back_.emplace_back(path, from);
        current_->editor.SetCursor(DocPos(d.at.line, d.at.column));
        current_->editor.SetFocus();
        say(name + " is defined here" + (current_->editor.IsReadOnlyEnabled() ? ", in the library (to read only)" : "") + ". " + key(Action::GoBack) + " goes back.", false, [this] { go_back(); });
    });
}

void Studio::go_back() {
    if (back_.empty()) return;
    const auto [path, at] = back_.back();
    back_.pop_back();
    if (!show_file(path)) return;
    current_->editor.SetCursor(at);
    current_->editor.SetFocus();
}

// ---- folding ---------------------------------------------------------------------------------------------------

void Studio::fold_here() {
    if (!current_) return;
    TextEditor& e = current_->editor;
    const size_t line = e.GetMainCursorPosition().line;
    if (e.IsLineFoldable(line) || e.IsLineFolded(line)) e.ToggleAtLine(line);
    else e.FoldAroundLine(line);
}

void Studio::fold_all(bool fold) {
    if (!current_) return;
    TextEditor& e = current_->editor;
    e.UnfoldAll();
    if (!fold) return;
    const auto& all = current_->functions;
    for (size_t i = 0; i < all.size(); ++i) {   // the { may be on the line after its name
        const size_t from = size_t(all[i].line - 1), end = std::min(i + 1 < all.size() ? size_t(all[i + 1].line - 1) : e.GetLineCount(), from + 8);
        for (size_t l = from; l < end; ++l)
            if (e.GetLineText(l).find('{') != std::string::npos) {
                if (e.IsLineFoldable(l)) e.ToggleAtLine(l);
                break;
            }
    }
}

}  // namespace studio
