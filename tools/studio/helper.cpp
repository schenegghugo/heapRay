// heapray-studio: what the helper noticed (heapray/advice.hpp), beside the code, on the Map and on
// the Growth tab. It explains first; the fix comes on request, and Ctrl+Z undoes it.
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <utility>

#include "studio.hpp"

using namespace heapray;
using namespace viewer;
namespace fs = std::filesystem;

namespace studio {

namespace {

// The lines that differ, as they were and as they become; `first`: the first one, from 0.
struct Changed {
    size_t first = 0;
    std::vector<std::string> before, after;
};
std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> out(1);
    for (char c : text) {
        if (c == '\n') out.emplace_back();
        else out.back() += c;
    }
    return out;
}
Changed changed_lines(const std::string& from, const std::string& to) {
    std::vector<std::string> a = lines_of(from), b = lines_of(to);
    Changed c;
    while (c.first < a.size() && c.first < b.size() && a[c.first] == b[c.first]) ++c.first;
    size_t tail = 0;
    while (tail < a.size() - c.first && tail < b.size() - c.first && a[a.size() - 1 - tail] == b[b.size() - 1 - tail]) ++tail;
    c.before.assign(a.begin() + long(c.first), a.end() - long(tail));
    c.after.assign(b.begin() + long(c.first), b.end() - long(tail));
    return c;
}

std::string trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t");
    return a == std::string::npos ? "" : s.substr(a);
}

std::vector<std::string> files_of(const Finding& f) {
    std::vector<std::string> out;
    for (const Edit& e : f.edits)
        if (std::find(out.begin(), out.end(), e.file) == out.end()) out.push_back(e.file);
    return out;
}

const char* what_it_counts(Finding::Kind k) { return k == Finding::Kind::Copy ? "Copied" : k == Finding::Kind::Grows ? "Moved" : nullptr; }

}  // namespace

Studio::~Studio() {
    tidy_.stop();
    forget_advice();
    std::error_code ec;
    if (!tidy_dir_.empty()) fs::remove_all(tidy_dir_, ec);
}

// Before the replay goes: the search reads it.
void Studio::forget_advice() {
    if (searching_.valid()) searching_.wait();
    searching_ = {};
    findings_.clear();
    gone_.clear();
    open_finding_ = SIZE_MAX;
    advised_ = false;
}

// When a run starts: clang-tidy reads the same files, meanwhile.
void Studio::start_advice(bool whole_program) {
    if (replay_ && !advised_ && !searching_.valid()) search();   // the last run, while what is known of it still holds
    tidy_.stop();
    run_texts_.clear();
    for (const auto* files : {&project_.sources, &project_.headers})
        for (const auto& f : *files) {
            Document d;
            d.path = f;
            std::string text, error;
            if (d.load(text, &error)) run_texts_[f.string()] = text;
        }
    run_record_ = record_;
    run_whole_ = whole_program;
    if (tidy_dir_.empty()) {
        std::string name = (fs::temp_directory_path() / "heapray-tidy-XXXXXX").string();
        if (::mkdtemp(name.data())) tidy_dir_ = name;
    }
    std::vector<std::string> sources;
    for (const auto& f : project_.sources) sources.push_back(f.string());
    if (!tidy_dir_.empty()) tidy_.start(sources, flags_, project_.folder.string(), tidy_dir_);
}

