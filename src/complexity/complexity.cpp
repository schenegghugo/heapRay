// heapRay: measured complexity. See heapray/complexity.hpp.
#include "heapray/complexity.hpp"

#include <stdlib.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace heapray {

namespace fs = std::filesystem;

const char* growth_name(Growth g) {
    switch (g) {
    case Growth::Constant: return "O(1)";
    case Growth::Log: return "O(log n)";
    case Growth::Linear: return "O(n)";
    case Growth::NLogN: return "O(n log n)";
    case Growth::Quadratic: return "O(n²)";
    case Growth::Cubic: return "O(n³)";
    }
    return "?";
}

const char* growth_hint(Growth g, bool memory) {
    if (memory) switch (g) {
        case Growth::Constant: return "a fixed set of variables, whatever n";
        case Growth::Log: return "recursion that halves the problem each call (log n calls deep)";
        case Growth::Linear: return "a copy of the data, a new container of n items, or recursion n calls deep";
        case Growth::NLogN: return "a new copy at every level of a divide-and-conquer recursion";
        case Growth::Quadratic: return "an n × n table";
        case Growth::Cubic: return "an n × n × n table";
        }
    switch (g) {
    case Growth::Constant: return "the work does not depend on n";
    case Growth::Log: return "the problem is halved at each step, like a binary search";
    case Growth::Linear: return "one pass over the data, a constant amount of work per item";
    case Growth::NLogN: return "sorting, or n operations on a balanced tree or a heap";
    case Growth::Quadratic:
        return "a loop over the data inside another loop over the data (or a search, insert or erase "
               "in a vector inside a loop)";
    case Growth::Cubic: return "three nested loops over the data";
    }
    return "";
}

double growth_value(Growth g, double n) {
    double lg = std::log2(std::max(n, 2.0));
    switch (g) {
    case Growth::Constant: return 1;
    case Growth::Log: return lg;
    case Growth::Linear: return n;
    case Growth::NLogN: return n * lg;
    case Growth::Quadratic: return n * n;
    case Growth::Cubic: return n * n * n;
    }
    return 1;
}

std::optional<Growth> parse_growth(const std::string& text) {
    std::string s;
    for (char c : text)
        if (!std::isspace(static_cast<unsigned char>(c)) && c != '*' && c != '^' && c != '(' && c != ')' && c != '.')
            s += char(std::tolower(static_cast<unsigned char>(c)));
    if (s.size() > 1 && s[0] == 'o') s.erase(0, 1);   // "O(n)" -> "n"
    if (s == "1" || s == "constant" || s == "const") return Growth::Constant;
    if (s == "logn" || s == "log" || s == "logarithmic" || s == "lgn") return Growth::Log;
    if (s == "n" || s == "linear") return Growth::Linear;
    if (s == "nlogn" || s == "nlog" || s == "nlgn" || s == "linearithmic") return Growth::NLogN;
    if (s == "n2" || s == "nn" || s == "n²" || s == "quadratic") return Growth::Quadratic;
    if (s == "n3" || s == "nnn" || s == "n³" || s == "cubic") return Growth::Cubic;
    return std::nullopt;
}

