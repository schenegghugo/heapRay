// heapRay: flaws worth knowing about, from what a run did. See heapray/advice.hpp.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>

#include "heapray/advice.hpp"
#include "heapray/replay.hpp"
#include "heapray/studio.hpp"
#include "heapray/symbols.hpp"

namespace heapray {

std::string count_text(uint64_t n) {
    std::string s = std::to_string(n);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}

std::string bytes_text(uint64_t n) {
    if (n == 1) return "1 byte";
    if (n < 1'000'000) return count_text(n) + " bytes";
    char b[32];
    std::snprintf(b, sizeof b, "%.1f %s", double(n) / (n < 1'000'000'000 ? 1e6 : 1e9), n < 1'000'000'000 ? "MB" : "GB");
    return b;
}

bool apply_edits(std::string& text, const std::string& file, std::vector<Edit> edits) {
    std::erase_if(edits, [&](const Edit& e) { return e.file != file; });
    std::stable_sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) { return a.offset < b.offset; });
    size_t end = 0;
    for (const Edit& e : edits) {
        if (e.offset < end || e.offset > text.size() || e.length > text.size() - e.offset) return false;
        end = e.offset + e.length;
    }
    for (size_t i = edits.size(); i-- > 0;) {
        std::string put = edits[i].text;
        // A whole new line: the one it pushes down keeps its indentation.
        if (edits[i].length == 0 && put.size() > 1 && put.back() == '\n') {
            size_t start = edits[i].offset;
            while (start > 0 && (text[start - 1] == ' ' || text[start - 1] == '\t')) --start;
            if (start == 0 || text[start - 1] == '\n') put += text.substr(start, edits[i].offset - start);
        }
        text.replace(edits[i].offset, edits[i].length, put);
    }
    return true;
}

std::string Finding::key() const {
    return std::to_string(int(kind)) + "|" + file + "|" + (name.empty() ? code : name);
}

namespace {

constexpr uint64_t kNever = UINT64_MAX;

std::string plural(uint64_t n, const std::string& one, const std::string& many) { return count_text(n) + " " + (n == 1 ? one : many); }
std::string times_text(uint64_t n) { return n == 1 ? "once" : n == 2 ? "twice" : count_text(n) + " times"; }

struct Finder {
    const Replay& r;
    const std::vector<TidyNote>& notes;
    const AdviceOptions& o;
    std::vector<Finding> out;

    const Trace& trace = r.trace();
    const std::vector<LineInfo>& lines = r.lines();
    std::vector<bool> own;                                    // by line: in the program's source
    std::map<std::string, std::string> texts;
    std::map<std::string, std::vector<SourceFunction>> functions;

    const std::string& text(const std::string& file) {
        auto [it, added] = texts.try_emplace(file);
        if (added && o.text) it->second = o.text(file);
        return it->second;
    }
    int line_at(const std::string& file, size_t offset) {
        const std::string& t = text(file);
        return offset > t.size() ? 0 : 1 + int(std::count(t.begin(), t.begin() + long(offset), '\n'));
    }
    // The line where the function that holds this line has its name; 0 outside of any.
    int function_line(const std::string& file, int line) {
        auto [it, added] = functions.try_emplace(file);
        if (added) it->second = find_functions(text(file));
        int at = 0;
        for (const auto& f : it->second)
            if (f.line <= line) at = std::max(at, f.line);
        return at;
    }
    std::string function_name(const std::string& file, int line) {
        const int at = function_line(file, line);
        for (const auto& f : functions[file])
            if (f.line == at) return f.name;
        return "";
    }
    bool is_own(uint32_t line) const { return line < own.size() && own[line]; }
    bool on(uint32_t line, const std::string& file, int number) const { return line < lines.size() && lines[line].line == number && lines[line].file == file; }
    bool ran(const std::string& file, int number) const {
        return std::any_of(lines.begin(), lines.end(), [&](const LineInfo& l) { return l.line == number && l.file == file; });
    }

