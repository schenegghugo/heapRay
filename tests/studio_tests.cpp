// Tests for the studio's model: command lines, compiler messages, child processes, and whole
// compile-run-open sessions (with every compiler found, under the real tracer).
#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include "heapray/probe.hpp"
#include "heapray/preferences.hpp"
#include "heapray/project.hpp"
#include "heapray/studio.hpp"

namespace fs = std::filesystem;
using namespace heapray;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

using Words = std::vector<std::string>;

static void test_split() {
    CHECK(split_command("").empty());
    CHECK((split_command("  -g   -O0 ") == Words{"-g", "-O0"}));
    CHECK((split_command("-DX='a b' \"c \\\" d\" e\\ f ''") == Words{"-DX=a b", "c \" d", "e f", ""}));
}

static void test_diagnostics() {
    auto d = parse_diagnostics(
        "a.cpp: In function 'int main()':\n"
        "a.cpp:7:3: error: expected ',' or ';' before 'std'\n"
        "    7 |   std::vector<P> v;\n"
        "a.cpp:8:3: warning: unused variable 'y' [-Wunused-variable]\n"
        "/dir/with:12:colons.hpp:3:1: note: declared here\n"
        "a.cpp:1:10: fatal error: nope.h: No such file or directory\n"
        "/usr/bin/ld.bfd: /tmp/cc.o: in function `main':\n"
        "/home/me/link.cpp:2:(.text+0x5): undefined reference to `foo()'\n"
        "/usr/bin/ld: crt1.o: in function `_start':\n"
        "(.text+0x1b): undefined reference to `main'\n"
        "collect2: error: ld returned 1 exit status\n"
        "g++: error: unrecognized command-line option '-nope'\n");
    CHECK(d.size() == 7);
    if (d.size() != 7) return;
    CHECK(d[0].severity == Diagnostic::Severity::Error && d[0].file == "a.cpp" && d[0].line == 7 && d[0].column == 3);
    CHECK(d[0].message == "expected ',' or ';' before 'std'" && d[0].hint.find("semicolon") != std::string::npos);
    CHECK(d[1].severity == Diagnostic::Severity::Warning && d[1].line == 8);
    CHECK(d[2].severity == Diagnostic::Severity::Note && d[2].file == "/dir/with:12:colons.hpp" && d[2].line == 3);
    CHECK(d[3].severity == Diagnostic::Severity::Error && d[3].line == 1 && d[3].hint.find("#include") != std::string::npos);
    CHECK(d[4].file == "/home/me/link.cpp" && d[4].line == 2 && d[4].message == "undefined reference to 'foo()'");
    CHECK(d[5].line == 0 && d[5].hint.find("main") != std::string::npos);
    CHECK(d[6].file.empty() && d[6].message.find("-nope") != std::string::npos);
}

static void test_linker_messages() {
    auto d = parse_diagnostics(
        "/usr/bin/ld.bfd: /tmp/ccLO.o: in function `main':\n"
        "/p/b.cpp:2: multiple definition of `main'; /tmp/ccLC.o:/p/a.cpp:1: first defined here\n"
        "/p/h.h:2: multiple definition of `twice(int)'; /tmp/ccYO.o:/p/h.h:2: first defined here\n"
        "ld.lld: error: duplicate symbol: main\n");
    CHECK(d.size() == 3);
    if (d.size() != 3) return;
    CHECK(d[0].file == "/p/b.cpp" && d[0].line == 2 && d[0].message == "multiple definition of 'main', also in a.cpp:1");
    CHECK(d[0].hint.find("two programs") != std::string::npos);
    CHECK(d[1].file == "/p/h.h" && d[1].hint.find("inline") != std::string::npos);
    CHECK(d[2].hint.find("two programs") != std::string::npos);
}

