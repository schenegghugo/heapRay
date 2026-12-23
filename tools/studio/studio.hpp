// heapray-studio: the window. A Code tab (the program's files, an editor, compiler messages,
// output) and a Map tab (the viewer of heapray-view, on the last run).
#pragma once

#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "TextEditor.h"
#include "heapray/advice.hpp"
#include "heapray/complexity.hpp"
#include "heapray/language.hpp"
#include "heapray/process.hpp"
#include "heapray/project.hpp"
#include "heapray/std_names.hpp"
#include "heapray/studio.hpp"
#include "keys.hpp"
#include "ui.hpp"
#include "widgets.hpp"

namespace studio {

struct StudioOptions {
    std::string folder;          // where new programs go
    std::string open;            // a file or a folder to open at start
    heapray::RunSettings settings;   // an empty compiler or flags: the remembered ones, or the defaults
    std::filesystem::path settings_file;   // "" = remember nothing
    heapray::Preferences preferences;      // without a settings file
    viewer::UiOptions view;
    bool show_map = true;        // go to the map after a run
    std::string trace_tool;      // heapray-trace, for the Growth tab
    std::string measure;         // the function to choose there at start
    std::optional<heapray::Growth> target;
    bool start_menu = false;     // open on it, unless the preferences say no
    std::string homepage;        // the address of the public repository; "": no link to it
};

class Studio {
    friend struct StudioTest;   // tests/studio_ui_tests.cpp: the explorer's dialogs, without their buttons
public:
    enum class Tab { Code, Map, Growth };

    Studio(heapray::Session& session, const StudioOptions& o);
    ~Studio();
    void frame();
    void run(bool to_the_end = true);   // save, compile; then run and open the map
    bool may_close();                   // false: it asks about unsaved changes first
    bool wants_close() const { return close_; }
    void update();                      // follow the session (frame() does it too)
    void follow_at_cursor();            // the variable or function under the cursor, on the map
    void measure_at_cursor();           // the function there, on the Growth tab
    void measure();                     // the Growth tab's button
    bool choose_function(const std::string& name);   // on the Growth tab, as a click in its list
    void run_from(const std::string& symbol, uint64_t n);   // its "See it on the map"
    bool busy() const { return session_.busy() || study_.busy(); }
    bool recorded_a_run() const { return replay_ != nullptr; }
    bool advised() const { return advised_; }           // the helper has looked at the last run
    const std::vector<heapray::Finding>& findings() const { return findings_; }
    const std::vector<heapray::Finding>& gone() const { return gone_; }
    void show_finding(size_t i);
    void show_fix() { fix_shown_ = scroll_to_fix_ = true; }
    void apply_fix(const heapray::Finding& f);
    const heapray::ComplexityStudy& study() const { return study_; }
    bool map_shown() const { return tab_ == Tab::Map && view_; }
    void show(Tab tab) { tab_ = tab; }
    const std::string& status() const { return status_; }
    // Shows a file of the program, in a tab. False, with a message, if it cannot be read.
    bool show_file(const std::filesystem::path& path, int line = 0);
    const heapray::Project& project() const { return project_; }
    const std::filesystem::path& root() const { return root_; }   // of the explorer
    const heapray::LanguageServer& language() const { return language_; }
    TextEditor* editor() { return current_ ? &current_->editor : nullptr; }   // the one in front
    void fold_all(bool fold = true);
    void go_to_definition();            // of the name under the cursor
    void go_back();                     // to where that was asked
    enum class SettingsPart { Look, Editor, Keys };
    void open_settings(SettingsPart part = SettingsPart::Look) { part_ = part; open_settings_ = true; }
    heapray::Preferences& preferences() { return preferences_; }     // used from the next frame on
    const std::string& call_shown() const { return call_.text; }     // the function being called
    const std::string& hover_shown() const { return hover_text_; }
    bool growth_compared() const { return compared_with() != nullptr; }   // the charts show an earlier run
    void keep_reference(bool keep) { reference_kept_ = keep && reference_; }
    void show_start(bool splash);       // the start menu; splash: after the animation
    bool start_shown() const { return start_; }
    void start_tour();
    bool touring() const { return tour_.has_value(); }
    size_t std_marked() const { return current_ ? current_->std_marks.size() : 0; }   // names from std, underlined

private:
    // ---- studio.cpp
    heapray::Session& session_;
    StudioOptions options_;

    std::vector<std::string> compilers_;
    std::string compiler_, flags_, arguments_, input_;
    heapray::Record record_ = heapray::Record::FromMain;
    heapray::Settings remembered_;