    // The line of the program that was running: its own, or the one that called the library.
    uint32_t own_line(uint64_t ref) const {
        const uint32_t tid = trace.refs[ref].tid;
        for (uint64_t i = ref + 1; i-- > 0 && ref - i < 2000;)
            if (trace.refs[i].tid == tid && is_own(r.line_id(i))) return r.line_id(i);
        return UINT32_MAX;
    }

    // The first load or store in a block.
    uint64_t first_use(const Allocation& a) const {
        for (uint64_t i = a.at; i < std::min<uint64_t>(a.freed, trace.refs.size()); ++i)
            if (const TraceRef& ref = trace.refs[i]; ref.kind != RefKind::Instr && ref.addr >= a.addr && ref.addr - a.addr < a.size) return i;
        return kNever;
    }

    // Which function of the program was called with the copy: the next one entered from that line.
    // Copies made one after the other, for the same call, share the answer.
    struct Entry {
        uint64_t at = kNever;
        uint32_t line = UINT32_MAX;
    };
    std::map<uint32_t, std::pair<uint64_t, Entry>> last_entry;   // by thread: where the search began, what it found
    Entry entry_after(const Allocation& a) {
        auto& [from, found] = last_entry[a.tid];
        if (found.at != kNever && from <= a.at && a.at < found.at) return found;
        from = a.at;
        found = {};
        bool call = false;
        for (uint64_t i = a.at; i < std::min<uint64_t>(a.freed, trace.refs.size()); ++i) {
            const TraceRef& ref = trace.refs[i];
            if (ref.kind != RefKind::Instr || ref.tid != a.tid) continue;
            const uint32_t line = r.line_id(i);
            if (call && is_own(line)) return found = {i, line};
            call = ref.is_call() && is_own(line);
        }
        return found;
    }

