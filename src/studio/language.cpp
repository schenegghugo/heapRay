// heapRay: talking to clangd (the Language Server Protocol). See heapray/language.hpp.
#include "heapray/language.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iterator>
#include <set>

#include "heapray/studio.hpp"

namespace heapray {

namespace {

std::string uri(const std::string& path) {
    static const char* const digits = "0123456789ABCDEF";
    std::string out = "file://";
    for (unsigned char c : path) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
        else out += '%', out += digits[c >> 4], out += digits[c & 15];
    }
    return out;
}
std::string path_of(const std::string& u) {
    if (u.rfind("file://", 0) != 0) return "";
    std::string out;
    for (size_t i = 7; i < u.size(); ++i) {
        if (u[i] == '%' && i + 2 < u.size()) out += char(std::strtol(u.substr(i + 1, 2).c_str(), nullptr, 16)), i += 2;
        else out += u[i];
    }
    return out;
}

// Line `n` of a text. clangd counts bytes in it, the editor characters.
std::string_view line_of(const std::string& text, size_t n) {
    size_t at = 0;
    while (n > 0 && at != std::string::npos) at = text.find('\n', at), at += at != std::string::npos, --n;
    if (at == std::string::npos) return {};
    return std::string_view(text).substr(at, text.find('\n', at) - at);
}
bool first_byte(char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }
size_t bytes(std::string_view line, size_t characters) {
    size_t i = 0;
    for (; i < line.size(); ++i)
        if (first_byte(line[i]) && characters-- == 0) break;
    return i;
}
size_t characters(std::string_view line, size_t bytes) { return size_t(std::count_if(line.begin(), line.begin() + long(std::min(bytes, line.size())), first_byte)); }

size_t count(const Json& j) { return size_t(std::max(0.0, std::min(j.number(), 1e9))); }

std::string trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(" \n\t"), z = s.find_last_not_of(" \n\t");
    return a == std::string::npos ? "" : s.substr(a, z - a + 1);
}

// The first sentence of a comment written for Doxygen: "@brief Add data to the end of the %vector."
std::string sentence(std::string s) {
    size_t from = s.find("@brief");
    if (from == std::string::npos) from = s.find("\\brief");
    if (from == std::string::npos) return "";
    s = s.substr(from + 6);
    s = trimmed(s.substr(0, std::min(s.find("\n@"), s.find("\n\n"))));
    std::string out;
    for (char c : s)
        if (c != '%') out += c == '\n' ? ' ' : c;
    return out.size() > 200 ? "" : out;
}

}  // namespace

// ---- its process ------------------------------------------------------------------------------

void LanguageServer::start(std::vector<std::string> command) {
    stop();
    command_ = command.empty() ? std::vector<std::string>{"clangd", "--background-index=false", "--clang-tidy=false", "--header-insertion=never", "--completion-style=bundled",
                                                          "--limit-results=200", "--pch-storage=memory", "--log=error", "--enable-config=false", "--use-dirty-headers", "-j=2"}
                               : std::move(command);
    launches_ = 0;
    launch();
}

