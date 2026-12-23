// heapRay symbolizer: ELF symbol tables and DWARF, with libelf and libdw.
//
// Addresses: DWARF and the symbol tables use link-time addresses. A module mapped at `base`
// (the page-aligned start of its lowest PT_LOAD segment) has bias = base - lowest p_vaddr
// (page-aligned), and link address = run-time address - bias. For an ET_EXEC program the bias
// is 0; for a shared library or a PIE it is its load address.
//
// Each module's tables are built on first use: functions with their address ranges and
// frame base, their locals and parameters (with scope or location-list ranges), and globals
// and static locals sorted by address.
#include "heapray/symbols.hpp"

#include <cxxabi.h>
#include <dwarf.h>
#include <elfutils/libdw.h>
#include <elfutils/libdwelf.h>
#include <fcntl.h>
#include <gelf.h>
#include <libelf.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>

namespace heapray {

std::string demangle(const std::string& name) {
    if (name.rfind("_Z", 0) != 0) return name;
    int status = 0;
    char* out = abi::__cxa_demangle(name.c_str(), nullptr, nullptr, &status);
    if (status != 0 || !out) return name;
    std::string s = out;
    std::free(out);
    return s;
}

namespace {

constexpr int kRegRbp = 6, kRegRsp = 7;   // DWARF register numbers on x86-64

// "ns::f(int, char)" -> "ns::f"; keeps template arguments.
std::string without_parameters(const std::string& s) {
    int depth = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '<') ++depth;
        else if (s[i] == '>') --depth;
        else if (s[i] == '(' && depth == 0 && i > 0) {
            if (s.compare(0, 9, "operator(") == 0 || (i >= 8 && s.compare(i - 8, 8, "operator") == 0)) continue;
            return s.substr(0, i);
        }
    }
    return s;
}

// Where a variable is, over an address range (link-time, [lo, hi)).
struct Piece {
    enum Kind : uint8_t { FrameBase, Static, RegisterRelative } kind;
    uint64_t lo, hi;
    int64_t value;   // FrameBase / RegisterRelative: offset; Static: link address
    int reg;         // RegisterRelative: DWARF register
};

struct LocalVar {
    Variable var;
    std::vector<Piece> pieces;
};

struct Function {
    std::vector<std::pair<uint64_t, uint64_t>> ranges;   // link-time [lo, hi)
    std::string name;
    std::string symbol;   // the linkage name, or the name
    SourceLine decl;      // no file for what the compiler made up
    enum FrameBaseKind : uint8_t { Unknown, Cfa, Register, RegisterOffset } fb = Unknown;
    int fb_reg = 0;
    int64_t fb_offset = 0;
    std::vector<LocalVar> locals;
    uint64_t span = 0;   // total size, to prefer the innermost of nested functions
    std::vector<struct InlineCall> inlines;   // outermost inlined calls only
};

struct InlineCall {
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
    SourceLine site;   // where it is called, in the function's own source
};

struct FunctionRange {
    uint64_t lo, hi;
    size_t fn;
};

struct Global {
    uint64_t lo;   // link-time
    Variable var;
};

struct ElfSymbol {
    uint64_t lo, hi;   // link-time
    std::string name;
};

struct ElfFile {
    int fd = -1;
    Elf* elf = nullptr;
    ~ElfFile() {
        if (elf) elf_end(elf);
        if (fd >= 0) close(fd);
    }
    bool open(const std::string& path) {
        fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        elf = elf_begin(fd, ELF_C_READ_MMAP, nullptr);
        return elf && elf_kind(elf) == ELF_K_ELF;
    }
};

std::string attr_string(Dwarf_Die* die, int name) {
    Dwarf_Attribute a;
    if (!dwarf_attr_integrate(die, name, &a)) return {};
    const char* s = dwarf_formstring(&a);
    return s ? s : "";
}

bool attr_die(Dwarf_Die* die, int name, Dwarf_Die* out) {
    Dwarf_Attribute a;
    return dwarf_attr_integrate(die, name, &a) && dwarf_formref_die(&a, out);
}

bool attr_flag(Dwarf_Die* die, int name) {
    Dwarf_Attribute a;
    bool v = false;
    return dwarf_attr_integrate(die, name, &a) && dwarf_formflag(&a, &v) == 0 && v;
}

bool attr_udata(Dwarf_Die* die, int name, Dwarf_Word* v) {
    Dwarf_Attribute a;
    return dwarf_attr_integrate(die, name, &a) && dwarf_formudata(&a, v) == 0;
}

// Follows typedefs and cv-qualifiers.
Dwarf_Die strip(Dwarf_Die t) {
    for (int i = 0; i < 32; ++i) {
        int tag = dwarf_tag(&t);
        if (tag != DW_TAG_typedef && tag != DW_TAG_const_type && tag != DW_TAG_volatile_type &&
            tag != DW_TAG_restrict_type && tag != DW_TAG_atomic_type)
            break;
        Dwarf_Die next;
        if (!attr_die(&t, DW_AT_type, &next)) break;
        t = next;
    }
    return t;
}

