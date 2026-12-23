// heapRay: finding compilers and reading what they say. See heapray/studio.hpp.
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>

#include "heapray/studio.hpp"

namespace heapray {

namespace fs = std::filesystem;

std::vector<std::string> find_compilers() {
    std::vector<std::string> out;
    auto add = [&](const std::string& name) {
        if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
    };
    if (const char* cxx = std::getenv("CXX"); cxx && *cxx) add(cxx);
    std::vector<std::string> plain, versioned;
    std::stringstream path(std::getenv("PATH") ? std::getenv("PATH") : "");
    for (std::string dir; std::getline(path, dir, ':');) {
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            std::string name = it->path().filename();
            for (std::string base : {"g++", "clang++"}) {
                if (name.rfind(base, 0) != 0) continue;
                std::string rest = name.substr(base.size());
                bool version = rest.size() > 1 && rest[0] == '-' &&
                               std::all_of(rest.begin() + 1, rest.end(), [](unsigned char c) { return std::isdigit(c); });
                if ((rest.empty() || version) && ::access(it->path().c_str(), X_OK) == 0)
                    (rest.empty() ? plain : versioned).push_back(name);
            }
        }
    }
    std::sort(plain.rbegin(), plain.rend());   // g++, then clang++
    std::sort(versioned.begin(), versioned.end());
    for (const auto& c : plain) add(c);
    for (const auto& c : versioned) add(c);
    return out;
}

namespace {

bool about_semicolon(const std::string& m) {
    return m.find("expected ';'") != std::string::npos || m.find("or ';' before") != std::string::npos;
}

}  // namespace

std::string hint_for(const std::string& m) {
    auto has = [&](const char* s) { return m.find(s) != std::string::npos; };
    auto quoted = [&](size_t from) {   // the next name between quotes
        size_t a = from == std::string::npos ? from : m.find('\'', from), b = a == std::string::npos ? a : m.find('\'', a + 1);
        return b == std::string::npos ? std::string() : m.substr(a + 1, b - a - 1);
    };
    if (has("undefined reference to 'main'"))
        return "Every program needs a function called main: that is where it starts.";
    if (has("multiple definition of 'main'") || has("duplicate symbol: main"))
        return "Two files have a main, so this folder holds two programs: give each its own folder.";
    if (has("multiple definition of") || has("duplicate symbol"))
        return "It has two bodies. If it is in a header, every file that includes it gets a copy: put only its "
               "declaration there and its body in one .cpp, or mark it inline.";
    if (has("undefined reference to") || has("undefined symbol"))
        return "It is declared and used, but its body is nowhere: check the spelling, and that the file that defines it is in this folder.";
    if (about_semicolon(m)) return "A semicolon is missing here: each statement ends with ;";
    if (has("expected '}'")) return "A { is never closed: count the braces above this point.";
    if (has("expected ')'")) return "A ( is never closed on this line.";
    if (has("'cout'") || has("'cin'") || has("'endl'"))
        return "Write std:: before it, as in std::cout, and add #include <iostream> at the top.";
    for (const std::string name : {"string", "vector"})
        if (has(("'" + name + "'").c_str()) && (has("not declared") || has("undeclared") || has("unknown type") || has("does not name a type")))
            return "Write std::" + name + ", and add #include <" + name + "> at the top.";
    if (has("not declared in this scope") || has("undeclared identifier")) {
        std::string name = quoted(0), meant = quoted(m.find("did you mean"));
        if (!name.empty() && !meant.empty()) return "The name " + name + " is unknown here. Did you mean " + meant + "?";
        return (name.empty() ? std::string("This name") : "The name " + name) +
               " is unknown here: check the spelling, declare it first, or add the #include it comes from.";
    }
    if (has("No such file or directory") || has("file not found"))
        return "This #include was not found: check the name between < > or \" \".";
    if (has("uninitialized"))
        return "It is read before it is given a value: it holds whatever was in that memory before.";
    if (has("unused variable") || has("unused parameter")) return "Harmless: it is never used.";
    if (has("comparison of integer expressions of different signedness") || has("comparison of integers of different signs"))
        return "An int is compared with an unsigned number (such as size()): a negative int would count as a huge one.";
    if (has("invalid conversion from") || has("cannot convert") || has("cannot initialize a variable"))
        return "The value has another type than the one wanted here.";
    if (has("no return statement in function returning") || has("non-void function does not return"))
        return "This function promises a result, but can end without 'return'.";
    if (has("assignment of read-only") || has("const-qualified type")) return "It is const: it cannot be changed.";
    return "";
}

