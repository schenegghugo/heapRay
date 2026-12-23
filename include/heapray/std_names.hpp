// heapRay: with `using namespace std;`, the names that come from std (cout, vector, sort...), so
// that the editor can say where they come from.
//
// How: the file is compiled twice, as it is and with the directive blanked out. A name the second
// compile does not know, at a place where the first had no error, was found through the directive.
// Asking the compiler is exact where a list of std names would guess; but names that are found
// anyway, through their arguments (`sort(v.begin(), v.end())`), are not marked: they would compile
// without the directive too.
#pragma once

#include <string>
#include <vector>

#include "heapray/process.hpp"

namespace heapray {

struct StdName {
    int line = 0, column = 0;   // from 1; column in bytes
    std::string name;           // "cout": its full name is "std::cout"
};

struct UsingStd {
    size_t offset = 0, length = 0;   // `using namespace std;`, from `using` to `;`
    int line = 0;                    // from 1
};
// Each `using namespace std;` of the code itself (not in comments or quoted text).
std::vector<UsingStd> find_using_std(const std::string& text);
// The same text, with the directives turned into spaces: every other place stays the same.
std::string blank_using_std(const std::string& text);

// The names that only `using namespace std;` made known. `with`/`without`: what the compiler said
// of `file` with and without the directive (clang, in English). `text`: the file, to check that
// each name is really there.
std::vector<StdName> std_names_from(const std::string& with, const std::string& without, const std::string& file, const std::string& text);

// `text` with std:: written before each name, and the directives (with their line, when nothing
// else is on it) removed.
std::string write_std_everywhere(const std::string& text, const std::vector<StdName>& names);

// Runs both compiles on the side, without waiting for them.
class StdNameCheck {
public:
    enum class State { Off, Busy, Done, Missing, Failed };   // Missing: clang++ is not installed
    // `dir`: an existing folder for the copies. `folder`: the file's own, for its #include "...".
    // `flags`: the compiler's; the ones that change the language are kept.
    void start(const std::string& text, const std::string& extension, const std::string& flags, const std::string& folder, const std::string& dir);
    void update();
    void stop();
    State state() const { return state_; }
    const std::string& text() const { return text_; }   // what was checked
    const std::vector<StdName>& names() const { return names_; }

private:
    State state_ = State::Off;
    Process with_, without_;
    std::string out_with_, out_without_, file_with_, file_without_, text_;
    bool with_done_ = false, without_done_ = false;
    double deadline_ = 0;
    std::vector<StdName> names_;
};

}  // namespace heapray