void LanguageServer::launch() {
    ++launches_;
    input_.clear();
    waiting_.clear();
    for (auto& a : asked_) a = {};
    Process::Options o;
    o.talk = true;
    o.cwd = "/";
    std::string error;
    if (!process_.start(command_, o, &error)) {
        state_ = State::Missing;
        return;
    }
    state_ = State::Busy;
    hello_ = next_id_++;
    const Json plain = Json::array({"plaintext"}), yes(true);
    const Json document = Json::object({{"hover", Json::object({{"contentFormat", plain}})},
                                        {"completion", Json::object({{"completionItem", Json::object({{"labelDetailsSupport", yes}, {"documentationFormat", plain}})}})},
                                        {"signatureHelp", Json::object({{"signatureInformation", Json::object({{"documentationFormat", plain}, {"parameterInformation", Json::object({{"labelOffsetSupport", yes}})}})}})}});
    const Json can = Json::object({{"general", Json::object({{"positionEncodings", Json::array({"utf-8"})}})}, {"offsetEncoding", Json::array({"utf-8"})}, {"textDocument", document}});
    const Json hello = Json::object({{"jsonrpc", "2.0"}, {"id", hello_}, {"method", "initialize"}, {"params", Json::object({{"processId", Json()}, {"rootUri", Json()}, {"capabilities", can}})}});
    const std::string body = hello.write();
    process_.write("Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
    for (auto& [path, f] : files_) open(path, f);
}

void LanguageServer::stop() {
    process_.kill();
    state_ = State::Off;
    files_.clear();
    waiting_.clear();
    for (auto& a : asked_) a = {};
}

void LanguageServer::update() {
    if (state_ != State::Busy && state_ != State::Ready) return;
    const bool alive = process_.poll(input_);
    // Messages: "Content-Length: N", perhaps other headers, an empty line, N bytes.
    bool broken = false;
    size_t at = 0;
    for (;;) {
        const size_t end = input_.find("\r\n\r\n", at);
        if (end == std::string::npos) {
            broken = input_.size() - at > 4096;
            break;
        }
        std::string head = input_.substr(at, end - at);
        for (char& c : head) c = char(std::tolower(static_cast<unsigned char>(c)));
        const size_t found = head.find("content-length:");
        const size_t size = found == std::string::npos ? 0 : std::strtoul(head.c_str() + found + 15, nullptr, 10);
        if (size == 0 || size > (64u << 20)) {
            broken = true;
            break;
        }
        if (input_.size() - end - 4 < size) break;   // the rest comes later
        Json message;
        const bool good = Json::read(std::string_view(input_).substr(end + 4, size), message);
        at = end + 4 + size;
        if (good) received(message);
        if (state_ != State::Busy && state_ != State::Ready) return;   // an answer may stop it
    }
    input_.erase(0, at);
    if (alive && !broken) return;
    process_.kill();
    if (launches_ < 2) launch();   // once more; after that, do without it
    else {
        state_ = State::Failed;
        for (auto& a : asked_) a = {};
    }
}

void LanguageServer::send(Json message) {
    if (state_ == State::Busy) waiting_.push_back(std::move(message));
    if (state_ != State::Ready) return;
    const std::string body = message.write();
    process_.write("Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
}

void LanguageServer::notify(const char* method, Json params) { send(Json::object({{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}})); }

void LanguageServer::received(const Json& m) {
    if (m.has("method")) {
        const std::string& method = m["method"].string();
        if (method == "textDocument/publishDiagnostics") {
            const std::string path = path_of(m["params"]["uri"].string());
            auto it = files_.find(path);
            if (it == files_.end()) return;
            File& f = it->second;
            f.known = true;
            if (int(m["params"]["version"].number(f.version)) != f.version) return;   // the text has changed since
            f.looked_at = f.version;
            f.problems.clear();
            for (const Json& d : m["params"]["diagnostics"].items())
                if (d["severity"].number(1) == 1) {   // errors only: code being typed is never tidy
                    std::string text = d["message"].string();
                    f.problems.push_back({place(path, d["range"]["start"]), place(path, d["range"]["end"]), text.substr(0, text.find("\n\n"))});
                }
        } else if (m.has("id")) {   // it asks something: we have nothing to say
            send(Json::object({{"jsonrpc", "2.0"}, {"id", m["id"]}, {"result", Json()}}));
        }
        return;
    }
    const int id = int(m["id"].number());
    if (id == hello_ && state_ == State::Busy) {
        if (m.has("error")) return;   // it will end, or never be ready
        state_ = State::Ready;
        auto waiting = std::move(waiting_);
        waiting_.clear();
        notify("initialized", Json::object());
        for (Json& w : waiting) send(std::move(w));
        return;
    }
    for (Asked& a : asked_)
        if (a.id == id && a.then) {
            auto then = std::move(a.then);
            a = {};
            then(m["result"]);
            return;
        }
}

// ---- files and questions ------------------------------------------------------------------------

void LanguageServer::open(const std::string& path, File& f) {
    f.version = 1;
    f.looked_at = -1;
    f.known = false;
    std::vector<Json> command = {"clang++"};
    for (const auto& x : language_flags(f.flags)) command.push_back(x);
    command.push_back(path);
    const std::string folder = path.substr(0, path.rfind('/'));
    notify("workspace/didChangeConfiguration",
           Json::object({{"settings", Json::object({{"compilationDatabaseChanges", Json::object({{path, Json::object({{"workingDirectory", folder}, {"compilationCommand", Json::array(command)}})}})}})}}));
    notify("textDocument/didOpen", Json::object({{"textDocument", Json::object({{"uri", uri(path)}, {"languageId", "cpp"}, {"version", f.version}, {"text", f.text}})}}));
}

void LanguageServer::set_text(const std::string& path, const std::string& text, const std::string& flags) {
    if (state_ != State::Busy && state_ != State::Ready) return;
    auto [it, fresh] = files_.try_emplace(path);
    File& f = it->second;
    if (!fresh && f.flags == flags && f.text == text) return;
    const bool reopen = fresh || f.flags != flags;
    f.text = text;
    f.flags = flags;
    if (reopen) {
        if (!fresh) notify("textDocument/didClose", Json::object({{"textDocument", Json::object({{"uri", uri(path)}})}}));
        open(path, f);
        return;
    }
    ++f.version;
    notify("textDocument/didChange", Json::object({{"textDocument", Json::object({{"uri", uri(path)}, {"version", f.version}})}, {"contentChanges", Json::array({Json::object({{"text", text}})})}}));
}

void LanguageServer::close(const std::string& path) {
    if (!files_.erase(path)) return;
    notify("textDocument/didClose", Json::object({{"textDocument", Json::object({{"uri", uri(path)}})}}));
    for (Asked& a : asked_)
        if (a.file == path) a = {};
}

bool LanguageServer::knows(const std::string& path) const {
    auto it = files_.find(path);
    return state_ == State::Ready && it != files_.end() && it->second.known;
}

const std::vector<CodeProblem>* LanguageServer::problems(const std::string& path) const {
    auto it = files_.find(path);
    return state_ == State::Ready && it != files_.end() && it->second.looked_at == it->second.version ? &it->second.problems : nullptr;
}

TextPlace LanguageServer::place(const std::string& path, const Json& p) const {
    TextPlace out{count(p["line"]), count(p["character"])};
    auto it = files_.find(path);
    if (it != files_.end()) out.column = characters(line_of(it->second.text, out.line), out.column);
    return out;
}

void LanguageServer::ask(Kind kind, const char* method, const std::string& path, TextPlace at, std::function<void(const Json&)> then) {
    auto it = files_.find(path);
    if (it == files_.end() || (state_ != State::Busy && state_ != State::Ready)) return;
    Asked& a = asked_[kind];
    if (a.then) notify("$/cancelRequest", Json::object({{"id", a.id}}));
    a = {next_id_++, path, std::move(then)};
    const Json where = Json::object({{"line", at.line}, {"character", bytes(line_of(it->second.text, at.line), at.column)}});
    send(Json::object({{"jsonrpc", "2.0"}, {"id", a.id}, {"method", method}, {"params", Json::object({{"textDocument", Json::object({{"uri", uri(path)}})}, {"position", where}})}}));
}

void LanguageServer::suggest(const std::string& path, TextPlace at, std::function<void(std::vector<Suggestion>)> then) {
    ask(Suggest, "textDocument/completion", path, at, [this, path, then = std::move(then)](const Json& r) {
        std::vector<Suggestion> out;
        for (const Json& i : (r.type() == Json::Type::Array ? r : r["items"]).items()) {
            if (i["kind"].number() == 1) continue;   // only a word it saw: it does not know the headers yet
            Suggestion s;
            const Json& edit = i["textEdit"];
            s.name = edit["newText"].string().empty() ? i["insertText"].string() : edit["newText"].string();
            if (s.name.empty()) s.name = trimmed(i["label"].string());
            s.parameters = i["labelDetails"]["detail"].string();
            s.type = i["detail"].string();
            if (!s.type.empty() && s.type[0] == '[') s.type.clear();   // "[2 overloads]"
            s.order = i["sortText"].string();
            s.from = place(path, edit["range"]["start"]);
            s.to = place(path, edit["range"]["end"]);
            if (!s.name.empty()) out.push_back(std::move(s));
        }
        then(std::move(out));
    });
}

void LanguageServer::call_help(const std::string& path, TextPlace at, std::function<void(CallHelp)> then) {
    ask(Call, "textDocument/signatureHelp", path, at, [then = std::move(then)](const Json& r) {
        CallHelp h;
        const auto& all = r["signatures"].items();
        if (!all.empty()) {
            const Json& s = all[std::min(count(r["activeSignature"]), all.size() - 1)];
            h.text = s["label"].string();
            h.others = all.size() - 1;
            for (const Json& one : all)
                if (h.about.empty()) h.about = sentence(one["documentation"].type() == Json::Type::String ? one["documentation"].string() : one["documentation"]["value"].string());
            const auto& parameters = s["parameters"].items();
            const size_t active = count(s.has("activeParameter") ? s["activeParameter"] : r["activeParameter"]);
            if (active < parameters.size()) {
                const auto& range = parameters[active]["label"].items();
                if (range.size() == 2) h.from = std::min(count(range[0]), h.text.size()), h.to = std::min(std::max(count(range[1]), h.from), h.text.size());
            }
        }
        then(std::move(h));
    });
}

void LanguageServer::about(const std::string& path, TextPlace at, std::function<void(std::string)> then) {
    ask(About, "textDocument/hover", path, at, [then = std::move(then)](const Json& r) { then(r["contents"]["value"].string()); });
}

void LanguageServer::find_definition(const std::string& path, TextPlace at, std::function<void(std::vector<Definition>)> then) {
    ask(Define, "textDocument/definition", path, at, [this, then = std::move(then)](const Json& r) {
        std::vector<Definition> out;
        for (const Json& d : r.items())
            if (const std::string file = path_of(d["uri"].string()); !file.empty()) out.push_back({file, place(file, d["range"]["start"])});
        then(std::move(out));
    });
}

// ---- choosing ---------------------------------------------------------------------------------------

std::vector<Suggestion> choose(const std::vector<Suggestion>& all, const std::string& typed, size_t at_most) {
    // What a beginner is most likely looking for, when clangd finds several as likely.
    static const std::vector<std::string> common = {
        "push_back", "size", "empty", "begin", "end", "front", "back", "pop_back", "at", "insert", "erase", "clear", "find", "reserve", "resize", "push", "pop", "top", "length", "substr", "first", "second",
        "cout", "cin", "endl", "string", "vector", "to_string", "getline", "sort", "map", "set", "pair", "unique_ptr", "make_unique", "shared_ptr", "make_shared", "swap", "move", "min", "max"};
    auto rank = [](const std::string& name) { return int(std::find(common.begin(), common.end(), name) - common.begin()); };
    auto lower = [](std::string s) {
        for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    const std::string want = lower(typed);
    auto inside = [&](const std::string& name) {   // the letters typed, in this order
        size_t i = 0;
        for (char c : name) i += i < want.size() && c == want[i];
        return i == want.size();
    };
    std::vector<std::pair<int, const Suggestion*>> kept;
    for (const Suggestion& s : all) {
        if (typed.empty() || (typed[0] != '_' && typed[0] != '~'))
            if (s.name[0] == '_' || s.name[0] == '~' || s.name.rfind("operator", 0) == 0) continue;
        const std::string name = lower(s.name);
        if (!inside(name)) continue;
        const bool starts = name.rfind(want, 0) == 0;
        if (!starts && typed.size() < 3) continue;   // two letters are in nearly everything
        kept.push_back({(starts ? 0 : 1000) + rank(s.name), &s});
    }
    std::stable_sort(kept.begin(), kept.end(), [&](const auto& a, const auto& b) {
        if (a.first / 1000 != b.first / 1000) return a.first < b.first;
        // clangd knows what fits the types here: its order first, but not for small differences.
        const std::string x = a.second->order.substr(0, 3), y = b.second->order.substr(0, 3);
        if (x != y) return x < y;
        if (a.first != b.first) return a.first < b.first;
        return a.second->order != b.second->order ? a.second->order < b.second->order : a.second->name < b.second->name;
    });
    std::vector<Suggestion> out;
    for (const auto& k : kept) {
        if (out.size() >= at_most) break;
        if (std::none_of(out.begin(), out.end(), [&](const Suggestion& o) { return o.name == k.second->name && o.parameters == k.second->parameters; })) out.push_back(*k.second);
    }
    return out;
}

std::vector<Suggestion> words_of(const std::vector<std::string>& texts) {
    std::set<std::string> words = {"int", "char", "bool", "void", "long", "double", "float", "unsigned", "auto", "const", "return", "if", "else", "for", "while", "do", "switch", "case", "break",
                                   "continue", "new", "delete", "class", "struct", "enum", "public", "private", "using", "namespace", "std", "include", "true", "false", "nullptr", "template", "static"};
    for (const std::string& t : texts)
        for (size_t i = 0; i < t.size();) {
            auto word = [&](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
            size_t end = i;
            while (end < t.size() && word(t[end])) ++end;
            if (end - i > 1 && !std::isdigit(static_cast<unsigned char>(t[i]))) words.insert(t.substr(i, end - i));
            i = std::max(end, i + 1);
        }
    std::vector<Suggestion> out;
    for (const auto& w : words) {
        Suggestion s;
        s.name = w;
        out.push_back(std::move(s));
    }
    return out;
}

}  // namespace heapray