void Studio::update_advice() {
    tidy_.update();
    if (!replay_ || advised_) return;
    if (!searching_.valid()) {
        if (tidy_.state() == Tidy::State::Busy || session_.busy()) return;
        search();
    }
    if (searching_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    found(searching_.get());
}

void Studio::search() {
    AdviceOptions o;
    o.to_its_end = run_whole_ && !session_.crashed();
    o.text = [texts = map_texts_](const std::string& file) {
        auto it = texts.find(file);
        return it == texts.end() ? std::string() : it->second;
    };
    searching_ = std::async(std::launch::async, [replay = replay_.get(), notes = tidy_.notes(), o] { return find_flaws(*replay, notes, o); });
}

void Studio::found(std::vector<Finding> all) {
    advised_ = true;
    dismissed_ = 0;
    findings_.clear();
    for (Finding& f : all) {
        if (("\n" + remembered_.dismissed).find("\n" + f.key() + "\n") != std::string::npos) ++dismissed_;
        else findings_.push_back(std::move(f));
    }
    // What the last change did: the same program, edited, and a flaw that is not there any more.
    const auto program = std::make_pair(project_.path().string(), input_ + "\n" + arguments_ + "\n" + std::to_string(int(run_record_)) + std::to_string(run_whole_));
    gone_.clear();
    if (program == before_.program && !session_.crashed() && before_.texts != map_texts_)
        for (const Finding& old : before_.findings) {
            const bool still = std::any_of(all.begin(), all.end(), [&](const Finding& f) { return f.key() == old.key(); }) ||
                               std::any_of(findings_.begin(), findings_.end(), [&](const Finding& f) { return f.key() == old.key(); });
            if (!still) gone_.push_back(old);
        }
    before_ = {program, map_texts_, findings_};
    open_finding_ = SIZE_MAX;
    show_advice_ = shown_.empty() || !findings_.empty() || !gone_.empty();
    if (view_ && std::any_of(findings_.begin(), findings_.end(), [](const Finding& f) { return f.judgement == Judgement::Avoidable; })) view_->offer_helper();
    mark_errors();
    if (!findings_.empty() && !status_bad_ && !session_.crashed() && view_ && view_->moves() == 0)
        say(recorded(tab_ == Tab::Map) + " The helper noticed " + (findings_.size() == 1 ? "something." : std::to_string(findings_.size()) + " things."), false, [this] { show_finding(0); });
}

void Studio::show_finding(size_t i) {
    if (i >= findings_.size()) return;
    open_finding_ = i;
    fix_shown_ = false;
    show_advice_ = true;
    const fs::path file = findings_[i].file;
    if (run_texts_.count(file.string())) show_file(file, findings_[i].line);
    else tab_ = Tab::Code;
}

// "What to do about it", from a step on the map.
void Studio::show_finding_at(const std::string& file, int line) {
    const bool library = is_system_source(file);   // as in ++ on an atomic: only threads get blamed there
    for (size_t i = 0; i < findings_.size(); ++i)
        if (library ? findings_[i].kind == Finding::Kind::FalseSharing : findings_[i].file == file && findings_[i].line == line) {
            open_finding_ = i;
            fix_shown_ = false;
            if (view_) view_->show_helper();
            return;
        }
    say(advised_ ? "The helper has nothing more to say about this line." : "The helper is still looking. Try again in a moment.");
}

bool Studio::can_apply(const Finding& f) {
    const auto files = files_of(f);
    return !files.empty() && std::all_of(files.begin(), files.end(), [&](const std::string& file) {
        auto it = map_texts_.find(file);
        return it != map_texts_.end() && text_of(file) == it->second;
    });
}

void Studio::apply_fix(const Finding& f) {
    if (!can_apply(f)) return;
    const auto files = files_of(f);
    for (const std::string& file : files) {   // all of them, or none
        std::string text = map_texts_[file];
        if (!apply_edits(text, file, f.edits)) {
            say("This fix does not fit the code any more. Run again (" + key(Action::Run) + ").", true);
            return;
        }
    }
    for (const std::string& file : files) {
        std::string text = map_texts_[file];
        apply_edits(text, file, f.edits);
        if (!show_file(file)) return;
        const Changed c = changed_lines(map_texts_[file], text);
        std::string put;
        for (size_t i = 0; i < c.after.size(); ++i) put += (i ? "\n" : "") + c.after[i];
        const size_t last = c.first + c.before.size() - 1;   // an edit changes a line: there is always one
        if (c.before.empty()) current_->editor.InsertSectionText(TextEditor::DocPos(c.first, 0), put + "\n");
        else current_->editor.ReplaceSectionText(TextEditor::DocPos(c.first, 0), TextEditor::DocPos(last, current_->editor.GetLineText(last).size()), put);
    }
    const int line = f.line;
    show_file(f.file, line);
    say(std::string("Changed") + (files.size() > 1 ? " in " + std::to_string(files.size()) + " files" : "") + ". Ctrl+Z undoes it. Run again (" + key(Action::Run) + ") to compare.", false, [this] { run(); });
}

void Studio::dismiss(size_t i) {
    remembered_.dismissed += findings_[i].key() + "\n";
    while (remembered_.dismissed.size() > 20000) remembered_.dismissed.erase(0, remembered_.dismissed.find('\n') + 1);
    ++dismissed_;
    findings_.erase(findings_.begin() + long(i));
    open_finding_ = SIZE_MAX;
    remember();
    mark_errors();
}

std::string Studio::helper_label() const {
    return advised_ && !findings_.empty() ? "Helper · " + std::to_string(findings_.size()) : "Helper";
}

// One finding. Closed: a line of the list. Open: why, its cost, and the fix on request.
void Studio::draw_finding(size_t i, bool beside_code) {
    const Finding& f = findings_[i];
    const bool open = open_finding_ == i, sure = f.judgement == Judgement::Avoidable;
    const float em = ImGui::GetFontSize(), pad = em * 0.7f, side = em * 1.35f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushID(int(i));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, text_x = pad + side + em * 0.6f, text_w = w - text_x - pad;
    const std::vector<Span> head = {{f.headline + ".", kText, open}};
    const std::string place = (map_texts_.size() > 1 ? fs::path(f.file).filename().string() + ", " : "") + "line " + std::to_string(f.line);
    const std::vector<Span> under = {{place, kAccentInk}, {open || f.cost.empty() ? (sure ? "" : " · it depends") : " · " + f.cost, kDim}};
    const float head_h = flow_height(head, kBody, text_w), under_h = flow_height(under, kSmall, text_w), h = pad * 2 + head_h + under_h + em * 0.15f;

    dl->ChannelsSplit(2);
    dl->ChannelsSetCurrent(1);
    ImGui::SetNextItemAllowOverlap();
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    const bool clicked = ImGui::InvisibleButton("head", ImVec2(w, h));
    ImGui::PopItemFlag();
    const bool hot = ImGui::IsItemHovered();
    if (hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    helper_mark(dl, ImVec2(p.x + pad, p.y + pad), side, sure, em);
    ImGui::SetCursorScreenPos(ImVec2(p.x + text_x, p.y + pad));
    flow(head, kBody, text_w);
    ImGui::SetCursorScreenPos(ImVec2(p.x + text_x, p.y + pad + head_h + em * 0.15f));
    flow(under, kSmall, text_w);
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));

    bool drop = false, apply = false;
    if (open) {
        auto inner = [&] { ImGui::SetCursorPosX(ImGui::GetCursorPosX() + text_x); };
        auto next = [&](float bw) {   // beside the last button if there is room
            ImGui::SameLine();
            if (ImGui::GetCursorScreenPos().x + bw > p.x + w - pad) {
                ImGui::NewLine();
                inner();
            }
        };
        inner();
        flow({{f.why, kSilver}}, kBody, text_w);
        if (!f.cost.empty()) {
            inner();
            flow({{"In this run: ", kDim}, {f.cost, kText, true}}, kBody, text_w);
        }
        if (fix_shown_) {
            inner();
            flow({{f.advice, kText}}, kBody, text_w);
            for (const std::string& file : files_of(f)) {
                std::string text = map_texts_[file];
                if (!apply_edits(text, file, f.edits)) continue;
                const Changed c = changed_lines(map_texts_[file], text);
                for (const auto& [label, lines] : {std::pair{"before", &c.before}, std::pair{"after", &c.after}}) {
                    const bool after = lines == &c.after;
                    for (size_t k = 0; k < std::min<size_t>(lines->size(), 6); ++k) {
                        inner();
                        const ImVec2 at = ImGui::GetCursorScreenPos();
                        const std::string code = trimmed((*lines)[k]);
                        const std::vector<Span> span = {{code, after ? kText : kDim, after}};
                        const float label_w = em * 4, code_w = text_w - label_w - em, ch = flow_height(span, kBody, code_w) + em * 0.5f;
                        dl->AddRectFilled(at, ImVec2(at.x + text_w, at.y + ch), kBg);
                        dl->AddRectFilled(at, ImVec2(at.x + 3, at.y + ch), after ? kAccentInk : kLineStrong);
                        if (k == 0) dl->AddText(fonts().ui, em * kSmall / kBody, ImVec2(at.x + em * 0.6f, at.y + em * 0.3f), after ? kAccentInk : kDim, label);
                        ImGui::SetCursorScreenPos(ImVec2(at.x + label_w, at.y + em * 0.25f));
                        flow(span, kBody, code_w);
                        ImGui::SetCursorScreenPos(ImVec2(p.x, at.y + ch));
                        ImGui::Dummy(ImVec2(0, 0));
                    }
                }
            }
        }
        inner();
        const bool fresh = !session_.busy();
        if (f.has_step() && view_ && !compile_failed_) {
            if (button("Show me on the map", {.look = fix_shown_ || !beside_code ? Look::Normal : Look::Primary})) {
                view_->show_step(f.show);
                tab_ = Tab::Map;
            }
            ImGui::SetItemTooltip("Goes to the first step that it is about");
            next(button_width("Show me the fix"));
        }
        if (!fix_shown_) {
            if (button("Show me the fix", {.look = beside_code ? Look::Normal : Look::Primary})) fix_shown_ = scroll_to_fix_ = true;
        } else if (!f.edits.empty()) {
            const bool can = fresh && can_apply(f);
            ImGui::BeginDisabled(!can);
            apply = button("Apply it", {.look = Look::Primary});
            ImGui::EndDisabled();
            if (!can) ImGui::SetItemTooltip("The code has changed since this run: run it again first");
            else ImGui::SetItemTooltip("Changes the code. Ctrl+Z undoes it.");
        } else if (!beside_code && button("Go to the line")) {
            show_finding(i);
        }
        next(button_width("Leave it", {.look = Look::Quiet}));
        drop = button("Leave it", {.look = Look::Quiet, .bold = false});
        ImGui::SetItemTooltip("Not a problem here: do not mention it again for this program");
        ImGui::Dummy(ImVec2(0, pad * 0.4f));
        if (fix_shown_ && std::exchange(scroll_to_fix_, false)) ImGui::SetScrollHereY(1);
    }
    const float bottom = ImGui::GetCursorScreenPos().y;
    dl->ChannelsSetCurrent(0);
    if (open || hot) dl->AddRectFilled(p, ImVec2(p.x + w, bottom - 1), kRaised);
    if (open) dl->AddRect(p, ImVec2(p.x + w, bottom - 1), sure ? kAccentInk : kLineStrong);
    else dl->AddLine(ImVec2(p.x, bottom - 1), ImVec2(p.x + w, bottom - 1), kLine);
    dl->ChannelsMerge();
    ImGui::Dummy(ImVec2(0, 0));
    ImGui::PopID();

    if (clicked) {
        if (open) open_finding_ = SIZE_MAX;
        else if (beside_code) show_finding(i);
        else open_finding_ = i, fix_shown_ = false;
    }
    if (apply) apply_fix(Finding(f));
    if (drop) dismiss(i);
}

