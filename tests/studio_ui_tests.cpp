// Drives the studio's window with the keyboard, without a display: ImGui draws its frames, and
// nobody renders them.
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include "heapray/probe.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "studio.hpp"

namespace fs = std::filesystem;
using namespace heapray;

static int failures = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); ++failures; } \
    } while (0)

namespace studio {
struct StudioTest {
    static std::string name(Studio& s, int what, const fs::path& subject, const std::string& name, bool folder = false) {   // what: as Studio::Naming
        std::string error;
        s.naming_ = Studio::Naming(what);
        s.subject_ = subject;
        s.subject_folder_ = folder;
        s.field_ = name;
        return s.named(&error) ? "" : error;
    }
    static bool remove(Studio& s, const fs::path& subject, bool folder, bool for_good = false) {
        s.subject_ = subject;
        s.subject_folder_ = folder;
        return s.remove_subject(for_good);
    }
    static void ask(Studio& s, viewer::Action a) {   // as a click on its key
        s.asking_ = a;
        s.key_refused_.clear();
    }
    static bool asking(const Studio& s) { return s.asking_.has_value(); }
    static const std::string& key_refused(const Studio& s) { return s.key_refused_; }
    static size_t tour_at(const Studio& s) { return s.tour_ ? s.tour_->at : SIZE_MAX; }
    static std::string tour_trouble(const Studio& s) { return s.tour_ ? s.tour_->trouble : ""; }
    static bool follows(const Studio& s) { return s.view_ && s.view_->follows(); }
    static bool inside(const Studio& s) { return s.view_ && s.view_->looks_inside(); }
    static std::string map_moves(const Studio& s) { return s.view_ ? std::to_string(s.view_->moves()) : ""; }
    static size_t open_files(const Studio& s) { return s.files_.size(); }
    static fs::path front(const Studio& s) { return s.current_ ? s.current_->doc.path : fs::path(); }
    static void write_std(Studio& s, size_t which) {   // as from its menu; SIZE_MAX: everywhere
        s.write_std(*s.current_, which == SIZE_MAX ? nullptr : &s.current_->std_marks.at(which));
    }
    static bool open_root(Studio& s, const fs::path& p) {
        std::string error;
        return s.open_root(p, &error);
    }
};
}  // namespace studio
using studio::StudioTest;

static void frames(studio::Studio& s, int n = 3) {
    for (int i = 0; i < n; ++i) {
        ImGui::GetIO().DeltaTime = 1.0f / 60;
        ImGui::NewFrame();
        s.frame();
        ImGui::Render();
    }
}

static void press(studio::Studio& s, ImGuiKey key, ImGuiKey mod = ImGuiKey_None) {
    ImGuiIO& io = ImGui::GetIO();
    auto mods = [&](bool down) {
        for (ImGuiKey one : {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiMod_Alt})
            if (int(mod) & int(one)) io.AddKeyEvent(one, down);
    };
    mods(true);
    io.AddKeyEvent(key, true);
    frames(s);
    io.AddKeyEvent(key, false);
    mods(false);
    frames(s);
}

static void type(studio::Studio& s, const char* text) {
    ImGui::GetIO().AddInputCharactersUTF8(text);
    frames(s);
}

static void click(studio::Studio& s, float x, float y) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    frames(s);
    io.AddMouseButtonEvent(0, true);
    frames(s);
    io.AddMouseButtonEvent(0, false);
    frames(s);
}

// Press at one place, move in steps, let go at another.
static void drag(studio::Studio& s, ImVec2 from, ImVec2 to) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(from.x, from.y);
    frames(s);
    io.AddMouseButtonEvent(0, true);
    frames(s);
    for (int i = 1; i <= 5; ++i) {
        io.AddMousePosEvent(from.x + (to.x - from.x) * float(i) / 5, from.y + (to.y - from.y) * float(i) / 5);
        frames(s, 1);
    }
    io.AddMouseButtonEvent(0, false);
    frames(s);
}

// The rectangle of a pane, by the name of its child window ("explorer").
static ImRect pane_rect(const char* name) {
    const std::string part = std::string("/") + name + "_";
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
        if (w->Active && std::string(w->Name).find(part) != std::string::npos) return w->Rect();
    return ImRect();
}

