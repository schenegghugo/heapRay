// Pictures of the studio in every state worth reviewing, for a design review (design/). Drives
// the real window, without a display, with a simulated mouse and keyboard.
//
//   design_shots OUT [WxH] [look.theme=light] [look.text-size=150] [NAME...]
//                                        default 1600x1000, all the pictures
//
// Nothing in them comes from this computer: the machine is made up, and the programs are in
// /tmp/heapray-demo (which must not exist yet, and is removed at the end).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "gfx.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "studio.hpp"

namespace fs = std::filesystem;
using namespace heapray;
using Tab = studio::Studio::Tab;

static const char* const kOther = std::getenv("HEAPRAY_DEMO");   // to take some pictures at the same time as others
static const fs::path kDemo = kOther && *kOther ? kOther : "/tmp/heapray-demo";
static Preferences preferences;   // of every picture

template <class T>
static Fact<T> fact(T v) { return Fact<T>::of(v, Source::Reported); }

static CacheInfo cache(uint8_t level, CacheType type, uint64_t size, uint32_t ways, std::vector<uint32_t> cpus) {
    CacheInfo c;
    c.level = level;
    c.type = type;
    c.size_bytes = fact(size);
    c.line_bytes = fact<uint32_t>(64);
    c.ways = fact(ways);
    c.sets = fact(uint32_t(size / 64 / ways));
    c.shared_by_cpus = std::move(cpus);
    return c;
}

static Machine demo_machine() {
    Machine m;
    m.hostname = "example";
    m.page_bytes = 4096;
    uint32_t sys = m.add(kNoParent, Kind::System, "system");
    PackageInfo p;
    p.vendor = "AuthenticAMD";
    p.brand = "Example 8-Core Processor";
    p.family = fact<uint32_t>(0x19);
    uint32_t pkg = m.add(sys, Kind::Package, "package", p);
    std::vector<uint32_t> all;
    for (uint32_t i = 0; i < 16; ++i) all.push_back(i);
    for (uint32_t i = 0; i < 8; ++i) {
        uint32_t core = m.add(pkg, Kind::Core, "core", CoreInfo{i, {}, {}, {}});
        m.add(core, Kind::Thread, "cpu", ThreadInfo{i});
        m.add(core, Kind::Thread, "cpu", ThreadInfo{i + 8});
        m.add(core, Kind::Cache, "L1d", cache(1, CacheType::Data, 32 << 10, 8, {i, i + 8}));
        m.add(core, Kind::Cache, "L1i", cache(1, CacheType::Instruction, 32 << 10, 8, {i, i + 8}));
        m.add(core, Kind::Cache, "L2", cache(2, CacheType::Unified, 512 << 10, 8, {i, i + 8}));
        const struct { uint8_t level; CacheType type; uint32_t entries, ways; } tlbs[] = {
            {1, CacheType::Data, 64, 0}, {1, CacheType::Instruction, 64, 0},
            {2, CacheType::Data, 2048, 8}, {2, CacheType::Instruction, 512, 8}};
        for (const auto& t : tlbs) {
            TlbInfo ti;
            ti.level = t.level;
            ti.type = t.type;
            ti.page_sizes = "4K";
            ti.entries = fact(t.entries);
            ti.ways = fact(t.ways);
            m.add(core, Kind::Tlb, "TLB", ti);
        }
    }
    m.add(pkg, Kind::Cache, "L3", cache(3, CacheType::Unified, 32 << 20, 16, all));
    MemoryInfo mi;
    mi.total_bytes = fact<uint64_t>(32ull << 30);
    mi.channels = fact<uint32_t>(2);
    uint32_t ram = m.add(sys, Kind::Memory, "RAM", mi);
    for (int i = 0; i < 4; ++i) {
        DimmInfo d;
        d.slot = std::string("DIMM_") + char('A' + i / 2) + char('1' + i % 2);
        d.size_bytes = 8ull << 30;
        d.ddr = "DDR4";
        d.configured_mts = 3200;
        d.channel = fact(char('A' + i / 2));
        m.add(ram, Kind::Dimm, d.slot, d);
    }
    StorageInfo s;
    s.device = "nvme0n1";
    s.model = "Example SSD 1TB";
    s.size_bytes = 1000ull * 1000 * 1000 * 1000;
    s.bus = StorageBus::NVMe;
    m.add(sys, Kind::Storage, "nvme0n1", s);
    return m;
}