uint64_t type_size(Dwarf_Die* t) {
    Dwarf_Word size = 0;
    return dwarf_aggregate_size(t, &size) == 0 ? size : 0;
}

// The element counts of an array type, outermost first; 0 when unknown.
std::vector<uint64_t> array_dims(Dwarf_Die* array) {
    std::vector<uint64_t> dims;
    Dwarf_Die c;
    if (dwarf_child(array, &c) != 0) return dims;
    do {
        if (dwarf_tag(&c) != DW_TAG_subrange_type) continue;
        Dwarf_Word n = 0, ub = 0;
        if (attr_udata(&c, DW_AT_count, &n)) dims.push_back(n);
        else if (attr_udata(&c, DW_AT_upper_bound, &ub)) dims.push_back(ub + 1);
        else dims.push_back(0);
    } while (dwarf_siblingof(&c, &c) == 0);
    return dims;
}

std::string type_name(Dwarf_Die* t, int depth = 0) {
    if (!t) return "void";
    if (depth > 16) return "...";
    int tag = dwarf_tag(t);
    Dwarf_Die inner;
    bool has_inner = attr_die(t, DW_AT_type, &inner);
    std::string name = attr_string(t, DW_AT_name);
    switch (tag) {
    case DW_TAG_pointer_type: return (has_inner ? type_name(&inner, depth + 1) : "void") + "*";
    case DW_TAG_reference_type: return (has_inner ? type_name(&inner, depth + 1) : "void") + "&";
    case DW_TAG_rvalue_reference_type: return (has_inner ? type_name(&inner, depth + 1) : "void") + "&&";
    case DW_TAG_const_type: return "const " + (has_inner ? type_name(&inner, depth + 1) : "void");
    case DW_TAG_volatile_type: return "volatile " + (has_inner ? type_name(&inner, depth + 1) : "void");
    case DW_TAG_restrict_type:
    case DW_TAG_atomic_type: return has_inner ? type_name(&inner, depth + 1) : "void";
    case DW_TAG_array_type: {
        std::string s = has_inner ? type_name(&inner, depth + 1) : "?";
        for (uint64_t n : array_dims(t)) s += n ? "[" + std::to_string(n) + "]" : "[]";
        return s;
    }
    case DW_TAG_subroutine_type: return "function";
    case DW_TAG_structure_type: return name.empty() ? "(anonymous struct)" : name;
    case DW_TAG_class_type: return name.empty() ? "(anonymous class)" : name;
    case DW_TAG_union_type: return name.empty() ? "(anonymous union)" : name;
    case DW_TAG_enumeration_type: return name.empty() ? "(anonymous enum)" : name;
    default: return name.empty() ? "?" : name;
    }
}

// ---- one module ---------------------------------------------------------------------------

struct Module {
    std::string path;
    uint64_t base = 0, size = 0, bias = 0;
    ElfFile file, debug_file;   // debug_file: from /usr/lib/debug when the module has no DWARF
    Dwarf* dwarf = nullptr;
    Dwarf_CFI* cfi = nullptr;   // .eh_frame of the module itself; owned by its Elf

    bool indexed = false;
    std::vector<ElfSymbol> symbols;
    std::vector<Function> functions;
    std::vector<FunctionRange> ranges;   // sorted by lo
    std::vector<Global> globals;         // sorted by lo
    std::unordered_map<uint64_t, std::vector<LocalAt>> locals_cache;   // by link pc

    ~Module() {
        if (dwarf) dwarf_end(dwarf);
    }

    bool contains(uint64_t a) const { return a >= base && a - base < size; }
    uint64_t link(uint64_t a) const { return a - bias; }

    bool open(std::string* error) {
        if (!file.open(path)) {
            if (error) *error = "cannot read " + path;
            return false;
        }
        size_t phnum = 0;
        uint64_t lowest = UINT64_MAX;
        if (elf_getphdrnum(file.elf, &phnum) == 0) {
            for (size_t i = 0; i < phnum; ++i) {
                GElf_Phdr ph;
                if (gelf_getphdr(file.elf, int(i), &ph) && ph.p_type == PT_LOAD) lowest = std::min(lowest, ph.p_vaddr);
            }
        }
        if (lowest == UINT64_MAX) lowest = 0;
        bias = base - (lowest & ~uint64_t(0xfff));

        dwarf = dwarf_begin_elf(file.elf, DWARF_C_READ, nullptr);
        if (!dwarf) {   // installed separately? (Fedora's *-debuginfo packages)
            const void* id = nullptr;
            ssize_t n = dwelf_elf_gnu_build_id(file.elf, &id);
            if (n > 1) {
                auto* b = static_cast<const unsigned char*>(id);
                char hex[3];
                std::string p = "/usr/lib/debug/.build-id/";
                for (ssize_t i = 0; i < n; ++i) {
                    std::snprintf(hex, sizeof hex, "%02x", b[i]);
                    p += hex;
                    if (i == 0) p += '/';
                }
                p += ".debug";
                if (debug_file.open(p)) dwarf = dwarf_begin_elf(debug_file.elf, DWARF_C_READ, nullptr);
            }
        }
        cfi = dwarf_getcfi_elf(file.elf);
        return true;
    }

