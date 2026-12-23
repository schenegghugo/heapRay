// heapRay child processes. See heapray/process.hpp.
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "heapray/process.hpp"

namespace heapray {

namespace {

void close_fd(int& fd) {
    if (fd >= 0) ::close(fd);
    fd = -1;
}

// A terminal that passes bytes through unchanged ("\n" stays "\n").
bool open_terminal(int& ours, int& theirs) {
    ours = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (ours < 0 || ::grantpt(ours) != 0 || ::unlockpt(ours) != 0) return false;
    char name[128];
    if (::ptsname_r(ours, name, sizeof name) != 0) return false;
    theirs = ::open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
    termios t;
    if (theirs < 0 || ::tcgetattr(theirs, &t) != 0) return false;
    t.c_oflag &= ~tcflag_t(OPOST);
    winsize size{};
    size.ws_row = 24;
    size.ws_col = 80;
    ::ioctl(theirs, TIOCSWINSZ, &size);
    return ::tcsetattr(theirs, TCSANOW, &t) == 0;
}

}  // namespace

Process::~Process() {
    kill();
    close_fd(fd_);
    close_fd(to_);
}

bool Process::start(const std::vector<std::string>& argv, const Options& o, std::string* error) {
    kill();
    close_fd(fd_);
    close_fd(to_);
    unsent_.clear();
    exit_code_ = -1;
    signal_ = 0;
    auto fail = [&](const std::string& what) {
        if (error) *error = what + ": " + std::strerror(errno);
        return false;
    };
    if (argv.empty()) {
        if (error) *error = "no program to run";
        return false;
    }

    int in = -1, to = -1, quiet = -1;
    if (o.talk) {   // a socket: writing to a program that has ended is then an error, not a signal
        int pair[2];
        if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) return fail("cannot start a program");
        in = pair[0], to = pair[1];
        quiet = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
    } else {
        in = ::open(o.stdin_file.empty() ? "/dev/null" : o.stdin_file.c_str(), O_RDONLY | O_CLOEXEC);
    }
    if (in < 0) return fail("cannot read " + o.stdin_file);
    int ours = -1, theirs = -1;
    int report[2] = {-1, -1};   // tells us why exec failed, if it does
    bool ok;
    if (o.terminal) {
        ok = open_terminal(ours, theirs);
    } else {
        int p[2];
        ok = ::pipe2(p, O_CLOEXEC) == 0;
        if (ok) ours = p[0], theirs = p[1];
    }
    if (!ok || ::pipe2(report, O_CLOEXEC) != 0) {
        fail("cannot start a program");
        close_fd(in), close_fd(ours), close_fd(theirs), close_fd(to), close_fd(quiet);
        return false;
    }

