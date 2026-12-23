// heapRay: names for addresses (M3). Reads ELF symbol tables and DWARF debug information with
// libelf and libdw (elfutils).
//
// Given the modules of a trace and where they were loaded, a Symbolizer answers:
//   - which function an address is in, and which source line;
//   - which global or static variable an address belongs to;
//   - which locals and parameters are live at a pc, and where they are relative to the
//     frame's CFA (the stack pointer just before the call that entered the function);
//   - which element or member of a variable an offset is ("[3]", ".y", "[2].x").
//
// Debug information is read from the module itself, or from /usr/lib/debug/.build-id when
// installed there. Nothing is downloaded (debuginfod is not used).
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace heapray {

struct SourceLine {
    std::string file;   // as the compiler recorded it, usually an absolute path
    int line = 0;
    int column = 0;
};

struct Variable {
    std::string name;       // as declared: "x", "g_points", "counter"
    std::string type;       // "int", "Point[4]", "const char*"
    uint64_t size = 0;      // bytes, 0 if unknown
    std::string function;   // the function a local or static local belongs to; empty for globals
    bool parameter = false;
    bool is_static = false;   // a global, or a static local
    SourceLine decl;

    // For member_path(): the module and DWARF offset of the type.
    const void* module = nullptr;
    uint64_t type_offset = 0;
};

// A global or static variable that contains an address.
struct GlobalHit {
    const Variable* var = nullptr;
    uint64_t addr = 0;   // where the variable starts, at run time
};

// A local or parameter in memory at some pc: it starts at CFA + cfa_offset.
struct LocalAt {
    const Variable* var = nullptr;
    int64_t cfa_offset = 0;
};

// A function the program's own code defines.
struct FunctionInfo {
    std::string name;     // "my_sort", "Stack::push", "twice(double)" when there are several
    std::string symbol;   // as heapray-trace --from takes it: exactly this one
    SourceLine decl;
};

class Symbolizer {
public:
    Symbolizer();
    ~Symbolizer();
    Symbolizer(const Symbolizer&) = delete;
    Symbolizer& operator=(const Symbolizer&) = delete;

    // Adds a module mapped at [base, base + size), as the trace's Module record gives it. A
    // module whose file cannot be read is ignored (false, with `error` set).
    bool add_module(const std::string& path, uint64_t base, uint64_t size, std::string* error = nullptr);

    bool has_debug_info(uint64_t pc);
    std::string function_name(uint64_t pc);   // from DWARF, else the symbol table; "" if unknown
    std::optional<SourceLine> line(uint64_t pc);
    // The line in the enclosing function's own source: for code inlined from elsewhere (an STL
    // header at -O2), where the outermost inlined call is; otherwise the same as line().
    std::optional<SourceLine> user_line(uint64_t pc);
    // Whether `pc` is in a copy constructor: X::X(X const&), one written in the program or not.
    bool in_copy_constructor(uint64_t pc);
    std::optional<GlobalHit> global_at(uint64_t addr);

    // The functions of a program file (not of a running module) whose source is under `folder`,
    // in source order.
    static std::vector<FunctionInfo> functions_of(const std::string& path, const std::string& folder);

    // The locals and parameters in memory at `pc`, with their offset from the frame's CFA. Empty
    // when the function has no debug information, or when its frame base cannot be related to
    // the CFA at this pc (in a prologue with a frame-pointer-based frame base, for instance).
    const std::vector<LocalAt>& locals_at(uint64_t pc);

    // The element or member of `v` at byte `offset`: "" (the whole of a scalar), "[3]", ".y",
    // "[2].x". An offset inside a scalar gives "+2"; padding or an unknown type gives "+N".
    std::string member_path(const Variable& v, uint64_t offset);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// A source file that came with the compiler or the system, not the reader's own.
bool is_system_source(const std::string& file);

// "_ZN3foo3barEv" -> "foo::bar()"; returns the input when it is not a mangled name.
std::string demangle(const std::string& name);

}  // namespace heapray