    void copies() {
        const auto& allocations = r.allocations();
        std::vector<Entry> entries(allocations.size());
        for (size_t i = 0; i < allocations.size(); ++i)
            if (allocations[i].copy && is_own(allocations[i].line)) entries[i] = entry_after(allocations[i]);
        std::set<std::tuple<bool, std::string, int>> known;   // is a parameter, file, line
        for (const TidyNote& n : notes) {
            using What = TidyNote::What;
            if (n.what != What::Parameter && n.what != What::LoopVariable && n.what != What::Local) continue;
            Finding f;
            f.kind = Finding::Kind::Copy;
            f.file = n.file;
            f.line = line_at(n.file, n.offset);
            f.name = n.name;
            f.edits = n.edits;
            if (f.line == 0) continue;
            known.insert({n.what == What::Parameter, n.file, n.what == What::Parameter ? function_line(n.file, f.line) : f.line});
            if (f.name.empty()) f.name = word_at(n.file, n.offset);
            const std::string fn = function_name(n.file, f.line);
            std::set<uint64_t> calls;
            uint64_t blocks = 0;
            for (size_t i = 0; i < allocations.size(); ++i) {
                const Allocation& a = allocations[i];
                if (!a.copy || !is_own(a.line)) continue;
                if (n.what == What::Parameter) {
                    const Entry& e = entries[i];
                    if (e.at == kNever || lines[e.line].file != n.file || function_line(n.file, lines[e.line].line) != function_line(n.file, f.line)) continue;
                    calls.insert(e.at);
                } else if (!on(a.line, n.file, f.line)) {
                    continue;
                }
                ++blocks;
                f.bytes += a.size;
                if (f.show == kNever) f.show = first_use(a);
            }
            if (n.what == What::Parameter) {
                f.headline = f.name + " is copied on every call" + (fn.empty() ? "" : " of " + fn) + ", and only read";
                f.why = "Without &, the function gets a copy of its own: a new block of memory, filled from the caller's. "
                        "It only reads it, so the caller's would do.";
                f.advice = "Take it by const reference: & means \"use the caller's\", and const promises not to change it.";
                f.times = calls.size();
            } else if (n.what == What::LoopVariable) {
                f.headline = f.name + " is a new copy on every turn of the loop, and only read";
                f.why = "Without &, each element is copied into " + f.name + " before the loop looks at it. Nothing changes the copy, so the element itself would do.";
                f.advice = "Use a const reference: " + f.name + " is then another name for the element.";
                f.times = blocks;
            } else {
                f.headline = f.name + " is a copy that is never changed";
                f.why = "It holds the same values as what it was copied from, twice in memory. Neither changes while it is used.";
                f.advice = "Make it a reference: another name for the same memory.";
                f.times = blocks;
            }
            if (f.bytes) {
                f.weight = double(f.bytes);
                f.cost = n.what == What::Parameter ? "Copied " + times_text(f.times) + ": " + bytes_text(f.bytes) + " in all."
                                                   : bytes_text(f.bytes) + " copied, into " + plural(blocks, "block", "blocks") + " of the heap.";
            } else {
                f.judgement = Judgement::Depends;
                f.why += ran(n.file, f.line) ? " In this run the copies were too small to need memory of their own."
                                             : " This line did not run this time.";
            }
            out.push_back(std::move(f));
        }

        // What clang-tidy does not dare to say, like v[i] on a parameter: here two things must agree.
        // The code only seems to read the copy, and nothing wrote to its memory in this run.
        const std::vector<bool> changed = changed_copies(entries);
        for (const std::string& file : r.files()) {
            if (is_system_source(file)) continue;
            for (const ReadOnlyCopy& c : find_read_only_copies(text(file))) {
                if (known.count({!c.loop, file, c.line})) continue;
                Finding f;
                f.kind = Finding::Kind::Copy;
                f.file = file;
                f.line = c.line;
                for (size_t k = 0; k < c.names.size(); ++k) f.name += (k == 0 ? "" : k + 1 == c.names.size() ? " and " : ", ") + c.names[k];
                std::set<uint64_t> calls;
                uint64_t blocks = 0;
                bool same = true;
                for (size_t i = 0; i < allocations.size() && same; ++i) {
                    const Allocation& a = allocations[i];
                    if (!a.copy || !is_own(a.line)) continue;
                    const Entry& e = entries[i];
                    if (c.loop ? !on(a.line, file, c.line) : e.at == kNever || lines[e.line].file != file || function_line(file, lines[e.line].line) != c.line) continue;
                    same = !changed[i];
                    calls.insert(e.at);
                    ++blocks;
                    f.bytes += a.size;
                    if (f.show == kNever) f.show = first_use(a);
                }
                if (!same || f.bytes == 0) continue;
                const bool one = c.names.size() == 1;
                f.times = c.loop ? blocks : calls.size();
                f.weight = double(f.bytes);
                f.judgement = c.sure ? Judgement::Avoidable : Judgement::Depends;
                if (c.loop) {
                    f.headline = f.name + " is a new copy on every turn of the loop, and only read";
                    f.why = "Without &, each element is copied into " + f.name + " before the loop looks at it. Nothing changed the copy in this run, so the element itself would do.";
                    f.cost = bytes_text(f.bytes) + " copied, into " + plural(blocks, "block", "blocks") + " of the heap.";
                } else {
                    f.headline = f.name + (one ? " is" : " are") + " copied on every call of " + c.function + ", and only read";
                    f.why = std::string("Without &, the function gets ") + (one ? "a copy of its own: a new block of memory, filled from the caller's." : "copies of its own: new blocks of memory, filled from the caller's.") +
                            " Nothing changed " + (one ? "it" : "them") + " in this run, so the caller's would do.";
                    f.cost = "Copied " + times_text(f.times) + ": " + bytes_text(f.bytes) + " in all.";
                }
                f.advice = std::string(c.loop ? "Use" : "Take " + std::string(one ? "it" : "them") + " by") +
                           (c.loop ? " a const reference: another name for the element." : " const reference: & means \"use the caller's\", and const promises not to change it.") +
                           " If it then compiles, the copy was not needed: the compiler checks the promise.";
                if (can_edit(file, c))
                    for (const auto& [at, put] : c.inserts) f.edits.push_back({file, at, 0, put});
                out.push_back(std::move(f));
            }
        }
    }