    // the last run
    std::unique_ptr<heapray::Replay> replay_;   // before view_: the view refers to it
    std::unique_ptr<viewer::Ui> view_;
    using FileTimes = std::map<std::filesystem::path, std::filesystem::file_time_type>;
    std::filesystem::path run_program_, map_program_;   // which program they were of
    FileTimes run_times_, map_times_;   // the files as the last run, and as the map's run, had them
    struct Message {
        heapray::Diagnostic d;
        std::filesystem::path file;   // "" if it has no place
        heapray::SourcePlace at;      // the line to edit: not always the one the compiler named
        bool open = false;            // shown in full
    };
    std::vector<Message> shown_;                // the messages worth showing, as numbered on screen
    bool was_busy_ = false, compile_failed_ = false, welcome_ = true;
    Tab tab_ = Tab::Code;

    std::string status_;                // what happened, and what to do next
    bool status_bad_ = false;
    std::function<void()> status_action_;       // what a click on it does
    bool close_ = false;

    void say(const std::string& text, bool bad = false, std::function<void()> action = nullptr) {
        status_ = text;
        status_bad_ = bad;
        status_action_ = std::move(action);
    }
    void remember();
    bool compile();                     // save and compile only; false if it did not start
    bool start(bool run, const std::string& from, uint64_t n);
    void stop();
    std::string recorded(bool on_map) const;   // the news after a run
    size_t errors() const;              // in shown_
    void draw_top();
    void draw_build_settings();
    void draw_code();
    void draw_welcome(float height);
    void draw_messages();
    bool draw_message(size_t i);        // true: clicked
    std::vector<std::pair<viewer::Side, float>> bottom_gaps_;   // the upright borders of the bottom panel, and their x
    void draw_no_map();
    void draw_status();

    // ---- helper.cpp
    using Texts = std::map<std::string, std::string>;
    heapray::Tidy tidy_;
    std::string tidy_dir_;
    Texts run_texts_, map_texts_;                // the files as the last run, and as the map's run, had them
    heapray::Record run_record_ = heapray::Record::FromMain;
    bool run_whole_ = true;                      // not only one function
    std::future<std::vector<heapray::Finding>> searching_;   // reads replay_
    bool advised_ = false, show_advice_ = true, fix_shown_ = false, scroll_to_fix_ = false;
    std::vector<heapray::Finding> findings_, gone_;          // gone_: since the run before
    size_t open_finding_ = SIZE_MAX, dismissed_ = 0;
    struct {
        std::pair<std::string, std::string> program;         // which one, and what it was given
        Texts texts;
        std::vector<heapray::Finding> findings;
    } before_;

    void start_advice(bool whole_program);
    void update_advice();
    void search();
    void found(std::vector<heapray::Finding> all);
    void forget_advice();
    void show_finding_at(const std::string& file, int line);
    bool can_apply(const heapray::Finding& f);
    void dismiss(size_t i);
    std::string helper_label() const;
    void draw_finding(size_t i, bool beside_code);
    void draw_helper(bool beside_code);
    void draw_helper_notes(const std::string& function);
    static void helper_mark(ImDrawList* dl, ImVec2 at, float side, bool sure, float size);

    // ---- growth.cpp
    heapray::ComplexityStudy study_;
    std::vector<heapray::FunctionInfo> functions_;   // of the last compiled program
    std::string function_;                           // the chosen one's symbol
    std::optional<heapray::Growth> target_, memory_target_;
    std::string study_name_, study_symbol_, growth_error_;
    FileTimes study_times_, text_times_;
    std::map<std::filesystem::path, std::string> closed_text_;
    bool measure_pending_ = false, show_table_ = false;
    // A finished measurement, kept to compare the next one with: the charts show it faded.
    struct GrowthRun {
        std::string name, symbol;
        std::vector<double> ns, steps, memory;
        FileTimes times;
    };
    std::optional<GrowthRun> latest_;      // the last one that ended well
    std::optional<GrowthRun> reference_;   // the one before it, or the one kept
    bool reference_kept_ = false;          // a new measurement does not replace it
    const GrowthRun* compared_with() const;   // what the charts show faded now
    void draw_comparison(const GrowthRun& before, const std::string& label, const std::vector<double>& ns, const std::vector<double>& steps, const std::vector<double>& memory);
    std::string wanted_;        // a function to choose once the program is compiled
    int n_ = 10;                // n for a plain run

    std::string program_text();
    std::string n_comes_from(const std::string& code) const;
    void list_functions();
    const heapray::FunctionInfo* function_named(const std::string& name, const std::string& file, int line) const;
    void measure_function(const std::string& name, const std::string& file, int line);   // choose it, on the Growth tab
    void start_study();
    void update_growth();
    void draw_growth();
    void draw_choices(const std::string& n_from, const std::string& code);
    void draw_results();
    void draw_nothing_measured(bool has_n, const std::string& code);
    void insert_n();

