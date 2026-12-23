// heapray-complexity: how the time and memory of one function grow with n, against a target.
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "heapray/complexity.hpp"
#include "heapray/paths.hpp"

namespace fs = std::filesystem;
using namespace heapray;

#ifndef HEAPRAY_TRACE_PATH
#define HEAPRAY_TRACE_PATH ""
#endif

namespace {

void usage() {
    std::puts(
        "usage: heapray-complexity [options] -- PROGRAM ARGS...\n"
        "Runs PROGRAM at several sizes n and measures how the steps (instructions) and the extra\n"
        "memory of one function grow, then compares them with the complexity you expected.\n"
        "Put {n} in the arguments where the size goes; the program also gets it as HEAPRAY_N.\n"
        "\n"
        "  --function NAME   the function to measure (default main); its first call is measured\n"
        "  --target SHAPE    the expected time: 1, log n, n, n log n, n^2, n^3\n"
        "  --memory SHAPE    the expected extra memory (same shapes)\n"
        "  --sizes A,B,...   the sizes to run (default: 6 doublings, chosen from the target)\n"
        "  --keep DIR        keep the traces, for heapray-sim or heapray-explain\n"
        "\n"
        "example:\n"
        "  heapray-complexity --function my_sort --target 'n log n' -- ./sort {n}\n"
        "\n"
        "Compile with -g, and keep the function from being inlined (-O0, or\n"
        "__attribute__((noinline))) so it can be found.");
}

std::string with_commas(uint64_t v) {
    std::string s = std::to_string(v);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}

std::string bytes(uint64_t v) {
    char b[32];
    if (v < 10 * 1024) std::snprintf(b, sizeof b, "%" PRIu64 " B", v);
    else if (v < 10 * 1024 * 1024) std::snprintf(b, sizeof b, "%.1f KiB", double(v) / 1024);
    else std::snprintf(b, sizeof b, "%.1f MiB", double(v) / (1024 * 1024));
    return b;
}

std::string ratio(double now, double before) {
    if (before <= 0) return "-";
    char b[32];
    std::snprintf(b, sizeof b, "×%.2f", now / before);
    return b;
}

std::string percent(double e) {
    if (!std::isfinite(e)) return "no fit";
    char b[32];
    std::snprintf(b, sizeof b, e < 0.1 ? "%.1f%%" : "%.0f%%", 100 * e);
    return b;
}

void report(bool memory, const std::vector<double>& ns, const std::vector<double>& ys, std::optional<Growth> target) {
    Verdict v = judge(memory, ns, ys, target);
    std::printf("  %s\n", v.growth.c_str());
    if (target) std::printf("  %s\n", v.expected.c_str());
    const char* mark = v.result == Verdict::Result::NoTarget ? "" : v.result == Verdict::Result::Worse ? "✗ " : "✓ ";
    std::printf("  %s%s\n  %s\n", mark, v.summary.c_str(), v.formula.c_str());
    std::printf("  how well each shape fits the %s (smaller is closer):", memory ? "memory" : "steps");
    for (const auto& f : v.fit.fits) std::printf("  %s %s", growth_name(f.growth), percent(f.error).c_str());
    std::printf("\n");
}

}  // namespace