void Studio::draw_helper(bool beside_code) {
    if (!replay_ && !session_.busy()) {
        caption("After a run, it says what is worth a look: copies for nothing, loops against memory order, memory never given back...");
        return;
    }
    if (!advised_) {
        caption(session_.busy() ? "It looks at your program once the run is over." : "Looking at what your program did...");
        return;
    }
    const float em = ImGui::GetFontSize();
    if (map_program_ != project_.path()) caption(("This is about " + map_program_.filename().string() + ", which ran last.").c_str(), kAccentInk);
    else if (map_times_ != times_ || !unsaved_here().empty()) caption("This is about the code as it last ran. Run again (" + key(Action::Run) + ") after a change.", kAccentInk);
    for (const Finding& f : gone_) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        draw_icon(ImGui::GetWindowDrawList(), Icon::Check, ImVec2(p.x + em * 0.6f, p.y + em * 0.62f), em * 0.9f, kText);
        ImGui::SetCursorScreenPos(ImVec2(p.x + em * 1.6f, p.y));
        const char* verb = f.bytes ? what_it_counts(f.kind) : nullptr;
        if (verb) flow({{(f.name.empty() ? "" : f.name + ": ") + std::string(verb) + " before: " + bytes_text(f.bytes) + ". Now: 0.", kText, true}});
        else flow({{"Gone since the last run: ", kText, true}, {f.headline + ".", kSilver}});
    }
    for (size_t i = 0; i < findings_.size(); ++i) draw_finding(i, beside_code);
    if (findings_.empty()) {
        title("Nothing obvious.");
        caption("It looks for copies made for nothing, loops against memory order, vectors that grow step by step, memory never given back, and threads that fight over a line. "
                "It cannot tell if the result is right.", kSilver);
    }
    // What was not checked, so that silence is not taken for praise.
    if (tidy_.state() == Tidy::State::Missing) caption("Checked in part: clang-tidy is not installed (the package clang-tools-extra).");
    else if (tidy_.state() == Tidy::State::Failed) caption("Checked in part: clang-tidy could not read this program.");
    if (run_record_ == Record::OnlyMine) caption("Only your code was recorded: copies and the heap were not checked.");
    else if (session_.crashed()) caption("The program crashed: memory never given back was not checked.");
    if (dismissed_) {
        caption((std::to_string(dismissed_) + " left as " + (dismissed_ == 1 ? "it is" : "they are") + ", as you asked.").c_str());
        if (button("Show again", {.look = Look::Quiet, .bold = false})) {
            std::string kept;
            for (size_t at = 0; at < remembered_.dismissed.size();) {
                const size_t end = std::min(remembered_.dismissed.find('\n', at), remembered_.dismissed.size());
                const std::string key = remembered_.dismissed.substr(at, end - at);
                if (std::none_of(map_texts_.begin(), map_texts_.end(), [&](const auto& t) { return key.find("|" + t.first + "|") != std::string::npos; })) kept += key + "\n";
                at = end + 1;
            }
            remembered_.dismissed = kept;
            remember();
            advised_ = false;   // search again
        }
    }
}

