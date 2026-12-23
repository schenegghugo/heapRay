// heapray-studio: write a small C++ program, run it, and see on a map of your machine what it did.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#include "gfx.hpp"
#include "heapray/paths.hpp"
#include "heapray/probe.hpp"
#include "heapray/studio.hpp"
#include "studio.hpp"

using namespace heapray;
namespace fs = std::filesystem;

static void usage() {
    std::puts(
        "usage: heapray-studio [options] [folder | program.cpp]\n"
        "A folder is a program: all the .cpp files in it. Write one, press Run (F5), and step through what it did on a map of your machine.\n"
        "\n"
        "  --machine FILE      the machine model (from heapray-probe, timed by heapray-bench);\n"
        "                      default: probe this machine\n"
        "  --folder DIR        where new programs are saved (default: ~/heapray)\n"
        "  --compiler CXX      default: the last one used, $CXX, g++ or clang++\n"
        "  --flags \"...\"       default: the last ones used, or -std=c++20 -g -O0 -Wall -Wextra\n"
        "  --run               run the program at once\n"
        "  --version           say which heapRay this is\n"
        "  --size WxH          window or screenshot size (default 1600x1000)\n"
        "\n"
        "for tests and documentation:\n"
        "  --screenshot FILE   no window: save a PNG and exit (with --run: once the run is over)\n"
        "  --tab code|map      the tab to show after --run (default: map)\n"
        "  --measure FUNCTION [--target SHAPE] [--input TEXT]\n"
        "                      measure how it grows and show the Growth tab; {n} in TEXT is the size\n"
        "  --follow NAME, --step N, --focus PART: as in heapray-view\n"
        "\n"
        "the usual keys (File > Settings changes them): F5 run, F7 check for errors, F8 follow the name under the cursor on the map,\n"
        "Ctrl+G measure the function there, Ctrl+1/2/3 Code, Map, Growth, Ctrl+S save, Ctrl+O open;\n"
        "on the map: Left/Right step, Tab next slow access, Space play/pause, Home/End, Esc back to the whole computer");
}

int main(int argc, char** argv) {
    std::string machine_path, screenshot;
    studio::StudioOptions o;
    o.settings.compiler.clear();   // let the studio choose
    o.settings.flags.clear();
    viewer::GfxOptions gfx;
    bool run = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 < argc) return argv[++i];
            std::fprintf(stderr, "heapray-studio: %s needs a value\n", a.c_str());
            std::exit(2);
        };
        if (a == "--machine") machine_path = next();
        else if (a == "--folder") o.folder = next();
        else if (a == "--compiler") o.settings.compiler = next();
        else if (a == "--flags") o.settings.flags = next();
        else if (a == "--run") run = true;
        else if (a == "--screenshot") screenshot = next();
        else if (a == "--tab") o.show_map = next() != "code";
        else if (a == "--measure") o.measure = next();
        else if (a == "--input") o.settings.input = next();
        else if (a == "--target") {
            o.target = parse_growth(next());
            if (!o.target) { std::fputs("heapray-studio: unknown shape (try 1, log n, n, n log n, n^2, n^3)\n", stderr); return 2; }
        }
        else if (a == "--follow") o.view.follow = next();
        else if (a == "--focus") o.view.focus = next();
        else if (a == "--step") o.view.start_step = std::max<uint64_t>(std::strtoull(next().c_str(), nullptr, 10), 1) - 1;
        else if (a == "--size") std::sscanf(next().c_str(), "%dx%d", &gfx.width, &gfx.height);
        else if (a == "--version") { std::puts("heapRay " HEAPRAY_VERSION); return 0; }
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (o.open.empty() && a[0] != '-') o.open = a;
        else { usage(); return 2; }
    }
    std::error_code ec;
    if (o.folder.empty()) {
        const char* home = std::getenv("HOME");
        o.folder = (home && *home ? fs::path(home) : fs::current_path(ec)) / "heapray";
    }
    o.folder = fs::absolute(o.folder, ec);

    Machine machine;
    if (!machine_path.empty()) {
        if (!load(machine, machine_path)) {
            std::fprintf(stderr, "heapray-studio: cannot read the machine model %s\n", machine_path.c_str());
            return 1;
        }
    } else {
        machine = probe().machine;
    }
    for (const auto& c : machine.components)
        if (auto* mi = std::get_if<MemoryInfo>(&c.info); mi && mi->latency_cycles.known()) o.view.latencies_measured = true;

    SessionOptions so;
    const char* tool = std::getenv("HEAPRAY_TRACE");
    so.trace_tool = tool && *tool ? tool : heapray::installed("bin/heapray-trace", HEAPRAY_TRACE_PATH);
    o.trace_tool = so.trace_tool;
    Session session(std::move(machine), so);

    gfx.headless = !screenshot.empty();
    if (!gfx.headless) o.settings_file = settings_path();   // a screenshot does not depend on them
    o.start_menu = !gfx.headless && o.open.empty() && !run && o.measure.empty();
    o.homepage = HEAPRAY_HOMEPAGE;
    gfx.title = "heapRay studio";
    viewer::Gfx g;
    std::string error;
    if (!g.init(gfx, &error)) {
        std::fprintf(stderr, "heapray-studio: %s\n", error.c_str());
        return gfx.headless ? 77 : 1;   // 77: tests treat it as "skipped" (no Vulkan here)
    }
    viewer::load_fonts();
    studio::Studio window(session, o);
    if (run) window.run();
    else if (!o.measure.empty()) window.measure();
    if (gfx.headless) {
        while (window.busy()) {
            window.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!g.screenshot([&] { window.frame(); }, 6, screenshot, &error)) {
            std::fprintf(stderr, "heapray-studio: %s\n", error.c_str());
            return 1;
        }
        std::fprintf(stderr, "heapray-studio: %s\nheapray-studio: saved %s\n", window.status().c_str(), screenshot.c_str());
        return (run && session.failed()) || (!o.measure.empty() && (session.failed() || window.study().failed())) ? 1 : 0;
    }
    g.run([&] { window.frame(); if (window.wants_close()) g.request_close(); }, [&] { return window.may_close(); });
    return 0;
}
