// heapRay: JSON. See heapray/json.hpp.
#include "heapray/json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace heapray {

Json Json::array(std::vector<Json> items) {
    Json j;
    j.type_ = Type::Array;
    j.items_ = std::move(items);
    return j;
}
Json Json::object(std::map<std::string, Json> members) {
    Json j;
    j.type_ = Type::Object;
    j.members_ = std::move(members);
    return j;
}

const Json& Json::operator[](const std::string& key) const {
    static const Json nothing;
    auto it = members_.find(key);
    return it == members_.end() ? nothing : it->second;
}

namespace {

void write_string(const std::string& s, std::string& out) {
    out += '"';
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') out += '\\', out += char(c);
        else if (c == '\n') out += "\\n";
        else if (c < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            out += b;
        } else out += char(c);
    }
    out += '"';
}

void write_to(const Json& j, std::string& out) {
    switch (j.type()) {
    case Json::Type::Null: out += "null"; break;
    case Json::Type::Bool: out += j.boolean() ? "true" : "false"; break;
    case Json::Type::Number: {
        char b[32];
        const double n = j.number();
        if (!std::isfinite(n)) out += "null";
        else {
            std::snprintf(b, sizeof b, n == std::floor(n) && std::fabs(n) < 1e15 ? "%.0f" : "%.17g", n);
            out += b;
        }
        break;
    }
    case Json::Type::String: write_string(j.string(), out); break;
    case Json::Type::Array: {
        out += '[';
        bool first = true;
        for (const Json& i : j.items()) {
            if (!std::exchange(first, false)) out += ',';
            write_to(i, out);
        }
        out += ']';
        break;
    }
    case Json::Type::Object: {
        out += '{';
        bool first = true;
        for (const auto& [key, value] : j.members()) {
            if (!std::exchange(first, false)) out += ',';
            write_string(key, out);
            out += ':';
            write_to(value, out);
        }
        out += '}';
        break;
    }
    }
}

void add_utf8(unsigned c, std::string& out) {
    if (c < 0x80) out += char(c);
    else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 63));
    else if (c < 0x10000) out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 63)), out += char(0x80 | (c & 63));
    else out += char(0xF0 | c >> 18), out += char(0x80 | (c >> 12 & 63)), out += char(0x80 | (c >> 6 & 63)), out += char(0x80 | (c & 63));
}

struct Reader {
    std::string_view s;
    size_t at = 0;

    void space() {
        while (at < s.size() && (s[at] == ' ' || s[at] == '\t' || s[at] == '\n' || s[at] == '\r')) ++at;
    }
    bool take(char c) {
        space();
        if (at >= s.size() || s[at] != c) return false;
        ++at;
        return true;
    }
    bool word(std::string_view w) {
        if (s.substr(at, w.size()) != w) return false;
        at += w.size();
        return true;
    }
    bool hex4(unsigned& c) {
        if (at + 4 > s.size()) return false;
        c = 0;
        for (int i = 0; i < 4; ++i) {
            const char h = s[at++];
            const int v = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
            if (v < 0) return false;
            c = c * 16 + unsigned(v);
        }
        return true;
    }
    bool string(std::string& out) {
        if (!take('"')) return false;
        while (at < s.size()) {
            char c = s[at++];
            if (c == '"') return true;
            if (c != '\\') { out += c; continue; }
            if (at >= s.size()) return false;
            switch (c = s[at++]) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case '"': case '\\': case '/': out += c; break;
            case 'u': {
                unsigned a, b;
                if (!hex4(a)) return false;
                if (a >= 0xD800 && a < 0xDC00 && s.substr(at, 2) == "\\u") {   // two halves of one character
                    at += 2;
                    if (!hex4(b)) return false;
                    a = b >= 0xDC00 && b < 0xE000 ? 0x10000 + ((a - 0xD800) << 10) + (b - 0xDC00) : 0xFFFD;
                }
                add_utf8(a >= 0xD800 && a < 0xE000 ? 0xFFFD : a, out);
                break;
            }
            default: return false;
            }
        }
        return false;
    }
    bool value(Json& out, int depth) {
        space();
        if (at >= s.size() || depth > 200) return false;
        const char c = s[at];
        if (c == 'n') return word("null");
        if (c == 't') return out = Json(true), word("true");
        if (c == 'f') return out = Json(false), word("false");
        if (c == '"') {
            std::string text;
            if (!string(text)) return false;
            out = Json(std::move(text));
            return true;
        }
        if (c == '[') {
            ++at;
            std::vector<Json> items;
            if (!take(']')) {
                do {
                    items.emplace_back();
                    if (!value(items.back(), depth + 1)) return false;
                } while (take(','));
                if (!take(']')) return false;
            }
            out = Json::array(std::move(items));
            return true;
        }
        if (c == '{') {
            ++at;
            std::map<std::string, Json> members;
            if (!take('}')) {
                do {
                    std::string key;
                    space();
                    if (!string(key) || !take(':') || !value(members[key], depth + 1)) return false;
                } while (take(','));
                if (!take('}')) return false;
            }
            out = Json::object(std::move(members));
            return true;
        }
        size_t end = at;
        while (end < s.size() && std::string_view("+-.0123456789eE").find(s[end]) != std::string_view::npos) ++end;
        const std::string digits(s.substr(at, end - at));
        char* stop = nullptr;
        const double n = std::strtod(digits.c_str(), &stop);
        if (digits.empty() || *stop) return false;
        at = end;
        out = Json(n);
        return true;
    }
};

}  // namespace

std::string Json::write() const {
    std::string out;
    write_to(*this, out);
    return out;
}

bool Json::read(std::string_view text, Json& out) {
    Reader r{text};
    Json j;
    if (!r.value(j, 0)) return false;
    r.space();
    if (r.at != text.size()) return false;
    out = std::move(j);
    return true;
}

}  // namespace heapray