    // Everything the child needs is ready before fork: this process has other threads, so the
    // child may not allocate memory.
    std::vector<char*> args, env;
    for (const auto& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    for (char** e = environ; *e; ++e) {
        std::string_view var(*e);
        bool replaced = false;
        for (const auto& x : o.env) replaced = replaced || var.substr(0, var.find('=')) == std::string_view(x).substr(0, x.find('='));
        if (!replaced) env.push_back(*e);
    }
    for (const auto& x : o.env) env.push_back(const_cast<char*>(x.c_str()));
    env.push_back(nullptr);

    pid_t pid = ::fork();
    if (pid == 0) {
        ::setsid();
        rlimit no_core{0, 0};   // a crash is expected here: no core file
        ::setrlimit(RLIMIT_CORE, &no_core);
        sigset_t none;
        ::sigemptyset(&none);
        ::sigprocmask(SIG_SETMASK, &none, nullptr);
        if ((o.cwd.empty() || ::chdir(o.cwd.c_str()) == 0) && ::dup2(in, 0) >= 0 && ::dup2(theirs, 1) >= 0 && ::dup2(quiet >= 0 ? quiet : theirs, 2) >= 0)
            ::execvpe(args[0], args.data(), env.data());
        int e = errno;
        ssize_t ignored = ::write(report[1], &e, sizeof e);
        (void)ignored;
        ::_exit(127);
    }
    int fork_errno = errno;
    close_fd(in), close_fd(theirs), close_fd(report[1]), close_fd(quiet);
    if (pid < 0) {
        close_fd(ours), close_fd(report[0]), close_fd(to);
        errno = fork_errno;
        return fail("cannot start a program");
    }
    int e = 0;
    ssize_t n;
    do n = ::read(report[0], &e, sizeof e);   // ends at once: exec closes the other side
    while (n < 0 && errno == EINTR);
    close_fd(report[0]);
    if (n == ssize_t(sizeof e)) {
        ::waitpid(pid, nullptr, 0);
        close_fd(ours), close_fd(to);
        errno = e;
        return fail("cannot run " + argv[0]);
    }
    ::fcntl(ours, F_SETFL, ::fcntl(ours, F_GETFL) | O_NONBLOCK);
    pid_ = pid;
    fd_ = ours;
    to_ = to;
    return true;
}

void Process::write(const std::string& text) {
    if (to_ < 0) return;
    unsent_ += text;
    send();
}

void Process::send() {
    size_t sent = 0;
    while (to_ >= 0 && sent < unsent_.size()) {
        ssize_t n = ::send(to_, unsent_.data() + sent, unsent_.size() - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) sent += size_t(n);
        else if (n < 0 && errno == EINTR) continue;
        else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        else close_fd(to_);   // it does not listen any more
    }
    unsent_.erase(0, to_ >= 0 ? sent : unsent_.size());
}

void Process::drain(std::string& output) {
    // At most 1 MiB at a time: a program that never stops printing must not freeze the window.
    char buffer[16384];
    for (int i = 0; i < 64 && fd_ >= 0; ++i) {
        ssize_t n = ::read(fd_, buffer, sizeof buffer);
        if (n > 0) output.append(buffer, size_t(n));
        else if (n < 0 && errno == EINTR) continue;
        else if (n < 0 && errno == EAGAIN) return;
        else close_fd(fd_);   // the end (a terminal reports it as EIO)
    }
}

bool Process::poll(std::string& output) {
    if (pid_ <= 0) return false;
    if (!unsent_.empty()) send();
    int status = 0;
    // Asked before reading: what it wrote before it ended is then certainly there to read.
    pid_t done = ::waitpid(pid_, &status, WNOHANG);
    drain(output);
    if (done == 0 || (done < 0 && errno == EINTR)) return true;
    // Ended. A program it left running may still hold the output open: do not wait for that.
    for (size_t before = output.size() + 1; fd_ >= 0 && output.size() != before;) {
        before = output.size();
        drain(output);
        if (output.size() - before > (8u << 20)) break;
    }
    if (done == pid_) {
        if (WIFEXITED(status)) exit_code_ = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) signal_ = WTERMSIG(status);
    }
    pid_ = -1;
    close_fd(fd_);
    close_fd(to_);
    return false;
}

void Process::kill() {
    if (pid_ <= 0) return;
    ::kill(-pid_, SIGKILL);
    ::kill(pid_, SIGKILL);   // in case setsid() had not run yet
    int status;
    while (::waitpid(pid_, &status, 0) < 0 && errno == EINTR) {}
    signal_ = SIGKILL;
    pid_ = -1;
}

std::vector<std::string> split_command(const std::string& line) {
    std::vector<std::string> out;
    std::string word;
    bool in_word = false;
    char quote = 0;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (quote) {
            if (c == quote) quote = 0;
            else if (c == '\\' && quote == '"' && i + 1 < line.size() && (line[i + 1] == '"' || line[i + 1] == '\\')) word += line[++i];
            else word += c;
        } else if (c == '\'' || c == '"') {
            quote = c;
            in_word = true;
        } else if (c == '\\' && i + 1 < line.size()) {
            word += line[++i];
            in_word = true;
        } else if (c == ' ' || c == '\t' || c == '\n') {
            if (in_word) out.push_back(std::move(word));
            word.clear();
            in_word = false;
        } else {
            word += c;
            in_word = true;
        }
    }
    if (in_word) out.push_back(std::move(word));
    return out;
}

std::string with_n(std::string text, unsigned long long n) {
    const std::string value = std::to_string(n);
    for (size_t at = 0; (at = text.find("{n}", at)) != std::string::npos; at += value.size()) text.replace(at, 3, value);
    return text;
}

}  // namespace heapray