    // ---- building the tables

    void index() {
        if (indexed) return;
        indexed = true;
        read_symbols(file.elf);
        if (debug_file.elf) read_symbols(debug_file.elf);
        read_plt(file.elf);
        std::sort(symbols.begin(), symbols.end(), [](auto& a, auto& b) { return a.lo < b.lo || (a.lo == b.lo && a.hi > b.hi); });
        symbols.erase(std::unique(symbols.begin(), symbols.end(), [](auto& a, auto& b) { return a.lo == b.lo; }),
                      symbols.end());
        // A symbol without a size (C runtime start-up code, hand-written assembly) runs to the
        // next one, within reason.
        for (size_t i = 0; i < symbols.size(); ++i)
            if (symbols[i].hi == symbols[i].lo + 1 && i + 1 < symbols.size())
                symbols[i].hi = std::min(symbols[i + 1].lo, symbols[i].lo + 4096);

        if (dwarf) {
            Dwarf_CU* cu = nullptr;
            Dwarf_CU* next = nullptr;
            Dwarf_Die cudie;
            uint8_t unit_type = 0;
            while (dwarf_get_units(dwarf, cu, &next, nullptr, &unit_type, &cudie, nullptr) == 0) {
                cu = next;
                if (unit_type != DW_UT_compile && unit_type != DW_UT_partial) continue;
                current_cu = cudie;
                walk_scope(&cudie, nullptr, {});
            }
        }
        for (size_t i = 0; i < functions.size(); ++i)
            for (auto [lo, hi] : functions[i].ranges) ranges.push_back(FunctionRange{lo, hi, i});
        std::sort(ranges.begin(), ranges.end(), [](auto& a, auto& b) { return a.lo < b.lo; });
        std::stable_sort(globals.begin(), globals.end(), [](auto& a, auto& b) { return a.lo < b.lo; });
    }

    void read_symbols(Elf* elf) {
        Elf_Scn* scn = nullptr;
        while ((scn = elf_nextscn(elf, scn))) {
            GElf_Shdr sh;
            if (!gelf_getshdr(scn, &sh) || (sh.sh_type != SHT_SYMTAB && sh.sh_type != SHT_DYNSYM) || !sh.sh_entsize)
                continue;
            Elf_Data* data = elf_getdata(scn, nullptr);
            if (!data) continue;
            for (size_t i = 0; i < sh.sh_size / sh.sh_entsize; ++i) {
                GElf_Sym sym;
                if (!gelf_getsym(data, int(i), &sym)) continue;
                int type = GELF_ST_TYPE(sym.st_info);
                if (sym.st_value == 0 || sym.st_shndx == SHN_UNDEF) continue;
                const char* name = elf_strptr(elf, sh.sh_link, sym.st_name);
                if (!name || !*name) continue;
                if (type == STT_OBJECT && sym.st_size && !dwarf) {   // names for data, without DWARF
                    Variable v;
                    v.name = demangle(name);
                    v.type = "?";
                    v.size = sym.st_size;
                    v.is_static = true;
                    v.module = this;
                    globals.push_back(Global{sym.st_value, std::move(v)});
                    continue;
                }
                if (type != STT_FUNC && type != STT_GNU_IFUNC) continue;
                symbols.push_back(ElfSymbol{sym.st_value, sym.st_value + std::max<uint64_t>(sym.st_size, 1), name});
            }
        }
    }