    // A function declared somewhere else too, as in a header: changing one of the two breaks it.
    bool can_edit(const std::string& file, const ReadOnlyCopy& c) {
        if (c.loop) return true;
        const std::string& t = text(file);
        if (t.find("#include \"") != std::string::npos) return false;
        for (size_t at = t.find(c.function); at != std::string::npos; at = t.find(c.function, at + 1)) {
            const size_t open = at + c.function.size();
            if (open >= t.size() || t[open] != '(' || (at > 0 && (std::isalnum(static_cast<unsigned char>(t[at - 1])) || t[at - 1] == '_'))) continue;
            // "type name(...);" at the start of a line: a declaration.
            const size_t line = t.rfind('\n', at) + 1, close = t.find(')', open);
            if (close != std::string::npos && t.compare(close + 1, 1, ";") == 0 && !std::isspace(static_cast<unsigned char>(t[line])) && t[line] != '}') return false;
        }
        return true;
    }

    // Which copies were written to, once they were made.
    std::vector<bool> changed_copies(const std::vector<Entry>& entries) {
        const auto& allocations = r.allocations();
        std::vector<bool> changed(allocations.size());
        std::map<uint64_t, size_t> there;                     // by address, the copies that exist
        std::unordered_map<uint32_t, uint64_t> in_own_code;   // by thread, since when
        size_t next = 0;
        for (uint64_t i = 0; i < trace.refs.size(); ++i) {
            for (; next < allocations.size() && allocations[next].at <= i; ++next)
                if (allocations[next].copy) there[allocations[next].addr] = next;
                else there.erase(allocations[next].addr);
            if (there.empty()) continue;
            const TraceRef& ref = trace.refs[i];
            if (ref.kind == RefKind::Instr) {
                if (is_own(r.line_id(i))) in_own_code[ref.tid] = i;
                continue;
            }
            if (ref.kind != RefKind::Write) continue;
            auto it = there.upper_bound(ref.addr);
            if (it == there.begin()) continue;
            const size_t k = std::prev(it)->second;
            const Allocation& a = allocations[k];
            if (ref.addr - a.addr >= a.size || i >= a.freed) continue;
            auto own_code = in_own_code.find(ref.tid);
            const bool after = entries[k].at != kNever ? i > entries[k].at : own_code != in_own_code.end() && own_code->second > a.at;
            if (after) changed[k] = true;
        }
        return changed;
    }

    std::string word_at(const std::string& file, size_t offset) {
        const std::string& t = text(file);
        auto part = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
        size_t end = offset;
        while (end < t.size() && part(t[end])) ++end;
        return offset <= t.size() ? t.substr(offset, end - offset) : "";
    }

    void orders() {
        std::map<uint32_t, Finding> by_line;
        for (const LoopOrder& l : r.loops()) {
            if (!is_own(l.line)) continue;
            Finding& f = by_line[l.line];
            f.kind = Finding::Kind::Order;
            f.file = lines[l.line].file;
            f.line = lines[l.line].line;
            f.times += l.slow;
            f.bytes += l.slow_in_order;   // kept here until the sentence is made
            f.weight += l.cycles * 8;
            if (f.show == kNever) {
                f.show = l.first;
                std::string what = r.what(l.first);
                f.name = what.substr(0, what.find_first_of("[.+"));
                if (f.name.rfind("heap ", 0) == 0) f.name.clear();
                f.why = "Each step jumps " + bytes_text(uint64_t(std::llabs(l.jump))) + ", to another 64-byte line. Memory comes a whole line at a time, and the rest of the "
                        "line has left the cache before the loop comes back for it.";
            }
        }
        for (auto& [line, f] : by_line) {
            f.headline = "This loop goes through " + (f.name.empty() ? "memory" : f.name) + " against its order";
            f.cost = count_text(f.times) + " of its loads and stores were not in L1. In memory order: " + count_text(f.bytes) + " (both simulated).";
            f.bytes = 0;
            f.advice = "If the order does not change your result, swap the two loops, so that the last index [ ] changes fastest. Neighbours in a row are neighbours in memory.";
            out.push_back(std::move(f));
        }
    }

