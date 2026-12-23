// heapray-view: step through a trace on a map of the machine.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "gfx.hpp"
#include "heapray/preferences.hpp"
#include "heapray/probe.hpp"
#include "heapray/replay.hpp"
#include "imgui.h"
#include "style.hpp"
#include "ui.hpp"

using namespace heapray;

static void usage() {
    std::puts(
        "usage: heapray-view [options] run.hrt\n"
        "Steps through a recorded run on a map of your machine: your source on the left, the\n"
        "caches and RAM in the middle, what each step did on the right.\n"
        "\n"
        "  --machine FILE      the machine model (from heapray-probe, timed by heapray-bench);\n"
        "                      default: probe this machine\n"
        "  --step N            start at step N\n"
        "  --follow NAME       start following this variable\n"
        "  --screenshot FILE   no window: save a PNG of the first screen and exit\n"
        "  --size WxH          window or screenshot size (default 1600x1000)\n"
        "  --theme NAME        for a screenshot: dark, light or contrast. The window takes the\n"
        "                      settings of heapray-studio\n"
        "  --focus PART        zoom the map on core0, L1d, L2, L3, tlb, ram or dimm at\n"
        "                      start; walk: show how the address is translated\n"
        "\n"
        "keys: Left/Right step, Tab next slow access, Space play/pause, Home/End, Esc back to the whole map");
}

int main(int argc, char** argv) {
    std::string trace, machine_path, screenshot;
    viewer::UiOptions ui;
    viewer::GfxOptions gfx;
    Preferences preferences;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        if (a == "--machine") { if (auto v = next()) machine_path = v; }
        else if (a == "--step") {   // 1-based, as on screen
            if (auto v = next()) ui.start_step = std::max<uint64_t>(std::strtoull(v, nullptr, 10), 1) - 1;
        }
        else if (a == "--follow") { if (auto v = next()) ui.follow = v; }
        else if (a == "--screenshot") { if (auto v = next()) screenshot = v; }
        else if (a == "--focus") { if (auto v = next()) ui.focus = v; }
        else if (a == "--size") {
            if (auto v = next()) std::sscanf(v, "%dx%d", &gfx.width, &gfx.height);
        }
        else if (a == "--theme") { if (auto v = next()) preferences = read_preferences({{"look.theme", v}}); }
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (trace.empty() && a[0] != '-') trace = a;
        else { usage(); return 2; }
    }
    if (trace.empty()) { usage(); return 2; }

    Machine machine;
    if (!machine_path.empty()) {
        if (!load(machine, machine_path)) {
            std::fprintf(stderr, "heapray-view: cannot read the machine model %s\n", machine_path.c_str());
            return 1;
        }
    } else {
        machine = probe().machine;
    }
    for (const auto& c : machine.components)
        if (auto* mi = std::get_if<MemoryInfo>(&c.info); mi && mi->latency_cycles.known()) ui.latencies_measured = true;

    std::fprintf(stderr, "heapray-view: reading %s...\n", trace.c_str());
    Replay replay;
    std::string error;
    if (!replay.open(trace, machine, {}, &error)) {
        std::fprintf(stderr, "heapray-view: %s\n", error.c_str());
        return 1;
    }
    if (replay.size() == 0) {
        std::fprintf(stderr, "heapray-view: %s has no instructions\n", trace.c_str());
        return 1;
    }

    gfx.headless = !screenshot.empty();
    gfx.title = "heapRay - " + trace;
    viewer::Gfx g;
    if (!g.init(gfx, &error)) {
        std::fprintf(stderr, "heapray-view: %s\n", error.c_str());
        return gfx.headless ? 77 : 1;   // 77: tests treat it as "skipped" (no Vulkan here)
    }
    viewer::load_fonts();
    if (gfx.headless) viewer::use(preferences);   // a picture does not depend on what you chose
    else viewer::use(read_preferences(load_settings(settings_path()).more));
    viewer::Ui view(replay, ui);
    auto frame = [&] { view.frame(); };
    if (gfx.headless) {
        if (!g.screenshot(frame, 4, screenshot, &error)) {
            std::fprintf(stderr, "heapray-view: %s\n", error.c_str());
            return 1;
        }
        std::fprintf(stderr, "heapray-view: saved %s (rendered on %s)\n", screenshot.c_str(), g.device_name().c_str());
        return 0;
    }
    g.run(frame);
    return 0;
}
