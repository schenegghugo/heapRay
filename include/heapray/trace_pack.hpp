// heapRay: the packed encoding of instruction, load and store records (.hrt version 4).
//
// Shared by the DynamoRIO client, which packs, and the reader, which unpacks. Plain C++ with no
// standard library, so the client can use it.
//
// Each RawRef becomes one header byte, sometimes followed by varints:
//   bits 0-1  kind: kInstr, kRead or kWrite, or 3 for a call or return instruction
//   Instr     bit 2 set: pc is the expected one (the previous instruction's pc + length).
//             bits 3-7: length 1..31; 0 means a varint length follows.
//             If bit 2 is clear, a zigzag varint of (pc - expected) follows.
//   3         As Instr, but bits 3-6 hold the length (1..15; 0: varint) and bit 7 is clear for
//             a call (kRefCall), set for a return (kRefReturn). Version 5.
//   Read      bits 2-7: size 1..63; 0 means a varint size follows.
//   Write     Then a zigzag varint of (address - previous load or store address).
// Varints are LEB128: 7 bits per byte, low bits first, high bit set on every byte but the last.
// Both predictions start at 0 in every record, so each record decodes on its own. A packed ref
// takes at most 16 bytes (1 + 5 + 10), the size of a RawRef: packing never grows a record.
#pragma once

#include <cstddef>
#include <cstdint>

#include "heapray/trace_format.hpp"

namespace heapray::hrt {

inline constexpr size_t kMaxPackedRefBytes = 16;

inline uint8_t* put_varint(uint8_t* p, uint64_t v) {
    while (v >= 0x80) {
        *p++ = uint8_t(v | 0x80);
        v >>= 7;
    }
    *p++ = uint8_t(v);
    return p;
}

// Returns null if the varint runs past `end` or is longer than 10 bytes.
inline const uint8_t* get_varint(const uint8_t* p, const uint8_t* end, uint64_t* v) {
    *v = 0;
    for (int shift = 0; shift < 70 && p < end; shift += 7) {
        uint8_t b = *p++;
        *v |= uint64_t(b & 0x7f) << shift;
        if (!(b & 0x80)) return p;
    }
    return nullptr;
}

inline uint64_t zigzag(uint64_t delta) {   // delta is a wrapped difference
    return (delta << 1) ^ uint64_t(int64_t(delta) >> 63);
}
inline uint64_t unzigzag(uint64_t z) { return (z >> 1) ^ (0 - (z & 1)); }

// Packs n refs into out, which must hold n * kMaxPackedRefBytes. Returns the bytes written.
inline size_t pack_refs(const RawRef* refs, uint32_t n, uint8_t* out) {
    uint8_t* p = out;
    uint64_t next_pc = 0, last_data = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const RawRef& r = refs[i];
        uint8_t* head = p++;
        if ((r.kind & kRefKindMask) == kInstr) {
            uint8_t h = kInstr;
            if (r.addr == next_pc) h |= 4;
            bool control = r.kind & (kRefCall | kRefReturn);
            uint32_t max_len = control ? 15 : 31;
            if (control) h = uint8_t(h | 3 | (r.kind & kRefReturn ? 0x80 : 0));
            if (r.size >= 1 && r.size <= max_len) h |= uint8_t(r.size << 3);
            else p = put_varint(p, r.size);
            if (r.addr != next_pc) p = put_varint(p, zigzag(r.addr - next_pc));
            *head = h;
            next_pc = r.addr + r.size;
        } else {
            uint8_t h = uint8_t(r.kind & 3);
            if (r.size >= 1 && r.size <= 63) h |= uint8_t(r.size << 2);
            else p = put_varint(p, r.size);
            p = put_varint(p, zigzag(r.addr - last_data));
            *head = h;
            last_data = r.addr;
        }
    }
    return size_t(p - out);
}

// Unpacks exactly n refs from [p, end) into out. False if the bytes are malformed, too few or
// too many.
inline bool unpack_refs(const uint8_t* p, const uint8_t* end, uint32_t n, RawRef* out) {
    uint64_t next_pc = 0, last_data = 0, v = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (p >= end) return false;
        uint8_t h = *p++;
        uint32_t kind = h & 3;
        RawRef& r = out[i];
        r.kind = kind;
        if (kind == kInstr || kind == 3) {
            uint32_t len = kind == 3 ? (h >> 3) & 15 : h >> 3;
            r.kind = kind == 3 ? (kInstr | (h & 0x80 ? kRefReturn : kRefCall)) : kInstr;
            if (len) r.size = len;
            else if (!(p = get_varint(p, end, &v)) || v > 0xffffffffu) return false;
            else r.size = uint32_t(v);
            if (h & 4) r.addr = next_pc;
            else if (!(p = get_varint(p, end, &v))) return false;
            else r.addr = next_pc + unzigzag(v);
            next_pc = r.addr + r.size;
        } else if (kind == kRead || kind == kWrite) {
            if (h >> 2) r.size = h >> 2;
            else if (!(p = get_varint(p, end, &v)) || v > 0xffffffffu) return false;
            else r.size = uint32_t(v);
            if (!(p = get_varint(p, end, &v))) return false;
            r.addr = last_data + unzigzag(v);
            last_data = r.addr;
        }
    }
    return p == end;
}

}  // namespace heapray::hrt
