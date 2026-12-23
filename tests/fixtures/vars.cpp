// Fixture for the symbolization test, built with -g -O0. Each line the test looks for carries a
// marker comment ("// @name"), so the test finds line numbers in this file instead of
// hard-coding them.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>

struct Point {
    int x;
    int y;
};

Point g_points[4];
static int counter;

// Writes the caller's local through a pointer.
int bump(int* p) {
    int before = *p;      // @read_through_pointer
    *p = before + 1;      // @write_through_pointer
    return before;
}

int main() {
    int x = 5;                                          // @store_x
    for (int i = 0; i < 4; ++i) g_points[i].y = i;      // @store_points
    bump(&x);                                           // @call_bump
    int* block = static_cast<int*>(std::malloc(8 * sizeof(int)));   // @malloc
    if (!block) return 1;
    block[3] = 7;                                       // @store_block
    counter += x;                                       // @update_counter
    char msg[32];
    int n = std::snprintf(msg, sizeof msg, "%d\n", counter + block[3]);
    std::free(block);
    return write(1, msg, size_t(n)) == n ? 0 : 1;
}
