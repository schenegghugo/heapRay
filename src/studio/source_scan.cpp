// heapRay: what the studio reads in the source itself, without a compiler. See heapray/studio.hpp.
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

#include "heapray/studio.hpp"

namespace heapray {

namespace {
bool word_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
}  // namespace

std::string code_only(const std::string& text) {
    std::string out = text;
    auto blank = [&](size_t i) {
        if (out[i] != '\n') out[i] = ' ';
    };
    bool line_start = true;
    for (size_t i = 0; i < text.size();) {
        if (text[i] == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            while (i < text.size() && text[i] != '\n') blank(i++);
        } else if (text[i] == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            size_t end = text.find("*/", i + 2);
            end = end == std::string::npos ? text.size() : end + 2;
            while (i < end) blank(i++);
        } else if (text[i] == 'R' && i + 1 < text.size() && text[i + 1] == '"' && (i == 0 || !word_char(text[i - 1]))) {
            size_t open = text.find('(', i);
            size_t end = open == std::string::npos ? std::string::npos : text.find(")" + text.substr(i + 2, open - i - 2) + "\"", open);
            end = end == std::string::npos ? text.size() : end + (open - i - 2) + 2;
            while (i < end) blank(i++);
        } else if (text[i] == '"' || (text[i] == '\'' && (i == 0 || !word_char(text[i - 1])))) {   // not 1'000
            char quote = text[i];
            blank(i++);
            while (i < text.size() && text[i] != quote && text[i] != '\n') {
                if (text[i] == '\\' && i + 1 < text.size()) blank(i++);
                blank(i++);
            }
            if (i < text.size() && text[i] == quote) blank(i++);
            line_start = false;
        } else if (text[i] == '#' && line_start) {
            while (i < text.size() && text[i] != '\n') {
                if (text[i] == '\\' && i + 1 < text.size()) blank(i++);   // it goes on on the next line
                blank(i++);
            }
        } else {
            if (text[i] == '\n') line_start = true;
            else if (!std::isspace(static_cast<unsigned char>(text[i]))) line_start = false;
            ++i;
        }
    }
    return out;
}

namespace {

struct Body {
    SourceFunction function;
    size_t open = 0;                      // the ( of its parameters
    size_t begin = 0, end = 0;            // its { and }
};

std::vector<Body> find_bodies(const std::string& s) {   // s: code only
    std::vector<Body> out;
    size_t open = 0;
    std::vector<bool> inside;   // for each open {: is it a function's (or a block in one)?
    SourceFunction candidate;   // "name(...)" at this level, still waiting for its {
    int line = 0, parens = 0;
    bool assigned = false;      // an = before the {: an initialiser
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '\n') ++line;
        if (c == '(' || c == ')') {
            parens += c == '(' ? 1 : parens > 0 ? -1 : 0;
            if (c == ')' || parens != 1 || !candidate.name.empty() || assigned) continue;
            size_t end = i;
            while (end > 0 && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
            size_t from = end;
            while (from > 0 && word_char(s[from - 1])) --from;
            std::string name = s.substr(from, end - from);
            if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0])) || name == "if" || name == "for" || name == "while" ||
                name == "switch" || name == "catch" || name == "decltype" || name == "alignas" || name == "noexcept" || name == "requires")
                continue;
            int at = line;
            for (size_t k = from; k < i; ++k) at -= s[k] == '\n';
            candidate = {name, at + 1};
            open = i;
        } else if (parens) {
            continue;
        } else if (c == '=') {
            assigned = true;
        } else if (c == ';') {
            candidate = {};
            assigned = false;
        } else if (c == '{') {
            bool in = !inside.empty() && inside.back();
            bool body = !in && !candidate.name.empty() && !assigned;
            if (body) out.push_back({candidate, open, i, s.size()});
            inside.push_back(in || body || assigned);
            candidate = {};
            assigned = false;
        } else if (c == '}') {
            const bool in = !inside.empty() && inside.back();
            if (!inside.empty()) inside.pop_back();
            if (in && (inside.empty() || !inside.back()) && !out.empty() && out.back().end == s.size()) out.back().end = i;
            candidate = {};
            assigned = false;
        }
    }
    return out;
}

bool space(char c) { return std::isspace(static_cast<unsigned char>(c)); }
size_t skip_spaces(const std::string& s, size_t i) {
    while (i < s.size() && space(s[i])) ++i;
    return i;
}
// The bracket that closes the one at i; the end of the text if none does.
size_t closing(const std::string& s, size_t i) {
    int depth = 0;
    for (; i < s.size(); ++i) {
        if (s[i] == '(' || s[i] == '[' || s[i] == '{') ++depth;
        else if ((s[i] == ')' || s[i] == ']' || s[i] == '}') && --depth == 0) return i;
    }
    return s.size();
}
std::string word_before(const std::string& s, size_t end) {
    size_t from = end;
    while (from > 0 && word_char(s[from - 1])) --from;
    return s.substr(from, end - from);
}
bool one_of(const std::string& word, std::initializer_list<const char*> words) {
    return std::any_of(words.begin(), words.end(), [&](const char* w) { return word == w; });
}