int main(int argc, char** argv) {
    RunRequest req;
    std::optional<Growth> target, memory_target;
    std::vector<uint64_t> sizes;
    std::string keep;
    int i = 1;
    for (; i < argc; ++i) {
        std::string a = argv[i];
        auto shape = [&](std::optional<Growth>& out) {
            if (i + 1 >= argc) return false;
            out = parse_growth(argv[++i]);
            if (!out) std::fprintf(stderr, "heapray-complexity: unknown shape '%s' (try 1, log n, n, n log n, n^2, n^3)\n", argv[i]);
            return bool(out);
        };
        if (a == "--") { ++i; break; }
        if (a == "--function" && i + 1 < argc) req.function = argv[++i];
        else if (a == "--target") { if (!shape(target)) return 2; }
        else if (a == "--memory") { if (!shape(memory_target)) return 2; }
        else if (a == "--keep" && i + 1 < argc) keep = argv[++i];
        else if (a == "--sizes" && i + 1 < argc) {
            std::string list = argv[++i];
            for (size_t at = 0; at <= list.size();) {
                size_t comma = list.find(',', at);
                if (comma == std::string::npos) comma = list.size();
                uint64_t v = std::strtoull(list.substr(at, comma - at).c_str(), nullptr, 10);
                if (v) sizes.push_back(v);
                at = comma + 1;
            }
        } else if (a == "-h" || a == "--help") { usage(); return 0; }
        else { usage(); return 2; }
    }
    for (; i < argc; ++i) req.command.push_back(argv[i]);
    if (req.command.empty()) { usage(); return 2; }

    if (!sizes.empty() && sizes.size() < 3) {
        std::fprintf(stderr, "heapray-complexity: give at least 3 sizes\n");
        return 2;
    }

    // The tracer: HEAPRAY_TRACE, else the one built with this tool, else next to it.
    req.trace_tool = std::getenv("HEAPRAY_TRACE") ? std::getenv("HEAPRAY_TRACE") : heapray::installed("bin/heapray-trace", HEAPRAY_TRACE_PATH);
    if (req.trace_tool.empty() || access(req.trace_tool.c_str(), X_OK) != 0)
        req.trace_tool = (fs::read_symlink("/proc/self/exe").parent_path() / "heapray-trace").string();
    if (access(req.trace_tool.c_str(), X_OK) != 0) {
        std::fprintf(stderr, "heapray-complexity: cannot find heapray-trace (set HEAPRAY_TRACE)\n");
        return 1;
    }
    bool uses_n = false;
    for (const auto& a : req.command) uses_n |= a.find("{n}") != std::string::npos;

    std::string cmdline;
    for (const auto& a : req.command) cmdline += (cmdline.empty() ? "" : " ") + a;
    std::printf("Measuring %s in: %s\n", req.function.c_str(), cmdline.c_str());
    if (!uses_n) std::printf("(no {n} in the arguments: the program must read the size from HEAPRAY_N)\n");
    std::fflush(stdout);

    StudyRequest request;
    request.run = req;
    request.target = target;
    request.sizes = sizes;
    request.keep = keep;
    const uint64_t budget = request.step_budget;
    ComplexityStudy study;
    std::string error;
    study.start(request, &error);
    size_t shown = 0, notes = 0;
    uint64_t running = 0;
    while (true) {
        for (; shown < study.points().size(); ++shown) {
            std::fprintf(stderr, " %s steps\n", with_commas(study.points()[shown].s.steps).c_str());
            for (; notes < study.notes().size(); ++notes) std::fprintf(stderr, "note: %s\n", study.notes()[notes].c_str());
            running = 0;
        }
        if (study.measuring() != running) {
            running = study.measuring();
            if (running) std::fprintf(stderr, "  n=%-10" PRIu64 "...", running);
        }
        if (!study.busy()) break;
        study.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (study.stopped_early())
        std::printf("(bigger sizes would go over %s steps and take long to trace: stopped there)\n", with_commas(budget).c_str());
    if (!keep.empty()) std::printf("traces kept in %s\n", keep.c_str());
    if (study.failed()) {
        std::fprintf(stderr, "\nheapray-complexity: %s\n", study.error().c_str());
        if (study.error().find("no symbol") != std::string::npos)
            std::fprintf(stderr, "  Is the name right, and the function not inlined? Compile with -O0 or mark it "
                                 "__attribute__((noinline)).\n");
        return 1;
    }
    const std::vector<StudyPoint> points = study.sorted();

    std::vector<double> ns, steps, memory;
    std::printf("\n%10s %16s %8s %14s %8s\n", "n", "steps", "", "extra memory", "");
    for (const auto& p : points) {
        std::printf("%10" PRIu64 " %16s %8s %14s %8s\n", p.n, with_commas(p.s.steps).c_str(),
                    steps.empty() ? "" : ratio(double(p.s.steps), steps.back()).c_str(), bytes(p.s.memory()).c_str(),
                    memory.empty() ? "" : ratio(double(p.s.memory()), memory.back()).c_str());
        ns.push_back(double(p.n));
        steps.push_back(double(p.s.steps));
        memory.push_back(double(p.s.memory()));
    }
    if (study.not_returned())
        std::printf("note: %s did not return in every run (exit() or a crash?): counted to the end of the program\n",
                    req.function.c_str());

    std::printf("\nTime (steps: instructions executed inside %s and what it calls; the same on every run)\n",
                req.function.c_str());
    report(false, ns, steps, target);
    std::printf("\nMemory (extra: heap blocks allocated inside %s and still held, plus its deepest stack;\n"
                "        memory made before the call, such as its input, is not counted)\n",
                req.function.c_str());
    report(true, ns, memory, memory_target);
    const WindowStats& last = points.back().s;
    std::printf("  at n=%.0f: %s of heap at the peak (%" PRIu64 " allocation%s), %s of stack\n", ns.back(),
                bytes(last.peak_heap).c_str(), last.allocs, last.allocs == 1 ? "" : "s", bytes(last.stack).c_str());
    return 0;
}
