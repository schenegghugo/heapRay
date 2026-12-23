// Tests for measured complexity: the curve fitting on made-up data, then real runs of the
// growth fixture under the tracer.
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "heapray/complexity.hpp"

namespace fs = std::filesystem;
using namespace heapray;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

static void test_parse() {
    CHECK(parse_growth("n log n") == Growth::NLogN);
    CHECK(parse_growth("O(n log n)") == Growth::NLogN);
    CHECK(parse_growth("nlogn") == Growth::NLogN);
    CHECK(parse_growth("O(n^2)") == Growth::Quadratic);
    CHECK(parse_growth("n*n") == Growth::Quadratic);
    CHECK(parse_growth("n²") == Growth::Quadratic);
    CHECK(parse_growth("1") == Growth::Constant);
    CHECK(parse_growth("O(1)") == Growth::Constant);
    CHECK(parse_growth("log n") == Growth::Log);
    CHECK(parse_growth("linear") == Growth::Linear);
    CHECK(parse_growth("O(n)") == Growth::Linear);
    CHECK(parse_growth("cubic") == Growth::Cubic);
    CHECK(!parse_growth("n!"));
    CHECK(!parse_growth(""));
}

// Made-up measurements: start + scale * f(n), with a deterministic ±noise wobble.
static std::vector<double> curve(Growth g, const std::vector<double>& ns, double start, double scale, double noise) {
    std::vector<double> y;
    for (size_t i = 0; i < ns.size(); ++i)
        y.push_back((start + scale * growth_value(g, ns[i])) * (1 + noise * ((i % 2) ? 1 : -1)));
    return y;
}

static void test_fit() {
    std::vector<double> ns;
    for (int k = 0; k < 6; ++k) ns.push_back(1000.0 * (1 << k));
    for (Growth g : kAllGrowths)
        for (double noise : {0.0, 0.01, 0.03})
            for (double start : {0.0, 500.0}) {
                // 500 + 7 log n grows by 6% over the range: 3% noise hides it, as it would anyone.
                if (g == Growth::Log && start > 0 && noise > 0.02) continue;
                FitResult r = fit_growth(ns, curve(g, ns, start, 7, noise));
                if (r.best != g)
                    std::fprintf(stderr, "  %s, start %.0f, noise %.0f%%: fitted %s\n", growth_name(g), start, noise * 100,
                                 growth_name(r.best));
                CHECK(r.best == g);
            }
    // A big constant start (the call itself) on top of a little linear work.
    CHECK(fit_growth(ns, curve(Growth::Linear, ns, 50000, 1, 0)).best == Growth::Linear);
    // All zero (no memory at all): constant.
    CHECK(fit_growth(ns, std::vector<double>(6, 0.0)).best == Growth::Constant);
    // Slope of n²: 2.
    FitResult q = fit_growth(ns, curve(Growth::Quadratic, ns, 0, 1, 0));
    CHECK(std::abs(q.slope - 2) < 0.01);
}

static void test_meter() {
    WindowMeter m;
    std::vector<Ref> before = {Ref{0x1000, 4, RefKind::Instr}};
    m.refs(1, before);   // before the start: not counted
    m.start(1, 0x2000, 0x7000);
    Ref call{0x2000, 5, RefKind::Instr, Ref::kCall};
    Ref ret{0x3000, 1, RefKind::Instr, Ref::kReturn};
    std::vector<Ref> body = {Ref{0x2000, 4, RefKind::Instr}, call, Ref{0x6ff0, 8, RefKind::Write}, ret,
                             Ref{0x6f00, 8, RefKind::Write}, Ref{0x2010, 4, RefKind::Instr}};
    m.refs(1, body);
    m.alloc(HeapAlloc{1, AllocKind::Malloc, 0x9000, 100, 0});
    m.alloc(HeapAlloc{1, AllocKind::Malloc, 0xa000, 50, 0});
    m.free(HeapFree{1, 0x9000, 0});
    m.alloc(HeapAlloc{1, AllocKind::Malloc, 0xb000, 20, 0});
    m.alloc(HeapAlloc{2, AllocKind::Malloc, 0xc000, 1000, 0});   // another thread
    m.free(HeapFree{1, 0x1234, 0});                               // not allocated in the window
    std::vector<Ref> end = {ret, Ref{0x4000, 4, RefKind::Instr}, Ref{0x1000, 8, RefKind::Write}};
    m.refs(2, end);   // another thread: ignored
    m.refs(1, end);   // the function's own return: the end
    const WindowStats& s = m.stats();
    CHECK(s.started && s.returned);
    CHECK(s.steps == 5);   // 4 in the body, then the final return
    CHECK(s.accesses == 2);
    CHECK(s.stack == 0x100);
    CHECK(s.peak_heap == 150);
    CHECK(s.allocs == 3);
}

#ifdef HEAPRAY_TRACE_TOOL
struct Series {
    std::vector<double> n, steps, memory;
};

static Series run(const char* mode, std::vector<uint64_t> sizes, const fs::path& dir) {
    RunRequest req;
    req.trace_tool = HEAPRAY_TRACE_TOOL;
    req.function = "work";
    req.command = {HEAPRAY_GROWTH_FIXTURE, mode, "{n}"};
    req.trace_path = (dir / (std::string(mode) + ".hrt")).string();
    Series s;
    for (uint64_t n : sizes) {
        WindowStats w;
        std::string err;
        bool ok = measure_run(req, n, w, &err);
        if (!ok) std::fprintf(stderr, "  %s n=%llu: %s\n", mode, (unsigned long long)n, err.c_str());
        CHECK(ok && w.returned);
        s.n.push_back(double(n));
        s.steps.push_back(double(w.steps));
        s.memory.push_back(double(w.memory()));
    }
    return s;
}

