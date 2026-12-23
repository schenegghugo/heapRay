// heapRay: asking clang-tidy about copies. See heapray/advice.hpp.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "heapray/advice.hpp"
#include "heapray/studio.hpp"

namespace heapray {

namespace {

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct Check {
    const char* name;
    TidyNote::What what;
};
constexpr Check kChecks[] = {
    {"performance-unnecessary-value-param", TidyNote::What::Parameter},
    {"performance-for-range-copy", TidyNote::What::LoopVariable},
    {"performance-unnecessary-copy-initialization", TidyNote::What::Local},
    {"performance-inefficient-vector-operation", TidyNote::What::Reserve},
    {"performance-avoid-endl", TidyNote::What::Endl},
};

// A YAML value as LLVM writes them: plain, 'single' (a quote is doubled), or "double".
std::string scalar(std::string s) {
    const size_t from = s.find_first_not_of(" \t");
    if (from == std::string::npos) return "";
    s.erase(0, from);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\r')) s.pop_back();
    if (s.size() < 2 || (s[0] != '\'' && s[0] != '"') || s.back() != s[0]) return s;
    std::string out;
    for (size_t i = 1; i + 1 < s.size(); ++i) {
        if (s[0] == '\'') {
            out += s[i];
            if (s[i] == '\'') ++i;
        } else if (s[i] == '\\' && i + 2 < s.size()) {
            const char c = s[++i];
            if (c == 'x' && i + 3 < s.size()) {
                out += char(std::stoi(s.substr(i + 1, 2), nullptr, 16));
                i += 2;
            } else {
                out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
            }
        } else {
            out += s[i];
        }
    }
    return out;
}

size_t number(const std::string& s) {
    size_t n = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return SIZE_MAX;
        n = n * 10 + size_t(c - '0');
    }
    return s.empty() ? SIZE_MAX : n;
}

}  // namespace

std::vector<TidyNote> parse_tidy(const std::string& yaml) {
    std::vector<TidyNote> out;
    std::stringstream in(yaml);
    TidyNote note;
    std::string message;
    bool known = false, edits = false;
    auto keep = [&] {
        if (known && note.offset != SIZE_MAX && !note.file.empty()) {
            // The first quoted word is the variable, except where it is a function or std::endl.
            if (note.what == TidyNote::What::Parameter || note.what == TidyNote::What::Local)
                if (size_t a = message.find('\''); a != std::string::npos)
                    if (size_t b = message.find('\'', a + 1); b != std::string::npos) note.name = message.substr(a + 1, b - a - 1);
            // "only copied once: move it" is another lesson, and its fix needs an #include.
            const bool move = message.find("std::move") != std::string::npos || message.find("moving it") != std::string::npos;
            std::erase_if(note.edits, [](const Edit& e) { return e.offset == SIZE_MAX || e.length == SIZE_MAX || e.file.empty(); });
            const bool twice = std::any_of(out.begin(), out.end(), [&](const TidyNote& n) { return n.what == note.what && n.file == note.file && n.offset == note.offset; });
            if (!move && !twice) out.push_back(note);
        }
        known = edits = false;
    };
    for (std::string line; std::getline(in, line);) {
        size_t at = line.find_first_not_of(" -");
        if (at == std::string::npos) continue;
        const size_t colon = line.find(':', at);
        if (colon == std::string::npos) continue;
        const std::string key = line.substr(at, colon - at), value = scalar(line.substr(colon + 1));
        if (key == "DiagnosticName") {
            keep();
            note = TidyNote{};
            note.offset = SIZE_MAX;
            message.clear();
            for (const Check& c : kChecks)
                if (value == c.name) known = true, note.what = c.what;
        } else if (key == "Message" && message.empty()) {
            message = value;
        } else if (key == "Replacements") {
            edits = value != "[]";
        } else if (key == "Notes" || key == "Ranges") {
            edits = false;
        } else if (key == "FilePath") {
            if (edits) note.edits.push_back({value, SIZE_MAX, SIZE_MAX, ""});
            else if (note.file.empty()) note.file = value;
        } else if (key == "FileOffset" && note.offset == SIZE_MAX) {
            note.offset = number(value);
        } else if (edits && !note.edits.empty()) {
            Edit& e = note.edits.back();
            if (key == "Offset") e.offset = number(value);
            else if (key == "Length") e.length = number(value);
            else if (key == "ReplacementText") e.text = value;
        }
    }
    keep();
    return out;
}

void Tidy::start(const std::vector<std::string>& sources, const std::string& flags, const std::string& folder, const std::string& dir) {
    stop();
    notes_.clear();
    output_.clear();
    result_ = dir + "/tidy.yaml";
    std::remove(result_.c_str());   // with nothing to say it writes no file, and the last one would be read again
    std::string checks = "--checks=-*";
    for (const Check& c : kChecks) checks += std::string(",") + c.name;
    std::vector<std::string> argv = {"clang-tidy", "--quiet", "--config={}", checks, "--header-filter=.*", "--export-fixes=" + result_};
    argv.insert(argv.end(), sources.begin(), sources.end());
    argv.push_back("--");
    for (const auto& f : language_flags(flags)) argv.push_back(f);
    argv.push_back("-w");
    Process::Options o;
    o.cwd = folder;
    o.env = {"LC_ALL=C"};
    std::string error;
    deadline_ = now() + 30;
    state_ = process_.start(argv, o, &error) ? State::Busy : State::Missing;
}

void Tidy::update() {
    if (state_ != State::Busy) return;
    if (process_.poll(output_)) {
        if (now() > deadline_) {
            process_.kill();
            state_ = State::Failed;
        }
        return;
    }
    std::ifstream in(result_, std::ios::binary);   // not written when there is nothing to fix
    std::stringstream text;
    if (in) text << in.rdbuf();
    notes_ = parse_tidy(text.str());
    state_ = process_.exit_code() == 0 ? State::Done : process_.exit_code() == 127 ? State::Missing : State::Failed;
}

void Tidy::stop() {
    process_.kill();
    state_ = State::Off;
}

}  // namespace heapray