    void heap() {
        struct Line {
            std::vector<const Allocation*> all;
        };
        std::map<uint32_t, Line> by_line;
        for (const Allocation& a : r.allocations())
            if (is_own(a.line)) by_line[a.line].all.push_back(&a);
        for (auto& [line, l] : by_line) {
            Finding f;
            f.file = lines[line].file;
            f.line = lines[line].line;

            // Never given back.
            uint64_t left = 0, left_bytes = 0;
            const Allocation* one = nullptr;
            for (const Allocation* a : l.all)
                if (a->direct && a->freed == kNever) ++left, left_bytes += a->size, one = one ? one : a;
            if (left && o.to_its_end) {
                Finding g = f;
                g.kind = Finding::Kind::Leak;
                g.headline = left == 1 ? "The memory asked for here is never given back" : "Memory asked for here is never given back";
                g.why = "What new gives stays taken until delete. Nothing did it, so it was lost when the last pointer to it went away. The system takes all back when the "
                        "program ends, but one that runs for long keeps growing.";
                g.cost = bytes_text(left_bytes) + " still taken at the end, in " + plural(left, "block", "blocks") + ".";
                g.advice = "Give it back with delete (delete[] after new[]) when you are done. Better: let a std::vector or std::unique_ptr own it, and it is done for you.";
                g.bytes = left_bytes;
                g.times = left;
                g.weight = double(left_bytes) + 1000;
                g.show = first_use(*one);
                out.push_back(std::move(g));
            }

            // Moved into bigger and bigger blocks: the old one goes just after the new one comes.
            uint64_t moves = 0, moved = 0, same = 0;
            const Allocation *before = nullptr, *grown = nullptr;
            for (size_t k = 0; k < l.all.size(); ++k) {
                const Allocation* a = l.all[k];
                if (a->copy || a->direct) continue;
                if (before && before->tid == a->tid) {
                    const uint64_t next = k + 1 < l.all.size() ? l.all[k + 1]->at : kNever;
                    if (a->size > before->size && before->freed > a->at && before->freed < next) {
                        ++moves;
                        moved += before->size;
                        grown = a;
                    } else if (before->freed <= a->at && a->size == before->size) {
                        ++same;
                    }
                }
                before = a;
            }
            if (moves >= 5) {
                Finding g = f;
                g.kind = Finding::Kind::Grows;
                g.judgement = Judgement::Depends;
                g.headline = "It moved to a bigger block " + times_text(moves) + " while it grew";
                g.why = "A vector keeps its elements side by side. When its block is full, it asks for a bigger one, moves everything there, and gives the old one back. "
                        "That is normal when nobody knows how many will come.";
                g.cost = bytes_text(moved) + " moved from block to block.";
                g.advice = "If you know how many there will be, say so before the loop with reserve(how_many): one block, no moves.";
                for (const TidyNote& n : notes)
                    if (n.what == TidyNote::What::Reserve && n.file == g.file && line_at(n.file, n.offset) == g.line) g.edits = n.edits;
                g.bytes = moved;
                g.times = moves;
                g.weight = double(moved) / 4;
                g.show = first_use(*grown);
                out.push_back(std::move(g));
            }
            if (same >= 100) {
                Finding g = f;
                g.kind = Finding::Kind::Again;
                g.judgement = Judgement::Depends;
                g.headline = "The same memory is asked for and given back, " + times_text(same + 1);
                g.why = "Each time, the program looks for a free block of " + bytes_text(before->size) + ", uses it, and returns it.";
                g.cost = plural(same + 1, "block", "blocks") + " of " + bytes_text(before->size) + ", one after the other.";
                g.advice = "If this is in a loop, make the container once, before the loop, and reuse it: clear() empties it and keeps its memory.";
                g.times = same + 1;
                g.weight = double(same) * 20;
                g.show = first_use(*l.all.front());
                out.push_back(std::move(g));
            }
        }
    }