// "std::vector<int> v": a copy with a name, of something that is not a plain number.
struct Declared {
    std::string name;
    size_t type = 0, at = 0;   // where the type and the name begin
    bool by_value = false, is_const = false;
};
Declared declared(const std::string& s, size_t from, size_t to) {
    Declared d;
    size_t end = to;
    int depth = 0;
    for (size_t i = from; i < to; ++i) {   // without its default value
        if (s[i] == '<' || s[i] == '(') ++depth;
        if (s[i] == '>' || s[i] == ')') --depth;
        if (s[i] == '=' && depth == 0) { end = i; break; }
    }
    from = skip_spaces(s, from);
    while (end > from && space(s[end - 1])) --end;
    d.name = word_before(s, end);
    d.at = end - d.name.size();
    d.type = from;
    if (d.name.empty() || d.at <= from) return {};
    const std::string type = s.substr(from, d.at - from);
    if (type.find_first_of("&*[(.") != std::string::npos) return d;
    bool plain = true;   // int, unsigned long, std::size_t...
    for (size_t i = 0; i < type.size();) {
        if (!word_char(type[i])) {
            plain = plain && type[i] != '<';
            ++i;
            continue;
        }
        size_t e = i;
        while (e < type.size() && word_char(type[e])) ++e;
        const std::string w = type.substr(i, e - i);
        if (w == "const") d.is_const = true;
        else if (!one_of(w, {"int", "long", "short", "char", "bool", "float", "double", "unsigned", "signed", "void", "std", "size_t", "ptrdiff_t", "int8_t", "int16_t", "int32_t", "int64_t",
                             "uint8_t", "uint16_t", "uint32_t", "uint64_t"})) plain = false;
        i = e;
    }
    d.by_value = !plain;
    return d;
}

enum class Use { Read, Handed, Changed };   // Handed: to other code, that could change it

Use use_at(const std::string& s, size_t from, size_t at, const std::string& name) {
    size_t before = at;
    while (before > 0 && space(s[before - 1])) --before;
    auto ends = [&](const char* w, size_t n) { return before >= n && s.compare(before - n, n, w) == 0; };
    if (ends("++", 2) || ends("--", 2) || ends(">>", 2) || (ends("&", 1) && !ends("&&", 2))) return Use::Changed;
    if (ends("(", 1) && word_before(s, before - 1) == "move") return Use::Changed;
    // T& other = name...: a way to change it later.
    size_t start = before;
    while (start > from && s[start - 1] != ';' && s[start - 1] != '{' && s[start - 1] != '}' && s[start - 1] != '(') --start;
    const std::string lead = s.substr(start, before - start);
    const bool constant = lead.find("const") != std::string::npos;
    if (!constant && lead.find('&') != std::string::npos && !lead.empty()) {
        const size_t amp = lead.rfind('&');
        size_t k = skip_spaces(lead, amp + 1);
        const size_t word = k;
        while (k < lead.size() && word_char(lead[k])) ++k;
        k = skip_spaces(lead, k);
        if (k > word && k < lead.size() && (lead[k] == ':' || (lead[k] == '=' && (k + 1 >= lead.size() || lead[k + 1] != '=')))) return Use::Changed;
    }
    Use use = Use::Read;
    size_t i = skip_spaces(s, at + name.size());
    bool chained = false;
    while (i < s.size()) {
        if (s[i] == '[' || (s[i] == '(' && chained)) {
            i = skip_spaces(s, closing(s, i) + 1);
        } else if (s[i] == '.' || s.compare(i, 2, "->") == 0) {
            i = skip_spaces(s, i + (s[i] == '.' ? 1 : 2));
            size_t e = i;
            while (e < s.size() && word_char(s[e])) ++e;
            const std::string member = s.substr(i, e - i);
            if (one_of(member, {"push_back", "emplace_back", "pop_back", "push_front", "emplace_front", "pop_front", "emplace", "try_emplace", "insert", "insert_or_assign", "erase", "clear", "resize",
                                "reserve", "assign", "swap", "append", "replace", "shrink_to_fit", "merge", "splice", "sort", "reverse", "remove", "remove_if", "unique", "push", "pop", "extract"}))
                return Use::Changed;
            if (!one_of(member, {"size", "empty", "length", "at", "front", "back", "count", "contains", "find", "substr", "compare", "c_str", "capacity"})) use = Use::Handed;
            i = skip_spaces(s, e);
        } else {
            break;
        }
        chained = true;
    }
    if (i >= s.size()) return Use::Changed;
    const std::string after = s.substr(i, 3);
    if (after[0] == '=' && after[1] != '=') return Use::Changed;
    if (after.compare(0, 2, "++") == 0 || after.compare(0, 2, "--") == 0 || after == "<<=" || after == ">>=") return Use::Changed;
    if (after.size() > 1 && after[1] == '=' && std::string("+-*/%|&^").find(after[0]) != std::string::npos) return Use::Changed;
    if (chained) return use;
    // The name alone.
    if (ends(":", 1) && !ends("::", 2) && after[0] == ')') return Use::Read;            // for (... : name)
    if (ends("<<", 2) && (after.compare(0, 2, "<<") == 0 || after[0] == ';')) return Use::Read;   // printed
    if ((ends("(", 1) || ends(",", 1)) && (after[0] == ')' || after[0] == ',')) return Use::Handed;
    return Use::Changed;   // returned, assigned, compared...: not worth a guess
}