    // ---- files.cpp
    struct OpenFile {
        heapray::Document doc;
        TextEditor editor;
        std::string seen;                // the text that the marks and functions were worked out from
        std::vector<heapray::SourceFunction> functions;
        struct Mark {                    // a compiler message, on its line
            size_t line = 0;             // from 0; follows the line when others come above it
            std::string text;            // of the line then
            size_t message = 0;          // which of shown_
            bool error = true, semicolon = false;
            int column = 0;
        };
        std::vector<Mark> marks;         // message: which of shown_
        std::vector<Mark> advice;        // message: which of findings_; error: avoidable
        bool cpp = true;                 // its language: completion, errors and folding are for C++
        bool told = false;               // the language server has its text
        bool underlined = false;         // the errors shown are about this text
        struct StdMark {                 // a name from std, under its yellow line
            size_t line = 0, from = 0, to = 0;   // from 0, in characters
            int column = 0;                      // from 1, in bytes
            std::string name;
        };
        std::vector<StdMark> std_marks;  // about std_text
        std::string std_text;            // the text last asked about; "" = ask again
        double changed_at = 0;
        bool dirty() const { return editor.GetText() != doc.saved_text; }
        std::string name() const { return doc.path.filename(); }
    };
    heapray::Project project_;
    std::vector<std::unique_ptr<OpenFile>> files_;   // the editor's tabs
    OpenFile* current_ = nullptr;                    // the one in front
    OpenFile* to_front_ = nullptr;                   // bring this one there
    double next_disk_check_ = 0;
    FileTimes times_;                                // of the project, at the last check

    OpenFile* find(const std::filesystem::path& path);
    OpenFile& add_file(const std::filesystem::path& path, const std::string& text);
    bool load(OpenFile& f, std::string* error);
    void forget(OpenFile* f);          // closes its tab
    std::vector<OpenFile*> unsaved();
    bool save(OpenFile& f, bool overwrite = false);
    bool save_all();
    void check_disk(bool now = false);
    bool open_path(const std::filesystem::path& path, std::string* error);
    bool open_root(const std::filesystem::path& path, std::string* error);   // a folder for the explorer
    void open_example(const heapray::Example& e, const std::string& as = "");   // as: another folder name
    void new_program(const std::string& name);
    void mark_errors();
    void place_marks(OpenFile& f);       // again, after the text changed
    void gutter(OpenFile& f, TextEditor::Decorator& d);
    std::string text_of(const std::filesystem::path& path);
    void go_to(const Message& m);
    std::string name_at_cursor();        // "" if there is none
    void follow_at(const OpenFile& f, TextEditor::DocPos pos);
    void follow_function(const std::string& name);
    OpenFile* menu_file_ = nullptr;      // the function whose mark was clicked
    heapray::SourceFunction menu_function_;
    ImVec2 menu_at_{0, 0};
    bool open_menu_ = false;

    void draw_editors(float height);

    // ---- explorer.cpp
    std::filesystem::path root_;                     // the folder it shows
    std::set<std::filesystem::path> unfolded_;       // the folders open in it
    std::map<std::filesystem::path, std::vector<heapray::FolderEntry>> listed_;   // what was read of the disk
    std::filesystem::path picked_;                   // the folder clicked last: new files go there
    const OpenFile* picked_for_ = nullptr;
    const OpenFile* scrolled_for_ = nullptr;
    bool show_explorer_ = true;
    std::map<std::filesystem::path, std::pair<std::string, std::string>> given_;   // input and arguments, by program

    std::filesystem::path root_for(const std::filesystem::path& folder) const;
    void reveal(const std::filesystem::path& path);  // unfolds what hides it
    void follow_front();                             // Run is about the folder of the file in front
    void enter_program(heapray::Project p);
    void one_main(heapray::Project& p, const std::filesystem::path& front);
    std::vector<heapray::FolderEntry> children(const std::filesystem::path& folder);
    std::filesystem::path new_goes_to() const;
    std::vector<OpenFile*> unsaved_here();           // without the sources of other programs
    void draw_explorer();
    void draw_folder(const std::filesystem::path& folder, int depth, std::filesystem::path& clicked);
    bool create_folder(const std::filesystem::path& path, std::string* error);
    bool rename_folder(const std::filesystem::path& to, std::string* error);
    bool remove_subject(bool for_good);

    // ---- assist.cpp
    heapray::LanguageServer language_;
    std::vector<heapray::Suggestion> suggestions_;   // the last list, all of it
    std::filesystem::path suggested_for_;
    TextEditor::DocPos suggested_at_{SIZE_MAX, 0};   // the start of the word it is for
    std::string suggested_word_;
    bool ask_again_ = false;                         // it did not know the headers yet
    unsigned int completion_popup_ = 0;
    bool told_missing_ = false;
    heapray::CallHelp call_;
    bool in_call_ = false;
    TextEditor::DocPos call_at_, call_cursor_;
    std::string call_before_;                        // the line, when it was last asked
    TextEditor::DocPos hover_at_{SIZE_MAX, 0};
    double hover_since_ = 0;
    bool hover_asked_ = false;
    std::string hover_text_;
    std::vector<std::pair<std::filesystem::path, TextEditor::DocPos>> back_;