    void threads() {
        struct Shared {
            uint64_t times = 0, first = kNever;
            std::set<std::string> names;
        };
        std::map<uint64_t, Shared> by_line;
        for (const Miss& m : r.misses()) {
            if (m.reason.why != Reason::Why::SharedLine || own_line(m.ref) == UINT32_MAX) continue;
            Shared& s = by_line[trace.refs[m.ref].addr >> 6];
            ++s.times;
            if (s.first == kNever) s.first = m.ref;
            std::string what = r.what(m.ref);
            s.names.insert(what.substr(0, what.find("._M_")));   // not the library's own member
        }
        for (auto& [line, s] : by_line) {
            if (s.times < 10 || s.names.size() < 2) continue;
            Finding f;
            f.kind = Finding::Kind::FalseSharing;
            const LineInfo& at = lines[own_line(s.first)];
            f.file = at.file;
            f.line = at.line;
            const std::string a = *s.names.begin(), b = *std::next(s.names.begin());
            f.name = a;
            f.headline = "Two threads fight over one line of memory: " + a + " and " + b;
            f.why = "They are different variables, but they lie in the same 64 bytes. A core must own the whole line to change it, so each thread keeps taking it from the other.";
            f.cost = "The line was taken back " + times_text(s.times) + " at least.";
            f.advice = "Keep them apart: give each thread a variable of its own and add them up at the end, or put alignas(64) before each.";
            f.times = s.times;
            f.weight = double(s.times) * 70 * 8;
            f.show = s.first;
            out.push_back(std::move(f));
        }
    }

    void endl() {
        std::map<std::pair<std::string, int>, Finding> by_line;
        for (const TidyNote& n : notes) {
            if (n.what != TidyNote::What::Endl) continue;
            const int line = line_at(n.file, n.offset);
            Finding& f = by_line[{n.file, line}];
            f.file = n.file;
            f.line = line;
            f.edits.insert(f.edits.end(), n.edits.begin(), n.edits.end());
        }
        for (auto& [at, f] : by_line) {
            uint64_t times = 0;
            for (const LineInfo& l : lines)
                if (l.line == f.line && l.file == f.file) times = l.times;
            if (times < 10) continue;
            f.kind = Finding::Kind::Endl;
            f.judgement = Judgement::Depends;
            f.headline = "std::endl sends the text out at once, every time";
            f.why = "It ends the line and then makes the program hand over what it has printed so far. In a terminal that changes nothing. Into a file, each line then costs a call to the "
                    "system, where one call could carry hundreds.";
            f.cost = "This line ran " + times_text(times) + ".";
            f.advice = "'\\n' ends the line and lets the library choose when to send it.";
            f.times = times;
            f.weight = double(times);
            for (uint64_t i = 0; i < trace.refs.size() && f.show == kNever; ++i)
                if (on(r.line_id(i), f.file, f.line)) f.show = i;
            out.push_back(std::move(f));
        }
    }

    std::vector<Finding> run() {
        for (const auto& l : lines) own.push_back(!is_system_source(l.file));
        copies();
        orders();
        heap();
        threads();
        endl();
        for (Finding& f : out) {
            f.function = function_name(f.file, f.line);
            const std::string& t = text(f.file);
            size_t from = 0;
            for (int l = 1; l < f.line && from != std::string::npos; ++l) from = t.find('\n', from) + 1;
            f.code = t.substr(from, t.find('\n', from) - from);
            f.code.erase(0, std::min(f.code.find_first_not_of(" \t"), f.code.size()));
        }
        std::stable_sort(out.begin(), out.end(), [](const Finding& a, const Finding& b) {
            return a.judgement != b.judgement ? a.judgement == Judgement::Avoidable : a.weight > b.weight;
        });
        return std::move(out);
    }
};

}  // namespace

std::vector<Finding> find_flaws(const Replay& r, const std::vector<TidyNote>& notes, const AdviceOptions& o) {
    return Finder{r, notes, o, {}, r.trace(), r.lines(), {}, {}, {}, {}}.run();
}

}  // namespace heapray
