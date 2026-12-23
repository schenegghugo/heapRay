// Minimal SMBIOS reader: only what heapRay needs (type 17, memory devices).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "heapray/machine.hpp"

namespace heapray::smbios {

// Parses a raw SMBIOS structure table (the contents of /sys/firmware/dmi/tables/DMI).
// Empty slots are skipped.
std::vector<DimmInfo> memory_devices(const std::vector<uint8_t>& table);

// Guesses the memory channel letter from the bank and slot locator strings,
// e.g. "CHANNEL A" or "DIMM_B1". Returns 0 if no pattern matches.
char infer_channel(const std::string& bank, const std::string& slot);

}  // namespace heapray::smbios