static void test_source_scan() {
    const std::string text =
        "#include <vector>\n"
        "struct S { void push(int v); };\n"
        "// int old() {\n"
        "void S::push(int v) {\n"
        "    if (v) { v = 1; }\n"
        "    const char* t = \"int no() {\";\n"
        "}\n"
        "int twice(int n);\n"
        "int main() {\n"
        "    int total = 0   // forgotten\n"
        "\n"
        "    for (;;) push(1);\n"
        "}\n";
    auto f = find_functions(text);
    CHECK(f.size() == 2);
    if (f.size() == 2) {
        CHECK(f[0].name == "push" && f[0].line == 4);
        CHECK(f[1].name == "main" && f[1].line == 9);
    }
    // GCC names the next word, on line 12: the place is after the 0 on line 10.
    SourcePlace at = missing_semicolon(text, 12, 5);
    CHECK(at.line == 10 && at.column == 18);
    CHECK(find_functions("").empty());
    missing_semicolon("", 3, 4);   // no such place: no crash
}

static void write(const fs::path& p, const std::string& text) { std::ofstream(p) << text; }
static void touch(const fs::path& p) { fs::last_write_time(p, fs::last_write_time(p) + std::chrono::seconds(5)); }

static void test_folders(const fs::path& base) {
    fs::path dir = base / "tree";
    for (const char* f : {"b/main.cpp", "a/one.cpp", "build/x.cpp", ".git/x", "other/CMakeCache.txt", "z.cpp", "data.txt", "x.o"}) {
        fs::create_directories((dir / f).parent_path());
        std::ofstream(dir / f) << "x";
    }
    std::ofstream(dir / "program") << "x";
    fs::permissions(dir / "program", fs::perms::owner_all);
    const std::vector<FolderEntry> all = list_folder(dir), wanted = {{dir / "a", true}, {dir / "b", true}, {dir / "data.txt", false}, {dir / "z.cpp", false}};
    CHECK(all == wanted);
    CHECK(list_folder(dir / "nope").empty());
    CHECK(inside(dir / "a", dir) && inside(dir, dir) && !inside(dir, dir / "a") && !inside(base / "tree2", dir) && !inside(dir / ".." / "x", dir) && !inside(dir, ""));

    ::setenv("XDG_DATA_HOME", (base / "data home").c_str(), 1);
    std::string error;
    const fs::path trash = base / "data home" / "Trash";
    CHECK(move_to_trash(dir / "b", &error) && !fs::exists(dir / "b") && fs::exists(trash / "files" / "b" / "main.cpp"));
    fs::create_directories(dir / "b");
    CHECK(move_to_trash(dir / "b", &error) && fs::exists(trash / "files" / "b.2") && fs::exists(trash / "files" / "b" / "main.cpp"));
    std::ifstream info(trash / "info" / "b.trashinfo");
    std::string line;
    CHECK(std::getline(info, line) && line == "[Trash Info]" && std::getline(info, line) && line.rfind("Path=/", 0) == 0 && line.find("heapray%20studio%20tests") != std::string::npos);
    CHECK(!move_to_trash(dir / "nope", &error) && !error.empty() && !fs::exists(trash / "info" / "nope.trashinfo"));
}

