// heapRay: from a source file to a replay (the model behind heapray-studio, M7). No GUI here.
//
// A Session compiles the C++ files of a program with the user's compiler, runs it under heapray-trace and
// opens the trace, one phase after the other. update() never blocks: the window calls it once
// per frame and shows phase(), the output so far and the compiler's messages.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "heapray/process.hpp"
#include "heapray/replay.hpp"

namespace heapray {

// ---- the compiler ---------------------------------------------------------------------------

// The C++ compilers in PATH, the user's $CXX first.
std::vector<std::string> find_compilers();

struct Diagnostic {
    enum class Severity { Error, Warning, Note } severity = Severity::Error;
    std::string file;       // "" if the message has no place (e.g. no main)
    int line = 0, column = 0;   // from 1; 0 if unknown
    std::string message;    // as the compiler said it
    std::string hint;       // in plain words, for common mistakes; "" otherwise
    bool semicolon = false; // a ; is missing: see missing_semicolon() for where
};

// What a message usually means, for someone who sees it for the first time. "" if unknown.
std::string hint_for(const std::string& message);
// Only the options that change the meaning of the code: GCC has others that Clang's tools refuse.
std::vector<std::string> language_flags(const std::string& flags);

// Reads the messages of GCC, Clang and the linker (in English: compile with LC_ALL=C).
std::vector<Diagnostic> parse_diagnostics(const std::string& compiler_output);

// ---- the source itself, read without a compiler ----------------------------------------------

// The same text, with comments, quoted text and # lines blanked out: every place stays the same.
std::string code_only(const std::string& text);

struct SourceFunction {
    std::string name;   // "bubble_sort", "push"
    int line = 0;       // of its name, from 1
};
// The functions whose body is in this text.
std::vector<SourceFunction> find_functions(const std::string& text);

// Parameters and loop variables that are copies, and that the code only seems to read: a const
// reference would do. Read without a compiler, so it must be checked against a run.
struct ReadOnlyCopy {
    bool loop = false;                 // for (auto x : all); else the parameters of a function
    std::string function;              // whose parameters they are
    int line = 0;                      // of the function's name, or of the loop
    std::vector<std::string> names;    // all the ones of this function: none of them is changed
    std::vector<std::pair<size_t, std::string>> inserts;   // what makes them const references
    bool sure = true;                  // false: also handed to other code, which might change them
};
std::vector<ReadOnlyCopy> find_read_only_copies(const std::string& text);

struct SourcePlace {
    int line = 0, column = 0;   // from 1
};
// The compiler notices a missing ; at the next word, which is often on a later line: the place to
// type it, given the place the compiler named.
SourcePlace missing_semicolon(const std::string& text, int line, int column);

// ---- programs to start from -------------------------------------------------------------------

struct Example {
    struct File {
        const char* name;
        const char* text;
    };
    const char* folder;  // "hello": the program's name
    const char* title;
    const char* about;   // what it is, and what it shows
    const char* where;   // the tab it is about, and what to do there
    std::vector<File> files;   // the one with main first
    const char* input = "";    // what it reads
};
const std::vector<Example>& examples();
const Example& tour_program();   // the one of the guided tour, not in the list

// ---- compile, run, open -------------------------------------------------------------------------

enum class Record { FromMain, OnlyMine, Everything };

struct Program {
    std::vector<std::string> sources;   // compiled together
    std::string folder;                 // where the compiler and the program run
    std::string name;
};

struct RunSettings {
    std::string compiler = "g++";   // may hold arguments: "ccache g++"
    std::string flags = "-std=c++20 -g -O0 -Wall -Wextra";
    std::string arguments;          // the program's
    std::string input;              // what it reads from std::cin
    Record record = Record::FromMain;
    std::string from = {};          // a function's symbol, to record from instead of main
    uint64_t n = 10;                // replaces {n} in the arguments and the input; also HEAPRAY_N
};

struct SessionOptions {
    std::string trace_tool;                       // heapray-trace
    uint64_t max_trace_bytes = 256ull << 20;      // stop the program there: an endless loop?
    size_t max_output = 1u << 20;                 // keep this much of what it prints
    ReplayOptions replay;
};

class Session {
public:
    enum class Phase { Idle, Compiling, Running, Opening };

    Session(Machine machine, SessionOptions options);
    ~Session();

    // Compiles the program's files, as saved; then, if `run`, runs it and opens the trace. Stops
    // what was going on before.
    bool start(const Program& program, const RunSettings& settings, bool run, std::string* error);
    void stop();
    void update();

    Phase phase() const { return phase_; }
    bool busy() const { return phase_ != Phase::Idle; }
    bool started() const { return run_number_ > 0; }
    const std::string& compiler_output() const { return compiler_output_; }
    const std::vector<Diagnostic>& diagnostics() const { return diagnostics_; }
    const std::string& program_output() const { return program_output_; }
    const std::string& message() const { return message_; }   // how the last phase went, in a sentence
    bool failed() const { return failed_; }
    bool crashed() const { return crashed_; }                  // a signal ended the program
    uint64_t trace_bytes() const { return trace_bytes_; }
    // The compiled program, until the next start(). "" if the last compilation did not work.
    const std::string& program_path() const { return program_path_; }

    // The opened trace, once, after a run that worked (a crash counts: it can be replayed).
    std::unique_ptr<Replay> take_replay();

private:
    void finish(bool failed, std::string message);
    void compiled();
    void ran();
    void join();

    Machine machine_;
    SessionOptions options_;
    std::string program_path_;
    std::string dir_, run_dir_;   // temporary; removed at the end
    int run_number_ = 0;

    Phase phase_ = Phase::Idle;
    RunSettings settings_;
    Program program_;
    bool run_ = false, too_long_ = false, failed_ = false, crashed_ = false;
    Process process_;
    std::string compiler_output_, program_output_, message_, ending_;
    std::vector<Diagnostic> diagnostics_;
    uint64_t trace_bytes_ = 0;

    struct Opening;   // the trace being opened, on another thread
    std::unique_ptr<Opening> opening_;
    std::unique_ptr<Replay> replay_;
};

}  // namespace heapray
