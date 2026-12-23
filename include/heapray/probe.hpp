// heapRay: discover the hardware of the machine this runs on.
#pragma once

#include <string>
#include <vector>

#include "heapray/machine.hpp"

namespace heapray {

struct ProbeOptions {
    // Prefix for every /sys and /proc path. Tests point this at a fake tree.
    std::string sysroot = "/";
    // Run the cpuid instruction. Off when probing a fake tree from another machine.
    bool use_cpuid = true;
};

struct ProbeResult {
    Machine machine;
    std::vector<std::string> warnings;   // things we could not read, and why
};

ProbeResult probe(const ProbeOptions& opts = {});

}  // namespace heapray
