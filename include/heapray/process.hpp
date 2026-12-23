// heapRay: running other programs without waiting for them.
#pragma once

#include <string>
#include <vector>

namespace heapray {

// A child process in its own session, with stdout and stderr read together.
class Process {
public:
    struct Options {
        std::string cwd;          // "" = this process's
        std::string stdin_file;   // "" = /dev/null
        // Writes to a terminal instead of a pipe. The C library then sends each line as it is
        // printed, as it does in a real terminal, instead of everything at exit.
        bool terminal = false;
        std::vector<std::string> env = {};   // extra "NAME=value"
        bool talk = false;              // write() reaches its stdin; its stderr is dropped, not mixed in
    };

    Process() = default;
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;
    ~Process();   // kills it if it still runs

    bool start(const std::vector<std::string>& argv, const Options& o, std::string* error);
    // Appends what it wrote since the last call. False once it has ended and all is read.
    bool poll(std::string& output);
    // With Options::talk. Never waits: what the program does not read yet is sent by later calls
    // of write() or poll().
    void write(const std::string& text);
    void kill();   // it and the processes it started
    bool running() const { return pid_ > 0; }
    int exit_code() const { return exit_code_; }   // -1 if a signal ended it
    int signal() const { return signal_; }         // 0 if it exited by itself

private:
    void drain(std::string& output);
    void send();
    int pid_ = -1, fd_ = -1;
    int to_ = -1;              // its stdin, if we talk to it
    std::string unsent_;
    int exit_code_ = -1, signal_ = 0;
};

// Splits a command line as a shell would: spaces, '..', "..", and backslashes. No variables.
std::vector<std::string> split_command(const std::string& line);

// `text` with every "{n}" replaced by n.
std::string with_n(std::string text, unsigned long long n);

}  // namespace heapray