static void test_talk() {
    Process p;
    std::string error, out;
    Process::Options o;
    o.talk = true;
    CHECK(p.start({"cat"}, o, &error));
    const std::string much(3 << 20, 'x');   // more than any pipe holds
    p.write(much);
    for (int i = 0; i < 5000 && out.size() < much.size(); ++i) {
        p.poll(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(out == much);
    p.kill();
    p.write("to nobody");
    CHECK(p.start({"true"}, o, &error));
    for (int i = 0; i < 2000 && p.running(); ++i) {   // it does not listen: an error, not a signal
        p.write("x");
        p.poll(out);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(!p.running() && p.exit_code() == 0);
}

// The preferences: kept, damaged, and colours that can be read in every theme.
static void test_preferences(const fs::path& dir) {
    const fs::path conf = dir / "preferences.conf";
    Preferences p;
    CHECK(read_preferences({}) == p);
    p.theme = Preferences::Base::Light;
    p.color_blind = true;
    p.text_size = 150;
    p.own[Preferences::Base::Light]["accent"] = rgb(10, 120, 200);
    p.own[Preferences::Base::Dark]["comment"] = rgb(1, 2, 3);
    p.tab_width = 8;
    p.suggest = p.folding = p.close_brackets = false;
    p.line_spacing = 150;
    p.keys = {{"run", "Ctrl+R"}, {"fold", "Ctrl+="}};   // an = in the value too
    p.layout = {{"map.source", 0.25f}, {"code.bottom", 0.4375f}};
    Settings s;
    s.compiler = "clang++";
    s.more["future.thing"] = "kept";
    write_preferences(p, s.more);
    CHECK(save_settings(s, conf));
    Settings back = load_settings(conf);
    CHECK(read_preferences(back.more) == p && back.compiler == "clang++" && back.more["future.thing"] == "kept");
    write_preferences({}, back.more);   // the defaults leave nothing behind
    CHECK(back.more.size() == 1);

    // What makes no sense counts as not given; the rest is kept.
    std::ofstream(conf, std::ios::binary) << "look.theme=purple\nlook.text-size=9000\nlook.text-size\nlook.color-blind=perhaps\nlook.own.dark.accent=#12\nlook.own.dark.text=#gggggg\n"
                                          << "editor.tab-width=-4\neditor.line-spacing=99999999999\neditor.folding=no\n"
                                          << "layout.a=1.5\nlayout.b=x\nlayout.c=0.3x\nlayout.d=-0.2\nlayout.e=0.5\n" << std::string("\0\xff.\x01=\n=\n...=x", 14);
    p = read_preferences(load_settings(conf).more);
    Preferences only;
    only.folding = false;
    only.layout["e"] = 0.5f;   // the only size that makes sense
    CHECK(p == only);

    CHECK(read_color("#ffe500") == rgb(255, 229, 0) && color_text(rgb(255, 229, 0)) == "#ffe500" && !read_color("ffe500") && !read_color("#ffe50"));
    CHECK(std::abs(contrast(rgb(0, 0, 0), rgb(255, 255, 255)) - 21) < 0.01);

    // Every theme as it comes: 4.5 at least, wherever each text is written.
    for (auto base : {Preferences::Base::Dark, Preferences::Base::Light, Preferences::Base::Contrast})
        for (bool color_blind : {false, true}) {
            Preferences q;
            q.theme = base, q.color_blind = color_blind;
            const Theme t = make_theme(q);
            CHECK(hard_to_read(t).empty());
            auto least = [&](Color ink, std::initializer_list<Color> on) {
                double worst = 21;
                for (Color c : on) worst = std::min(worst, contrast(ink, c));
                return worst;
            };
            for (Color ink : {t.text, t.silver, t.dim, t.accent_ink, t.error_text, t.follow}) CHECK(least(ink, {t.bg, t.panel, t.raised}) >= kReadable);
            for (Color ink : t.levels) CHECK(least(ink, {t.bg, t.panel, t.raised}) >= kReadable);
            CHECK(least(t.text, {t.selected, t.chosen, t.raised_hi}) >= kReadable);
            CHECK(least(t.accent_ink, {t.chosen}) >= kReadable);
            for (Color ink : {t.keyword, t.string, t.directive, t.comment}) CHECK(contrast(ink, t.code_bg) >= kReadable);
            CHECK(contrast(t.on_accent, t.accent) >= kReadable);
            if (base == Preferences::Base::Contrast) CHECK(least(t.text, {t.bg, t.raised}) >= 7 && least(t.dim, {t.bg, t.raised}) >= 7);
        }

    // Your own colours: text of the accent stays readable whatever it is, the rest is said.
    Preferences q;
    q.theme = Preferences::Base::Light;
    q.own[q.theme]["accent"] = rgb(255, 255, 0);
    CHECK(make_theme(q).accent == rgb(255, 255, 0) && contrast(make_theme(q).accent_ink, make_theme(q).panel) >= kReadable && hard_to_read(make_theme(q)).empty());
    q.own[q.theme]["text"] = rgb(220, 220, 220);
    CHECK(!hard_to_read(make_theme(q)).empty());
    q.theme = Preferences::Base::Dark;   // each theme has its own
    CHECK(make_theme(q).accent == Theme{}.accent);
    q.own[q.theme]["background"] = rgb(255, 255, 255);   // the levels follow the background, not the name
    CHECK(make_theme(q).light && contrast(make_theme(q).levels[0], rgb(255, 255, 255)) >= kReadable);
}

static void test_project(const fs::path& base) {
    fs::path dir = base / "my program";
    fs::create_directories(dir / "sub");
    for (const char* f : {"b.cpp", "a.cc", "x.h", "notes.txt", ".hidden.cpp", "sub/c.cpp"}) write(dir / f, "\n");
    Project p;
    std::string err;
    CHECK(Project::open(dir.string() + "/", p, &err));
    CHECK(p.name() == "my program" && p.single.empty());
    CHECK((p.sources == std::vector<fs::path>{dir / "a.cc", dir / "b.cpp"}));
    CHECK((p.headers == std::vector<fs::path>{dir / "x.h"}));
    auto before = p.times();
    write(dir / "new.cpp", "");
    p.rescan();
    CHECK(p.sources.size() == 3 && p.times() != before);

    CHECK(Project::open(dir / "b.cpp", p, &err));
    CHECK(p.name() == "b" && p.sources.size() == 1 && p.headers.empty() && p.others == 3);
    CHECK(!Project::open(dir / "notes.txt", p, &err));
    CHECK(!Project::open(dir / "nothing", p, &err));
    CHECK(!Project::open(base, p, &err));   // no C++ file directly in it
    CHECK(p.name() == "b");                 // a failure changes nothing

    CHECK(check_name("stack.h").empty() && !check_name("").empty() && !check_name("../x").empty() && !check_name(".x").empty());

    Document d;
    std::string text;
    d.path = dir / "b.cpp";
    write(d.path, "one");
    CHECK(d.load(text, &err) && text == "one" && !d.changed_on_disk());
    CHECK(d.save("two") == Document::Saved::Yes);
    write(d.path, "theirs");
    touch(d.path);
    CHECK(d.changed_on_disk());
    CHECK(d.save("two") == Document::Saved::Yes);        // nothing of ours to save
    CHECK(d.save("mine") == Document::Saved::Conflict);
    CHECK(d.load(text, &err) && text == "theirs");
    CHECK(d.save("mine", true) == Document::Saved::Yes);
    Document fresh;
    fresh.path = dir / "b.cpp";
    CHECK(fresh.save("new file") == Document::Saved::Conflict);   // it exists: not ours
    CHECK(!d.rename(dir / "x.h", &err));
    CHECK(d.rename(dir / "c.cpp", &err) && fs::exists(dir / "c.cpp") && !fs::exists(dir / "b.cpp"));

    Settings s;
    s.compiler = "ccache g++";
    s.flags = "-O2 -DX='a=b'";
    s.record = "mine";
    s.last = "/home/me/my program";
    s.input = "10\n20\n\\n = not a new line\n";
    s.arguments = "--size 3";
    s.recent = "/a b/one\n/two";
    s.welcomed = "yes";
    fs::path conf = base / "conf" / "studio.conf";
    CHECK(load_settings(conf).compiler.empty());
    CHECK(save_settings(s, conf));
    Settings l = load_settings(conf);
    CHECK(l.compiler == s.compiler && l.flags == s.flags && l.record == s.record && l.last == s.last);
    CHECK(l.input == s.input && l.arguments == s.arguments && l.recent == s.recent && l.welcomed == s.welcomed);
}

static void test_start_preference() {
    ConfLines lines;
    CHECK(read_preferences(lines).start_menu);   // on, until it is turned off
    Preferences p;
    p.start_menu = false;
    write_preferences(p, lines);
    CHECK(lines == ConfLines({{"start.menu", "no"}}) && !read_preferences(lines).start_menu);
    write_preferences({}, lines);
    CHECK(lines.empty());
}

static std::string finish(Process& p) {
    std::string out;
    for (int i = 0; i < 1000 && p.poll(out); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return out;
}

static void test_process(const fs::path& dir) {
    Process p;
    std::string err;
    CHECK(p.start({"sh", "-c", "echo $X; pwd; echo oops >&2; exit 3"}, {dir.string(), "", false, {"X=1 2"}}, &err));
    CHECK(finish(p) == "1 2\n" + fs::canonical(dir).string() + "\noops\n");
    CHECK(p.exit_code() == 3 && p.signal() == 0 && !p.running());

    CHECK(!p.start({"/no/such/program"}, {}, &err));
    CHECK(err.find("/no/such/program") != std::string::npos);

    // On a terminal: the program sees one, and the bytes are unchanged.
    std::ofstream(dir / "in.txt") << "typed";
    CHECK(p.start({"sh", "-c", "test -t 1 && echo terminal; cat"}, {"", (dir / "in.txt").string(), true, {}}, &err));
    CHECK(finish(p) == "terminal\ntyped");

    CHECK(p.start({"sh", "-c", "kill -SEGV $$"}, {}, &err));
    finish(p);
    CHECK(p.signal() == SIGSEGV);

    // More than one read, nothing lost; and a child left behind does not block the end.
    CHECK(p.start({"sh", "-c", "head -c 3000000 /dev/zero; sleep 30 & exit 0"}, {}, &err));
    CHECK(finish(p).size() == 3000000);
    CHECK(p.exit_code() == 0);

    CHECK(p.start({"sleep", "30"}, {}, &err));
    p.kill();
    CHECK(!p.running());
}

#ifdef HEAPRAY_TRACE_TOOL
static std::string write_source(const fs::path& dir, const char* name, const std::string& code) {
    std::ofstream(dir / name) << code;
    return (dir / name).string();
}

static Program one(const std::string& source) { return {{source}, fs::path(source).parent_path(), fs::path(source).stem()}; }

static bool wait(Session& s, int seconds = 60) {
    for (int i = 0; i < seconds * 200 && s.busy(); ++i) {
        s.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return !s.busy();
}

static bool has_followed(const Replay& r, const std::string& name) {
    for (const auto& f : r.followed())
        if (f.name == name) return true;
    return false;
}

static void test_session(const fs::path& dir, const std::string& compiler) {
    std::fprintf(stderr, "sessions with %s\n", compiler.c_str());
    SessionOptions o;
    o.trace_tool = HEAPRAY_TRACE_TOOL;
    o.max_trace_bytes = 8 << 20;
    Session s(probe().machine, o);
    RunSettings rs;
    rs.compiler = compiler;
    std::string err;

    // A folder and a file name with spaces; arguments and input.
    std::string ok = write_source(dir, "my first, one.cpp",
                                  "#include <iostream>\n#include <string>\n"
                                  "int main(int argc, char** argv) {\n"
                                  "    int number = 0;\n"
                                  "    std::cin >> number;\n"
                                  "    std::cout << argc << ' ' << argv[1] << ' ' << number * 2 << std::endl;\n"
                                  "}\n");
    rs.arguments = "'a b'";
    rs.input = "21\n";
    for (Record r : {Record::FromMain, Record::OnlyMine}) {
        rs.record = r;
        CHECK(s.start(one(ok), rs, true, &err));
        CHECK(wait(s));
        CHECK(!s.failed());
        CHECK(s.program_output() == "2 a b 42\n");
        auto replay = s.take_replay();
        CHECK(replay != nullptr && replay->refused().empty());
        if (replay) {
            CHECK(has_followed(*replay, "number"));
            bool found = false;
            for (const auto& f : replay->files()) found = found || f == ok;
            CHECK(found);   // the editor's path and the map's are the same
        }
        CHECK(s.take_replay() == nullptr);
    }
    rs = RunSettings{};
    rs.compiler = compiler;

    // Compile only.
    CHECK(s.start(one(ok), rs, false, &err));
    CHECK(wait(s) && !s.failed() && s.take_replay() == nullptr);

    // A mistake: an error on the right line, and no run.
    std::string bad = write_source(dir, "bad.cpp", "int main() {\n    int x = 5\n    return x;\n}\n");
    CHECK(s.start(one(bad), rs, true, &err));
    CHECK(wait(s) && s.failed());
    CHECK(!s.diagnostics().empty() && s.diagnostics()[0].file == bad && s.diagnostics()[0].hint.find("semicolon") != std::string::npos);
    CHECK(s.program_output().empty() && s.take_replay() == nullptr);

    // A crash can be replayed.
    std::string crash = write_source(dir, "crash.cpp",
                                     "#include <cstdio>\nint main() {\n    std::puts(\"before\");\n"
                                     "    int* volatile p = nullptr;\n    *p = 1;\n}\n");
    CHECK(s.start(one(crash), rs, true, &err));
    CHECK(wait(s) && s.failed());
    CHECK(s.message().find("Segmentation fault") != std::string::npos);
    CHECK(s.crashed());
    CHECK(s.program_output() == "before\n");
    auto crashed = s.take_replay();
    CHECK(crashed != nullptr);
    if (crashed && crashed->size()) {
        uint64_t last = crashed->size() - 1;
        CHECK(crashed->refused().find("null pointer") != std::string::npos);
        CHECK(crashed->what(last) == "?");   // not a part of main's stack frame
        uint32_t line = crashed->line_id(last);
        CHECK(line != kNone && crashed->lines()[line].line == 5);
    }
    std::string literal = write_source(dir, "literal.cpp", "int main() {\n    char* s = const_cast<char*>(\"abc\");\n    s[0] = 'x';\n}\n");
    CHECK(s.start(one(literal), rs, true, &err));
    CHECK(wait(s) && s.crashed());
    auto changed = s.take_replay();
    CHECK(changed && changed->refused().find("only be read") != std::string::npos);

    // Two sources and a header: lines of both on the map, one object seen from both.
    fs::path multi = dir / "two files";
    fs::create_directories(multi);
    write(multi / "main.cpp", "#include \"box.h\"\nint main() {\n    Box box;\n    box.put(3);\n    return box.value_ - 3;\n}\n");
    write(multi / "box.cpp", "#include \"box.h\"\nvoid Box::put(int v) {\n    value_ = v;\n}\n");
    write(multi / "box.h", "#pragma once\nstruct Box {\n    void put(int v);\n    int value_ = 0;\n};\n");
    Project p;
    CHECK(Project::open(multi, p, &err));
    Program prog{{p.sources[0], p.sources[1]}, p.folder, p.name()};
    CHECK(s.start(prog, rs, true, &err));
    CHECK(wait(s) && !s.failed());
    if (auto r = s.take_replay()) {
        bool seen[2] = {};
        for (const auto& f : r->followed())
            if (f.name == "box")
                for (uint64_t ref : f.refs) {
                    uint32_t l = r->line_id(ref);
                    if (l == kNone) continue;
                    seen[0] |= r->lines()[l].file == (multi / "main.cpp").string();
                    seen[1] |= r->lines()[l].file == (multi / "box.cpp").string();
                }
        CHECK(seen[0] && seen[1]);
    } else CHECK(false);
    // Its functions, and a run recorded from one of them, with n in the arguments.
    CHECK(!s.program_path().empty());
    auto fns = Symbolizer::functions_of(s.program_path(), multi.string());
    CHECK(fns.size() == 2 && fns[0].name == "Box::put" && fns[0].decl.line == 2 && fns[1].name == "main");
    RunSettings from = rs;
    from.from = fns.empty() ? "" : fns[0].symbol;
    CHECK(s.start(prog, from, true, &err));
    CHECK(wait(s) && !s.failed());
    if (auto r = s.take_replay()) CHECK(r->function(0) == "Box::put");
    // An error in the header is reported there.
    write(multi / "box.h", "#pragma once\nstruct Box {\n    void put(int v);\n    int value_ = nope;\n};\n");
    CHECK(s.start(prog, rs, true, &err));
    CHECK(wait(s) && s.failed());
    CHECK(!s.diagnostics().empty() && fs::path(s.diagnostics()[0].file).lexically_normal() == multi / "box.h" && s.diagnostics()[0].line == 4);
    // Two mains: two programs in one folder.
    CHECK(s.start({{ok, crash}, dir, "both"}, rs, true, &err));
    CHECK(wait(s) && s.failed());
    CHECK(!s.diagnostics().empty() && s.diagnostics()[0].hint.find("two programs") != std::string::npos);
    CHECK(!s.start({{}, dir, "none"}, rs, true, &err));

    // An endless loop is stopped once it has recorded too much; or by hand.
    std::string loop = write_source(dir, "loop.cpp", "int main() {\n    volatile int i = 0;\n    while (true) i = i + 1;\n}\n");
    CHECK(s.start(one(loop), rs, true, &err));
    CHECK(wait(s) && s.failed());
    CHECK(s.message().find("endless loop") != std::string::npos);
    CHECK(s.start(one(loop), rs, true, &err));
    for (int i = 0; i < 4000 && s.phase() == Session::Phase::Compiling; ++i) {
        s.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(s.phase() == Session::Phase::Running);
    s.stop();
    CHECK(!s.busy() && !s.failed());
}

static void test_examples(const fs::path& dir, const std::string& compiler) {
    SessionOptions o;
    o.trace_tool = HEAPRAY_TRACE_TOOL;
    Session s(probe().machine, o);
    RunSettings rs;
    rs.compiler = compiler;
    std::string err;
    for (const auto& e : examples()) {
        fs::path folder = dir / "examples" / e.folder;
        fs::create_directories(folder);
        Program p{{}, folder, e.folder};
        for (const auto& f : e.files) {
            write(folder / f.name, f.text);
            if (is_source_file(f.name)) p.sources.push_back(folder / f.name);
        }
        rs.input = e.input;
        CHECK(s.start(p, rs, true, &err));
        CHECK(wait(s, 120));
        if (s.failed() || !s.diagnostics().empty()) {
            std::fprintf(stderr, "%s: %s\n%s\n", e.folder, s.message().c_str(), s.compiler_output().c_str());
            ++failures;
        }
        auto r = s.take_replay();
        CHECK(r != nullptr);
        if (!r) continue;
        // Output goes out line by line, as on a real terminal: each line is its own write.
        if (std::string(e.folder) == "growing") {
            int writes = 0;
            for (const auto& c : r->trace().syscalls) writes += c.enter.number == 1;
            CHECK(writes == 20);
        }
    }
}
#endif

int main() {
    fs::path dir = fs::temp_directory_path() / ("heapray studio tests " + std::to_string(::getpid()));
    fs::create_directories(dir);
    test_split();
    test_diagnostics();
    test_linker_messages();
    test_source_scan();
    test_project(dir);
    test_preferences(dir);
    test_folders(dir);
    test_talk();
    test_start_preference();
    test_process(dir);
#ifdef HEAPRAY_TRACE_TOOL
    auto compilers = find_compilers();
    if (compilers.empty()) std::puts("no compiler found: sessions not tested");
    for (const auto& c : compilers)
        if (c == "g++" || c == "clang++") test_session(dir, c);
    if (!compilers.empty()) test_examples(dir, compilers.front());
#endif
    fs::remove_all(dir);
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::puts("all studio tests passed");
    return 0;
}