std::vector<std::string> language_flags(const std::string& flags) {
    std::vector<std::string> out;
    const auto all = split_command(flags);
    for (size_t i = 0; i < all.size(); ++i) {
        const std::string& f = all[i];
        if (f.rfind("-std=", 0) == 0 || f.rfind("-I", 0) == 0 || f.rfind("-D", 0) == 0 || f.rfind("-U", 0) == 0 || f == "-isystem" || f == "-include" || f == "-pthread") {
            out.push_back(f);
            if ((f == "-I" || f == "-D" || f == "-U" || f == "-isystem" || f == "-include") && i + 1 < all.size()) out.push_back(all[++i]);
        }
    }
    return out;
}

namespace {

// GCC quotes `like this' in linker messages.
std::string plain_quotes(std::string s) {
    std::replace(s.begin(), s.end(), '`', '\'');
    return s;
}

bool number(const std::string& s, size_t& at, int& value) {
    size_t from = at;
    value = 0;
    while (at < s.size() && std::isdigit(static_cast<unsigned char>(s[at])) && at - from < 9) value = value * 10 + (s[at++] - '0');
    return at > from;
}

bool parse_line(const std::string& line, Diagnostic& d) {
    // "b.cpp:2: multiple definition of `main'; /tmp/x.o:a.cpp:1: first defined here"
    if (size_t m = line.find(": multiple definition of "); m != std::string::npos) {
        std::string what = line.substr(m + 2), also;
        if (size_t semi = what.find("; "); semi != std::string::npos) {
            also = what.substr(semi + 2);
            what.resize(semi);
        }
        d.message = plain_quotes(what);
        std::string place = line.substr(0, m);
        size_t colon = place.rfind(':'), at = colon + 1;
        if (colon != std::string::npos && number(place, at, d.line) && at == place.size()) d.file = place.substr(0, colon);
        else d.line = 0;
        if (size_t end = also.rfind(": first defined here"); end != std::string::npos) {
            also.resize(end);
            also = also.substr(also.rfind('/') + 1);
            if (also.find(".o:") == std::string::npos) d.message += ", also in " + also;
        }
        return true;
    }
    // "undefined reference" comes from the linker: "hello.cpp:2:(.text+0x5): undefined ..."
    if (size_t u = line.find("undefined reference to "); u != std::string::npos) {
        d.message = plain_quotes(line.substr(u));
        size_t place = line.find(":(");
        if (place != std::string::npos) {
            size_t colon = line.rfind(':', place - 1);
            size_t at = colon == std::string::npos ? 0 : colon + 1;
            if (colon != std::string::npos && number(line, at, d.line) && at == place) d.file = line.substr(0, colon);
            else d.line = 0;
        }
        return true;
    }
    // "file:line:column: error: message" (the column may be missing)
    static const std::pair<const char*, Diagnostic::Severity> kinds[] = {
        {": fatal error: ", Diagnostic::Severity::Error}, {": error: ", Diagnostic::Severity::Error},
        {": warning: ", Diagnostic::Severity::Warning},   {": note: ", Diagnostic::Severity::Note}};
    size_t best = std::string::npos;
    for (const auto& [text, severity] : kinds)
        if (size_t p = line.find(text); p < best) {
            best = p;
            d.severity = severity;
            d.message = line.substr(p + std::string(text).size());
        }
    if (best == std::string::npos) return false;
    // Backwards from the kind: up to two numbers.
    std::string place = line.substr(0, best);
    int numbers[2] = {0, 0}, n = 0;
    while (n < 2) {
        size_t colon = place.rfind(':');
        if (colon == std::string::npos) break;
        size_t at = colon + 1;
        int v;
        if (!number(place, at, v) || at != place.size()) break;
        numbers[n++] = v;
        place.resize(colon);
    }
    if (n == 0) {
        // "g++: error: ..." is about the command. "collect2: error: ld returned 1" only repeats
        // that linking failed.
        return d.message.find("ld returned") == std::string::npos && d.message.find("linker command failed") == std::string::npos;
    }
    d.file = place;
    d.line = n == 2 ? numbers[1] : numbers[0];
    d.column = n == 2 ? numbers[0] : 0;
    return true;
}

}  // namespace

std::vector<Diagnostic> parse_diagnostics(const std::string& output) {
    std::vector<Diagnostic> out;
    std::stringstream in(output);
    for (std::string line; std::getline(in, line);) {
        Diagnostic d;
        if (!parse_line(line, d)) continue;
        d.hint = hint_for(d.message);
        d.semicolon = about_semicolon(d.message);
        bool seen = std::any_of(out.begin(), out.end(), [&](const Diagnostic& o) {
            return o.file == d.file && o.line == d.line && o.column == d.column && o.message == d.message;
        });
        if (!seen) out.push_back(std::move(d));
    }
    return out;
}

}  // namespace heapray
