// Fixture for the complexity test: `growth MODE N` builds N random ints in main, then calls
// work(), the measured function, which does something of a known complexity.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static long recursive_sum(const std::vector<int>& v, size_t i) {   // stack depth n
    return i == v.size() ? 0 : v[i] + recursive_sum(v, i + 1);
}

__attribute__((noinline)) long work(std::vector<int>& v, const char* mode) {
    long r = 0;
    if (!std::strcmp(mode, "constant")) {
        r = v.front() + v.back();
    } else if (!std::strcmp(mode, "search")) {     // v is sorted in main: O(log n)
        r = std::lower_bound(v.begin(), v.end(), 12345) - v.begin();
    } else if (!std::strcmp(mode, "linear")) {
        for (int x : v) r += x;
    } else if (!std::strcmp(mode, "sort")) {
        std::sort(v.begin(), v.end());
    } else if (!std::strcmp(mode, "quadratic")) {   // inversions, counted pair by pair
        for (size_t i = 0; i < v.size(); ++i)
            for (size_t j = i + 1; j < v.size(); ++j) r += v[i] > v[j];
    } else if (!std::strcmp(mode, "copy")) {        // O(n) time and O(n) memory
        std::vector<int> c(v);
        r = c[c.size() / 2];
    } else if (!std::strcmp(mode, "recursive")) {   // O(n) time and O(n) stack
        r = recursive_sum(v, 0);
    }
    return r;
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    size_t n = std::strtoul(argv[2], nullptr, 10);
    if (!std::strcmp(argv[2], "-") && std::scanf("%zu", &n) != 1) return 2;   // from its input
    std::vector<int> v(n);
    unsigned x = 1;
    for (auto& e : v) e = int((x = x * 1103515245u + 12345u) >> 8);
    if (!std::strcmp(argv[1], "search")) std::sort(v.begin(), v.end());
    long r = work(v, argv[1]);
    std::printf("%ld\n", r);
    return 0;
}