FitResult fit_growth(const std::vector<double>& n, const std::vector<double>& y) {
    FitResult r;
    size_t k = std::min(n.size(), y.size());
    // Weights 1/y²: minimise the relative error, so the small sizes count as much as the big.
    std::vector<double> w(k);
    for (size_t i = 0; i < k; ++i) w[i] = 1.0 / std::max(y[i] * y[i], 1.0);
    auto rel_error = [&](double a, double b, Growth g) {
        double sum = 0, wsum = 0;
        for (size_t i = 0; i < k; ++i) {
            double e = (a + b * growth_value(g, n[i]) - y[i]) / std::max(std::abs(y[i]), 1.0);
            sum += e * e;
            wsum += 1;
        }
        return wsum ? std::sqrt(sum / wsum) : 0.0;
    };
    double nmax = k ? *std::max_element(n.begin(), n.begin() + std::ptrdiff_t(k)) : 1;
    for (Growth g : kAllGrowths) {
        GrowthFit f;
        f.growth = g;
        // x scaled to (0, 1] keeps the sums well conditioned (n³ is 1e13 at n = 32000).
        double scale = growth_value(g, nmax);
        double sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (size_t i = 0; i < k; ++i) {
            double x = growth_value(g, n[i]) / scale;
            sw += w[i];
            sx += w[i] * x;
            sy += w[i] * y[i];
            sxx += w[i] * x * x;
            sxy += w[i] * x * y[i];
        }
        double det = sw * sxx - sx * sx;
        if (g == Growth::Constant || !(std::abs(det) > 1e-9 * sw * sxx)) {
            f.a = sw ? sy / sw : 0;
            f.b = 0;
            if (g != Growth::Constant) f.error = std::numeric_limits<double>::infinity();
            else f.error = rel_error(f.a, 0, g);
        } else {
            f.b = (sw * sxy - sx * sy) / det;
            f.a = (sy - f.b * sx) / sw;
            f.b /= scale;
            // A shape that shrinks as n grows, or that needs a large negative start, is not it.
            bool shrinks = f.b <= 0;
            double ymax = *std::max_element(y.begin(), y.begin() + std::ptrdiff_t(k));
            bool negative_start = f.a < -0.25 * ymax;
            f.error = shrinks || negative_start ? std::numeric_limits<double>::infinity() : rel_error(f.a, f.b, g);
        }
        r.fits.push_back(f);
    }
    // The closest, unless a simpler shape is nearly as close.
    size_t best = 0;
    for (size_t i = 1; i < r.fits.size(); ++i)
        if (r.fits[i].error < r.fits[best].error) best = i;
    double limit = std::max(2 * r.fits[best].error, r.fits[best].error + 0.01);
    for (size_t i = 0; i < best; ++i)
        if (r.fits[i].error <= limit) { best = i; break; }
    r.best = r.fits[best].growth;

    // Log-log slope between the two largest sizes.
    if (k >= 2) {
        std::vector<size_t> order(k);
        for (size_t i = 0; i < k; ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return n[a] < n[b]; });
        size_t i = order[k - 2], j = order[k - 1];
        if (n[j] > n[i] && y[i] > 0 && y[j] > 0) r.slope = std::log(y[j] / y[i]) / std::log(n[j] / n[i]);
    }
    return r;
}

// ---- WindowMeter ----------------------------------------------------------------------------

void WindowMeter::start(uint32_t tid, uint64_t, uint64_t sp) {
    if (s_.started) return;
    s_.started = true;
    tid_ = tid;
    sp_ = sp;
}

void WindowMeter::refs(uint32_t tid, std::span<const Ref> refs) {
    if (!s_.started || s_.returned || tid != tid_) return;
    constexpr uint64_t kMaxStack = uint64_t(1) << 30;
    for (const Ref& r : refs) {
        if (r.kind == RefKind::Instr) {
            ++s_.steps;
            if (r.is_call()) {
                ++depth_;
            } else if (r.is_return()) {
                if (depth_ == 0) { s_.returned = true; return; }
                --depth_;
            }
            continue;
        }
        ++s_.accesses;
        // The stack grows down from the stack pointer at entry (where the return address is).
        if (sp_ && r.kind == RefKind::Write && r.addr < sp_ && sp_ - r.addr < kMaxStack)
            s_.stack = std::max(s_.stack, sp_ - r.addr);
    }
}

void WindowMeter::alloc(const HeapAlloc& a) {
    if (!s_.started || s_.returned || a.tid != tid_) return;
    blocks_[a.addr] = a.size;
    live_ += a.size;
    ++s_.allocs;
    s_.peak_heap = std::max(s_.peak_heap, live_);
}

void WindowMeter::free(const HeapFree& f) {
    auto it = blocks_.find(f.addr);
    if (it == blocks_.end()) return;   // allocated before the function: not its memory
    live_ -= it->second;
    blocks_.erase(it);
}

