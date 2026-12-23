// heapRay: measured time and memory complexity of one function, against a target.
//
// The program is run at several input sizes n, each under the tracer from the function's first
// instruction to its return. For each run:
//   - steps:  instructions executed inside the function (and everything it calls). Unlike a
//             stopwatch, the same on every run, so growth shows clearly even at small n.
//   - memory: extra memory used inside the function: the peak of heap blocks it allocated and
//             had not freed, plus how deep its stack went. Its input, made before the call, is
//             not counted (the usual "auxiliary space").
// Then each curve is fitted to a + b*f(n) for f in O(1), O(log n), O(n), O(n log n), O(n^2),
// O(n^3), and the closest shape is compared with the target.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "heapray/process.hpp"
#include "heapray/trace.hpp"

namespace heapray {

enum class Growth : uint8_t { Constant, Log, Linear, NLogN, Quadratic, Cubic };
inline constexpr Growth kAllGrowths[] = {Growth::Constant, Growth::Log,       Growth::Linear,
                                         Growth::NLogN,    Growth::Quadratic, Growth::Cubic};

const char* growth_name(Growth g);   // "O(1)", "O(log n)", "O(n)", "O(n log n)", "O(n²)", "O(n³)"
// What code usually looks like when its time (or memory) grows like this.
const char* growth_hint(Growth g, bool memory = false);
double growth_value(Growth g, double n);
// Accepts "n log n", "nlogn", "O(n^2)", "n2", "n*n", "quadratic", "linear", "1", "constant", ...
std::optional<Growth> parse_growth(const std::string& text);

struct GrowthFit {
    Growth growth = Growth::Constant;
    double a = 0, b = 0;   // y ≈ a + b * f(n)
    double error = 0;      // relative RMS error of the fit; +inf if the shape does not fit at all
};

struct FitResult {
    Growth best = Growth::Constant;
    std::vector<GrowthFit> fits;   // one per growth, in kAllGrowths order
    double slope = 0;              // log-log slope between the two largest n (n^slope)
};

// Needs at least 3 points with distinct n. Picks the closest shape, preferring the simpler
// one when a more complex shape is barely closer (measurements are never perfectly clean).
FitResult fit_growth(const std::vector<double>& n, const std::vector<double>& y);

// ---- measuring one run ----------------------------------------------------------------------

struct WindowStats {
    uint64_t steps = 0;        // instructions
    uint64_t accesses = 0;     // loads and stores
    uint64_t peak_heap = 0;    // bytes
    uint64_t stack = 0;        // bytes below the stack pointer at entry
    uint64_t allocs = 0;
    bool started = false;      // the trace had a Start record (from --from)
    bool returned = false;     // the function returned (else: counted to the end of the trace)
    uint64_t memory() const { return peak_heap + stack; }
};

// Counts the first call of the function the trace was started from (--from), on its thread,
// until it returns (calls and returns are balanced from its entry).
class WindowMeter : public TraceVisitor {
public:
    void start(uint32_t tid, uint64_t pc, uint64_t sp) override;
    void refs(uint32_t tid, std::span<const Ref> refs) override;
    void alloc(const HeapAlloc&) override;
    void free(const HeapFree&) override;
    const WindowStats& stats() const { return s_; }

private:
    WindowStats s_;
    uint32_t tid_ = 0;
    uint64_t sp_ = 0, live_ = 0;
    int64_t depth_ = 0;
    std::unordered_map<uint64_t, uint64_t> blocks_;
};

struct RunRequest {
    std::string trace_tool;              // path of heapray-trace
    std::string function = "main";
    std::vector<std::string> command;    // the program and its arguments; "{n}" is replaced by n
    std::string trace_path;              // where to write the trace
    std::string input;                   // what it reads; "{n}" is replaced here too
    std::string folder;                  // where it runs; "" = here
};

// Runs the program at size n (also given as HEAPRAY_N in its environment) under the tracer and
// measures the function. False, with a message, if it could not be measured.
bool measure_run(const RunRequest& req, uint64_t n, WindowStats& out, std::string* error);

// ---- several runs ----------------------------------------------------------------------------

struct StudyRequest {
    RunRequest run;                      // trace_path is ignored
    std::optional<Growth> target;        // chooses the default sizes
    std::vector<uint64_t> sizes;         // empty: 6 doublings
    uint64_t step_budget = 300'000'000;  // beyond this, tracing gets slow and big
    double run_seconds = 0;              // give up on bigger sizes after a run of this long; 0 = no limit
    std::string keep;                    // keep the traces in this folder
};

struct StudyPoint {
    uint64_t n = 0;
    WindowStats s;
};

// Measures a function at growing sizes, one run after the other, without blocking: call
// update() until busy() is false. It stops before a run predicted to go over the budget, and
// then adds smaller sizes if it has too few.
class ComplexityStudy {
public:
    ComplexityStudy();
    ~ComplexityStudy();

    bool start(StudyRequest request, std::string* error);
    void update();
    void stop();

    bool busy() const { return busy_; }
    uint64_t measuring() const { return busy_ ? n_ : 0; }   // the size running now
    bool failed() const { return failed_; }
    const std::string& error() const { return error_; }
    const std::vector<StudyPoint>& points() const { return points_; }   // in the order measured
    std::vector<StudyPoint> sorted() const;                             // by n
    const std::vector<std::string>& notes() const { return notes_; }    // e.g. the program exited with 1
    bool stopped_early() const { return stopped_; }     // the budget left out the biggest sizes
    bool not_returned() const { return not_returned_; } // in some run
    // Every run did exactly the same: O(1), or the size never reaches the function.
    bool same_every_time() const;

private:
    struct Reading;   // a trace being read, on another thread
    void next();
    bool launch(uint64_t n);
    void measured();
    void end(bool failed, std::string error);

    StudyRequest req_;
    std::string dir_;
    bool remove_dir_ = false;
    std::vector<StudyPoint> points_;
    std::vector<std::string> notes_;
    size_t k_ = 0;   // the next of req_.sizes
    uint64_t n_ = 0;
    bool busy_ = false, failed_ = false, stopped_ = false, not_returned_ = false;
    std::string error_;
    Process process_;
    std::string output_;
    std::chrono::steady_clock::time_point launched_;
    std::unique_ptr<Reading> reading_;
};

// What a measured curve says, compared with the target: numbers, and sentences to print.
struct Verdict {
    enum class Result { NoTarget, OnTarget, Better, Worse } result = Result::NoTarget;
    FitResult fit;
    GrowthFit best;                  // of fit.fits, the one of fit.best
    std::optional<Growth> target;
    std::string growth;    // "grows like O(n²): going from n=1000 to n=2000 multiplied the steps by 4.00"
    std::string expected;  // "target O(n): that step should multiply it by about 2.00"; "" without one
    std::string summary;   // "on target", "grows faster than the target. O(n²) usually means ..."
    std::string formula;   // "about 12 + 56 × n² steps"
};
// Needs at least 3 points, by increasing n. `memory`: ys are bytes, not steps.
Verdict judge(bool memory, const std::vector<double>& ns, const std::vector<double>& ys, std::optional<Growth> target);

}  // namespace heapray
