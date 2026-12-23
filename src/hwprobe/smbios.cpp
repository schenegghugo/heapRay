#include "smbios.hpp"

#include <cctype>
#include <cstring>

namespace heapray::smbios {

namespace {

uint16_t u16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t u32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

std::string trim(std::string s) {
    size_t a = s.find_first_not_of(" \t"), z = s.find_last_not_of(" \t");
    return a == std::string::npos ? "" : s.substr(a, z - a + 1);
}

const char* ddr_name(uint8_t t) {
    switch (t) {
        case 0x12: return "DDR";
        case 0x13: return "DDR2";
        case 0x18: return "DDR3";
        case 0x1A: return "DDR4";
        case 0x1B: return "LPDDR";
        case 0x1C: return "LPDDR2";
        case 0x1D: return "LPDDR3";
        case 0x1E: return "LPDDR4";
        case 0x22: return "DDR5";
        case 0x23: return "LPDDR5";
        default: return "";
    }
}

std::string upper(std::string s) {
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// Letter following `key` (after optional separators), if it stands alone or is followed by a digit.
char letter_after(const std::string& s, const char* key) {
    for (size_t pos = s.find(key); pos != std::string::npos; pos = s.find(key, pos + 1)) {
        size_t i = pos + std::strlen(key);
        while (i < s.size() && (s[i] == ' ' || s[i] == '_' || s[i] == '-')) ++i;
        if (i >= s.size() || !std::isalpha(static_cast<unsigned char>(s[i]))) continue;
        char c = s[i];
        char next = i + 1 < s.size() ? s[i + 1] : '\0';
        if (next == '\0' || std::isdigit(static_cast<unsigned char>(next)) || next == ' ' || next == '_' || next == '-')
            return c;
    }
    return 0;
}

}  // namespace

char infer_channel(const std::string& bank, const std::string& slot) {
    std::string b = upper(bank), s = upper(slot);
    if (char c = letter_after(b, "CHANNEL")) return c;
    if (char c = letter_after(s, "CHANNEL")) return c;
    if (char c = letter_after(s, "DIMM")) return c;
    return 0;
}

std::vector<DimmInfo> memory_devices(const std::vector<uint8_t>& t) {
    std::vector<DimmInfo> out;
    size_t off = 0;
    while (off + 4 <= t.size()) {
        const uint8_t* h = t.data() + off;
        uint8_t type = h[0], len = h[1];
        if (len < 4 || off + len > t.size()) break;

        // Collect the string set that follows the formatted area.
        std::vector<std::string> strings;
        size_t p = off + len;
        while (p < t.size()) {
            size_t start = p;
            while (p < t.size() && t[p] != 0) ++p;
            if (p == start) { ++p; break; }   // empty string = end of set
            strings.emplace_back(reinterpret_cast<const char*>(t.data() + start), p - start);
            ++p;
        }
        if (strings.empty() && p < t.size() && t[p] == 0) ++p;   // "\0\0" terminator with no strings
        auto str = [&](uint8_t idx) { return idx && idx <= strings.size() ? trim(strings[idx - 1]) : std::string(); };

        if (type == 127) break;   // end of table
        if (type == 17 && len >= 0x15) {
            uint16_t size = u16(h + 0x0C);
            if (size != 0 && size != 0xFFFF) {
                DimmInfo d;
                if (size == 0x7FFF && len >= 0x20) d.size_bytes = uint64_t(u32(h + 0x1C) & 0x7FFFFFFF) << 20;
                else if (size & 0x8000) d.size_bytes = uint64_t(size & 0x7FFF) << 10;
                else d.size_bytes = uint64_t(size) << 20;
                d.slot = str(h[0x10]);
                d.bank = str(h[0x11]);
                d.ddr = ddr_name(h[0x12]);
                if (len >= 0x17) d.speed_mts = u16(h + 0x15);
                if (len >= 0x1B) d.part_number = str(h[0x1A]);
                if (len >= 0x22) d.configured_mts = u16(h + 0x20);
                if (len >= 0x5C && d.speed_mts == 0xFFFF) d.speed_mts = u32(h + 0x54);
                if (len >= 0x5C && d.configured_mts == 0xFFFF) d.configured_mts = u32(h + 0x58);
                if (char c = infer_channel(d.bank, d.slot)) d.channel = Fact<char>::of(c, Source::Inferred);
                out.push_back(std::move(d));
            }
        }
        off = p;
    }
    return out;
}

}  // namespace heapray::smbios