// ---- running the program ------------------------------------------------------------------

namespace {

bool launch_run(const RunRequest& req, uint64_t n, const std::string& trace, Process& p, std::string* error) {
    std::vector<std::string> args = {req.trace_tool, "-o", trace, "--from", req.function, "--until-return", "--"};
    for (const std::string& a : req.command) args.push_back(with_n(a, n));
    Process::Options o;
    o.cwd = req.folder;
    // Library functions are found before main, not at their first call: that search would run
    // inside the measured function, on its stack, and differ from run to run.
    o.env = {"HEAPRAY_N=" + std::to_string(n), "LD_BIND_NOW=1"};
    if (!req.input.empty()) {
        o.stdin_file = trace + ".in";
        std::ofstream(o.stdin_file, std::ios::binary) << with_n(req.input, n);
    }
    return p.start(args, o, error);
}

// The program's output is not needed, only what the tracer says: at the start or at the end.
void trim(std::string& output) {
    constexpr size_t kKeep = 64 << 10;
    if (output.size() > 16 * kKeep) output.erase(kKeep, output.size() - 2 * kKeep);
}

// What the tracer said, without its "writing FILE" line.
std::string tracer_says(const std::string& output) {
    std::string said, line;
    for (std::stringstream in(output); std::getline(in, line);) {
        size_t at = line.find("heapray");
        if (at != std::string::npos && line.find("heapray-trace: writing") == std::string::npos &&
            (line.compare(at, 9, "heapray: ") == 0 || line.compare(at, 15, "heapray-trace: ") == 0))
            said += (said.empty() ? "" : "\n") + line.substr(at);
    }
    return said;
}

// Reads the trace of a run that has ended. False, with a message, if it measured nothing.
bool read_run(const std::string& function, const std::string& trace, uint64_t n, const std::string& output, int exit_code,
              int signal, WindowStats& out, std::string* error) {
    WindowMeter meter;
    std::string read_error, at = "n=" + std::to_string(n) + ": ";
    bool read = read_trace(trace, meter, &read_error);
    out = meter.stats();
    if (!read || !out.started) {
        std::string why = tracer_says(output);
        if (why.empty()) why = read ? "the function " + function + " never ran" : read_error;
        *error = at + why;
        return false;
    }
    if (signal) *error = at + "the program crashed";
    else if (exit_code != 0) *error = at + "the program exited with status " + std::to_string(exit_code);
    return true;
}

}  // namespace

