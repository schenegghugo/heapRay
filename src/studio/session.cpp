// heapRay: compile, run under the tracer, open. See heapray/studio.hpp.
#include <signal.h>
#include <stdlib.h>

#include <atomic>
#include <cctype>
#include <cstring>
#include <fstream>

#include "heapray/studio.hpp"

namespace heapray {

namespace fs = std::filesystem;

struct Session::Opening {
    std::thread thread;
    std::atomic<bool> done{false};
    bool ok = false;
    std::string error;
    std::unique_ptr<Replay> replay = std::make_unique<Replay>();
};

namespace {

// The program's file name: without characters that the tracer's options split on.
std::string file_name(std::string name) {
    for (char& c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') c = '_';
    return name.empty() || name[0] == '-' ? "program" : name;
}

std::string crash_reason(int sig) {
    switch (sig) {
    case SIGSEGV: return "Segmentation fault: it used memory that is not its own (a null or dangling pointer, an index far out of bounds, endless recursion).";
    case SIGBUS: return "Bus error: it used an address with nothing behind it.";
    case SIGFPE: return "Arithmetic error: usually an integer divided by zero.";
    case SIGABRT: return "It gave up (abort): an exception nobody caught, a failed assert, or a damaged heap.";
    case SIGILL: return "Illegal instruction: often the end of a function that should have returned a value.";
    default: return std::string(::strsignal(sig)) + ".";
    }
}

// The tracer's own "heapray-trace: writing ..." is not the program's output.
void drop_tracer_line(std::string& s) {
    if (s.rfind("heapray-trace: writing ", 0) == 0)
        if (size_t end = s.find('\n'); end != std::string::npos) s.erase(0, end + 1);
}

}  // namespace

Session::Session(Machine machine, SessionOptions options) : machine_(std::move(machine)), options_(std::move(options)) {}

Session::~Session() {
    stop();
    std::error_code ec;
    if (!dir_.empty()) fs::remove_all(dir_, ec);
}

void Session::join() {
    if (opening_ && opening_->thread.joinable()) opening_->thread.join();
    opening_.reset();
}

void Session::stop() {
    process_.kill();
    join();
    if (busy()) finish(false, "Stopped.");
}

void Session::finish(bool failed, std::string message) {
    phase_ = Phase::Idle;
    failed_ = failed;
    message_ = std::move(message);
}

bool Session::start(const Program& program, const RunSettings& settings, bool run, std::string* error) {
    stop();
    replay_.reset();
    program_path_.clear();
    settings_ = settings;
    program_ = program;
    run_ = run;
    too_long_ = failed_ = crashed_ = false;
    compiler_output_.clear();
    program_output_.clear();
    ending_.clear();
    diagnostics_.clear();
    trace_bytes_ = 0;
    auto fail = [&](const std::string& e) {
        finish(true, e);
        if (error) *error = e;
        return false;
    };

    std::error_code ec;
    if (dir_.empty()) {
        std::string pattern = (fs::temp_directory_path(ec) / "heapray-studio-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) return fail("cannot create a temporary folder: " + std::string(std::strerror(errno)));
        dir_ = pattern;
    }
    // A new folder each time, so that a failed build can never run the previous program.
    if (!run_dir_.empty()) fs::remove_all(run_dir_, ec);
    run_dir_ = dir_ + "/" + std::to_string(++run_number_);
    if (!fs::create_directory(run_dir_, ec)) return fail("cannot create " + run_dir_);

    std::vector<std::string> argv = split_command(settings_.compiler);
    if (program_.sources.empty()) return fail("There is nothing to compile: the program needs a .cpp file.");
    if (argv.empty()) return fail("Choose a compiler first (g++ or clang++).");
    argv.push_back("-fdiagnostics-color=never");
    argv.insert(argv.end(), program_.sources.begin(), program_.sources.end());
    for (auto& f : split_command(settings_.flags)) argv.push_back(std::move(f));   // after the sources: -l needs that
    argv.push_back("-o");
    argv.push_back(run_dir_ + "/" + file_name(program_.name));
    Process::Options o;
    o.cwd = program_.folder;
    o.env = {"LC_ALL=C"};   // messages in English, for parse_diagnostics
    std::string e;
    if (!process_.start(argv, o, &e)) return fail(e + ". Is this compiler installed?");
    phase_ = Phase::Compiling;
    message_ = "Compiling...";
    return true;
}

void Session::compiled() {
    diagnostics_ = parse_diagnostics(compiler_output_);
    if (process_.exit_code() != 0) {
        int errors = 0;
        for (const auto& d : diagnostics_) errors += d.severity == Diagnostic::Severity::Error;
        finish(true, errors == 0   ? "It did not compile: see the compiler's output."
                     : errors == 1 ? "It did not compile: 1 error."
                                   : "It did not compile: " + std::to_string(errors) + " errors. Start with the first: the others often come from it.");
        return;
    }
    program_path_ = run_dir_ + "/" + file_name(program_.name);
    if (!run_) {
        finish(false, "It compiles.");
        return;
    }
    std::string input = run_dir_ + "/input.txt";
    std::ofstream(input, std::ios::binary) << with_n(settings_.input, settings_.n);
    std::string name = file_name(program_.name);
    std::vector<std::string> argv = {options_.trace_tool, "-o", run_dir_ + "/run.hrt"};
    if (!settings_.from.empty()) argv.insert(argv.end(), {"--from", settings_.from, "--until-return"});
    else if (settings_.record != Record::Everything) argv.insert(argv.end(), {"--from", "main"});
    if (settings_.record == Record::OnlyMine) argv.insert(argv.end(), {"--modules", name});
    argv.insert(argv.end(), {"--", run_dir_ + "/" + name});
    for (auto& a : split_command(settings_.arguments)) argv.push_back(with_n(a, settings_.n));
    Process::Options o;
    o.cwd = program_.folder;
    o.stdin_file = input;
    o.terminal = true;
    o.env = {"HEAPRAY_N=" + std::to_string(settings_.n)};
    std::string e;
    if (!process_.start(argv, o, &e)) {
        finish(true, "It compiled, but the tracer did not start: " + e);
        return;
    }
    phase_ = Phase::Running;
    message_ = "Running, recording every step...";
}

void Session::ran() {
    drop_tracer_line(program_output_);
    if (too_long_) {
        finish(true, "Stopped: it ran for too many steps to show. An endless loop? If not, try a smaller input, "
                     "or record only your own code.");
        return;
    }
    crashed_ = process_.signal() != 0;
    if (crashed_) ending_ = "Your program crashed. " + crash_reason(process_.signal()) + " The map stops at that point.";
    else if (process_.exit_code()) ending_ = "Your program ended with code " + std::to_string(process_.exit_code()) + " (0 means all went well).";
    else ending_ = "Your program ran to its end.";

    std::string trace = run_dir_ + "/run.hrt";
    std::error_code ec;
    if (fs::file_size(trace, ec) == 0 || ec) {
        finish(true, "Nothing was recorded. The tracer may not work here: see the output.");
        return;
    }
    opening_ = std::make_unique<Opening>();
    opening_->thread = std::thread([o = opening_.get(), trace, machine = machine_, options = options_.replay] {
        o->ok = o->replay->open(trace, machine, options, &o->error);
        o->done = true;
    });
    phase_ = Phase::Opening;
    message_ = "Working out what the caches did...";
}

void Session::update() {
    if (phase_ == Phase::Compiling) {
        if (!process_.poll(compiler_output_)) compiled();
    } else if (phase_ == Phase::Running) {
        std::string fresh;
        bool more = process_.poll(fresh);
        if (program_output_.size() < options_.max_output) {
            program_output_ += fresh;
            if (program_output_.size() >= options_.max_output) {
                program_output_.resize(options_.max_output);
                program_output_ += "\n[... it printed more: not kept]\n";
            }
        }
        std::error_code ec;
        uint64_t size = fs::file_size(run_dir_ + "/run.hrt", ec);
        if (!ec) trace_bytes_ = size;
        if (more && trace_bytes_ > options_.max_trace_bytes) {
            too_long_ = true;
            process_.kill();
            more = false;
        }
        if (!more) ran();
    } else if (phase_ == Phase::Opening && opening_->done) {
        opening_->thread.join();
        auto o = std::move(opening_);
        if (!o->ok) {
            bool big = o->error.find("more than the viewer keeps") != std::string::npos;
            finish(true, big ? ending_ + " But it took too many steps to show: try a smaller input, or record only your own code."
                             : ending_ + " But its recording cannot be read: " + o->error);
        } else if (o->replay->size() == 0) {
            finish(true, ending_ + " But nothing was recorded: " + (settings_.from.empty() ? "main" : "that function") + " never ran.");
        } else {
            replay_ = std::move(o->replay);
            finish(crashed_, ending_);
        }
    }
}

std::unique_ptr<Replay> Session::take_replay() { return std::move(replay_); }

}  // namespace heapray