    // Names the PLT stubs "puts@plt": entry j of .rela.plt is stub j of .plt.sec when there is
    // one (with -z ibt), else stub j + 1 of .plt (stub 0 calls the resolver).
    void read_plt(Elf* elf) {
        size_t shstrndx = 0;
        if (elf_getshdrstrndx(elf, &shstrndx) != 0) return;
        Elf_Scn *scn = nullptr, *rela = nullptr;
        GElf_Shdr plt{}, plt_sec{}, rela_sh{};
        bool have_plt = false, have_sec = false;
        while ((scn = elf_nextscn(elf, scn))) {
            GElf_Shdr sh;
            if (!gelf_getshdr(scn, &sh)) continue;
            const char* name = elf_strptr(elf, shstrndx, sh.sh_name);
            if (!name) continue;
            if (!std::strcmp(name, ".plt")) plt = sh, have_plt = true;
            else if (!std::strcmp(name, ".plt.sec")) plt_sec = sh, have_sec = true;
            else if (!std::strcmp(name, ".rela.plt")) rela = scn, rela_sh = sh;
        }
        if (!rela || !rela_sh.sh_entsize || (!have_plt && !have_sec)) return;
        Elf_Scn* dynsym = elf_getscn(elf, rela_sh.sh_link);
        GElf_Shdr dynsym_sh;
        Elf_Data* rel_data = elf_getdata(rela, nullptr);
        Elf_Data* sym_data = dynsym ? elf_getdata(dynsym, nullptr) : nullptr;
        if (!rel_data || !sym_data || !gelf_getshdr(dynsym, &dynsym_sh)) return;
        if (have_plt) symbols.push_back(ElfSymbol{plt.sh_addr, plt.sh_addr + 16, "[lazy binding stub]"});
        bool first = true;
        for (size_t j = 0; j < rela_sh.sh_size / rela_sh.sh_entsize; ++j) {
            GElf_Rela r;
            GElf_Sym sym;
            if (!gelf_getrela(rel_data, int(j), &r) || !gelf_getsym(sym_data, int(GELF_R_SYM(r.r_info)), &sym)) continue;
            const char* raw = elf_strptr(elf, dynsym_sh.sh_link, sym.st_name);
            if (!raw || !*raw) continue;
            std::string name = without_parameters(demangle(raw));   // _Znwm -> operator new
            uint64_t lo = have_sec ? plt_sec.sh_addr + 16 * j : plt.sh_addr + 16 * (j + 1);
            symbols.push_back(ElfSymbol{lo, lo + 16, name + "@plt"});
            // Its GOT slot: where the stub jumps through, filled in by the loader.
            Variable v;
            v.name = name + "@got";
            v.type = "function address";
            v.size = 8;
            v.is_static = true;
            v.module = this;
            globals.push_back(Global{r.r_offset, v});
            if (first) {   // the GOT's first three slots, before the first function's
                first = false;
                const char* reserved[3] = {"GOT[0] (_DYNAMIC)", "GOT[1] (link map)", "GOT[2] (lazy binding resolver)"};
                v.type = "void*";
                for (int k = 0; k < 3; ++k) {
                    v.name = reserved[k];
                    globals.push_back(Global{r.r_offset - 24 + 8 * uint64_t(k), v});
                }
            }
        }
    }

    std::vector<std::pair<uint64_t, uint64_t>> die_ranges(Dwarf_Die* die) {
        std::vector<std::pair<uint64_t, uint64_t>> out;
        ptrdiff_t off = 0;
        Dwarf_Addr base = 0, lo = 0, hi = 0;
        while ((off = dwarf_ranges(die, off, &base, &lo, &hi)) > 0)
            if (hi > lo) out.emplace_back(lo, hi);
        return out;
    }

    Variable make_variable(Dwarf_Die* die, const std::string& function) {
        Variable v;
        v.name = attr_string(die, DW_AT_name);
        v.function = function;
        v.parameter = dwarf_tag(die) == DW_TAG_formal_parameter;
        v.module = this;
        Dwarf_Die t;
        if (attr_die(die, DW_AT_type, &t)) {
            v.type = type_name(&t);
            v.size = type_size(&t);
            v.type_offset = dwarf_dieoffset(&t);
        } else {
            v.type = "?";
        }
        if (const char* f = dwarf_decl_file(die)) v.decl.file = f;
        dwarf_decl_line(die, &v.decl.line);
        return v;
    }

    // Reads a variable's DW_AT_location into pieces; `scope` gives the range of a single
    // expression (not a location list).
    std::vector<Piece> location_pieces(Dwarf_Die* die, const std::vector<std::pair<uint64_t, uint64_t>>& scope) {
        std::vector<Piece> out;
        Dwarf_Attribute attr;
        if (!dwarf_attr_integrate(die, DW_AT_location, &attr)) return out;
        ptrdiff_t off = 0;
        Dwarf_Addr base = 0, lo = 0, hi = 0;
        Dwarf_Op* expr = nullptr;
        size_t len = 0;
        while ((off = dwarf_getlocations(&attr, off, &base, &lo, &hi, &expr, &len)) > 0) {
            if (len != 1) continue;   // only simple locations: in memory at one place
            Piece p{};
            uint8_t op = expr[0].atom;
            if (op == DW_OP_fbreg) p = Piece{Piece::FrameBase, 0, 0, int64_t(expr[0].number), 0};
            else if (op == DW_OP_addr) p = Piece{Piece::Static, 0, 0, int64_t(expr[0].number), 0};
            else if (op == DW_OP_addrx || op == DW_OP_GNU_addr_index) {   // DWARF 5: an index into .debug_addr
                Dwarf_Attribute slot;
                Dwarf_Addr a = 0;
                if (dwarf_getlocation_attr(&attr, &expr[0], &slot) != 0 || dwarf_formaddr(&slot, &a) != 0) continue;
                p = Piece{Piece::Static, 0, 0, int64_t(a), 0};
            }
            else if (op == DW_OP_bregx) p = Piece{Piece::RegisterRelative, 0, 0, int64_t(expr[0].number2), int(expr[0].number)};
            else if (op >= DW_OP_breg0 && op <= DW_OP_breg31)
                p = Piece{Piece::RegisterRelative, 0, 0, int64_t(expr[0].number), op - DW_OP_breg0};
            else continue;
            bool whole = lo == 0 && hi == Dwarf_Addr(-1);
            if (p.kind == Piece::Static || !whole) {
                p.lo = whole ? 0 : lo;
                p.hi = whole ? UINT64_MAX : hi;
                out.push_back(p);
            } else {
                for (auto [slo, shi] : scope) {
                    p.lo = slo;
                    p.hi = shi;
                    out.push_back(p);
                }
            }
        }
        return out;
    }

