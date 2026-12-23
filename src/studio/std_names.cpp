// heapRay: the names that `using namespace std;` made known. See heapray/std_names.hpp.
#include "heapray/std_names.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <set>
#include <utility>

#include "heapray/studio.hpp"

namespace heapray {

namespace {

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool word_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

size_t skip_spaces(const std::string& s, size_t i) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return i;
}

// The word at i, if it is exactly this one.
bool word_at(const std::string& s, size_t i, const char* word) {
    const size_t n = std::char_traits<char>::length(word);
    return s.compare(i, n, word) == 0 && (i == 0 || !word_char(s[i - 1])) && (i + n >= s.size() || !word_char(s[i + n]));
}

// The offset of a line (from 1) and a byte column (from 1).
size_t offset_of(const std::string& text, int line, int column) {
    size_t at = 0;
    for (int l = 1; l < line && at != std::string::npos; ++l) {
        at = text.find('\n', at);
        if (at != std::string::npos) ++at;
    }
    return at == std::string::npos ? std::string::npos : at + size_t(column - 1);
}

// The name the message is about: "use of undeclared identifier 'cout'; did you mean ..." gives cout.
std::string unknown_name(const std::string& message) {
    for (const char* start : {"use of undeclared identifier '", "unknown type name '", "no template named '"}) {
        if (message.rfind(start, 0) != 0) continue;
        const size_t from = std::char_traits<char>::length(start), end = message.find('\'', from);
        if (end != std::string::npos) return message.substr(from, end - from);
    }
    return "";
}

}  // namespace

std::vector<UsingStd> find_using_std(const std::string& text) {
    std::vector<UsingStd> out;
    const std::string code = code_only(text);
    for (size_t i = code.find("using"); i != std::string::npos; i = code.find("using", i + 1)) {
        if (!word_at(code, i, "using")) continue;
        size_t at = skip_spaces(code, i + 5);
        if (!word_at(code, at, "namespace")) continue;
        at = skip_spaces(code, at + 9);
        if (code.compare(at, 2, "::") == 0) at = skip_spaces(code, at + 2);
        if (!word_at(code, at, "std")) continue;
        at = skip_spaces(code, at + 3);
        if (at >= code.size() || code[at] != ';') continue;   // std::chrono and the like are not std itself
        out.push_back({i, at + 1 - i, int(std::count(text.begin(), text.begin() + long(i), '\n')) + 1});
    }
    return out;
}

std::string blank_using_std(const std::string& text) {
    std::string out = text;
    for (const UsingStd& u : find_using_std(text))
        for (size_t i = u.offset; i < u.offset + u.length; ++i)
            if (out[i] != '\n') out[i] = ' ';
    return out;
}

std::vector<StdName> std_names_from(const std::string& with, const std::string& without, const std::string& file, const std::string& text) {
    std::set<std::pair<int, int>> wrong_anyway;   // errors with the directive: not its doing
    for (const Diagnostic& d : parse_diagnostics(with))
        if (d.file == file && d.severity == Diagnostic::Severity::Error) wrong_anyway.insert({d.line, d.column});
    std::vector<StdName> out;
    for (const Diagnostic& d : parse_diagnostics(without)) {
        if (d.file != file || d.severity != Diagnostic::Severity::Error || wrong_anyway.count({d.line, d.column})) continue;
        const std::string name = unknown_name(d.message);
        if (name.empty() || d.line < 1 || d.column < 1) continue;
        const size_t at = offset_of(text, d.line, d.column);
        if (at == std::string::npos || !word_at(text, at, name.c_str())) continue;
        if (std::any_of(out.begin(), out.end(), [&](const StdName& n) { return n.line == d.line && n.column == d.column; })) continue;
        out.push_back({d.line, d.column, name});
    }
    std::sort(out.begin(), out.end(), [](const StdName& a, const StdName& b) { return std::pair(a.line, a.column) < std::pair(b.line, b.column); });
    return out;
}

