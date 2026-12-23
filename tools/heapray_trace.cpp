// heapray-trace: run a program under the heapRay DynamoRIO client and save its trace.
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "heapray/paths.hpp"

using heapray::installed;

// Set by CMake: where drrun and the client were found or built. HEAPRAY_DRRUN and
// HEAPRAY_CLIENT in the environment override them (e.g. for an installed copy).
#ifndef HEAPRAY_DRRUN_PATH
#define HEAPRAY_DRRUN_PATH "drrun"
#endif
#ifndef HEAPRAY_CLIENT_PATH
#define HEAPRAY_CLIENT_PATH "libheapray_client.so"
#endif

static void usage() {
    std::puts("usage: heapray-trace [-o run.hrt] [--from SYMBOL [--until-return]] [--modules LIST] [--] program [args...]\n"
              "  -o FILE          write the trace to FILE (default: <program>.hrt)\n"
              "  --from SYMBOL    record from the first time SYMBOL runs, e.g. main (the dynamic\n"
              "                   loader and libc start-up are left out); module!symbol for a\n"
              "                   symbol in a library. Needs the symbol table (not stripped).\n"
              "  --until-return   end the program when that first call of SYMBOL returns\n"
              "  --modules LIST   only record instructions (and their loads and stores) in these\n"
              "                   modules, comma-separated: hello,libc matches the program hello\n"
              "                   and libc.so.6. System calls are recorded whoever makes them.\n"
              "Runs the program under DynamoRIO and records every instruction, load, store,\n"
              "loaded module, memory region and system call. Expect it to run 10 to 100 times\n"
              "slower.");
}

static const char* setting(const char* env, const char* fallback) {
    const char* v = std::getenv(env);
    return v && *v ? v : fallback;
}

int main(int argc, char** argv) {
    std::string out, from, modules;
    bool until_return = false;
    int i = 1;
    for (; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-o" && i + 1 < argc) out = argv[++i];
        else if (a == "--from" && i + 1 < argc) from = argv[++i];
        else if (a == "--until-return") until_return = true;
        else if (a == "--modules" && i + 1 < argc) modules = argv[++i];
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a == "--") { ++i; break; }
        else if (!a.empty() && a[0] == '-') { usage(); return 2; }
        else break;
    }
    if (i >= argc || (until_return && from.empty())) { usage(); return 2; }

    if (out.empty()) {
        std::string prog = argv[i];
        out = prog.substr(prog.find_last_of('/') + 1) + ".hrt";
    }

    // Installed: DynamoRIO's few files and the client are under PREFIX/lib/heapray (heapray/paths.hpp).
    const std::string drrun_path = installed("lib/heapray/dynamorio/bin64/drrun", HEAPRAY_DRRUN_PATH);
    const std::string client_path = installed("lib/heapray/libheapray_client.so", HEAPRAY_CLIENT_PATH);
    const char* drrun = setting("HEAPRAY_DRRUN", drrun_path.c_str());
    const char* client = setting("HEAPRAY_CLIENT", client_path.c_str());
    if (access(client, R_OK) != 0) {
        std::fprintf(stderr, "heapray-trace: cannot find the client %s\n", client);
        return 1;
    }

    // Child processes are not followed: they would all write to the same file.
    // -quiet: an installed copy holds only the few files the client needs, which drrun warns about.
    std::vector<char*> args = {const_cast<char*>(drrun), const_cast<char*>("-quiet"), const_cast<char*>("-no_follow_children"),
                               const_cast<char*>("-c"), const_cast<char*>(client),
                               const_cast<char*>("-o"), out.data()};
    if (!from.empty()) { args.push_back(const_cast<char*>("-from")); args.push_back(from.data()); }
    if (until_return) args.push_back(const_cast<char*>("-until-return"));
    if (!modules.empty()) { args.push_back(const_cast<char*>("-modules")); args.push_back(modules.data()); }
    args.push_back(const_cast<char*>("--"));
    for (; i < argc; ++i) args.push_back(argv[i]);
    args.push_back(nullptr);

    std::fprintf(stderr, "heapray-trace: writing %s\n", out.c_str());
    std::fflush(stderr);
    execvp(drrun, args.data());
    std::fprintf(stderr, "heapray-trace: cannot run %s: %s\n", drrun, std::strerror(errno));
    std::fputs("  DynamoRIO is installed in the dev box (distrobox.ini); set HEAPRAY_DRRUN to use another.\n", stderr);
    return 1;
}
