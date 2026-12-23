// The programs heapray-studio offers to start from: short, and each shows one thing on the map.
#include "heapray/studio.hpp"

namespace heapray {

// For the guided tour (tools/studio/tour.cpp): x at the start, to follow on the map; then a function
// whose work grows like n squared, and enough of the library to wait for RAM.
const Example& tour_program() {
    static const Example tour = {"tour", "The tour", "", "",
         {{"tour.cpp", R"(#include <iostream>

// p holds the address of x: *p is x itself.
void add_one(int* p) {
    *p = *p + 1;
}

// Tries every pair (i, j): twice the n, four times the work.
int count_pairs(int n) {
    int pairs = 0;
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j)
            if ((i + j) % 2 == 0) ++pairs;
    return pairs;
}

int main() {
    int x = 5;
    add_one(&x);
    std::cout << "x = " << x << std::endl;

    int n = 0;
    std::cin >> n;
    std::cout << count_pairs(n) << " pairs" << std::endl;
    return 0;
}
)"}}, "{n}"};
    return tour;
}

const std::vector<Example>& examples() {
    static const std::vector<Example> list = {
        {"variables", "Variables and pointers", "x is changed by its name, then through a pointer: the same place in memory.",
         "Map · follow x",
         {{"variables.cpp", R"(#include <cstdio>

// p holds the address of the caller's variable: *p is that variable.
void add_one(int* p) {
    *p = *p + 1;
}

int main() {
    int x = 5;              // on the stack
    add_one(&x);

    int* box = new int(x);  // on the heap
    *box = *box * 2;

    std::printf("x = %d, box = %d\n", x, *box);
    delete box;
    return 0;
}
)"}}},
        {"hello", "Hello World", "The smallest program. Follow its text from the program's file to the screen.",
         "Map · step by memory access",
         {{"hello.cpp", R"(#include <cstdio>

int main() {
    std::puts("Hello World!");
    return 0;
}
)"}}},
        {"grid", "Rows or columns first?", "The same sum twice: by rows, then by columns. One waits for memory much more often.",
         "Map · step by slow access",
         {{"grid.cpp", R"(#include <cstdio>

const int N = 128;
int grid[N][N];

// Neighbours in a row are neighbours in memory: one cache line brings 16 of them.
long sum_by_rows() {
    long sum = 0;
    for (int row = 0; row < N; ++row)
        for (int col = 0; col < N; ++col)
            sum += grid[row][col];
    return sum;
}

// Each step jumps a whole row ahead: another cache line every time.
long sum_by_columns() {
    long sum = 0;
    for (int col = 0; col < N; ++col)
        for (int row = 0; row < N; ++row)
            sum += grid[row][col];
    return sum;
}

int main() {
    for (int row = 0; row < N; ++row)
        for (int col = 0; col < N; ++col)
            grid[row][col] = row + col;
    long a = sum_by_rows();
    long b = sum_by_columns();
    std::printf("%ld %ld\n", a, b);
    return 0;
}
)"}}},
        {"growing", "A vector that grows", "Each time the vector is full, it moves to a bigger block of memory.",
         "Map · follow the heap blocks",
         {{"growing.cpp", R"(#include <cstdio>
#include <vector>

int main() {
    std::vector<int> v;
    for (int i = 0; i < 20; ++i) {
        v.push_back(i);
        std::printf("size %zu, room for %zu, at %p\n", v.size(), v.capacity(), (void*)v.data());
    }
    return 0;
}
)"}}},
        {"copying", "Copy or reference?", "One missing & and a whole vector is copied, on every call. The helper notices.",
         "Map · see what the helper noticed",
         {{"copying.cpp", R"(#include <cstdio>
#include <vector>

// Adds the numbers up. It only reads them...
long total(std::vector<int> numbers) {
    long sum = 0;
    for (int x : numbers)
        sum += x;
    return sum;
}

int main() {
    std::vector<int> numbers(1000, 2);
    long sum = 0;
    for (int day = 0; day < 5; ++day)
        sum += total(numbers);
    std::printf("%ld\n", sum);
    return 0;
}
)"}}},
        {"stack", "Two files and a header", "A small stack split across files, compiled together. Both files use the same memory.",
         "Code and Map · follow numbers",
         {{"main.cpp", R"(#include <cstdio>

#include "stack.h"   // what a Stack can do; how is in stack.cpp

int main() {
    Stack numbers;
    for (int i = 1; i <= 4; ++i)
        numbers.push(i * 10);
    while (!numbers.empty())
        std::printf("%d\n", numbers.pop());
    return 0;
}
)"},
          {"stack.cpp", R"(#include "stack.h"

void Stack::push(int value) {
    if (count_ < kRoom) {
        items_[count_] = value;
        ++count_;
    }
}

// The last one in is the first one out.
int Stack::pop() {
    --count_;
    return items_[count_];
}

bool Stack::empty() const {
    return count_ == 0;
}
)"},
          {"stack.h", R"(#pragma once

class Stack {
public:
    void push(int value);
    int pop();            // only when it is not empty
    bool empty() const;

private:
    static const int kRoom = 16;
    int items_[kRoom];
    int count_ = 0;
};
)"}}},
        {"sorting", "Two ways to sort", "Bubble sort and the library's sort, on the same numbers.",
         "Growth · expect O(n log n) of both",
         {{"main.cpp", R"(#include <algorithm>
#include <iostream>
#include <vector>

// Swaps neighbours that are in the wrong order, again and again.
void bubble_sort(std::vector<int>& v) {
    for (size_t end = v.size(); end > 1; --end)
        for (size_t i = 0; i + 1 < end; ++i)
            if (v[i] > v[i + 1])
                std::swap(v[i], v[i + 1]);
}

void library_sort(std::vector<int>& v) {
    std::sort(v.begin(), v.end());
}

int main() {
    int n = 0;
    std::cin >> n;   // the size: {n} in the input box

    std::vector<int> a;
    unsigned x = 1;
    for (int i = 0; i < n; ++i) {
        x = x * 1103515245 + 12345;   // numbers that look random
        a.push_back(int(x >> 16) % 1000);
    }
    std::vector<int> b = a;

    library_sort(b);
    bubble_sort(a);
    std::cout << (a == b ? "same result" : "different!") << std::endl;
    return 0;
}
)"}},
         "{n}\n"},
    };
    return list;
}

}  // namespace heapray
