// Fixture for the tracer test: a known pattern of stores, then one write() that reports where
// they went. The addresses travel inside the trace itself (as the write's data), so the test
// does not depend on where the loader placed this program.
//
// One store target per kind of memory: a global (the executable's data), a local (the stack),
// a small malloc block (the brk heap) and a large one (glibc gives it its own anonymous mmap).
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>

volatile uint32_t g_array[64];

int main() {
    for (uint32_t i = 0; i < 64; ++i) g_array[i] = 0xC0DE0000u + i;

    volatile uint32_t local[16];
    for (uint32_t i = 0; i < 16; ++i) local[i] = i;

    auto* small = static_cast<volatile uint32_t*>(std::malloc(64));
    auto* big = static_cast<volatile uint32_t*>(std::malloc(1 << 20));
    if (!small || !big) return 1;
    for (uint32_t i = 0; i < 16; ++i) small[i] = i;
    for (uint32_t i = 0; i < 16; ++i) big[i] = i;

    char msg[160];
    int n = std::snprintf(msg, sizeof msg, "g_array=%p stack=%p heap=%p mmap=%p\n",
                          static_cast<void*>(const_cast<uint32_t*>(g_array)),
                          static_cast<void*>(const_cast<uint32_t*>(local)),
                          static_cast<void*>(const_cast<uint32_t*>(small)),
                          static_cast<void*>(const_cast<uint32_t*>(big)));
    bool ok = write(1, msg, size_t(n)) == n;
    std::free(const_cast<uint32_t*>(big));
    std::free(const_cast<uint32_t*>(small));
    return ok ? 0 : 1;
}