// On the Growth tab: what it noticed inside the measured function, in a line each.
void Studio::draw_helper_notes(const std::string& function) {
    if (!advised_ || map_times_ != times_) return;
    for (size_t i = 0; i < findings_.size(); ++i) {
        const Finding& f = findings_[i];
        if (f.function != function) continue;
        const float em = ImGui::GetFontSize();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float all = ImGui::GetContentRegionAvail().x;
        helper_mark(ImGui::GetWindowDrawList(), ImVec2(p.x, p.y + em * 0.2f), em * 1.35f, f.judgement == Judgement::Avoidable, em);
        ImGui::SetCursorScreenPos(ImVec2(p.x + em * 2, p.y + em * 0.25f));
        ImGui::PushID(int(i));
        const float bw = button_width("See why"), right = p.x + all;
        flow({{"The helper noticed: ", kDim}, {f.headline + ".", kText, true}}, kBody, ImGui::GetContentRegionAvail().x - bw - em);
        ImGui::SameLine();
        ImGui::SetCursorScreenPos(ImVec2(right - bw, p.y));
        if (button("See why")) show_finding(i);
        ImGui::PopID();
    }
}

// Yellow: avoidable. Grey: it depends.
void Studio::helper_mark(ImDrawList* dl, ImVec2 at, float side, bool sure, float size) {
    const ImU32 c = sure ? kAccentInk : kSilver;
    dl->AddRectFilled(at, ImVec2(at.x + side, at.y + side), kBg);
    dl->AddRect(at, ImVec2(at.x + side, at.y + side), c, 0, 2.0f);
    const std::string sign = sure ? "!" : "?";
    const ImVec2 s = text_size(sign, size, true);
    dl->AddText(fonts().bold, size, ImVec2(at.x + (side - s.x) / 2, at.y + (side - size) / 2 - 1), c, sign.c_str());
}

}  // namespace studio
