// Tests for what the editor knows of the code: JSON, the language client against a server with
// bad manners, then against the real clangd (if it is installed).
#include <chrono>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>

#include "heapray/language.hpp"

using namespace heapray;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

static bool until(LanguageServer& l, const std::function<bool()>& done, int ms = 15000) {
    for (int i = 0; i < ms / 2; ++i) {
        l.update();
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

static void test_json() {
    Json j;
    CHECK(Json::read(" {\"a\": [1, -2.5e1, true, null, \"x\\n\\u00e9\\ud83d\\ude00\\\"\"], \"b\": {}} ", j));
    CHECK(j["a"].items().size() == 5 && j["a"].items()[1].number() == -25 && j["a"].items()[2].boolean());
    CHECK(j["a"].items()[4].string() == "x\n\xc3\xa9\xf0\x9f\x98\x80\"");
    CHECK(j["b"].type() == Json::Type::Object && j["c"]["d"].is_null() && j["a"].number(7) == 7);
    Json again;
    CHECK(Json::read(j.write(), again) && again.write() == j.write());
    for (const char* bad : {"", "{", "[1,]", "{\"a\"}", "\"abc", "nul", "1 2", "{\"a\":1,}", "\"\\u12\"", "--1", "[1 2]"}) CHECK(!Json::read(bad, j));
    CHECK(!Json::read(std::string(100000, '['), j));   // too deep, and not a crash
    CHECK(Json("\x01").write() == "\"\\u0001\"");
}

static void test_manners() {
    const std::string file = "/nowhere/a b.cpp", text = "int é = 1;\nint x;\n";
    for (const char* manner : {"", "late", "split"}) {
        LanguageServer l;
        l.start({FAKE_CLANGD, manner});
        l.set_text(file, text, "-std=c++20");
        std::vector<Suggestion> first, second;
        bool answered = false, dropped = false;
        l.suggest(file, {0, 5}, [&](std::vector<Suggestion> s) { first = std::move(s), dropped = true; });
        l.suggest(file, {0, 6}, [&](std::vector<Suggestion> s) { second = std::move(s), answered = true; });   // replaces it
        CHECK(until(l, [&] { return answered; }));
        CHECK(!dropped);
        // Character 6 is after é, which is two bytes; its answer is turned back into characters.
        CHECK(second.size() == 1 && second[0].name == "at_0_7" && second[0].type == "int" && second[0].from == (TextPlace{0, 6}));
        CHECK(l.state() == LanguageServer::State::Ready && !l.knows(file) && !l.problems(file));
        l.close(file);
        l.suggest(file, {0, 0}, [&](auto) { CHECK(false); });   // closed: not asked
        until(l, [] { return false; }, 50);
    }
    for (const char* manner : {"broken", "dies"}) {   // started once more, then given up
        LanguageServer l;
        l.start({FAKE_CLANGD, manner});
        l.set_text(file, text, "");
        int answers = 0;
        for (int i = 0; i < 2; ++i) {
            l.suggest(file, {1, 4}, [&](auto) { ++answers; });
            until(l, [&] { return l.state() == LanguageServer::State::Failed; }, 1500);
        }
        CHECK(l.state() == LanguageServer::State::Failed && answers == 0);
    }
    {
        LanguageServer l;   // an error for an answer: nothing to suggest
        l.start({FAKE_CLANGD, "empty"});
        l.set_text(file, text, "");
        bool empty = false, no_call = false;
        l.suggest(file, {1, 4}, [&](std::vector<Suggestion> s) { empty = s.empty(); });
        l.call_help(file, {1, 4}, [&](CallHelp h) { no_call = h.text.empty(); });
        CHECK(until(l, [&] { return empty && no_call; }));
    }
    LanguageServer l;
    l.start({"/no/such/clangd"});
    CHECK(l.state() == LanguageServer::State::Missing);
    l.set_text(file, text, "");
    l.update();
}

static void test_choose() {
    auto named = [](const char* n, const char* order = "4") {
        Suggestion s;
        s.name = n;
        s.order = order;
        return s;
    };
    const std::vector<Suggestion> all = {named("assign"), named("push_back"), named("_M_push"), named("operator="), named("~vector"), named("pop_back"), named("size")};
    auto some = choose(all, "");
    CHECK(some.size() == 4 && some.front().name == "push_back" && some.back().name == "assign");
    some = choose(all, "pu");
    CHECK(some.size() == 1 && some[0].name == "push_back");
    CHECK(choose(all, "pback").size() == 2);       // letters left out
    CHECK(choose(all, "_M").size() == 1 && choose(all, "zz").empty());
    const auto words = words_of({"int counter = 10; x"});
    CHECK(choose(words, "coun").size() == 1 && choose(words, "retu").size() == 1);
}

static bool has(const std::vector<Suggestion>& all, const std::string& name) {
    for (const auto& s : all)
        if (s.name == name) return true;
    return false;
}

static void test_clangd() {
    LanguageServer l;
    l.start();
    if (l.state() == LanguageServer::State::Missing) {
        std::puts("clangd is not installed: not tested");
        return;
    }
    const std::string file = "/nowhere/demo/main.cpp", header = "/nowhere/demo/shape.h";
    // The header was never saved: it is known all the same.
    l.set_text(header, "#pragma once\n/// @brief How much it covers.\ndouble area(double width, double height);\n", "-std=c++20");
    const std::string text = "#include <vector>\n#include \"shape.h\"\nint main() {\n    std::vector<int> numbers;\n    numbers.push_back(1);\n    double a = area(1, 2);\n    return wrong;\n}\n";
    l.set_text(file, text, "-std=c++20 -g -O0 -Wall -fno-such-option-of-gcc");
    CHECK(until(l, [&] { return l.problems(file) != nullptr; }, 60000));
    CHECK(l.knows(file));
    if (const auto* p = l.problems(file)) CHECK(p->size() == 1 && (*p)[0].from == (TextPlace{6, 11}) && (*p)[0].message.find("wrong") != std::string::npos);

    std::vector<Suggestion> members, names;
    bool got = false;
    l.suggest(file, {4, 12}, [&](std::vector<Suggestion> s) { members = std::move(s), got = true; });
    CHECK(until(l, [&] { return got; }));
    CHECK(has(members, "push_back") && has(members, "size") && !has(members, "numbers"));
    got = false;
    l.suggest(file, {5, 17}, [&](std::vector<Suggestion> s) { names = std::move(s), got = true; });   // "ar"
    CHECK(until(l, [&] { return got; }));
    CHECK(has(names, "area"));
    for (const auto& s : names)
        if (s.name == "area") CHECK(s.parameters == "(double width, double height)" && s.type == "double");

    CallHelp call;
    got = false;
    l.call_help(file, {5, 23}, [&](CallHelp h) { call = std::move(h), got = true; });   // at the 2
    CHECK(until(l, [&] { return got; }));
    CHECK(call.text == "area(double width, double height) -> double" && call.text.substr(call.from, call.to - call.from) == "double height");
    CHECK(call.about == "How much it covers.");

    std::string about;
    l.about(file, {4, 6}, [&](std::string s) { about = std::move(s); });
    CHECK(until(l, [&] { return !about.empty(); }));
    CHECK(about.find("std::vector<int>") != std::string::npos);

    std::vector<Definition> where;
    l.find_definition(file, {5, 16}, [&](std::vector<Definition> d) { where = std::move(d); });
    CHECK(until(l, [&] { return !where.empty(); }));
    if (!where.empty()) CHECK(where[0].file == header && where[0].at == (TextPlace{2, 7}));

    // After a change, the errors are about the new text only.
    std::string fixed = text;
    fixed.replace(fixed.find("wrong"), 5, "0");
    l.set_text(file, fixed, "-std=c++20 -g -O0 -Wall -fno-such-option-of-gcc");
    CHECK(!l.problems(file));
    CHECK(until(l, [&] { return l.problems(file) != nullptr; }));
    if (const auto* p = l.problems(file)) CHECK(p->empty());
}

int main() {
    test_json();
    test_manners();
    test_choose();
    test_clangd();
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::puts("all language tests passed");
    return 0;
}