    void read_frame_base(Dwarf_Die* die, Function& f) {
        Dwarf_Attribute attr;
        Dwarf_Op* expr = nullptr;
        size_t len = 0;
        if (!dwarf_attr_integrate(die, DW_AT_frame_base, &attr) || dwarf_getlocation(&attr, &expr, &len) != 0 || len != 1)
            return;
        uint8_t op = expr[0].atom;
        if (op == DW_OP_call_frame_cfa) f.fb = Function::Cfa;
        else if (op >= DW_OP_reg0 && op <= DW_OP_reg31) f.fb = Function::Register, f.fb_reg = op - DW_OP_reg0;
        else if (op >= DW_OP_breg0 && op <= DW_OP_breg31)
            f.fb = Function::RegisterOffset, f.fb_reg = op - DW_OP_breg0, f.fb_offset = int64_t(expr[0].number);
    }

    void add_global(Dwarf_Die* die, const std::string& function) {
        if (attr_flag(die, DW_AT_declaration)) return;
        for (const Piece& p : location_pieces(die, {})) {
            if (p.kind != Piece::Static) continue;
            Global g{uint64_t(p.value), make_variable(die, function)};
            g.var.is_static = true;
            if (g.var.name.empty()) continue;
            globals.push_back(std::move(g));
            return;
        }
    }

    // Walks the children of a CU, namespace, function or block. `fn` is the function index
    // when inside one (-1 otherwise, encoded as nullptr), `scope` the current block's ranges.
    Dwarf_Die current_cu{};   // the CU being indexed: its file table names call sites

    void walk_scope(Dwarf_Die* parent, const size_t* fn, std::vector<std::pair<uint64_t, uint64_t>> scope,
                    bool in_inline = false) {
        Dwarf_Die c;
        if (dwarf_child(parent, &c) != 0) return;
        do {
            switch (dwarf_tag(&c)) {
            case DW_TAG_subprogram: {
                auto r = die_ranges(&c);
                if (r.empty()) break;   // a declaration, or not emitted
                Function f;
                f.ranges = r;
                for (auto [lo, hi] : r) f.span += hi - lo;
                std::string linkage = attr_string(&c, DW_AT_linkage_name);
                if (linkage.empty()) linkage = attr_string(&c, DW_AT_MIPS_linkage_name);
                f.name = linkage.empty() ? attr_string(&c, DW_AT_name) : without_parameters(demangle(linkage));
                f.symbol = linkage.empty() ? f.name : linkage;
                if (!attr_flag(&c, DW_AT_artificial)) {
                    if (const char* file = dwarf_decl_file(&c)) f.decl.file = file;
                    dwarf_decl_line(&c, &f.decl.line);
                }
                read_frame_base(&c, f);
                functions.push_back(std::move(f));
                size_t index = functions.size() - 1;
                walk_scope(&c, &index, r);
                break;
            }
            case DW_TAG_lexical_block: {
                auto r = die_ranges(&c);
                walk_scope(&c, fn, r.empty() ? scope : r, in_inline);
                break;
            }
            case DW_TAG_inlined_subroutine: {
                auto r = die_ranges(&c);
                Dwarf_Word file = 0, line_no = 0, column = 0;
                Dwarf_Files* files = nullptr;
                size_t nfiles = 0;
                if (fn && !in_inline && !r.empty() && attr_udata(&c, DW_AT_call_file, &file) &&
                    attr_udata(&c, DW_AT_call_line, &line_no) && dwarf_getsrcfiles(&current_cu, &files, &nfiles) == 0 &&
                    file < nfiles) {
                    InlineCall call;
                    call.ranges = r;
                    if (const char* f = dwarf_filesrc(files, file, nullptr, nullptr)) call.site.file = f;
                    call.site.line = int(line_no);
                    if (attr_udata(&c, DW_AT_call_column, &column)) call.site.column = int(column);
                    functions[*fn].inlines.push_back(std::move(call));
                }
                walk_scope(&c, fn, r.empty() ? scope : r, true);
                break;
            }
            case DW_TAG_namespace:
            case DW_TAG_structure_type:
            case DW_TAG_class_type:
                if (!fn) walk_scope(&c, nullptr, {});
                break;
            case DW_TAG_variable:
            case DW_TAG_formal_parameter: {
                if (!fn) {
                    add_global(&c, "");
                    break;
                }
                std::string owner = functions[*fn].name;
                auto pieces = location_pieces(&c, scope);
                bool is_static = !pieces.empty() && pieces[0].kind == Piece::Static;
                if (is_static) {
                    add_global(&c, owner);
                } else if (!pieces.empty()) {
                    LocalVar lv{make_variable(&c, owner), std::move(pieces)};
                    if (!lv.var.name.empty()) functions[*fn].locals.push_back(std::move(lv));
                }
                break;
            }
            default: break;
            }
        } while (dwarf_siblingof(&c, &c) == 0);
    }

