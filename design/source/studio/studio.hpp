// heapray-studio: the window. A Code tab (the program's files, an editor, compiler messages,
// output) and a Map tab (the viewer of heapray-view, on the last run).
#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "TextEditor.h"
#include "heapray/complexity.hpp"
#include "heapray/project.hpp"
#include "heapray/studio.hpp"
#include "ui.hpp"

namespace studio {

struct StudioOptions {
    std::string folder;          // where new programs go
    std::string open;            // a file or a folder to open at start
    heapray::RunSettings settings;   // an empty compiler or flags: the remembered ones, or the defaults
    std::filesystem::path settings_file;   // "" = remember nothing
    viewer::UiOptions view;
    bool show_map = true;        // go to the map after a run
    std::string trace_tool;      // heapray-trace, for the Growth tab
    std::string measure;         // the function to choose there at start
    std::optional<heapray::Growth> target;
};

class Studio {
public:
    Studio(heapray::Session& session, const StudioOptions& o, viewer::Fonts fonts);
    void frame();
    void run(bool to_the_end = true);   // save, compile; then run and open the map
    bool may_close();                   // false: it asks about unsaved changes first
    bool wants_close() const { return close_; }
    void update();                      // follow the session (frame() does it too)
    void follow_at_cursor();            // the variable under the cursor, on the map
    void measure();                     // the Growth tab's button
    void run_from(const std::string& symbol, uint64_t n);   // its "See it on the map"
    bool busy() const { return session_.busy() || study_.busy(); }
    const heapray::ComplexityStudy& study() const { return study_; }
    bool map_shown() const { return map_shown_; }
    const std::string& status() const { return status_; }
    // Shows a file of the program, in a tab. False, with a message, if it cannot be read.
    bool show_file(const std::filesystem::path& path, int line = 0);
    const heapray::Project& project() const { return project_; }

private:
    // ---- studio.cpp
    heapray::Session& session_;
    StudioOptions options_;
    viewer::Fonts fonts_;

    std::vector<std::string> compilers_;
    std::string compiler_, flags_, arguments_, input_;
    heapray::Record record_ = heapray::Record::FromMain;
    heapray::Settings remembered_;

    // the last run
    std::unique_ptr<heapray::Replay> replay_;   // before view_: the view refers to it
    std::unique_ptr<viewer::Ui> view_;
    using FileTimes = std::map<std::filesystem::path, std::filesystem::file_time_type>;
    FileTimes run_times_, map_times_;   // the files as the last run, and as the map's run, had them
    std::vector<heapray::Diagnostic> shown_;    // the messages worth showing
    bool was_busy_ = false, select_map_ = false, select_code_ = true, map_shown_ = false;

    std::string status_;
    bool status_bad_ = false;
    bool close_ = false;

    void say(const std::string& text, bool bad = false) { status_ = text; status_bad_ = bad; }
    void remember();
    bool compile();                     // save and compile only; false if it did not start
    bool start(bool run, const std::string& from, uint64_t n);
    void draw_menu();
    void draw_run_bar();
    void draw_code();
    void draw_messages();

    // ---- growth.cpp
    heapray::ComplexityStudy study_;
    std::vector<heapray::FunctionInfo> functions_;   // of the last compiled program
    std::string function_;                           // the chosen one's symbol
    std::optional<heapray::Growth> target_, memory_target_;
    std::string study_name_, study_symbol_, growth_error_;
    FileTimes study_times_, text_times_;
    std::map<std::filesystem::path, std::string> closed_text_;
    bool measure_pending_ = false, select_growth_ = false;
    int map_n_ = 16, n_ = 10;   // n for "See it on the map", and for a plain run

    std::string program_text();
    std::string n_comes_from(const std::string& code) const;
    void list_functions();
    const heapray::FunctionInfo* function_named(const std::string& name, const std::string& file, int line) const;
    void start_study();
    void update_growth();
    void draw_growth();

    // ---- files.cpp
    struct OpenFile {
        heapray::Document doc;
        TextEditor editor;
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
    void open_example(const heapray::Example& e);
    void new_program(const std::string& name);
    void mark_errors();
    void follow_at(const OpenFile& f, TextEditor::DocPos pos);

    void draw_file_list();
    void draw_editors(float height);

    // dialogs
    enum class Naming { Program, File, Rename };
    Naming naming_ = Naming::Program;
    std::function<void()> then_;         // what to do once the changes are saved or dropped
    std::vector<OpenFile*> asked_;       // the files it is about
    OpenFile* conflict_ = nullptr;
    std::filesystem::path subject_;      // the file to rename or delete
    std::filesystem::path browse_;       // the folder the Open dialog shows
    std::vector<std::filesystem::path> browse_folders_, browse_files_;
    std::string field_, dialog_error_;
    bool open_unsaved_ = false, open_conflict_ = false, open_naming_ = false, open_browse_ = false, open_delete_ = false;

    void unless_unsaved(std::vector<OpenFile*> about, std::function<void()> then);
    void ask_name(Naming what, const std::string& suggestion, std::filesystem::path subject = {});
    bool named(std::string* error);
    void ask_open();
    void browse(const std::filesystem::path& folder);
    void draw_dialogs();
};

// An ImGui text field on a std::string.
bool input_text(const char* id, const char* hint, std::string& s, int flags = 0);
bool input_lines(const char* id, std::string& s, ImVec2 size);

inline const ImVec4 kRed(1, 0.45f, 0.42f, 1), kYellow(1, 0.82f, 0.4f, 1), kGreen(0.45f, 0.85f, 0.55f, 1);

}  // namespace studio
