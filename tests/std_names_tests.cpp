// Tests for the names that `using namespace std;` made known: finding the directive, reading what
// clang said, writing std:: everywhere, then a real run of clang++ (if it is installed).
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include "heapray/std_names.hpp"

using namespace heapray;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

static bool has(const std::vector<StdName>& names, int line, const std::string& name) {
    for (const auto& n : names)
        if (n.line == line && n.name == name) return true;
    return false;
}

static void test_directive() {
    const std::string text = "// using namespace std;\nconst char* s = \"using namespace std;\";\n  using  namespace ::std ;\nusing namespace std::chrono;\nusing namespace stdx;\n";
    const auto found = find_using_std(text);
    CHECK(found.size() == 1 && found[0].line == 3);
    const std::string blank = blank_using_std(text);
    CHECK(blank.size() == text.size() && blank.find("::std") == std::string::npos && blank.find("std::chrono") != std::string::npos);
}

static void test_parse() {
    const std::string text = "using namespace std;\nint main() {\n    int count = 0;\n    cout << count;\n    vector<int> v;\n    string s;\n    oops();\n}\n";
    // As clang says it: cout is "corrected" to count, which must not matter.
    const std::string without =
        "<stdin>:4:5: error: use of undeclared identifier 'cout'; did you mean 'count'?\n"
        "<stdin>:3:9: note: 'count' declared here\n"
        "<stdin>:5:5: error: no template named 'vector'; did you mean 'std::vector'?\n"
        "/usr/include/c++/16/bits/stl_vector.h:460:11: note: 'std::vector' declared here\n"
        "<stdin>:6:5: error: unknown type name 'string'; did you mean 'std::string'?\n"
        "<stdin>:7:5: error: use of undeclared identifier 'oops'\n"
        "<stdin>:4:10: error: invalid operands to binary expression ('int' and 'int')\n";
    const std::string with = "<stdin>:7:5: error: use of undeclared identifier 'oops'\n";
    const auto names = std_names_from(with, without, "<stdin>", text);
    CHECK(names.size() == 3);
    CHECK(has(names, 4, "cout") && has(names, 5, "vector") && has(names, 6, "string"));
    CHECK(!has(names, 7, "oops"));   // wrong with the directive too: a real mistake
    const std::string fixed = write_std_everywhere(text, names);
    CHECK(fixed == "int main() {\n    int count = 0;\n    std::cout << count;\n    std::vector<int> v;\n    std::string s;\n    oops();\n}\n");
    // A directive that shares its line keeps the line.
    CHECK(write_std_everywhere("#include <x>\nint a; using namespace std; int b;\n", {}) == "#include <x>\nint a;  int b;\n");
}

static void test_real() {
    const fs::path fixture = fs::path(HEAPRAY_FIXTURES) / "using_std.cpp";
    std::ifstream in(fixture);
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    const fs::path dir = fs::temp_directory_path() / "heapray-std-names-test";
    fs::create_directories(dir);
    StdNameCheck check;
    check.start(text, ".cpp", "-std=c++20 -O0 -g", fixture.parent_path().string(), dir.string());
    for (int i = 0; i < 3000 && check.state() == StdNameCheck::State::Busy; ++i) {
        check.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (check.state() == StdNameCheck::State::Missing) {
        std::printf("clang++ is not installed: the real run is skipped\n");
        return;
    }
    CHECK(check.state() == StdNameCheck::State::Done);
    const auto& names = check.names();
    for (const auto& n : names) std::printf("  %d:%d %s\n", n.line, n.column, n.name.c_str());
    CHECK(has(names, 9, "vector") && has(names, 10, "string") && has(names, 14, "cout") && has(names, 14, "endl"));
    CHECK(has(names, 17, "cout") && has(names, 17, "max") && has(names, 17, "endl") && has(names, 18, "vector") && has(names, 18, "string"));
    CHECK(!has(names, 12, "sort"));    // found through its arguments: fine without the directive
    for (const auto& n : names) CHECK(n.name != "count" && n.name != "s" && n.name != "v");

    // Written out, it compiles without the directive.
    const std::string fixed = write_std_everywhere(text, names);
    CHECK(find_using_std(fixed).empty());
    const fs::path out = dir / "fixed.cpp";
    std::ofstream(out) << fixed;
    const std::string cmd = "clang++ -std=c++20 -fsyntax-only " + out.string() + " 2>&1";
    CHECK(std::system(cmd.c_str()) == 0);
    fs::remove_all(dir);
}

int main() {
    test_directive();
    test_parse();
    test_real();
    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::printf("std_names_tests: all passed\n");
    return failures ? 1 : 0;
}