    // ---- queries (link-time addresses)

    const Function* function_at(uint64_t pc) {
        index();
        const Function* best = nullptr;
        auto it = std::upper_bound(ranges.begin(), ranges.end(), pc, [](uint64_t a, auto& r) { return a < r.lo; });
        // Ranges may nest (local classes, lambdas defined inside a function): look back a little.
        for (int i = 0; it != ranges.begin() && i < 64; ++i) {
            --it;
            if (pc < it->hi) {
                const Function& f = functions[it->fn];
                if (!best || f.span < best->span) best = &f;
            }
        }
        return best;
    }

    const ElfSymbol* symbol_at(uint64_t pc) {
        index();
        auto it = std::upper_bound(symbols.begin(), symbols.end(), pc, [](uint64_t a, auto& s) { return a < s.lo; });
        if (it == symbols.begin()) return nullptr;
        --it;
        return pc < it->hi ? &*it : nullptr;
    }

    // The register `reg` as an offset from the CFA at `pc`, when the CFI rule for the CFA is
    // "reg + k" (then reg = CFA - k).
    std::optional<int64_t> reg_from_cfa(uint64_t pc, int reg) {
        if (!cfi) return std::nullopt;
        Dwarf_Frame* frame = nullptr;
        if (dwarf_cfi_addrframe(cfi, pc, &frame) != 0) return std::nullopt;
        std::optional<int64_t> out;
        Dwarf_Op* ops = nullptr;
        size_t n = 0;
        // libdw gives a "register + offset" rule as DW_OP_bregx (number: register, number2:
        // offset); a CFA expression may also use DW_OP_bregN.
        if (dwarf_frame_cfa(frame, &ops, &n) == 0 && n == 1) {
            if (ops[0].atom == DW_OP_bregx && int(ops[0].number) == reg) out = -int64_t(ops[0].number2);
            else if (ops[0].atom >= DW_OP_breg0 && ops[0].atom <= DW_OP_breg31 && ops[0].atom - DW_OP_breg0 == reg)
                out = -int64_t(ops[0].number);
        }
        std::free(frame);
        return out;
    }

    const std::vector<LocalAt>& locals_at(uint64_t pc) {
        auto [it, added] = locals_cache.try_emplace(pc);
        if (!added) return it->second;
        const Function* f = function_at(pc);
        if (!f) return it->second;

        // The frame base, as an offset from the CFA.
        std::optional<int64_t> fb;
        if (f->fb == Function::Cfa) fb = 0;
        else if (f->fb == Function::Register || f->fb == Function::RegisterOffset)
            if (auto r = reg_from_cfa(pc, f->fb_reg)) fb = *r + f->fb_offset;

        for (const LocalVar& lv : f->locals) {
            for (const Piece& p : lv.pieces) {
                if (pc < p.lo || pc >= p.hi) continue;
                if (p.kind == Piece::FrameBase && fb) it->second.push_back(LocalAt{&lv.var, *fb + p.value});
                else if (p.kind == Piece::RegisterRelative && (p.reg == kRegRsp || p.reg == kRegRbp))
                    if (auto r = reg_from_cfa(pc, p.reg)) it->second.push_back(LocalAt{&lv.var, *r + p.value});
                break;
            }
        }
        return it->second;
    }

    const Global* global_at(uint64_t a) {
        index();
        auto it = std::upper_bound(globals.begin(), globals.end(), a, [](uint64_t x, auto& g) { return x < g.lo; });
        // Several globals can start at or before `a`; the nearest one that contains it wins.
        for (int i = 0; it != globals.begin() && i < 8; ++i) {
            --it;
            if (a - it->lo < std::max<uint64_t>(it->var.size, 1)) return &*it;
        }
        return nullptr;
    }

    std::optional<SourceLine> line(uint64_t pc) {
        if (!dwarf) return std::nullopt;
        Dwarf_Die cu;
        if (!dwarf_addrdie(dwarf, pc, &cu)) return std::nullopt;
        Dwarf_Line* l = dwarf_getsrc_die(&cu, pc);
        if (!l) return std::nullopt;
        SourceLine s;
        if (const char* f = dwarf_linesrc(l, nullptr, nullptr)) s.file = f;
        dwarf_lineno(l, &s.line);
        dwarf_linecol(l, &s.column);
        if (s.line == 0) return std::nullopt;
        return s;
    }

