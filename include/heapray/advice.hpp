// heapRay: the helper (M11). No GUI here.
//
// Two things, both from what happened in the recorded run:
//   - why a load or store was not in L1, and whether that is normal;
//   - flaws in the program: a copy for nothing, a loop against memory order, a leak...
//
// It is for beginners, so a wrong accusation costs more than a missed flaw. "Avoidable" needs
// proof from the run: for a loop's order, the same accesses simulated again in memory order.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "heapray/cachesim.hpp"
#include "heapray/process.hpp"

namespace heapray {

class Replay;

enum class Judgement : uint8_t { Normal, Depends, Avoidable };

// Why one load or store did not find its data in L1.
struct Reason {
    enum class Why : uint8_t {
        None,         // it was in L1, or it is not a load or store
        FirstUse,     // this core had never used this line
        MoreSince,    // more other memory was used since than the cache holds
        SamePlace,    // there was room, but not where this line must go (its set)
        Order,        // MoreSince or SamePlace, in a loop that goes against memory order
        Shared,       // another core changed these bytes
        SharedLine,   // another core changed other bytes of the line
    } why = Why::None;
    uint8_t cache = 1;       // MoreSince, SamePlace: the cache it had to leave, 1 or 2
    bool in_a_row = false;   // FirstUse: the line beside it was brought just before
    uint8_t used = 0;        // bytes of the line used until it was brought again
    uint32_t loop = UINT32_MAX;   // Order: which of Replay::loops()

    Judgement judgement() const;
};

struct Miss {
    uint64_t ref = 0;
    Reason reason;
};

// Finds the reasons, fed with every load and store in order, and where each was found.
class Reasons {
public:
    // The sizes of L1 and L2, in lines of 64 bytes. `many`: the program has several threads.
    Reasons(size_t l1_lines, size_t l2_lines, bool many);
    ~Reasons();
    void access(uint64_t ref, int core, uint64_t addr, uint32_t size, bool write, Level found);
    std::vector<Miss> finish();   // by ref

private:
    struct Core;
    struct User {
        int core = 0;
        uint64_t changed = 0;   // bytes the others changed since it last used the line
    };
    size_t l1_, l2_;
    bool many_;
    std::unordered_map<int, std::unique_ptr<Core>> cores_;
    std::unordered_map<uint64_t, std::vector<User>> users_;   // by line
    std::vector<Miss> out_;
};

// An instruction that jumps from line to line, though its data lies in order.
struct LoopOrder {
    uint64_t pc = 0;
    uint32_t line = UINT32_MAX;      // into Replay::lines()
    int64_t jump = 0;                // bytes, most of the time
    uint64_t accesses = 0;
    uint64_t slow = 0, slow_in_order = 0;   // not in L1: as written, and in memory order (both simulated)
    double cycles = 0;               // of waiting that memory order saves
    uint64_t first = 0;              // the first of these accesses that its order made slow
};

// A block of the heap, with the line of the program that asked for it.
struct Allocation {
    uint64_t addr = 0, size = 0;
    uint64_t at = 0;                 // refs before it
    uint64_t freed = UINT64_MAX;     // refs before its free; UINT64_MAX: never
    uint32_t tid = 0;
    uint32_t line = UINT32_MAX;      // into Replay::lines(); none: the libraries' own business
    bool copy = false;               // to hold a copy of something (made in a copy constructor)
    bool direct = false;             // a new or malloc written on that line, not a container's
};

// ---- what clang-tidy says, if it is installed ------------------------------------------------

struct Edit {
    std::string file;
    size_t offset = 0, length = 0;   // in bytes, in the file as it was on disk
    std::string text;
};

struct TidyNote {
    enum class What : uint8_t { Parameter, LoopVariable, Local, Reserve, Endl } what = What::Parameter;
    std::string file, name;          // name: of the copy, "" if not given
    size_t offset = 0;
    std::vector<Edit> edits;
};
std::vector<TidyNote> parse_tidy(const std::string& yaml);

// Runs clang-tidy on the files of a program without waiting for it.
class Tidy {
public:
    enum class State { Off, Busy, Done, Missing, Failed };   // Missing: not installed
    // `dir`: an existing folder for its result. `flags`: the compiler's; the ones it needs are kept.
    void start(const std::vector<std::string>& sources, const std::string& flags, const std::string& folder, const std::string& dir);
    void update();
    void stop();
    State state() const { return state_; }
    const std::vector<TidyNote>& notes() const { return notes_; }

private:
    State state_ = State::Off;
    Process process_;
    std::string output_, result_;
    double deadline_ = 0;
    std::vector<TidyNote> notes_;
};

// ---- the flaws ----------------------------------------------------------------------------------

struct Finding {
    enum class Kind : uint8_t { Copy, Order, Leak, FalseSharing, Grows, Again, Endl } kind = Kind::Copy;
    Judgement judgement = Judgement::Avoidable;   // never Normal
    std::string file;
    int line = 0;
    std::string name;                // of the variable, when known
    std::string function;            // it is in; "" if outside of any
    std::string code;                // of the line
    std::string headline;            // "v is copied, and only read"
    std::string why;                 // what happens, in plain words
    std::string cost;                // in this run; "" if it cost nothing that can be shown
    std::string advice;              // what to do: only on request
    std::vector<Edit> edits;         // that do it; empty if it needs thinking
    uint64_t bytes = 0, times = 0;
    double weight = 0;               // to put the worst first
    uint64_t show = UINT64_MAX;      // the step to look at on the map

    bool has_step() const { return show != UINT64_MAX; }
    // The same flaw in another run: its line may have moved.
    std::string key() const;
};

struct AdviceOptions {
    bool to_its_end = true;                     // false: it crashed or was stopped, so nothing is said of leaks
    // The text of a file as it was compiled.
    std::function<std::string(const std::string&)> text;
};
// Worst first.
std::vector<Finding> find_flaws(const Replay& r, const std::vector<TidyNote>& notes, const AdviceOptions& o);

// Changes a text. Edits must not overlap; false, and nothing changed, if one does not fit.
bool apply_edits(std::string& text, const std::string& file, std::vector<Edit> edits);

// "40,000 bytes", "1.2 MB"
std::string bytes_text(uint64_t n);
std::string count_text(uint64_t n);   // "1,024"

}  // namespace heapray
