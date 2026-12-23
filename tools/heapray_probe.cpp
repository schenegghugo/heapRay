// heapray-probe: print the hardware tree of this machine and optionally save it.
#include <cstdio>
#include <cstring>
#include <string>

#include "heapray/probe.hpp"

static void usage() {
    std::puts("usage: heapray-probe [-o machine.hrm] [--sysroot DIR] [--no-cpuid] [--load machine.hrm]\n"
              "  -o FILE         save the machine model to FILE\n"
              "  --sysroot DIR   read /sys and /proc under DIR instead of /\n"
              "  --no-cpuid      do not execute cpuid (implied by --sysroot)\n"
              "  --load FILE     print a previously saved machine model instead of probing");
}

int main(int argc, char** argv) {
    heapray::ProbeOptions opts;
    std::string out, in;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { usage(); std::exit(2); }
            return argv[++i];
        };
        if (a == "-o") out = next();
        else if (a == "--sysroot") { opts.sysroot = next(); opts.use_cpuid = false; }
        else if (a == "--no-cpuid") opts.use_cpuid = false;
        else if (a == "--load") in = next();
        else { usage(); return a == "-h" || a == "--help" ? 0 : 2; }
    }

    if (!in.empty()) {
        heapray::Machine m;
        if (!heapray::load(m, in)) { std::fprintf(stderr, "cannot read %s\n", in.c_str()); return 1; }
        std::fputs(heapray::to_text(m).c_str(), stdout);
        return 0;
    }

    auto res = heapray::probe(opts);
    std::fputs(heapray::to_text(res.machine).c_str(), stdout);
    for (const auto& w : res.warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
    if (!out.empty()) {
        if (!heapray::save(res.machine, out)) { std::fprintf(stderr, "cannot write %s\n", out.c_str()); return 1; }
        std::fprintf(stderr, "saved %s\n", out.c_str());
    }
    return 0;
}
