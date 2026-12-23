// Fixture for the symbolization test, built with -g -O2: std::vector's allocation is inlined
// from the standard library's headers, but its heap block should be attributed to this line.
#include <cstdio>
#include <vector>

int main() {
    std::vector<int> v(1000);                       // @vector
    for (size_t i = 0; i < v.size(); ++i) v[i] = int(i * 3);
    long sum = 0;
    for (int x : v) sum += x;
    std::printf("%ld\n", sum);
}