    void prepare_editor(OpenFile& f);
    void update_language();
    void complete(OpenFile& f, TextEditor::AutoCompleteState& state);
    void offer(OpenFile& f, TextEditor::AutoCompleteState* state, const std::string& word);
    bool completing() const;             // the only popup open is the list of suggestions
    void underline(OpenFile& f);
    // With using namespace std: the names that come from it, underlined in yellow.
    heapray::StdNameCheck std_check_;
    OpenFile* std_file_ = nullptr;     // the one being checked
    void mark_std_names(OpenFile& f);
    const OpenFile::StdMark* std_mark_at(OpenFile& f, TextEditor::DocPos at);
    void write_std(OpenFile& f, const OpenFile::StdMark* only);   // nullptr: all, and the directive goes
    void draw_assist(OpenFile& f, ImVec2 a, ImVec2 z);
    void fold_here();

    // ---- settings.cpp
    heapray::Preferences preferences_, used_;        // as chosen; as the window was last drawn
    SettingsPart part_ = SettingsPart::Look;
    bool open_settings_ = false;
    std::optional<viewer::Action> asking_;           // the action that waits for its new key
    std::string key_refused_;

    void use_preferences();
    void apply_preferences(OpenFile& f);
    std::string key_problem(viewer::Action a, ImGuiKeyChord c) const;   // "" if it can have it
    void take_key(viewer::Action a, ImGuiKeyChord c);
    void draw_settings();
    void draw_look();
    void draw_editor_settings();
    void draw_keys();

    // ---- start.cpp
    bool start_ = false;
    double start_since_ = -1;            // ImGui's time when the animation began; -1: it has not
    bool start_splash_ = false;
    float start_height_ = 0;             // of the menu, one frame ago
    heapray::Process browser_;           // xdg-open, for the link

    void draw_start();
    void open_homepage();
    void text_size_keys();

    // ---- tour.cpp
    struct TourStep;
    struct Tour {
        size_t at = 0;
        double since = 0;                // when this step began
        double done_at = -1;             // when the reader did it; -1: not yet
        uint64_t moves = 0;              // of the map, when it began
        bool was_busy = false;           // it has seen the program run, or the measurement
        std::string trouble;             // why that did not work
        std::filesystem::path before;    // the program that was open, to go back to
        ImVec2 a{-1, -1}, b{-1, -1};     // the hole in the dimming, on its way to its place
        ImVec2 card{0, 0};               // the card's size, one frame ago
    };
    std::optional<Tour> tour_;

    static const std::vector<TourStep>& tour_steps();
    bool can_show(const TourStep& s) const;     // the map without a run has nothing to show
    void enter_step(size_t i);
    void move_tour(bool forward);
    void leave_tour(bool go_back);
    bool step_done();
    void prepare_tour();                 // before the window is drawn: what the reader did
    void tour_keys();
    void draw_tour();

    // dialogs
    enum class Naming { Program, File, Folder, Rename };
    Naming naming_ = Naming::Program;
    std::function<void()> then_;         // what to do once the changes are saved or dropped
    std::vector<OpenFile*> asked_;       // the files it is about
    OpenFile* conflict_ = nullptr;
    std::filesystem::path subject_;      // the file or folder to rename or delete; the folder to add to
    bool subject_folder_ = false, for_good_ = false;
    size_t subject_holds_ = 0;           // files in it
    std::filesystem::path browse_;       // the folder the Open dialog shows
    struct Entry {
        std::filesystem::path path;
        size_t sources = 0, headers = 0;
        bool folder = false;
    };
    std::vector<Entry> entries_;         // in it
    Entry here_;                         // the folder itself
    std::filesystem::path chosen_;
    std::string field_, dialog_error_;
    bool open_unsaved_ = false, open_conflict_ = false, open_naming_ = false, open_browse_ = false, open_delete_ = false;

    void unless_unsaved(std::vector<OpenFile*> about, std::function<void()> then);
    void ask_name(Naming what, const std::string& suggestion, std::filesystem::path subject = {});
    bool named(std::string* error);
    void ask_program();
    void ask_open();
    void browse(const std::filesystem::path& folder);
    void draw_dialogs();
};

// An ImGui text field on a std::string.
bool input_text(const char* id, const char* hint, std::string& s, int flags = 0);
bool input_lines(const char* id, std::string& s, ImVec2 size);

}  // namespace studio