// How the code from `from` to `to` uses a name.
Use uses(const std::string& s, size_t from, size_t to, const std::string& name) {
    Use worst = Use::Read;
    for (size_t at = s.find(name, from); at < to; at = s.find(name, at + name.size())) {
        if ((at > 0 && word_char(s[at - 1])) || (at + name.size() < s.size() && word_char(s[at + name.size()]))) continue;
        if (at > 0 && (s[at - 1] == '.' || (at > 1 && (s.compare(at - 2, 2, "->") == 0 || s.compare(at - 2, 2, "::") == 0)))) continue;   // another's member
        worst = std::max(worst, use_at(s, from, at, name));
    }
    return worst;
}

}  // namespace

std::vector<SourceFunction> find_functions(const std::string& text) {
    std::vector<SourceFunction> out;
    for (const Body& b : find_bodies(code_only(text))) out.push_back(b.function);
    return out;
}

std::vector<ReadOnlyCopy> find_read_only_copies(const std::string& text) {
    const std::string s = code_only(text);
    std::vector<ReadOnlyCopy> out;
    auto insert = [](ReadOnlyCopy& c, const Declared& d) {
        c.names.push_back(d.name);
        if (!d.is_const) c.inserts.push_back({d.type, "const "});
        c.inserts.push_back({d.at, "&"});
    };
    for (const Body& b : find_bodies(s)) {
        const size_t close = closing(s, b.open);
        ReadOnlyCopy c;
        c.function = b.function.name;
        c.line = b.function.line;
        bool all = true;
        size_t from = b.open + 1;
        int depth = 0;
        for (size_t i = from; i <= close && i < s.size(); ++i) {
            if (i < close && (s[i] == '<' || s[i] == '(' || s[i] == '[' || s[i] == '{')) ++depth;
            if (i < close && (s[i] == '>' || s[i] == ')' || s[i] == ']' || s[i] == '}')) --depth;
            if (i != close && (s[i] != ',' || depth > 0)) continue;
            const Declared d = declared(s, from, i);
            from = i + 1;
            if (!d.by_value) continue;
            const Use u = uses(s, close, b.end, d.name);
            all = all && u != Use::Changed;
            c.sure = c.sure && u == Use::Read;
            insert(c, d);
        }
        if (all && !c.names.empty()) out.push_back(std::move(c));

        for (size_t at = s.find("for", b.begin); at < b.end; at = s.find("for", at + 3)) {
            if (word_char(s[at - 1]) || word_char(s[at + 3])) continue;
            const size_t open = skip_spaces(s, at + 3);
            if (open >= s.size() || s[open] != '(') continue;
            const size_t end = closing(s, open);
            size_t colon = open + 1;
            while (colon < end && s[colon] != ';' && (s[colon] != ':' || s[colon + 1] == ':' || s[colon - 1] == ':')) ++colon;
            if (colon >= end || s[colon] != ':') continue;
            const Declared d = declared(s, open + 1, colon);
            if (!d.by_value) continue;
            const size_t body = skip_spaces(s, end + 1);
            const size_t stop = body < s.size() && s[body] == '{' ? closing(s, body) : std::min(s.find(';', body), s.size() - 1) + 1;
            const Use u = uses(s, end, stop, d.name);
            if (u == Use::Changed) continue;
            ReadOnlyCopy l;
            l.loop = true;
            l.function = b.function.name;
            l.line = 1 + int(std::count(s.begin(), s.begin() + long(d.at), '\n'));
            l.sure = u == Use::Read;
            insert(l, d);
            out.push_back(std::move(l));
        }
    }
    return out;
}

SourcePlace missing_semicolon(const std::string& text, int line, int column) {
    std::vector<std::string> lines(1);
    for (char c : code_only(text)) {
        if (c == '\n') lines.emplace_back();
        else lines.back() += c;
    }
    if (line < 1 || line > int(lines.size())) return {line, column};
    auto end_of = [&](int l) {   // just after its last character that is code; 0 if there is none
        size_t e = lines[size_t(l - 1)].find_last_not_of(" \t\r");
        return e == std::string::npos ? 0 : int(e) + 1;
    };
    const std::string& there = lines[size_t(line - 1)];
    size_t first = there.find_first_not_of(" \t");
    // Noticed at the first word of a line: the statement before it did not end.
    if (column > 0 && first != std::string::npos && int(first) + 1 < column) return {line, column};
    for (int l = line - 1; l >= 1; --l)
        if (int e = end_of(l)) return {l, e + 1};
    return {line, column};
}

}  // namespace heapray
