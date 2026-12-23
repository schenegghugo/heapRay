// Fixture for the simulator test: a known memory pattern. It writes, then reads twice, a 4 MiB
// array with a 64-byte stride (one store or load per cache line), then the same 16 KiB twice
// (fits in L1). It reports the array's address in its write(), like the other fixtures.
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>

constexpr size_t kBig = 4 << 20, kSmall = 16 << 10, kLine = 64;

int main() {
    auto* big = static_cast<volatile uint8_t*>(std::malloc(kBig));
    if (!big) return 1;
    for (size_t i = 0; i < kBig; i += kLine) big[i] = 1;          // pass 1: write every line
    unsigned sum = 0;
    for (int pass = 0; pass < 2; ++pass)                            // passes 2, 3: read every line
        for (size_t i = 0; i < kBig; i += kLine) sum += big[i];
    for (int pass = 0; pass < 2; ++pass)                            // the first 16 KiB, twice
        for (size_t i = 0; i < kSmall; i += kLine) sum += big[i];
    char msg[64];
    int n = std::snprintf(msg, sizeof msg, "big=%p sum=%u\n", const_cast<uint8_t*>(big), sum);
    std::free(const_cast<uint8_t*>(big));
    return write(1, msg, size_t(n)) == n ? 0 : 1;
}