    // For a pc in inlined code: the call site of the outermost inlined subroutine, in the
    // enclosing function's source. (dwarf_getscopes can lose the subprogram between an inlined
    // instance and its CU, so these come from this module's own index.)
    std::optional<SourceLine> call_site(uint64_t pc) {
        const Function* f = function_at(pc);
        if (!f) return std::nullopt;
        for (const InlineCall& c : f->inlines)
            for (auto [lo, hi] : c.ranges)
                if (pc >= lo && pc < hi) return c.site;
        return std::nullopt;
    }

    std::string member_path(uint64_t type_offset, uint64_t offset) {
        if (!dwarf) return offset ? "+" + std::to_string(offset) : "";
        Dwarf_Die t;
        if (!dwarf_offdie(dwarf, type_offset, &t)) return offset ? "+" + std::to_string(offset) : "";
        std::string path;
        for (int depth = 0; depth < 16; ++depth) {
            t = strip(t);
            int tag = dwarf_tag(&t);
            if (tag == DW_TAG_array_type) {
                Dwarf_Die elem;
                if (!attr_die(&t, DW_AT_type, &elem)) break;
                uint64_t esize = type_size(&elem);
                auto dims = array_dims(&t);
                if (!esize || dims.empty()) break;
                uint64_t stride = esize;   // of the innermost dimension
                std::vector<uint64_t> strides(dims.size());
                for (size_t i = dims.size(); i-- > 0;) {
                    strides[i] = stride;
                    stride *= dims[i] ? dims[i] : 1;
                }
                for (size_t i = 0; i < dims.size(); ++i) {
                    path += "[" + std::to_string(offset / strides[i]) + "]";
                    offset %= strides[i];
                }
                t = elem;
                continue;
            }
            if (tag == DW_TAG_structure_type || tag == DW_TAG_class_type || tag == DW_TAG_union_type) {
                Dwarf_Die m;
                bool found = false;
                if (dwarf_child(&t, &m) == 0) {
                    do {
                        int mtag = dwarf_tag(&m);
                        if (mtag != DW_TAG_member && mtag != DW_TAG_inheritance) continue;
                        if (attr_flag(&m, DW_AT_external) || attr_flag(&m, DW_AT_declaration)) continue;   // static member
                        Dwarf_Word at = 0;
                        attr_udata(&m, DW_AT_data_member_location, &at);
                        Dwarf_Die mt;
                        if (!attr_die(&m, DW_AT_type, &mt)) continue;
                        uint64_t msize = type_size(&mt);
                        if (offset < at || offset - at >= std::max<uint64_t>(msize, 1)) continue;
                        if (mtag == DW_TAG_member) {
                            std::string name = attr_string(&m, DW_AT_name);
                            if (!name.empty()) path += "." + name;
                        }
                        offset -= at;
                        t = mt;
                        found = true;
                        break;
                    } while (dwarf_siblingof(&m, &m) == 0);
                }
                if (found) continue;
                break;
            }
            break;   // a scalar, pointer or enum
        }
        if (offset) path += "+" + std::to_string(offset);
        return path;
    }
};

}  // namespace

// ---- Symbolizer ---------------------------------------------------------------------------

struct Symbolizer::Impl {
    std::map<uint64_t, std::unique_ptr<Module>> modules;   // by base
    Module* last = nullptr;
    std::vector<LocalAt> no_locals;

    Module* find(uint64_t a) {
        if (last && last->contains(a)) return last;
        auto it = modules.upper_bound(a);
        if (it == modules.begin()) return nullptr;
        --it;
        return it->second->contains(a) ? (last = it->second.get()) : nullptr;
    }
};

Symbolizer::Symbolizer() : impl_(std::make_unique<Impl>()) { elf_version(EV_CURRENT); }
Symbolizer::~Symbolizer() = default;

bool Symbolizer::add_module(const std::string& path, uint64_t base, uint64_t size, std::string* error) {
    auto m = std::make_unique<Module>();
    m->path = path;
    m->base = base;
    m->size = size;
    if (!m->open(error)) return false;
    // A module loaded where another one was (after an unload) replaces it.
    for (auto it = impl_->modules.begin(); it != impl_->modules.end();)
        if (it->second->base < base + size && base < it->second->base + it->second->size) it = impl_->modules.erase(it);
        else ++it;
    impl_->last = nullptr;
    impl_->modules[base] = std::move(m);
    return true;
}

bool Symbolizer::has_debug_info(uint64_t pc) {
    Module* m = impl_->find(pc);
    return m && m->dwarf && m->function_at(m->link(pc));
}

std::string Symbolizer::function_name(uint64_t pc) {
    Module* m = impl_->find(pc);
    if (!m) return {};
    uint64_t l = m->link(pc);
    if (const Function* f = m->function_at(l); f && !f->name.empty()) return f->name;
    if (const ElfSymbol* s = m->symbol_at(l)) return without_parameters(demangle(s->name));
    return {};
}