static void wait(studio::Studio& s, Session& session) {
    for (int i = 0; i < 12000 && session.busy(); ++i) {
        frames(s, 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    frames(s);
}

static std::string read(const fs::path& p) {
    std::ifstream f(p);
    return {std::istreambuf_iterator<char>(f), {}};
}

static bool popup() { return ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel); }

int main() {
    auto compilers = find_compilers();
    if (compilers.empty()) {
        std::puts("no compiler found");
        return 77;   // skipped
    }
    fs::path dir = fs::temp_directory_path() / ("heapray_studio_ui_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    ::setenv("XDG_DATA_HOME", (dir / "data").c_str(), 1);   // not your trash
    const std::string code = "int main() {\n    int x = 1;\n    x = x + 1;\n    return 0;\n}\n";
    std::ofstream(dir / "a.cpp") << code;

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280, 800);
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    viewer::use({});
    viewer::load_fonts();
    {
        SessionOptions so;
        so.trace_tool = HEAPRAY_TRACE_TOOL;
        Session session(probe().machine, so);
        studio::StudioOptions o;
        o.folder = dir.string();
        o.open = (dir / "a.cpp").string();
        studio::Studio s(session, o);
        frames(s);
        CHECK(s.may_close());   // nothing changed yet

        // F8 before any run explains itself.
        press(s, ImGuiKey_F8);
        CHECK(s.status().find("Run the program first") != std::string::npos);

        // Type in the editor (a click on its first line), then close: it asks, Escape stays.
        click(s, 700, 160);
        press(s, ImGuiKey_Home, ImGuiMod_Ctrl);
        type(s, "// hi ");
        CHECK(!s.may_close());
        frames(s);
        CHECK(popup());
        press(s, ImGuiKey_Escape);
        CHECK(!popup() && !s.wants_close());
        CHECK(read(dir / "a.cpp") == code);

        // Ctrl+S saves; the comment makes the program wrong, and F5 says so.
        click(s, 700, 160);
        press(s, ImGuiKey_S, ImGuiMod_Ctrl);
        CHECK(read(dir / "a.cpp") == "// hi " + code);
        press(s, ImGuiKey_F5);
        wait(s, session);
        CHECK(session.failed() && !s.map_shown());

        // Undo, run again: the map opens.
        click(s, 700, 160);
        for (int i = 0; i < 10; ++i) press(s, ImGuiKey_Z, ImGuiMod_Ctrl);
        press(s, ImGuiKey_F5);
        wait(s, session);
        CHECK(read(dir / "a.cpp") == code);
        CHECK(!session.failed() && s.map_shown());

        // A file changed by another program: not overwritten without asking.
        std::string other = "// from another editor\n" + code;
        std::ofstream(dir / "a.cpp") << other;
        fs::last_write_time(dir / "a.cpp", fs::last_write_time(dir / "a.cpp") + std::chrono::seconds(5));
        for (int i = 0; i < 80; ++i) frames(s, 1);   // looked at once a second
        CHECK(s.status().find("loaded again") != std::string::npos);
        press(s, ImGuiKey_S, ImGuiMod_Ctrl);
        CHECK(read(dir / "a.cpp") == other);
    }
    {
        // F8 on a variable after a run shows the map again; a conflict asks first.
        std::ofstream(dir / "b.cpp") << "int x = 1;\nint main() { x = x + 1; }\n";
        SessionOptions so;
        so.trace_tool = HEAPRAY_TRACE_TOOL;
        Session session(probe().machine, so);
        studio::StudioOptions o;
        o.folder = dir.string();
        o.open = (dir / "b.cpp").string();
        o.show_map = false;
        studio::Studio s(session, o);
        frames(s);
        press(s, ImGuiKey_F5);
        wait(s, session);
        CHECK(!session.failed() && !s.map_shown());
        click(s, 700, 160);
        press(s, ImGuiKey_Home, ImGuiMod_Ctrl);
        for (int i = 0; i < 4; ++i) press(s, ImGuiKey_RightArrow);   // on x
        press(s, ImGuiKey_F8);
        CHECK(s.map_shown());
    }
    {
        studio::StudioOptions o;
        o.folder = dir.string();
        o.open = (dir / "b.cpp").string();
        Session session(probe().machine, {});
        studio::Studio s(session, o);
        frames(s);
        click(s, 700, 160);
        type(s, "// mine ");
        std::ofstream(dir / "b.cpp") << "// theirs\n";
        fs::last_write_time(dir / "b.cpp", fs::last_write_time(dir / "b.cpp") + std::chrono::seconds(5));
        press(s, ImGuiKey_S, ImGuiMod_Ctrl);
        CHECK(popup());
        CHECK(read(dir / "b.cpp") == "// theirs\n");
    }
    {
        // A program of two files: edit both, F5 saves both and compiles them together.
        fs::path multi = dir / "pair";
        fs::create_directories(multi);
        std::ofstream(multi / "main.cpp") << "#include \"twice.h\"\nint main() { return twice(0); }\n";
        std::ofstream(multi / "twice.cpp") << "#include \"twice.h\"\nint twice(int v) { return 2 * v; }\n";
        std::ofstream(multi / "twice.h") << "#pragma once\nint twice(int v);\n";
        SessionOptions so;
        so.trace_tool = HEAPRAY_TRACE_TOOL;
        Session session(probe().machine, so);
        studio::StudioOptions o;
        o.folder = dir.string();
        o.open = multi.string();
        o.settings_file = dir / "conf";
        o.show_map = false;
        studio::Studio s(session, o);
        frames(s);
        CHECK(s.project().sources.size() == 2 && s.project().headers.size() == 1);
        for (const char* f : {"main.cpp", "twice.cpp"}) {
            CHECK(s.show_file(multi / f));
            frames(s);
            click(s, 700, 160);
            press(s, ImGuiKey_Home, ImGuiMod_Ctrl);
            type(s, "/* edited */ ");
            CHECK(read(multi / f).find("edited") == std::string::npos);
        }
        // Closing asks about both; Escape, then run.
        CHECK(!s.may_close());
        frames(s);
        CHECK(popup());
        press(s, ImGuiKey_Escape);
        press(s, ImGuiKey_F5);
        wait(s, session);
        CHECK(!session.failed());
        CHECK(read(multi / "main.cpp").rfind("/* edited */", 0) == 0 && read(multi / "twice.cpp").rfind("/* edited */", 0) == 0);

        // A conflict in the file that is not in front still stops the run and asks.
        click(s, 700, 160);
        press(s, ImGuiKey_Home, ImGuiMod_Ctrl);
        type(s, "/* mine */ ");
        CHECK(s.show_file(multi / "main.cpp"));
        frames(s);
        std::ofstream(multi / "twice.cpp") << "// theirs\n";
        fs::last_write_time(multi / "twice.cpp", fs::last_write_time(multi / "twice.cpp") + std::chrono::seconds(5));
        press(s, ImGuiKey_F5);
        CHECK(popup() && !session.busy());
        CHECK(read(multi / "twice.cpp") == "// theirs\n");
        press(s, ImGuiKey_Escape);

        // The program is remembered.
        CHECK(load_settings(dir / "conf").last == multi.string());
        studio::StudioOptions again;
        again.folder = dir.string();
        again.settings_file = dir / "conf";
        studio::Studio next(session, again);
        CHECK(next.project().folder == multi);
    }
    {
        // Growth: measure one function, then see a small run of it on the map.
        fs::path grow = dir / "grow";
        fs::create_directories(grow);
        std::ofstream(grow / "main.cpp") << "#include <iostream>\nint work(int n) {\n    int s = 0;\n    for (int i = 0; i < n; ++i)\n"
                                            "        for (int j = 0; j < n; ++j) s += i ^ j;\n    return s;\n}\n"
                                            "int main() { int n = 0; std::cin >> n; std::cout << work(n) << std::endl; }\n";
        SessionOptions so;
        so.trace_tool = HEAPRAY_TRACE_TOOL;
        Session session(probe().machine, so);
        studio::StudioOptions o;
        o.folder = dir.string();
        o.open = grow.string();
        o.trace_tool = so.trace_tool;
        o.settings.input = "{n}";
        o.measure = "work";
        o.target = Growth::Linear;
        studio::Studio s(session, o);
        frames(s);
        s.measure();
        for (int i = 0; i < 60000 && s.busy(); ++i) {
            frames(s, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(!s.busy() && !s.study().failed() && s.study().points().size() >= 4);
        std::vector<double> ns, steps;
        for (const auto& p : s.study().sorted()) ns.push_back(double(p.n)), steps.push_back(double(p.s.steps));
        Verdict v = judge(false, ns, steps, o.target);
        CHECK(v.fit.best == Growth::Quadratic && v.result == Verdict::Result::Worse);
        CHECK(!s.growth_compared());   // nothing before it
        // Measured again: the first one is shown faded, to compare with.
        s.measure();
        frames(s);
        CHECK(!s.growth_compared() || s.busy());   // while measuring: compared with the last one
        for (int i = 0; i < 60000 && s.busy(); ++i) {
            frames(s, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(!s.busy() && s.growth_compared());
        s.keep_reference(true);
        s.measure();
        for (int i = 0; i < 60000 && s.busy(); ++i) {
            frames(s, 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(s.growth_compared());   // still the kept one
        CHECK(!s.map_shown());
        s.run_from("_Z4worki", 4);
        wait(s, session);
        frames(s);
        CHECK(!session.failed() && s.map_shown());
    }
    {
        // The helper: a needless copy is noticed, fixed on request, and gone after the next run.
        fs::path copies = dir / "copies";
        fs::create_directories(copies);
        const std::string flawed = "#include <vector>\nlong total(std::vector<int> v) {\n    long s = 0;\n    for (size_t i = 0; i < v.size(); ++i) s += v[i];\n    return s;\n}\n"
                                   "int main() {\n    std::vector<int> v(100, 1);\n    return int(total(v)) - 100;\n}\n";
        std::ofstream(copies / "main.cpp") << flawed;
        SessionOptions so;
        so.trace_tool = HEAPRAY_TRACE_TOOL;
        Session session(probe().machine, so);
        studio::StudioOptions o;
        o.folder = dir.string();
        o.open = copies.string();
        o.settings_file = dir / "conf2";
        studio::Studio s(session, o);
        auto run = [&] {
            s.run();
            wait(s, session);
            for (int i = 0; i < 4000 && !s.advised(); ++i) {
                frames(s, 1);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            frames(s);
        };
        run();
        CHECK(s.advised() && s.findings().size() == 1 && s.gone().empty());
        if (s.findings().size() == 1) {
            const Finding f = s.findings()[0];
            CHECK(f.kind == Finding::Kind::Copy && f.line == 2 && f.function == "total" && f.bytes == 400);
            s.show_finding(0);
            s.show_fix();
            frames(s);
            s.apply_fix(f);
            frames(s);
            press(s, ImGuiKey_S, ImGuiMod_Ctrl);
            CHECK(read(copies / "main.cpp").find("long total(const std::vector<int> &v) {") != std::string::npos);
            press(s, ImGuiKey_Z, ImGuiMod_Ctrl);   // one undo takes all of it back
            press(s, ImGuiKey_S, ImGuiMod_Ctrl);
            CHECK(read(copies / "main.cpp") == flawed);
            s.apply_fix(f);
            run();
            CHECK(!session.failed() && s.findings().empty() && s.gone().size() == 1);
            // Again with a loop that clang-tidy understands: its last answer must not be read twice.
            std::string tidy = flawed;
            tidy.replace(tidy.find("for (size_t i = 0; i < v.size(); ++i) s += v[i];"), 48, "for (int x : v) s += x;");
            std::ofstream(copies / "main.cpp") << tidy;
            fs::last_write_time(copies / "main.cpp", fs::last_write_time(copies / "main.cpp") + std::chrono::seconds(5));
            frames(s, 90);   // it looks at the disk every second
            run();
            CHECK(s.findings().size() == 1);
            if (s.findings().size() == 1) s.apply_fix(Finding(s.findings()[0]));
            run();
            CHECK(!session.failed() && s.findings().empty() && s.gone().size() == 1);
        }
    }
    {
        // The explorer: a root with three programs. Run follows the file in front.
        const fs::path root = dir / "root";
        for (const char* n : {"one", "two", "three"}) fs::create_directories(root / n);
        std::ofstream(root / "one" / "main.cpp") << "#include \"part.h\"\nint main() { return part(); }\n";
        std::ofstream(root / "one" / "part.cpp") << "int part() { return 0; }\n";
        std::ofstream(root / "one" / "part.h") << "#pragma once\nint part();\n";
        std::ofstream(root / "two" / "main.cpp") << "int main() { return 0; }\n";
        std::ofstream(root / "three" / "a.cpp") << "int main() { return 0; }\n";
        std::ofstream(root / "three" / "b.cpp") << "int main() { return 0; }\n";
        SessionOptions so;
        so.trace_tool = HEAPRAY_TRACE_TOOL;
        Session session(probe().machine, so);
        studio::StudioOptions o;
        o.folder = (dir / "mine").string();
        o.settings_file = dir / "conf3";
        {
            heapray::Settings before;
            before.root = root.string();
            before.last = (root / "one").string();
            save_settings(before, o.settings_file);
        }
        studio::Studio s(session, o);
        frames(s);
        CHECK(s.root() == root && s.project().folder == root / "one" && s.project().sources.size() == 2);
        CHECK(s.show_file(root / "two" / "main.cpp"));
        frames(s);
        CHECK(s.project().folder == root / "two" && s.project().single.empty() && s.project().sources.size() == 1);
        press(s, ImGuiKey_F5);
        wait(s, session);
        CHECK(!session.failed() && s.map_shown() && session.program_path().find("two") != std::string::npos);
        s.show(studio::Studio::Tab::Code);
        // Two files with a main: each is a program.
        CHECK(s.show_file(root / "three" / "b.cpp"));
        frames(s);
        CHECK(s.project().single == root / "three" / "b.cpp");
        CHECK(s.show_file(root / "three" / "a.cpp"));
        frames(s);
        CHECK(s.project().single == root / "three" / "a.cpp");
        press(s, ImGuiKey_F5);
        wait(s, session);
        CHECK(!session.failed());
        s.show(studio::Studio::Tab::Code);
        // A header is not a program; its folder holds one.
        CHECK(s.show_file(root / "one" / "part.h"));
        frames(s);
        CHECK(s.project().folder == root / "one" && s.project().single.empty());
        // Files from elsewhere do not change what Run is about.
        std::ofstream(dir / "elsewhere.cpp") << "int main() {}\n";
        CHECK(s.show_file(dir / "elsewhere.cpp"));
        frames(s);
        CHECK(s.project().folder == root / "one");
        // Files and folders: added, renamed with what is open in them, deleted; never outside the root.
        enum { kFile = 1, kFolder = 2, kRename = 3 };
        CHECK(StudioTest::name(s, kFolder, root, "four").empty() && fs::is_directory(root / "four"));
        CHECK(StudioTest::name(s, kFile, root / "four", "main.cpp").empty());
        frames(s);
        CHECK(StudioTest::front(s) == root / "four" / "main.cpp" && !fs::exists(root / "four" / "main.cpp"));
        CHECK(s.project().folder == root / "four" && s.editor()->GetText().find("int main()") != std::string::npos);
        press(s, ImGuiKey_S, ImGuiMod_Ctrl);
        CHECK(fs::exists(root / "four" / "main.cpp"));
        CHECK(!StudioTest::name(s, kFile, root / "four", "main.cpp").empty());
        CHECK(!StudioTest::name(s, kFile, root / "four", "../up.cpp").empty());
        CHECK(!StudioTest::name(s, kFile, dir, "out.cpp").empty() && !fs::exists(dir / "out.cpp"));
        CHECK(StudioTest::name(s, kRename, root / "four", "five", true).empty());
        frames(s);
        CHECK(StudioTest::front(s) == root / "five" / "main.cpp" && s.project().folder == root / "five" && !fs::exists(root / "four"));
        CHECK(StudioTest::name(s, kRename, root / "five" / "main.cpp", "start").empty());
        frames(s);
        CHECK(StudioTest::front(s) == root / "five" / "start.cpp" && fs::exists(root / "five" / "start.cpp"));
        press(s, ImGuiKey_F5);
        wait(s, session);
        CHECK(!session.failed());
        s.show(studio::Studio::Tab::Code);
        CHECK(!StudioTest::remove(s, dir / "elsewhere.cpp", false) && fs::exists(dir / "elsewhere.cpp"));
        CHECK(!StudioTest::remove(s, root, true) && fs::exists(root));
        const size_t open = StudioTest::open_files(s);
        CHECK(StudioTest::remove(s, root / "five", true) && !fs::exists(root / "five") && fs::exists(dir / "data" / "Trash" / "files" / "five" / "start.cpp"));
        frames(s);
        CHECK(StudioTest::open_files(s) == open - 1 && s.project().folder != root / "five");
        // A folder without any C++: shown, and ready for a first file.
        fs::create_directories(dir / "fresh");
        CHECK(StudioTest::open_root(s, dir / "fresh"));
        frames(s);
        CHECK(s.root() == dir / "fresh" && StudioTest::open_files(s) == 0 && !s.editor());
        press(s, ImGuiKey_F5);   // nothing to run: it says so
        CHECK(!session.busy() && s.status().find(".cpp") != std::string::npos);
        CHECK(StudioTest::name(s, kFile, dir / "fresh", "a").empty());
        frames(s);
        press(s, ImGuiKey_F5);
        wait(s, session);
        CHECK(!session.failed() && fs::exists(dir / "fresh" / "a.cpp"));
        CHECK(!StudioTest::open_root(s, dir / "no such folder") && s.root() == dir / "fresh");
        CHECK(StudioTest::open_root(s, root));
        frames(s);
        // Files that come and go beside the studio.
        fs::remove_all(root / "two");
        frames(s, 90);
        CHECK(load_settings(dir / "conf3").root == root.string());
    }
    {
        // Typing: suggestions, the parameters of a call, where a name is defined, folding.
        fs::path typed = dir / "typed";
        fs::create_directories(typed);
        const std::string before = "#include <vector>\n#include \"add.h\"\n\nint main() {\n    std::vector<int> numbers;\n    ";
        std::ofstream(typed / "main.cpp") << before << "\n    return 0;\n}\n";
        std::ofstream(typed / "add.h") << "#pragma once\nint add_both(int first, int second);\n";
        std::ofstream(typed / "add.cpp") << "#include \"add.h\"\nint add_both(int first, int second) {\n    return first + second;\n}\n";
        Session session(probe().machine, {});
        studio::StudioOptions o;
        o.folder = dir.string();
        o.open = typed.string();
        studio::Studio s(session, o);
        frames(s);
        auto until = [&](auto done, int ms = 20000) {
            for (int i = 0; i < ms / 5 && !done(); ++i) {
                frames(s, 1);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return done();
        };
        const std::string file = (typed / "main.cpp").string();
        const bool clangd = s.language().state() != LanguageServer::State::Missing;
        if (clangd) CHECK(until([&] { return s.language().knows(file) && s.language().knows((typed / "add.cpp").string()) == false; }, 60000));
        click(s, 700, 160);
        s.editor()->SetCursor(TextEditor::DocPos(5, 4));
        frames(s);
        auto line = [&] { return s.editor()->GetLineText(5); };
        if (clangd) {
            type(s, "n");
            type(s, "um");
            CHECK(until(popup));
            until([] { return false; }, 300);
            press(s, ImGuiKey_Tab);
            CHECK(line() == "    numbers");
            CHECK(!popup());
            type(s, ".");
            type(s, "pu");
            CHECK(until(popup));
            until([] { return false; }, 300);
            press(s, ImGuiKey_Enter);
            CHECK(line() == "    numbers.push_back");
            type(s, "(");
            CHECK(until([&] { return s.call_shown().find("push_back") != std::string::npos; }));
            CHECK(!popup());
            type(s, "add_b");
            CHECK(until(popup));
            until([] { return false; }, 300);
            press(s, ImGuiKey_Tab);
            CHECK(line().find("numbers.push_back(add_both") == 4);
            type(s, "(");
            CHECK(until([&] { return s.call_shown().find("int first") != std::string::npos; }));
            type(s, "1, 2");
            press(s, ImGuiKey_End);
            type(s, ";");
            CHECK(until([&] { return s.call_shown().empty(); }));
            CHECK(line() == "    numbers.push_back(add_both(1, 2));");
            until([] { return false; }, 400);
            CHECK(!popup());
            // A whole word typed: Enter starts a line, and chooses nothing.
            press(s, ImGuiKey_Enter);
            type(s, "int size = 3");
            press(s, ImGuiKey_Enter);
            CHECK(s.editor()->GetLineText(6) == "    int size = 3");
            press(s, ImGuiKey_Z, ImGuiMod_Ctrl);
            const std::string as_it_was = s.editor()->GetText();
            s.editor()->SetCursor(TextEditor::DocPos(1, 99));
            press(s, ImGuiKey_End);
            press(s, ImGuiKey_Enter);
            type(s, "#include <");
            type(s, "iost");
            CHECK(until(popup));
            until([] { return false; }, 300);
            press(s, ImGuiKey_Tab);
            CHECK(s.editor()->GetLineText(2).rfind("#include <iostream", 0) == 0);
            const std::string included = s.editor()->GetLineText(2);
            CHECK(std::count(included.begin(), included.end(), '>') <= 1);
            for (int i = 0; i < 40 && s.editor()->GetText() != as_it_was; ++i) press(s, ImGuiKey_Z, ImGuiMod_Ctrl);
            // F5 works while the list is open (and here it does not compile: it says so).
            s.editor()->SetCursor(TextEditor::DocPos(5, 25));
            frames(s);
            press(s, ImGuiKey_F12);
            CHECK(until([&] { return s.editor()->GetText().find("pragma") != std::string::npos || s.editor()->GetText().find("first + second") != std::string::npos; }));
            press(s, ImGuiKey_LeftArrow, ImGuiMod_Alt);
            CHECK(line().find("numbers.push_back") != std::string::npos);
        } else {
            type(s, "n");   // without it: the words of the file
            type(s, "um");
            CHECK(until(popup));
            press(s, ImGuiKey_Tab);
            CHECK(line() == "    numbers");
        }
        CHECK(s.show_file(typed / "add.cpp"));
        frames(s);
        s.fold_all();
        frames(s);
        CHECK(s.editor()->IsLineFolded(1) && s.editor()->IsLineHidden(2));
        CHECK(s.show_file(typed / "add.cpp", 3));   // a message points inside: it opens
        frames(s);
        CHECK(!s.editor()->IsLineFolded(1) && s.editor()->IsLineVisible(2));
        press(s, ImGuiKey_LeftBracket, ImGuiKey(int(ImGuiMod_Ctrl) | int(ImGuiMod_Shift)));
        CHECK(s.editor()->IsLineFolded(1));
        s.fold_all(false);
        frames(s);
        CHECK(!s.editor()->IsLineFolded(1));
    }
    // using namespace std: the names that come from it are underlined; std:: everywhere is one Ctrl+Z.
    {
        fs::path place = dir / "std";
        fs::create_directories(place);
        const std::string text = "#include <iostream>\n#include <vector>\nusing namespace std;\n\nint main() {\n    vector<int> v = {1, 2};\n    int count = 0;\n    for (int x : v) cout << x << endl;\n    return count;\n}\n";
        std::ofstream(place / "main.cpp") << text;
        Session session(probe().machine, {});
        studio::StudioOptions o;
        o.folder = dir.string();
        o.open = place.string();
        studio::Studio s(session, o);
        auto until = [&](auto done, int ms = 20000) {
            for (int i = 0; i < ms / 5 && !done(); ++i) {
                frames(s, 1);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return done();
        };
        if (!find_compilers().empty() && until([&] { return s.std_marked() > 0; })) {
            CHECK(s.std_marked() == 3);   // vector, cout, endl; not count
            StudioTest::write_std(s, 0);
            CHECK(s.editor()->GetLineText(5) == "    std::vector<int> v = {1, 2};");
            CHECK(until([&] { return s.std_marked() == 2; }));
            StudioTest::write_std(s, SIZE_MAX);
            frames(s);
            const std::string fixed = s.editor()->GetText();
            CHECK(fixed.find("using namespace") == std::string::npos && fixed.find("std::cout << x << std::endl") != std::string::npos);
            CHECK(until([&] { return s.std_marked() == 0; }, 3000) && s.std_marked() == 0);
            click(s, 700, 160);
            press(s, ImGuiKey_Z, ImGuiMod_Ctrl);   // one step back: the directive and both names
            CHECK(s.editor()->GetText().find("using namespace std;") != std::string::npos && s.editor()->GetText().find("std::vector<int>") != std::string::npos);
        } else {
            std::puts("clang++ is not installed: names from std are not checked");
        }
    }
    // The panes: a border or a corner dragged, held to its limits, kept, and given back.
    {
        fs::path place = dir / "panes";
        fs::create_directories(place);
        std::ofstream(place / "main.cpp") << "int main() {\n    return 0;\n}\n";
        studio::StudioOptions o;
        o.folder = dir.string();
        o.open = place.string();
        o.settings_file = dir / "panes.conf";
        auto conf = [&] { return load_settings(o.settings_file).more; };
        const float gx = ImGui::GetStyle().ItemSpacing.x, gy = ImGui::GetStyle().ItemSpacing.y;
        {
            Session session(probe().machine, {});
            studio::Studio s(session, o);
            frames(s);
            // Growth: the choices grow by 80 pixels.
            s.show(studio::Studio::Tab::Growth);
            frames(s);
            const ImRect before = pane_rect("choices");
            CHECK(before.GetWidth() > 0);
            drag(s, ImVec2(before.Max.x + gx / 2, before.GetCenter().y), ImVec2(before.Max.x + gx / 2 + 80, before.GetCenter().y));
            frames(s);
            CHECK(std::abs(pane_rect("choices").GetWidth() - before.GetWidth() - 80) < 3);
            CHECK(conf().count("layout.growth.choices") == 1);
            // Far beyond: held to less than half.
            const ImRect now = pane_rect("choices");
            drag(s, ImVec2(now.Max.x + gx / 2, now.GetCenter().y), ImVec2(now.Max.x + 3000, now.GetCenter().y));
            frames(s);
            CHECK(std::abs(s.preferences().layout["growth.choices"] - 0.45f) < 0.001f);
            // Code: the corner between the explorer and the panel below moves both.
            s.show(studio::Studio::Tab::Code);
            frames(s);
            const ImRect explorer = pane_rect("explorer");
            CHECK(explorer.GetWidth() > 0);
            drag(s, ImVec2(explorer.Max.x + gx / 2, explorer.Max.y + gy / 2), ImVec2(explorer.Max.x + gx / 2 + 40, explorer.Max.y + gy / 2 - 60));
            frames(s);
            CHECK(std::abs(pane_rect("explorer").GetWidth() - explorer.GetWidth() - 40) < 3);
            CHECK(std::abs(pane_rect("explorer").GetHeight() - explorer.GetHeight() + 60) < 3);
            CHECK(conf().count("layout.code.explorer") == 1 && conf().count("layout.code.bottom") == 1);
        }
        {
            // Started again: the same sizes. A double-click gives the usual width back.
            Session session(probe().machine, {});
            studio::Studio s(session, o);
            frames(s);
            CHECK(s.preferences().layout.count("code.explorer") == 1);
            const ImRect explorer = pane_rect("explorer");
            const ImVec2 middle(explorer.Max.x + gx / 2, explorer.GetCenter().y);
            click(s, middle.x, middle.y);
            click(s, middle.x, middle.y);
            frames(s);
            CHECK(s.preferences().layout.count("code.explorer") == 0 && conf().count("layout.code.explorer") == 0);
            CHECK(conf().count("layout.code.bottom") == 1);
        }
    }
    // The settings: the look, the editor and the keys, at once and after a restart.
    {
        using viewer::Action;
        fs::path place = dir / "settings";
        fs::create_directories(place);
        const std::string text = "#include <cstdio>\n\nint main() {\n    std::puts(\"hi\");\n}\n";
        std::ofstream(place / "main.cpp") << text;
        SessionOptions so;
        so.trace_tool = HEAPRAY_TRACE_TOOL;
        studio::StudioOptions o;
        o.folder = dir.string();
        o.open = place.string();
        o.settings_file = dir / "settings.conf";
        auto conf = [&] { return load_settings(o.settings_file).more; };
        {
            Session session(probe().machine, so);
            studio::Studio s(session, o);
            frames(s);
            CHECK(conf().empty());

            // Text size, with its keys; never more than the window has room for.
            io.DisplaySize = ImVec2(1920, 1200);
            const float before = ImGui::GetFontSize();
            press(s, ImGuiKey_Equal, ImGuiMod_Ctrl);
            press(s, ImGuiKey_KeypadAdd, ImGuiMod_Ctrl);
            CHECK(s.preferences().text_size == 120 && viewer::text_size_shown() == 120);
            CHECK(ImGui::GetStyle().FontScaleDpi > 1.19f && before > 0);
            press(s, ImGuiKey_Minus, ImGuiMod_Ctrl);
            CHECK(s.preferences().text_size == 110 && conf()["look.text-size"] == "110");
            for (int i = 0; i < 12; ++i) press(s, ImGuiKey_Equal, ImGuiMod_Ctrl);
            CHECK(s.preferences().text_size == 200 && viewer::text_size_shown() < 200 && viewer::text_size_shown() >= 150);
            io.DisplaySize = ImVec2(1280, 800);
            frames(s);
            CHECK(viewer::text_size_shown() <= 120);
            press(s, ImGuiKey_0, ImGuiMod_Ctrl);
            CHECK(s.preferences().text_size == 100 && conf().empty() && viewer::text_size_shown() == 100);
            CHECK(s.editor()->GetText() == text);   // none of it was typed

            // The window: Ctrl+, opens it, Escape closes it. A theme counts from the next frame on.
            press(s, ImGuiKey_Comma, ImGuiMod_Ctrl);
            CHECK(popup());
            s.preferences().theme = Preferences::Base::Light;
            frames(s);
            CHECK(viewer::the_theme.light && viewer::kBg == make_theme(s.preferences()).bg && conf()["look.theme"] == "light");
            CHECK(ImGui::ColorConvertFloat4ToU32(ImGui::GetStyleColorVec4(ImGuiCol_Text)) == viewer::kText);
            CHECK(s.editor()->GetPalette()[size_t(TextEditor::Color::text)] == viewer::kText);

            // A new key: those that write, those taken here and those of the editor are refused.
            s.open_settings(studio::Studio::SettingsPart::Keys);
            frames(s);
            StudioTest::ask(s, Action::Run);
            frames(s);
            press(s, ImGuiKey_R);
            CHECK(StudioTest::asking(s) && StudioTest::key_refused(s).find("add Ctrl or Alt") != std::string::npos);
            press(s, ImGuiKey_F7);
            CHECK(StudioTest::key_refused(s) == "F7 is taken: check for errors.");
            press(s, ImGuiKey_C, ImGuiMod_Ctrl);
            CHECK(StudioTest::key_refused(s) == "Ctrl+C is taken: in the editor, copy.");
            press(s, ImGuiKey_Enter);
            CHECK(StudioTest::asking(s) && StudioTest::key_refused(s).find("dialogs") != std::string::npos);
            CHECK(viewer::key(Action::Run) == "F5" && !session.busy() && popup());
            press(s, ImGuiKey_F9);
            CHECK(!StudioTest::asking(s) && viewer::key(Action::Run) == "F9" && conf()["key.run"] == "F9");
            CHECK(!session.busy());   // it was the answer, not the order

            // Escape leaves the question first, then the window.
            StudioTest::ask(s, Action::Check);
            frames(s);
            press(s, ImGuiKey_Escape);
            CHECK(!StudioTest::asking(s) && popup() && viewer::key(Action::Check) == "F7");
            // On the Map, a plain key is fine; one of the Code tab too.
            StudioTest::ask(s, Action::StepOn);
            frames(s);
            press(s, ImGuiKey_N);
            CHECK(viewer::key(Action::StepOn) == "N");
            StudioTest::ask(s, Action::Suggest);
            frames(s);
            press(s, ImGuiKey_Space, ImGuiMod_Alt);
            CHECK(viewer::key(Action::Suggest) == "Alt+Space");
            press(s, ImGuiKey_Escape);
            CHECK(!popup());

            // The old key does nothing, the new one runs; the texts say the new one.
            press(s, ImGuiKey_F5);
            CHECK(!session.busy());
            press(s, ImGuiKey_F9);
            CHECK(session.busy());
            wait(s, session);
            CHECK(s.map_shown());
            s.show(studio::Studio::Tab::Code);
            frames(s);
            CHECK(s.status().find("F5") == std::string::npos);
            s.preferences().folding = s.preferences().close_brackets = false;
            s.preferences().tab_width = 2;
            frames(s);
            CHECK(!s.editor()->IsLineFoldingEnabled() && !s.editor()->IsCompletingPairedGlyphs() && s.editor()->GetTabSize() == 2);
        }
        viewer::use({});
        {
            Session session(probe().machine, so);
            studio::Studio s(session, o);   // the next day
            frames(s);
            CHECK(viewer::the_theme.light && viewer::key(Action::Run) == "F9" && viewer::key(Action::StepOn) == "N" && s.editor()->GetTabSize() == 2);
            s.preferences().keys.clear();
            s.preferences().theme = Preferences::Base::Dark;
            frames(s);
            CHECK(!viewer::the_theme.light && viewer::key(Action::Run) == "F5");
        }
        // Keys written by hand: exchanged ones are fine, the same one twice gives the usual ones.
        viewer::set_keys({{"run", "F7"}, {"check", "F5"}});
        CHECK(viewer::key(Action::Run) == "F7" && viewer::key(Action::Check) == "F5" && viewer::changed_keys().size() == 2);
        viewer::set_keys({{"run", "F7"}});
        CHECK(viewer::key(Action::Run) == "F5" && viewer::changed_keys().empty());
        viewer::set_keys({{"run", "nonsense"}, {"check", ""}, {"unknown", "F9"}});
        CHECK(viewer::changed_keys().empty());
        for (const auto& a : viewer::actions()) CHECK(viewer::read_chord(viewer::chord_text(a.usual)) == a.usual && viewer::refused(a.action, a.usual).empty());
    }
    {
        // The start menu: only when asked for, and not when it was turned off.
        const fs::path place = dir / "start";
        fs::create_directories(place / "mine");
        std::ofstream(place / "mine" / "main.cpp") << code;
        SessionOptions so;
        so.trace_tool = HEAPRAY_TRACE_TOOL;
        studio::StudioOptions o;
        o.folder = place.string();
        o.settings_file = place / "settings.conf";
        auto centre = [](const char* name) {
            auto m = viewer::marked(name);
            CHECK(m.has_value());
            return m ? ImVec2((m->a.x + m->b.x) / 2, (m->a.y + m->b.y) / 2) : ImVec2(-1, -1);
        };
        auto click_on = [&](studio::Studio& s, const char* name) {
            const ImVec2 at = centre(name);
            click(s, at.x, at.y);
        };
        {
            Session session(probe().machine, so);
            studio::Studio s(session, o);
            frames(s);
            CHECK(!s.start_shown());   // not asked for
        }
        o.start_menu = true;
        {
            Session session(probe().machine, so);
            studio::Studio s(session, o);
            frames(s);
            CHECK(s.start_shown() && !viewer::marked("continue"));   // the animation
            press(s, ImGuiKey_Enter);                                 // skips it, and does nothing else
            CHECK(s.start_shown() && viewer::marked("continue") && viewer::marked("take the tour"));
            CHECK(!viewer::marked("homepage"));                       // no address: no link
            press(s, ImGuiKey_Escape);
            CHECK(!s.start_shown());
            // Once there, the menu stays where it is, whatever the size of the window and of the text.
            int moved = 0;
            for (int i = 0; i < 40; ++i) {
                io.DisplaySize = ImVec2(1024 + 37.0f * float(i % 27), 700 + 13.0f * float(i));
                s.preferences().text_size = 80 + 10 * (i % 9);
                viewer::set_display_scale(i % 4 == 3 ? 1.25f : 1.0f);
                s.show_start(false);
                frames(s, 5);
                const auto one = viewer::marked("continue"), two = viewer::marked("at start");
                for (int k = 0; k < 60; ++k) {   // it can take a while: one pixel, once in about 25 frames
                    frames(s, 1);
                    const auto now = viewer::marked("continue"), end = viewer::marked("at start");
                    if (!one || !two || !now || !end || now->a.y != one->a.y || now->b.x != one->b.x || end->a.y != two->a.y) { ++moved; break; }
                }
            }
            if (moved) std::fprintf(stderr, "the start menu moves by itself in %d windows of 40\n", moved);
            CHECK(moved == 0);
            viewer::set_display_scale(1);
            io.DisplaySize = ImVec2(1280, 800);
            s.preferences().text_size = 100;
            s.show_start(true);
            frames(s, 170);                                           // left alone, the menu comes by itself
            CHECK(s.start_shown() && viewer::marked("continue"));
            click_on(s, "continue");
            CHECK(!s.start_shown() && !s.touring());
            CHECK(StudioTest::open_root(s, place / "mine"));
        }
        o.homepage = "https://github.com/example/heapRay";
        {
            Session session(probe().machine, so);
            studio::Studio s(session, o);   // the next day
            frames(s);
            press(s, ImGuiKey_Space);
            CHECK(viewer::marked("homepage").has_value());
            const auto m = viewer::marked("at start");
            CHECK(m.has_value());
            if (m) click(s, m->b.x - 5, (m->a.y + m->b.y) / 2);   // Off
            CHECK(!s.preferences().start_menu && load_settings(o.settings_file).more.at("start.menu") == "no");
            press(s, ImGuiKey_Enter);       // Continue
            CHECK(!s.start_shown() && s.project().folder == place / "mine");
        }
        {
            Session session(probe().machine, so);
            studio::Studio s(session, o);
            frames(s);
            CHECK(!s.start_shown());
        }

        // The tour, from its first step to its last, with the real buttons.
        for (const ImVec2 size : {ImVec2(1280, 800), ImVec2(1024, 700), ImVec2(1920, 1200)}) {
            io.DisplaySize = size;
            Session session(probe().machine, so);
            o.trace_tool = so.trace_tool;
            studio::Studio s(session, o);
            frames(s);
            s.start_tour();
            frames(s, 60);
            auto at = [&] { return StudioTest::tour_at(s); };
            auto wait_for = [&](size_t step) {
                for (int i = 0; i < 12000 && at() != step && s.touring(); ++i) {
                    frames(s, 1);
                    if (s.busy()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                frames(s, 60);   // the light arrives
                if (at() != step) std::fprintf(stderr, "the tour is at step %zu, not %zu, at %.0fx%.0f: %s\n", at(), step, double(size.x), double(size.y), s.status().c_str());
                CHECK(at() == step);
            };
            CHECK(s.touring() && at() == 0 && s.project().name() == "tour");
            const std::string before = s.editor()->GetText();
            click_on(s, "editor");          // only to be read: nothing is written in it
            type(s, "zzz");
            CHECK(s.editor()->GetText() == before);
            click_on(s, "run");             // dimmed
            CHECK(!s.busy() && at() == 0);
            press(s, ImGuiKey_F5);          // not its turn
            CHECK(!s.busy());
            click_on(s, "tour next");
            wait_for(1);
            click_on(s, "tabs");            // dimmed
            CHECK(!s.map_shown());
            click_on(s, "run");
            CHECK(s.busy());
            wait_for(2);
            CHECK(s.map_shown());
            press(s, ImGuiKey_RightArrow);  // not its turn
            press(s, ImGuiKey_Enter);
            wait_for(3);
            click_on(s, "next");
            press(s, ImGuiKey_RightArrow);
            CHECK(at() == 3);
            click_on(s, "next");
            wait_for(4);
            CHECK(viewer::marked("details").has_value());
            click_on(s, "tour next");
            wait_for(5);
            const auto list = viewer::marked("variables");
            CHECK(list.has_value());
            for (float y = list ? list->a.y : 0; list && y < list->b.y && !StudioTest::follows(s); y += 12) click(s, list->a.x + 60, y);
            wait_for(6);
            press(s, ImGuiKey_Tab);
            wait_for(7);
            const auto map = viewer::marked("map");
            CHECK(map.has_value());
            for (float f = 0.2f; map && f < 0.95f && !StudioTest::inside(s); f += 0.05f) click(s, map->a.x + (map->b.x - map->a.x) * 0.3f, map->a.y + (map->b.y - map->a.y) * f);
            wait_for(8);
            press(s, ImGuiKey_3, ImGuiMod_Ctrl);
            wait_for(9);
            click_on(s, "measure");
            CHECK(s.busy());
            wait_for(10);
            CHECK(!s.study().failed() && s.study().points().size() >= 4);
            click_on(s, "tour next");
            wait_for(11);
            CHECK(viewer::marked("messages").has_value());
            press(s, ImGuiKey_Enter);
            wait_for(12);
            press(s, ImGuiKey_Enter);
            CHECK(!s.touring() && s.project().folder == place / "mine");   // back where it started from
            click(s, 5, 5);
            press(s, ImGuiKey_F5);          // and everything works as before
            CHECK(s.busy());
            wait(s, session);
            CHECK(s.map_shown());
            const std::string step = StudioTest::map_moves(s);
            press(s, ImGuiKey_RightArrow);
            CHECK(StudioTest::map_moves(s) != step);
        }
        io.DisplaySize = ImVec2(1280, 800);
        {
            // Left halfway, while the program runs; skipping Run goes past the map.
            Session session(probe().machine, so);
            studio::Studio s(session, o);
            frames(s);
            s.start_tour();
            frames(s, 60);
            press(s, ImGuiKey_Enter);
            press(s, ImGuiKey_F5);
            CHECK(s.busy());
            press(s, ImGuiKey_Escape);
            CHECK(!s.touring() && !s.busy() && s.project().folder == place / "mine");
            s.start_tour();
            frames(s, 60);
            press(s, ImGuiKey_Enter);
            frames(s, 60);
            click_on(s, "tour next");       // Skip this
            frames(s, 60);
            CHECK(StudioTest::tour_at(s) == 8 && !s.map_shown());
            press(s, ImGuiKey_Escape);
        }
        {
            // No compiler: it says why, and can still be left.
            Session session(probe().machine, so);
            studio::StudioOptions broken = o;
            broken.settings.compiler = "/no/such/compiler";
            studio::Studio s(session, broken);
            s.start_tour();
            frames(s, 60);
            press(s, ImGuiKey_Enter);
            press(s, ImGuiKey_F5);
            for (int i = 0; i < 400 && StudioTest::tour_trouble(s).empty(); ++i) {
                frames(s, 1);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            CHECK(!StudioTest::tour_trouble(s).empty() && StudioTest::tour_at(s) == 1);
            press(s, ImGuiKey_Escape);
            CHECK(!s.touring());
        }
        {
            // Its program was changed since: that copy is kept, the tour takes another folder.
            std::ofstream(place / "tour" / "tour.cpp") << code;
            Session session(probe().machine, so);
            studio::Studio s(session, o);
            s.start_tour();
            frames(s);
            CHECK(s.project().folder == place / "tour2" && read(place / "tour" / "tour.cpp") == code);
        }
    }
    // The fonts' textures were never created: say so, then ImGui can go.
    for (ImTextureData* t : ImGui::GetPlatformIO().Textures) t->SetStatus(ImTextureStatus_Destroyed);
    ImGui::DestroyContext();
    fs::remove_all(dir);
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::puts("all studio window tests passed");
    return 0;
}