static void expect(const char* mode, std::vector<uint64_t> sizes, Growth time, Growth memory, const fs::path& dir) {
    Series s = run(mode, std::move(sizes), dir);
    Growth t = fit_growth(s.n, s.steps).best, m = fit_growth(s.n, s.memory).best;
    if (t != time || m != memory) {
        std::fprintf(stderr, "  %s: time %s (expected %s), memory %s (expected %s)\n", mode, growth_name(t),
                     growth_name(time), growth_name(m), growth_name(memory));
        for (size_t i = 0; i < s.n.size(); ++i)
            std::fprintf(stderr, "    n=%.0f steps %.0f memory %.0f\n", s.n[i], s.steps[i], s.memory[i]);
    }
    CHECK(t == time);
    CHECK(m == memory);
}

static void test_fixture(const fs::path& dir) {
    std::vector<uint64_t> big = {1000, 2000, 4000, 8000, 16000}, small = {100, 200, 400, 800};
    expect("constant", big, Growth::Constant, Growth::Constant, dir);
    expect("search", big, Growth::Log, Growth::Constant, dir);
    expect("linear", big, Growth::Linear, Growth::Constant, dir);
    expect("sort", big, Growth::NLogN, Growth::Constant, dir);
    expect("quadratic", small, Growth::Quadratic, Growth::Constant, dir);
    expect("copy", big, Growth::Linear, Growth::Linear, dir);
    expect("recursive", big, Growth::Linear, Growth::Linear, dir);

    // A function that is not there.
    RunRequest req;
    req.trace_tool = HEAPRAY_TRACE_TOOL;
    req.function = "no_such_function";
    req.command = {HEAPRAY_GROWTH_FIXTURE, "linear", "{n}"};
    req.trace_path = (dir / "missing.hrt").string();
    WindowStats w;
    std::string err;
    CHECK(!measure_run(req, 10, w, &err));
    CHECK(err.find("no symbol") != std::string::npos);
}
#endif

#ifdef HEAPRAY_TRACE_TOOL
static void finish(ComplexityStudy& s) {
    for (int i = 0; i < 30000 && s.busy(); ++i) {
        s.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(!s.busy());
}

static void test_study(const fs::path& dir) {
    StudyRequest r;
    r.run.trace_tool = HEAPRAY_TRACE_TOOL;
    r.run.function = "work";
    r.run.command = {HEAPRAY_GROWTH_FIXTURE, "quadratic", "{n}"};
    r.run.folder = dir.string();
    r.target = Growth::NLogN;
    r.step_budget = 400'000;   // n = 80 goes over it: it stops, and adds smaller sizes
    r.sizes = {20, 40, 80, 160, 320};
    ComplexityStudy s;
    std::string err;
    CHECK(s.start(r, &err));
    finish(s);
    CHECK(!s.failed() && s.stopped_early() && !s.same_every_time());
    auto p = s.sorted();
    CHECK(p.size() >= 4 && p.front().n < p.back().n && p.back().n < 320);
    std::vector<double> ns, steps;
    for (const auto& x : p) ns.push_back(double(x.n)), steps.push_back(double(x.s.steps));
    Verdict v = judge(false, ns, steps, r.target);
    CHECK(v.fit.best == Growth::Quadratic && v.result == Verdict::Result::Worse);
    CHECK(judge(false, ns, steps, Growth::Cubic).result == Verdict::Result::Better);
    CHECK(judge(false, ns, steps, std::nullopt).expected.empty());

    // n through what the program reads ("-": from its input); then a program given always the same.
    r.run.command = {HEAPRAY_GROWTH_FIXTURE, "linear", "-"};
    r.run.input = "{n}\n";
    r.sizes = {100, 200, 400};
    CHECK(s.start(r, &err));
    finish(s);
    CHECK(!s.failed() && s.points().size() == 3 && s.points()[2].s.steps > 3 * s.points()[0].s.steps);
    CHECK(with_n("{n} and {n}", 12) == "12 and 12");
    r.run.command = {HEAPRAY_GROWTH_FIXTURE, "linear", "50"};
    r.run.function = "work";
    r.sizes = {10, 20, 40};
    CHECK(s.start(r, &err));
    finish(s);
    CHECK(!s.failed() && s.points().size() == 3 && s.same_every_time());

    // A function that is not there; too few sizes; stopped midway, then used again.
    r.run.function = "no_such_function";
    CHECK(s.start(r, &err));
    finish(s);
    CHECK(s.failed() && s.error().find("no symbol") != std::string::npos);
    r.run.function = "work";
    r.sizes = {1, 2};
    CHECK(!s.start(r, &err));
    r.sizes = {10, 20, 40};
    CHECK(s.start(r, &err));
    s.stop();
    CHECK(!s.busy() && s.failed());
    CHECK(s.start(r, &err));
    finish(s);
    CHECK(!s.failed());
}
#endif

int main() {
    test_parse();
    test_fit();
    test_meter();
#ifdef HEAPRAY_TRACE_TOOL
    auto dir = fs::temp_directory_path() / ("heapray_complexity_tests_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    test_fixture(dir);
    test_study(dir);
    fs::remove_all(dir);
#endif
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::puts("all complexity tests passed");
    return 0;
}