bool measure_run(const RunRequest& req, uint64_t n, WindowStats& out, std::string* error) {
    std::string ignored, output;
    if (!error) error = &ignored;
    Process p;
    if (!launch_run(req, n, req.trace_path, p, error)) return false;
    while (p.poll(output)) {
        trim(output);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::remove((req.trace_path + ".in").c_str());
    return read_run(req.function, req.trace_path, n, output, p.exit_code(), p.signal(), out, error);
}

// ---- several runs ----------------------------------------------------------------------------

struct ComplexityStudy::Reading {
    std::thread thread;
    std::atomic<bool> done{false};
    bool ok = false;
    WindowStats stats;
    std::string error;
    ~Reading() {
        if (thread.joinable()) thread.join();
    }
};

ComplexityStudy::ComplexityStudy() = default;
ComplexityStudy::~ComplexityStudy() { stop(); }

void ComplexityStudy::end(bool failed, std::string error) {
    busy_ = false;
    failed_ = failed;
    error_ = std::move(error);
    std::error_code ec;
    if (remove_dir_) fs::remove_all(dir_, ec);
    remove_dir_ = false;
}

void ComplexityStudy::stop() {
    process_.kill();
    reading_.reset();
    if (busy_) end(true, "Stopped.");
}

bool ComplexityStudy::start(StudyRequest request, std::string* error) {
    stop();
    req_ = std::move(request);
    points_.clear();
    notes_.clear();
    k_ = 0;
    stopped_ = not_returned_ = failed_ = false;
    error_.clear();
    if (req_.sizes.empty()) {
        // Six doublings, small enough to trace quickly for the expected shape.
        uint64_t base = !req_.target ? 500 : *req_.target == Growth::Cubic ? 16 : *req_.target == Growth::Quadratic ? 125 : 1000;
        for (int k = 0; k < 6; ++k) req_.sizes.push_back(base << k);
    }
    if (req_.sizes.size() < 3) {
        *error = "give at least 3 sizes";
        return false;
    }
    std::error_code ec;
    if (req_.keep.empty()) {
        std::string pattern = (fs::temp_directory_path(ec) / "heapray-complexity-XXXXXX").string();
        if (!mkdtemp(pattern.data())) {
            *error = "cannot create a temporary folder";
            return false;
        }
        dir_ = pattern;
        remove_dir_ = true;
    } else {
        dir_ = req_.keep;
        remove_dir_ = false;
        fs::create_directories(dir_, ec);
    }
    busy_ = true;
    next();
    if (failed_) *error = error_;
    return !failed_;
}

bool ComplexityStudy::launch(uint64_t n) {
    n_ = n;
    output_.clear();
    launched_ = std::chrono::steady_clock::now();
    std::string error;
    if (launch_run(req_.run, n, dir_ + "/n" + std::to_string(n) + ".hrt", process_, &error)) return true;
    end(true, error);
    return false;
}

// Chooses the next size, or ends.
void ComplexityStudy::next() {
    constexpr size_t kMinPoints = 4;
    // Grow while the next run is predicted (from the last growth) to stay within the budget...
    if (!stopped_ && k_ < req_.sizes.size()) {
        if (k_ >= 2) {
            const auto &a = points_[k_ - 2], &b = points_[k_ - 1];
            double per_step = a.s.steps ? double(b.s.steps) / double(a.s.steps) : 1;
            double size_step = double(req_.sizes[k_]) / double(b.n), last_size_step = double(b.n) / double(a.n);
            double predicted = double(b.s.steps) * std::pow(per_step, std::log(size_step) / std::log(last_size_step));
            stopped_ = predicted > double(req_.step_budget);
        }
        if (!stopped_) {
            launch(req_.sizes[k_++]);
            return;
        }
    }
    // ...and, if that left too few sizes, add smaller ones.
    if (stopped_ && points_.size() < kMinPoints) {
        uint64_t smallest = UINT64_MAX;
        for (const auto& p : points_) smallest = std::min(smallest, p.n);
        if (!points_.empty() && smallest >= 4) {
            launch(smallest / 2);
            return;
        }
    }
    if (points_.size() < 3) end(true, "fewer than 3 sizes measured: give smaller sizes");
    else end(false, "");
}

void ComplexityStudy::measured() {
    auto r = std::move(reading_);
    r->thread.join();
    std::error_code ec;
    std::string trace = dir_ + "/n" + std::to_string(n_) + ".hrt";
    fs::remove(trace + ".in", ec);
    if (req_.keep.empty()) fs::remove(trace, ec);
    if (!r->ok) {
        end(true, r->error);
        return;
    }
    if (!r->error.empty()) notes_.push_back(r->error);
    not_returned_ |= !r->stats.returned;
    points_.push_back({n_, r->stats});
    next();
}

void ComplexityStudy::update() {
    if (!busy_) return;
    if (reading_) {
        if (reading_->done) measured();
        return;
    }
    bool more = process_.poll(output_);
    trim(output_);
    std::string trace = dir_ + "/n" + std::to_string(n_) + ".hrt";
    if (more) {
        // Far over the budget: the growth was not predictable, or it never ends.
        std::error_code ec;
        uint64_t size = fs::file_size(trace, ec);
        std::chrono::duration<double> ran = std::chrono::steady_clock::now() - launched_;
        bool slow = req_.run_seconds > 0 && ran.count() > req_.run_seconds;
        if ((ec || size < req_.step_budget * 8) && !slow) return;
        process_.kill();
        fs::remove(trace, ec);
        stopped_ = true;
        if (points_.empty()) end(true, "n=" + std::to_string(n_) + ": it runs for too long. An endless loop, or a wait for input? Else give smaller sizes.");
        else next();
        return;
    }
    reading_ = std::make_unique<Reading>();
    reading_->thread = std::thread([r = reading_.get(), function = req_.run.function, trace, n = n_, output = output_,
                                    code = process_.exit_code(), signal = process_.signal()] {
        r->ok = read_run(function, trace, n, output, code, signal, r->stats, &r->error);
        r->done = true;
    });
}

std::vector<StudyPoint> ComplexityStudy::sorted() const {
    auto p = points_;
    std::sort(p.begin(), p.end(), [](const StudyPoint& a, const StudyPoint& b) { return a.n < b.n; });
    return p;
}

bool ComplexityStudy::same_every_time() const {
    return points_.size() > 1 && std::all_of(points_.begin(), points_.end(), [&](const StudyPoint& p) {
        return p.s.steps == points_[0].s.steps && p.s.accesses == points_[0].s.accesses;
    });
}

// ---- in words ----------------------------------------------------------------------------------

Verdict judge(bool memory, const std::vector<double>& ns, const std::vector<double>& ys, std::optional<Growth> target) {
    const char* unit = memory ? "bytes" : "steps";
    char b[256];
    Verdict v;
    v.target = target;
    v.fit = fit_growth(ns, ys);
    Growth best = v.fit.best;
    for (const auto& f : v.fit.fits)
        if (f.growth == best) v.best = f;
    double n1 = ns[ns.size() - 2], n2 = ns.back();
    double measured = ys[ys.size() - 2] > 0 ? ys.back() / ys[ys.size() - 2] : 0;
    std::snprintf(b, sizeof b, "grows like %s: going from n=%.0f to n=%.0f multiplied the %s by %.2f", growth_name(best), n1, n2, unit, measured);
    v.growth = b;
    std::string hint = std::string(growth_name(best)) + " usually means " + growth_hint(best, memory) + ".";
    if (target) {
        std::snprintf(b, sizeof b, "target %s: that step should multiply it by about %.2f", growth_name(*target),
                      growth_value(*target, n2) / growth_value(*target, n1));
        v.expected = b;
        if (best == *target) {
            v.result = Verdict::Result::OnTarget;
            v.summary = "on target";
        } else if (uint8_t(best) > uint8_t(*target)) {
            v.result = Verdict::Result::Worse;
            v.summary = "grows faster than the target. " + hint;
        } else {
            v.result = Verdict::Result::Better;
            v.summary = std::string("better than the target (") + growth_name(best) + " is slower-growing than " + growth_name(*target) + ")";
        }
    } else {
        v.summary = hint;
    }
    // The formula: a fixed part (the call itself, set-up) plus the part that grows. While the
    // fixed part is large, doubling n less than doubles the total.
    static const char* term[] = {"", "log n", "n", "n log n", "n²", "n³"};
    const GrowthFit& f = v.best;
    if (best == Growth::Constant) {
        std::snprintf(b, sizeof b, "about %.0f %s, whatever n", f.a, unit);
        v.formula = b;
        return v;
    }
    char slope[64];
    std::snprintf(slope, sizeof slope, f.b >= 10 ? "%.0f" : f.b >= 0.1 ? "%.2f" : "%.3g", f.b);
    std::snprintf(b, sizeof b, "about %.0f + %s × %s %s", std::max(f.a, 0.0), slope, term[uint8_t(best)], unit);
    v.formula = b;
    double grow = f.b * growth_value(best, n2), total = std::max(f.a, 0.0) + grow;
    if (total > 0 && grow < 0.8 * total) {
        std::snprintf(b, sizeof b, " (at n=%.0f the fixed part is still %.0f%% of it: doubling n does less than the shape alone)", n2,
                      100 * (1 - grow / total));
        v.formula += b;
    }
    return v;
}

}  // namespace heapray