std::string write_std_everywhere(const std::string& text, const std::vector<StdName>& names) {
    struct Change {
        size_t at, length;
        std::string put;
    };
    std::vector<Change> changes;
    for (const StdName& n : names)
        if (const size_t at = offset_of(text, n.line, n.column); at != std::string::npos && word_at(text, at, n.name.c_str())) changes.push_back({at, 0, "std::"});
    for (const UsingStd& u : find_using_std(text)) {
        size_t from = u.offset, to = u.offset + u.length;
        size_t line_start = from == 0 ? std::string::npos : text.rfind('\n', from - 1);
        line_start = line_start == std::string::npos ? 0 : line_start + 1;
        size_t line_end = text.find('\n', to);
        if (line_end == std::string::npos) line_end = text.size();
        auto blank = [&](size_t a, size_t b) { return std::all_of(text.begin() + long(a), text.begin() + long(b), [](char c) { return c == ' ' || c == '\t'; }); };
        if (blank(line_start, from) && blank(to, line_end)) from = line_start, to = std::min(text.size(), line_end + 1);   // the whole line
        changes.push_back({from, to - from, ""});
    }
    std::sort(changes.begin(), changes.end(), [](const Change& a, const Change& b) { return a.at > b.at; });
    std::string out = text;
    for (const Change& c : changes) out.replace(c.at, c.length, c.put);
    return out;
}

// ---- on the side ----------------------------------------------------------------------------------

void StdNameCheck::start(const std::string& text, const std::string& extension, const std::string& flags, const std::string& folder, const std::string& dir) {
    stop();
    names_.clear();
    out_with_.clear();
    out_without_.clear();
    text_ = text;
    file_with_ = dir + "/with-std" + extension;
    file_without_ = dir + "/without-std" + extension;
    for (const auto& [file, content] : {std::pair{file_with_, text}, std::pair{file_without_, blank_using_std(text)}}) {
        std::ofstream o(file, std::ios::binary | std::ios::trunc);
        o << content;
        if (!o) {
            state_ = State::Failed;
            return;
        }
    }
    // From stdin, so both are "<stdin>" in what is said; their #include "..." are looked for in
    // their own folder, as the file's would be.
    std::vector<std::string> argv = {"clang++", "-x", extension == ".c" ? "c" : "c++", "-fsyntax-only", "-ferror-limit=0", "-fno-color-diagnostics",
                                     "-fno-caret-diagnostics", "-fno-diagnostics-show-option", "-w", "-iquote", folder};
    for (const auto& f : language_flags(flags)) argv.push_back(f);
    argv.push_back("-");
    Process::Options o;
    o.cwd = folder;
    o.env = {"LC_ALL=C"};
    std::string error;
    o.stdin_file = file_with_;
    const bool a = with_.start(argv, o, &error);
    o.stdin_file = file_without_;
    const bool b = a && without_.start(argv, o, &error);
    with_done_ = without_done_ = false;
    deadline_ = now() + 30;
    state_ = a && b ? State::Busy : State::Missing;
    if (state_ != State::Busy) stop(), state_ = State::Missing;
}

void StdNameCheck::update() {
    if (state_ != State::Busy) return;
    if (!with_done_) with_done_ = !with_.poll(out_with_);
    if (!without_done_) without_done_ = !without_.poll(out_without_);
    if (!with_done_ || !without_done_) {
        if (now() > deadline_) {
            stop();
            state_ = State::Failed;
        }
        return;
    }
    if (with_.exit_code() == 127 || without_.exit_code() == 127) {
        state_ = State::Missing;
        return;
    }
    names_ = std_names_from(out_with_, out_without_, "<stdin>", text_);
    state_ = State::Done;
}

void StdNameCheck::stop() {
    with_.kill();
    without_.kill();
    state_ = State::Off;
}

}  // namespace heapray