bool Symbolizer::in_copy_constructor(uint64_t pc) {
    Module* m = impl_->find(pc);
    if (!m) return false;
    const ElfSymbol* s = m->symbol_at(m->link(pc));
    if (!s) return false;
    const std::string raw = s->name;
    if (raw.find("C1ERK") == std::string::npos && raw.find("C2ERK") == std::string::npos) return false;   // quick: most are not
    // "std::vector<int, A>::vector(std::vector<int, A> const&)": what it takes is what it makes.
    const std::string full = demangle(raw);
    const std::string end = " const&)";
    if (full.size() < end.size() || full.compare(full.size() - end.size(), end.size(), end) != 0) return false;
    for (size_t open = full.find('('); open != std::string::npos; open = full.find('(', open + 1)) {
        const std::string taken = full.substr(open + 1, full.size() - end.size() - open - 1);
        if (full.compare(0, taken.size() + 2, taken + "::") == 0 && !taken.empty()) return true;
    }
    return false;
}

bool is_system_source(const std::string& file) {
    return file.rfind("/usr/", 0) == 0 || file.rfind("/lib/", 0) == 0 || file.rfind("/lib64/", 0) == 0 || file.rfind("/builddir/", 0) == 0 ||
           file.find("/lib/gcc/") != std::string::npos || file.find("/include/c++/") != std::string::npos || file.rfind("../", 0) == 0 || file.empty() || file[0] == '<';
}

std::optional<SourceLine> Symbolizer::line(uint64_t pc) {
    Module* m = impl_->find(pc);
    return m ? m->line(m->link(pc)) : std::nullopt;
}

std::optional<SourceLine> Symbolizer::user_line(uint64_t pc) {
    Module* m = impl_->find(pc);
    if (!m) return std::nullopt;
    if (auto s = m->call_site(m->link(pc))) return s;
    return m->line(m->link(pc));
}

std::optional<GlobalHit> Symbolizer::global_at(uint64_t addr) {
    Module* m = impl_->find(addr);
    if (!m) return std::nullopt;
    const Global* g = m->global_at(m->link(addr));
    if (!g) return std::nullopt;
    return GlobalHit{&g->var, g->lo + m->bias};
}

const std::vector<LocalAt>& Symbolizer::locals_at(uint64_t pc) {
    Module* m = impl_->find(pc);
    if (!m) return impl_->no_locals;
    return m->locals_at(m->link(pc));
}

std::string Symbolizer::member_path(const Variable& v, uint64_t offset) {
    auto* m = static_cast<Module*>(const_cast<void*>(v.module));
    if (!m || !v.type_offset) return offset ? "+" + std::to_string(offset) : "";
    return m->member_path(v.type_offset, offset);
}

std::vector<FunctionInfo> Symbolizer::functions_of(const std::string& path, const std::string& folder) {
    elf_version(EV_CURRENT);   // libelf refuses to work before this
    Module m;
    m.path = path;
    std::vector<FunctionInfo> out;
    if (!m.open(nullptr)) return out;
    m.index();
    const std::string prefix = folder + "/";
    for (const Function& f : m.functions) {
        if (f.decl.file.rfind(prefix, 0) != 0 || f.name.empty()) continue;
        FunctionInfo info{f.name, f.symbol, f.decl};
        // "int twice<int>": a template's name comes with the type it returns.
        if (info.name.find("operator") == std::string::npos) {
            int depth = 0;
            for (size_t i = info.name.size(); i-- > 0;) {
                char c = info.name[i];
                depth += (c == '>' || c == ')') - (c == '<' || c == '(');
                if (c == ' ' && depth == 0) {
                    info.name.erase(0, i + 1);
                    break;
                }
            }
        }
        // A constructor is compiled in two versions, at the same place.
        bool twin = std::any_of(out.begin(), out.end(), [&](const FunctionInfo& o) {
            return o.name == info.name && o.decl.line == info.decl.line && o.decl.file == info.decl.file;
        });
        if (!twin) out.push_back(std::move(info));
    }
    // Overloads: tell them apart by their parameters.
    std::vector<bool> several(out.size());
    for (size_t i = 0; i < out.size(); ++i)
        for (size_t k = 0; k < out.size(); ++k) several[i] = several[i] || (i != k && out[i].name == out[k].name);
    for (size_t i = 0; i < out.size(); ++i)
        if (several[i]) {
            std::string full = demangle(out[i].symbol);
            if (size_t at = full.find(out[i].name + "("); at != std::string::npos) out[i].name = full.substr(at);
        }
    std::stable_sort(out.begin(), out.end(), [](const FunctionInfo& a, const FunctionInfo& b) {
        return a.decl.file != b.decl.file ? a.decl.file < b.decl.file : a.decl.line < b.decl.line;
    });
    return out;
}

}  // namespace heapray
