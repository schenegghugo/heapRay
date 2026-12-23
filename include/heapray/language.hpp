// heapRay: what clangd knows of the code being typed (M12): the names that fit here, the
// parameters of a call, what a name is, where it is defined, and the errors. No GUI here.
//
// clangd runs beside the studio and is never waited for: update(), once per frame, reads what
// it has answered. Without it, words_of() is what completion falls back to.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "heapray/json.hpp"
#include "heapray/process.hpp"

namespace heapray {

struct TextPlace {
    size_t line = 0, column = 0;   // from 0; the column in characters, not bytes
    bool operator==(const TextPlace&) const = default;
};

struct Suggestion {
    std::string name;        // "push_back": what is typed for you
    std::string parameters;  // "(const int &x)"; "(…)" if there are several versions; "" if it takes none
    std::string type;        // "void", "int"; "" if unknown
    std::string order;       // the best first
    TextPlace from, to;      // what it replaces
};

struct CallHelp {            // "push_back(const int &x) -> void"
    std::string text;
    size_t from = 0, to = 0; // the parameter being typed, in bytes of `text`; both 0 if none
    std::string about;       // a sentence, if the library has one
    size_t others = 0;       // versions with other parameters
};

struct Definition {
    std::string file;
    TextPlace at;
};

struct CodeProblem {
    TextPlace from, to;
    std::string message;
};

class LanguageServer {
public:
    enum class State { Off, Busy, Ready, Missing, Failed };   // Missing: clangd is not installed

    ~LanguageServer() { stop(); }
    // `command`: for tests, another program than clangd.
    void start(std::vector<std::string> command = {});
    void stop();
    void update();
    State state() const { return state_; }

    // The text of a file as it is being edited, on the disk or not; again after each change.
    // `flags`: the compiler's; the ones it needs are kept.
    void set_text(const std::string& file, const std::string& text, const std::string& flags);
    void close(const std::string& file);

    // Each question replaces the last one of its kind: an answer that comes too late is dropped.
    void suggest(const std::string& file, TextPlace at, std::function<void(std::vector<Suggestion>)> then);
    void call_help(const std::string& file, TextPlace at, std::function<void(CallHelp)> then);   // an empty text: not in a call
    void about(const std::string& file, TextPlace at, std::function<void(std::string)> then);
    void find_definition(const std::string& file, TextPlace at, std::function<void(std::vector<Definition>)> then);

    // It has read the headers of this file: its suggestions are complete from then on.
    bool knows(const std::string& file) const;
    // The errors in the text as last given; nullptr while it has not looked at that yet.
    const std::vector<CodeProblem>* problems(const std::string& file) const;

private:
    struct File {
        std::string text, flags;
        int version = 0, looked_at = -1;    // looked_at: the version the problems are about
        bool known = false;
        std::vector<CodeProblem> problems;
    };
    enum Kind { Suggest, Call, About, Define, kKinds };
    struct Asked {
        int id = 0;
        std::string file;
        std::function<void(const Json&)> then;
    };
    void launch();
    void send(Json message);
    void notify(const char* method, Json params);
    void open(const std::string& path, File& f);
    void ask(Kind kind, const char* method, const std::string& file, TextPlace at, std::function<void(const Json&)> then);
    void received(const Json& message);
    TextPlace place(const std::string& file, const Json& position) const;

    State state_ = State::Off;
    std::vector<std::string> command_;
    Process process_;
    std::string input_;
    std::vector<Json> waiting_;             // until it is ready
    std::map<std::string, File> files_;
    Asked asked_[kKinds];
    int next_id_ = 1, hello_ = 0, launches_ = 0;
};

// Keeps the suggestions that fit what was typed, the likely ones first, without what only the
// library itself uses (unless `typed` asks for it: it starts with _ or ~).
std::vector<Suggestion> choose(const std::vector<Suggestion>& all, const std::string& typed, size_t at_most = 60);
// The words of some texts, and the language's own.
std::vector<Suggestion> words_of(const std::vector<std::string>& texts);

}  // namespace heapray