// One studio window in the headless renderer.
struct Window {
    viewer::Gfx& g;
    std::unique_ptr<Session> session;
    std::unique_ptr<studio::Studio> s;
    std::string error;

    Window(viewer::Gfx& gfx, studio::StudioOptions o) : g(gfx) {
        SessionOptions so;
        so.trace_tool = o.trace_tool = HEAPRAY_TRACE_PATH;
        o.folder = kDemo;
        o.preferences = preferences;
        o.settings.compiler = "g++";
        session = std::make_unique<Session>(demo_machine(), so);
        s = std::make_unique<studio::Studio>(*session, o);
        ImGui::GetIO().AddMousePosEvent(-1000, -1000);
        frames(4);
    }
    ~Window() {
        // Close what is open: the next window shares the same ImGui state.
        for (int i = 0; i < 2; ++i) press(ImGuiKey_Escape);
    }
    void frames(int n, const std::string& png = "") {
        if (!g.screenshot([&] { s->frame(); }, n, png, &error)) std::fprintf(stderr, "%s\n", error.c_str());
    }
    void wait() {
        while (s->busy()) {
            s->update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        frames(4);
    }
    void run() {
        s->run();
        wait();
        for (int i = 0; i < 2000 && s->recorded_a_run() && !s->advised(); ++i) {   // the helper reads it too
            s->update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        frames(2);
    }
    template <class F>
    void until(F done, int ms = 8000) {
        for (int i = 0; i < ms / 10 && !done(); ++i) {
            frames(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
    }
    void press(ImGuiKey key, ImGuiKey mod = ImGuiKey_None) {
        ImGuiIO& io = ImGui::GetIO();
        if (mod) io.AddKeyEvent(mod, true);
        io.AddKeyEvent(key, true);
        frames(2);
        io.AddKeyEvent(key, false);
        if (mod) io.AddKeyEvent(mod, false);
        frames(2);
    }
    void type(const char* text) {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        frames(2);
    }
    void drag(ImVec2 from, ImVec2 to) {
        move(from.x, from.y);
        ImGui::GetIO().AddMouseButtonEvent(0, true);
        frames(2);
        for (int i = 1; i <= 5; ++i) move(from.x + (to.x - from.x) * float(i) / 5, from.y + (to.y - from.y) * float(i) / 5);
        ImGui::GetIO().AddMouseButtonEvent(0, false);
        frames(2);
    }
    // The rectangle of a pane, by the name of its child window ("source").
    static ImRect pane(const char* name) {
        const std::string part = std::string("/") + name + "_";
        for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
            if (w->Active && std::string(w->Name).find(part) != std::string::npos) return w->Rect();
        return ImRect();
    }
    void move(float x, float y) {
        ImGui::GetIO().AddMousePosEvent(x, y);
        frames(2);
    }
    void click(float x, float y, int button = 0) {
        move(x, y);
        ImGui::GetIO().AddMouseButtonEvent(button, true);
        frames(2);
        ImGui::GetIO().AddMouseButtonEvent(button, false);
        frames(2);
    }
};

static const char* const kSeveral = R"(#include <iostream>
#include <string>
#include <vector>

int letters(std::vector<std::string> words) {
    int n = 0;
    for (size_t i = 0; i < words.size(); ++i) n += int(words[i].size());
    return n;
}

int main() {
    std::vector<std::string> words;
    for (int i = 0; i < 200; ++i) words.push_back("a word that is long enough " + std::to_string(i));
    int* count = new int(letters(words));
    for (int i = 0; i < 20; ++i) std::cout << *count + i << std::endl;
}
)";

static const char* kUsingStd = R"(#include <iostream>
#include <string>
#include <vector>
using namespace std;

int main() {
    vector<string> names = {"Ada", "Linus", "Grace"};
    for (const string& name : names)
        cout << "Hello, " << name << endl;
}
)";

static fs::path write(const std::string& folder, const std::string& file, const std::string& text) {
    fs::create_directories(kDemo / folder);
    std::ofstream(kDemo / folder / file) << text;
    return kDemo / folder;
}
static fs::path example(const std::string& name) {
    for (const auto& e : examples())
        if (e.folder == name)
            for (const auto& f : e.files) write(name, f.name, f.text);
    return kDemo / name;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::puts("usage: design_shots OUT [WxH] [NAME...]");
        return 2;
    }
    const fs::path out = fs::absolute(argv[1]);
    viewer::GfxOptions go;
    go.headless = true;
    std::vector<std::string> only;
    ConfLines chosen;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if (const size_t eq = a.find('='); eq != std::string::npos) {
            chosen[a.substr(0, eq)] = a.substr(eq + 1);
            continue;
        }
        int width = 0, height = 0;
        if (std::sscanf(argv[i], "%dx%d", &width, &height) == 2) go.width = width, go.height = height;
        else only.push_back(argv[i]);
    }
    preferences = read_preferences(chosen);
    if (!fs::create_directory(kDemo)) {
        std::fprintf(stderr, "%s exists already\n", kDemo.c_str());
        return 1;
    }
    fs::create_directories(out);
    viewer::Gfx g;
    std::string error;
    if (!g.init(go, &error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    viewer::load_fonts();
    const float w = float(go.width), h = float(go.height);

    // The first step of a program's own code that a question finds, to open the map there.
    auto step_of = [&](const fs::path& folder, const std::function<bool(const Replay&, uint64_t)>& wanted) -> uint64_t {
        SessionOptions so;
        so.trace_tool = HEAPRAY_TRACE_PATH;
        Session s(demo_machine(), so);
        Project project;
        if (!Project::open(folder, project, &error)) return 0;
        Program p;
        for (const auto& f : project.sources) p.sources.push_back(f);
        p.folder = folder;
        p.name = project.name();
        if (!s.start(p, RunSettings{}, true, &error)) return 0;
        while (s.busy()) {
            s.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        auto r = s.take_replay();
        if (!r) return 0;
        for (uint64_t i = 0; i < r->size(); ++i) {
            uint32_t line = r->line_id(i);
            if (line != kNone && r->lines()[line].file.rfind(folder.string(), 0) == 0 && wanted(*r, i)) return i;
        }
        std::fprintf(stderr, "no such step in %s\n", folder.c_str());
        return 0;
    };
    auto ram_load = [](const Replay& r, uint64_t i) {
        return r.trace().refs[i].kind != RefKind::Instr && r.outcome(i).level == Level::Ram && r.what(i).find("grid") != std::string::npos;
    };
    auto late = [&, n = 0](const Replay& r, uint64_t i) mutable { return ram_load(r, i) && ++n == 600; };
    auto on_x = [](const Replay& r, uint64_t i) {
        uint32_t f = r.followed_id(i);
        return f != kNone && r.followed()[f].name == "x" && r.function(i) == "add_one";
    };
    auto walk = [](const Replay& r, uint64_t i) {
        auto v = r.walks_at(i);
        return !v.empty() && r.trace().refs[i].kind != RefKind::Instr && v[0].entry[2] == Level::None && r.what(i).find("grid") != std::string::npos;
    };

    const char* kBroken = "#include <iostream>\n#include <vector>\n\nint sum(const std::vector<int>& v) {\n    int total = 0\n"
                          "    for (int x : v)\n        total += x;\n    return totl;\n}\n\nint main() {\n    std::vector<int> v = {1, 2, 3};\n"
                          "    std::cout << sum(v) << std::endl;\n    string name = \"Ada\";\n}\n";
    const char* kCrash = "#include <cstdio>\n\nstruct Node {\n    int value;\n    Node* next;\n};\n\nint main() {\n    Node last = {2, nullptr};\n"
                         "    Node first = {1, &last};\n\n    Node* n = &first;\n    while (true) {\n        std::printf(\"%d\\n\", n->value);\n"
                         "        n = n->next;   // never checks for the end\n    }\n}\n";

    const char* kThreads = "#include <thread>\n\nint shared = 0;\n\nvoid add() {\n    for (int i = 0; i < 100; ++i) ++shared;\n}\n\n"
                           "int main() {\n    std::thread other(add);\n    other.join();\n    add();\n    return 0;\n}\n";

    auto open = [](const fs::path& p) {
        studio::StudioOptions o;
        o.open = p;
        return o;
    };
    auto map_of = [&](const char* name, uint64_t step, const char* focus = "", const char* follow = "") {
        auto o = open(example(name));
        o.view.start_step = step;
        o.view.focus = focus;
        o.view.follow = follow;
        auto win = std::make_unique<Window>(g, o);
        win->run();
        return win;
    };
    auto growth = [&](const char* function, Growth target) {
        auto o = open(example("sorting"));
        o.settings.input = "{n}";
        o.measure = function;
        o.target = target;
        auto win = std::make_unique<Window>(g, o);
        win->s->measure();
        return win;
    };

    const char* kTyping = "#include <iostream>\n#include <vector>\n\ndouble average(const std::vector<int>& values, double otherwise) {\n    if (values.empty()) return otherwise;\n"
                          "    double sum = 0;\n    for (int v : values) {\n        sum += v;\n    }\n    return sum / values.size();\n}\n\nint main() { std::vector<int> numbers = {3, 1, 2};\n"
                          "    double total = average(numbers, 0);\n    \n    std::cout << total << '\\n';\n}\n";
    auto typing = [&](const char* text) {   // on the empty line, once the headers are read
        auto folder = write("typing", "main.cpp", kTyping);
        auto win = std::make_unique<Window>(g, open(folder));
        win->until([&] { return win->s->language().knows((folder / "main.cpp").string()); }, 20000);
        win->click(700, 160);
        win->s->editor()->SetCursor(TextEditor::DocPos(14, 4));
        win->frames(3);
        for (const char* c = text; *c; ++c) win->type(std::string(1, *c).c_str());
        return win;
    };

    auto start = [&](bool known) {
        studio::StudioOptions o;
        o.start_menu = true;
        if (known) {   // as after some use
            Settings s;
            for (const char* name : {"sorting", "grid", "stack"}) s.recent += example(name).string() + "\n";
            s.last = example("sorting").string();
            s.welcomed = "yes";
            o.settings_file = kDemo / "studio.conf";
            write_preferences(preferences, s.more);
            save_settings(s, o.settings_file);
        }
        return std::make_unique<Window>(g, o);
    };
    auto tour = [&](int step) {   // walked with its real buttons, up to there
        auto win = std::make_unique<Window>(g, studio::StudioOptions{});
        auto click_on = [&](const char* name) {
            if (auto m = viewer::marked(name)) win->click((m->a.x + m->b.x) / 2, (m->a.y + m->b.y) / 2);
        };
        win->s->start_tour();
        win->frames(40);
        for (int at = 0; at < step; ++at) {
            if (at == 1) click_on("run"), win->wait();
            else if (at == 9) click_on("measure"), win->wait();
            else click_on("tour next");   // Next, or Skip this
            win->move(-1000, -1000);
            win->frames(at == 1 || at == 9 ? 90 : 40);
        }
        return win;
    };

    using Shot = std::function<std::unique_ptr<Window>()>;
    const std::vector<std::pair<std::string, Shot>> shots = {
        {"01-first-opening", [&] { return std::make_unique<Window>(g, studio::StudioOptions{}); }},
        {"02-examples-menu", [&] {
             auto win = std::make_unique<Window>(g, studio::StudioOptions{});
             win->click(185, 30);
             win->move(250, 250);
             return win;
         }},
        {"03-several-files", [&] {
             auto win = std::make_unique<Window>(g, open(example("stack")));
             win->s->show_file(kDemo / "stack" / "stack.cpp");
             return win;
         }},
        {"04-editor-right-click", [&] {
             auto o = open(example("sorting"));
             o.settings.input = "{n}";
             auto win = std::make_unique<Window>(g, o);
             win->run();
             win->s->show(Tab::Code);
             win->frames(3);
             win->click(530, 241);
             win->click(530, 241, 1);
             return win;
         }},
        {"05-compile-errors", [&] {
             auto win = std::make_unique<Window>(g, open(write("broken", "main.cpp", kBroken)));
             win->run();
             return win;
         }},
        {"06-unsaved-changes", [&] {
             auto win = std::make_unique<Window>(g, open(example("variables")));
             win->click(700, 160);
             win->press(ImGuiKey_End, ImGuiMod_Ctrl);
             win->type("// a note");
             win->s->may_close();
             return win;
         }},
        {"07-open-dialog", [&] {
             for (const auto& e : examples()) example(e.folder);
             auto win = std::make_unique<Window>(g, open(kDemo / "hello"));
             win->press(ImGuiKey_O, ImGuiMod_Ctrl);
             return win;
         }},
        {"08-map-after-run", [&] { return map_of("variables", 0); }},
        {"09-map-ram-access", [&] { return map_of("grid", step_of(example("grid"), ram_load)); }},
        {"10-map-next-slow-access", [&] {
             auto win = map_of("grid", step_of(example("grid"), ram_load));
             win->press(ImGuiKey_Tab);
             return win;
         }},
        {"11-map-follow-variable", [&] { return map_of("variables", step_of(example("variables"), on_x), "", "x"); }},
        {"12-map-cache-closer", [&] { return map_of("grid", step_of(example("grid"), late), "L1d"); }},
        {"13-map-tlbs", [&] { return map_of("grid", step_of(example("grid"), late), "tlb"); }},
        {"14-map-ram-pages", [&] { return map_of("grid", step_of(example("grid"), late), "ram"); }},
        {"15-map-page-tooltip", [&] {
             auto win = map_of("grid", step_of(example("grid"), late), "ram");
             win->move(w * 0.5f + 3, h * 0.406f);   // the page in use, at 1600x1000
             return win;
         }},
        {"16-map-page-walk", [&] { return map_of("grid", step_of(example("grid"), walk), "walk"); }},
        {"17-map-crash", [&] {
             auto win = std::make_unique<Window>(g, open(write("crash", "main.cpp", kCrash)));
             win->run();
             return win;
         }},
        {"18-map-code-changed", [&] {
             auto win = map_of("variables", 0);
             win->s->show(Tab::Code);
             win->click(700, 160);
             win->press(ImGuiKey_End, ImGuiMod_Ctrl);
             win->type("// a note");
             win->s->show(Tab::Map);
             return win;
         }},
        {"19-growth-empty", [&] {
             auto o = open(example("sorting"));
             o.settings.input = "{n}";
             auto win = std::make_unique<Window>(g, o);
             win->s->show(Tab::Growth);
             return win;
         }},
        {"20-growth-no-n", [&] {
             auto win = std::make_unique<Window>(g, open(example("variables")));
             win->s->run(false);
             win->wait();
             win->s->show(Tab::Growth);
             return win;
         }},
        {"21-growth-measuring", [&] {
             auto win = growth("library_sort", Growth::NLogN);
             while (win->s->busy() && win->s->study().points().size() < 4) win->frames(1);
             return win;
         }},
        {"22-growth-over-target", [&] {
             auto win = growth("bubble_sort", Growth::NLogN);
             win->wait();
             return win;
         }},
        {"23-growth-on-target", [&] {
             auto win = growth("library_sort", Growth::NLogN);
             win->wait();
             return win;
         }},
        {"51-growth-compared", [&] {   // the library's sort, against bubble sort just before
             auto win = growth("bubble_sort", Growth::NLogN);
             win->wait();
             win->s->choose_function("library_sort");
             win->s->measure();
             win->wait();
             return win;
         }},
        {"52-growth-measuring-compared", [&] {
             auto win = growth("bubble_sort", Growth::NLogN);
             win->wait();
             win->s->choose_function("library_sort");
             win->s->measure();
             for (int i = 0; i < 12000 && !(win->s->study().busy() && win->s->study().points().size() >= 3); ++i) {
                 win->s->update();
                 win->frames(1);
                 std::this_thread::sleep_for(std::chrono::milliseconds(5));
             }
             return win;
         }},
        {"53-resized-map", [&] {   // the source narrower, the step's details taller
             auto win = map_of("variables", 0);
             const float gx = ImGui::GetStyle().ItemSpacing.x, gy = ImGui::GetStyle().ItemSpacing.y;
             const ImRect source = Window::pane("source");
             win->drag(ImVec2(source.Max.x + gx / 2, source.GetCenter().y), ImVec2(source.Max.x + gx / 2 - 160, source.GetCenter().y));
             const ImRect details = Window::pane("details");
             win->drag(ImVec2(details.GetCenter().x, details.Max.y + gy / 2), ImVec2(details.GetCenter().x, details.Max.y + gy / 2 + 120));
             win->frames(3);
             return win;
         }},
        {"54-border-hover", [&] {
             auto win = map_of("variables", 0);
             const float gx = ImGui::GetStyle().ItemSpacing.x;
             const ImRect source = Window::pane("source");
             win->move(source.Max.x + gx / 2, source.GetCenter().y);
             win->frames(40);   // the tip comes after a moment
             return win;
         }},
        {"24-map-before-a-run", [&] {
             auto win = std::make_unique<Window>(g, open(example("variables")));
             win->s->show(Tab::Map);
             return win;
         }},
        {"25-map-after-errors", [&] {
             auto win = std::make_unique<Window>(g, open(write("broken", "main.cpp", kBroken)));
             win->run();
             win->s->show(Tab::Map);
             return win;
         }},
        {"26-build-settings", [&] {
             auto win = std::make_unique<Window>(g, open(example("variables")));
             win->click(w - 60, 30);
             return win;
         }},
        {"27-function-menu", [&] {
             auto win = std::make_unique<Window>(g, open(example("variables")));
             win->s->run(false);
             win->wait();
             win->click(326, 176);
             return win;
         }},
        {"28-output-and-input", [&] {
             auto o = open(example("sorting"));
             o.settings.input = "{n}";
             o.show_map = false;
             auto win = std::make_unique<Window>(g, o);
             win->run();
             return win;
         }},
        {"29-map-two-cores", [&] {
             auto folder = write("threads", "main.cpp", kThreads);
             auto o = open(folder);
             o.view.start_step = step_of(folder, [](const Replay& r, uint64_t i) { return r.outcome(i).level == Level::OtherCore && r.trace().refs[i].kind != RefKind::Instr; });
             auto win = std::make_unique<Window>(g, o);
             win->run();
             return win;
         }},
        {"30-helper-beside-the-code", [&] {
             auto o = open(example("copying"));
             o.show_map = false;
             auto win = std::make_unique<Window>(g, o);
             win->run();
             win->s->show_finding(0);
             win->frames(3);
             return win;
         }},
        {"31-helper-fix", [&] {
             auto o = open(example("copying"));
             o.show_map = false;
             auto win = std::make_unique<Window>(g, o);
             win->run();
             win->s->show_finding(0);
             win->s->show_fix();
             win->frames(3);
             return win;
         }},
        {"32-helper-fixed", [&] {
             auto o = open(example("copying"));
             o.show_map = false;
             auto win = std::make_unique<Window>(g, o);
             win->run();
             win->s->apply_fix(Finding(win->s->findings().at(0)));
             win->run();
             return win;
         }},
        {"33-map-avoidable", [&] {
             return map_of("grid", step_of(example("grid"), [](const Replay& r, uint64_t i) { return r.reason(i).why == Reason::Why::Order; }));
         }},
        {"34-helper-on-the-map", [&] {
             auto win = std::make_unique<Window>(g, open(example("copying")));
             win->run();
             return win;
         }},
        {"35-map-normal", [&] {
             return map_of("grid", step_of(example("grid"), [](const Replay& r, uint64_t i) { return r.reason(i).why == Reason::Why::FirstUse && r.reason(i).in_a_row && r.trace().refs[i].kind != RefKind::Instr; }));
         }},
        {"37-growth-helper-note", [&] {
             auto o = open(write("sum", "main.cpp", "#include <iostream>\n#include <vector>\n\nlong total(std::vector<int> v) {\n    long s = 0;\n    for (int x : v) s += x;\n    return s;\n}\n\nint main() {\n    int n = 0;\n    std::cin >> n;\n    std::vector<int> v(n, 1);\n    std::cout << total(v) << '\\n';\n}\n"));
             o.settings.input = "{n}";
             o.measure = "total";
             o.target = Growth::Linear;
             auto win = std::make_unique<Window>(g, o);
             win->run();
             win->press(ImGuiKey_3, ImGuiMod_Ctrl);
             win->s->measure();
             win->wait();
             return win;
         }},
        {"38-explorer", [&] {
             for (const auto& e : examples()) example(e.folder);
             write("stack/notes", "ideas.txt", "try a queue");
             auto win = std::make_unique<Window>(g, open(kDemo / "stack"));
             win->s->show_file(kDemo / "grid" / "grid.cpp");
             win->s->show_file(kDemo / "stack" / "stack.cpp");
             return win;
         }},
        {"39-suggestions", [&] {
             auto win = typing("numbers.");
             win->until([] { return ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel); });
             win->until([] { return false; }, 500);
             return win;
         }},
        {"40-call", [&] {
             auto win = typing("total = average(numbers, ");
             win->until([&] { return !win->s->call_shown().empty(); });
             return win;
         }},
        {"41-underlined", [&] {
             auto win = typing("totl = 2;");
             win->until([] { return false; }, 2500);
             return win;
         }},
        {"42-folded", [&] {
             auto win = typing("");
             win->s->fold_all();
             win->frames(3);
             return win;
         }},
        {"43-about", [&] {
             auto win = typing("");
             const ImVec2 at = win->s->editor()->DocPos2ScreenPos(TextEditor::DocPos(12, 32));
             win->move(at.x + 3, at.y + 8);   // on "numbers"
             win->until([&] { return !win->s->hover_shown().empty(); }, 5000);
             return win;
         }},
        {"44-delete-folder", [&] {
             for (const auto& e : examples()) example(e.folder);
             auto win = std::make_unique<Window>(g, open(kDemo / "stack"));
             win->click(60, 180, 1);   // its menu, then Delete
             win->click(95, 293);
             return win;
         }},
        {"36-helper-several", [&] {
             auto o = open(write("several", "main.cpp", kSeveral));
             o.show_map = false;
             auto win = std::make_unique<Window>(g, o);
             win->run();
             return win;
         }},
        {"49-std-names", [&] {
             auto win = std::make_unique<Window>(g, open(write("std", "main.cpp", kUsingStd)));
             win->until([&] { return win->s->std_marked() > 0; }, 20000);
             const ImVec2 at = win->s->editor()->DocPos2ScreenPos(TextEditor::DocPos(8, 9));
             win->move(at.x + 3, at.y + 8);   // on "cout": its tip
             win->frames(30);
             return win;
         }},
        {"50-std-names-menu", [&] {
             auto win = std::make_unique<Window>(g, open(write("std", "main.cpp", kUsingStd)));
             win->until([&] { return win->s->std_marked() > 0; }, 20000);
             const ImVec2 at = win->s->editor()->DocPos2ScreenPos(TextEditor::DocPos(8, 9));
             win->click(at.x + 3, at.y + 8, 1);
             return win;
         }},
        {"45-settings-look", [&] {
             auto win = std::make_unique<Window>(g, open(example("variables")));
             win->s->open_settings();
             win->frames(4);
             return win;
         }},
        {"46-settings-editor", [&] {
             auto win = std::make_unique<Window>(g, open(example("variables")));
             win->s->open_settings(studio::Studio::SettingsPart::Editor);
             win->frames(4);
             return win;
         }},
        {"47-settings-keys", [&] {
             auto win = std::make_unique<Window>(g, open(example("variables")));
             win->s->open_settings(studio::Studio::SettingsPart::Keys);
             win->frames(4);
             return win;
         }},
        {"48-settings-hard-to-read", [&] {
             auto win = std::make_unique<Window>(g, open(example("variables")));
             win->s->preferences().own[win->s->preferences().theme] = {{"background", rgb(120, 90, 90)}, {"accent", rgb(90, 200, 255)}};
             win->s->open_settings();
             win->frames(4);
             return win;
         }},
        {"55-splash", [&] {
             auto win = start(false);
             win->frames(68);   // the ray has just found its cell
             return win;
         }},
        {"56-start-first", [&] {
             auto win = start(false);
             win->frames(170);
             return win;
         }},
        {"57-start", [&] {
             auto win = start(true);
             win->frames(170);
             return win;
         }},
        {"60-tour-editor", [&] { return tour(0); }},
        {"61-tour-run", [&] { return tour(1); }},
        {"62-tour-map", [&] { return tour(2); }},
        {"63-tour-next", [&] { return tour(3); }},
        {"64-tour-details", [&] { return tour(4); }},
        {"65-tour-variables", [&] { return tour(5); }},
        {"66-tour-slow", [&] { return tour(6); }},
        {"67-tour-inside", [&] { return tour(7); }},
        {"68-tour-tabs", [&] { return tour(8); }},
        {"69-tour-measure", [&] { return tour(9); }},
        {"70-tour-results", [&] { return tour(10); }},
        {"71-tour-helper", [&] { return tour(11); }},
        {"72-tour-end", [&] { return tour(12); }},
    };
    for (const auto& [name, shot] : shots) {
        if (!only.empty() && std::none_of(only.begin(), only.end(), [&](const std::string& o) { return name.rfind(o, 0) == 0; })) continue;
        for (const auto& e : fs::directory_iterator(kDemo)) fs::remove_all(e.path());
        auto win = shot();
        win->frames(20, (out / (name + ".png")).string());   // the access is on its way on the map
        std::printf("%s: %s\n", name.c_str(), win->s->status().c_str());
        std::fflush(stdout);
    }
    fs::remove_all(kDemo);
    return 0;
}
