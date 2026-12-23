// heapRay: why a load or store was not in L1. See heapray/advice.hpp.
#include <algorithm>
#include <array>
#include <bit>

#include "heapray/advice.hpp"

namespace heapray {

namespace {

constexpr uint32_t kEnd = UINT32_MAX;

// The last `room` lines used: what a cache of that size would hold if a line could go anywhere.
class Recent {
public:
    explicit Recent(size_t room) : room_(std::max<size_t>(room, 1)) { index_.reserve(std::min<size_t>(room_ * 2, 1u << 20)); }
    // Uses a line. True if it was there.
    bool use(uint64_t line) {
        if (auto it = index_.find(line); it != index_.end()) {
            if (it->second != first_) unlink(it->second), push(it->second);
            return true;
        }
        uint32_t n;
        if (nodes_.size() < room_) {
            n = uint32_t(nodes_.size());
            nodes_.push_back({});
        } else {
            n = last_;
            index_.erase(nodes_[n].line);
            unlink(n);
        }
        nodes_[n].line = line;
        push(n);
        index_.emplace(line, n);
        return false;
    }

private:
    struct Node {
        uint64_t line = 0;
        uint32_t before = kEnd, after = kEnd;
    };
    void unlink(uint32_t n) {
        Node& x = nodes_[n];
        (x.before == kEnd ? first_ : nodes_[x.before].after) = x.after;
        (x.after == kEnd ? last_ : nodes_[x.after].before) = x.before;
    }
    void push(uint32_t n) {
        nodes_[n].before = kEnd;
        nodes_[n].after = first_;
        (first_ == kEnd ? last_ : nodes_[first_].before) = n;
        first_ = n;
    }
    size_t room_;
    std::vector<Node> nodes_;
    std::unordered_map<uint64_t, uint32_t> index_;
    uint32_t first_ = kEnd, last_ = kEnd;
};

uint64_t bytes_mask(uint64_t from, uint64_t to) {   // of a line: [from, to)
    const uint64_t n = to - from;
    return (n >= 64 ? ~0ull : (1ull << n) - 1) << from;
}

}  // namespace

Judgement Reason::judgement() const {
    switch (why) {
    case Why::None:
    case Why::FirstUse:
    case Why::Shared: return Judgement::Normal;
    case Why::MoreSince: return used >= 32 ? Judgement::Normal : Judgement::Depends;   // the trip served most of the line
    case Why::SamePlace: return Judgement::Depends;
    case Why::Order:
    case Why::SharedLine: return Judgement::Avoidable;
    }
    return Judgement::Normal;
}

struct Reasons::Core {
    Core(size_t l1, size_t l2) : near(l1), far(l2) { brought.fill(UINT64_MAX); }
    struct Line {
        uint32_t miss = kEnd;   // that brought it, into out_
        uint64_t used = 0;      // bytes, since then
    };
    Recent near, far;
    std::unordered_map<uint64_t, Line> lines;
    std::array<uint64_t, 8> brought{};   // the last lines that came
    size_t next = 0;
    uint64_t last = UINT64_MAX;          // the last line used, and where it is
    Line* last_line = nullptr;           // (the map never moves its values)
};

Reasons::Reasons(size_t l1_lines, size_t l2_lines, bool many) : l1_(l1_lines), l2_(l2_lines), many_(many) {}
Reasons::~Reasons() = default;

void Reasons::access(uint64_t ref, int core, uint64_t addr, uint32_t size, bool write, Level found) {
    auto& slot = cores_[core];
    if (!slot) slot = std::make_unique<Core>(l1_, l2_);
    Core& c = *slot;
    bool told = found == Level::L1 || found == Level::None;
    const uint64_t end = addr + std::max<uint32_t>(size, 1);
    for (uint64_t line = addr >> 6; line <= (end - 1) >> 6; ++line) {
        const uint64_t start = line << 6, mask = bytes_mask(std::max(addr, start) - start, std::min(end, start + 64) - start);
        uint64_t changed = 0;
        if (many_) {
            auto& users = users_[line];
            User* me = nullptr;
            for (auto& u : users) {
                if (u.core == core) me = &u;
                else if (write) u.changed |= mask;
            }
            if (!me) users.push_back({core, 0}), me = &users.back();
            changed = me->changed;
            me->changed = 0;
        }
        if (line == c.last && told) {
            c.last_line->used |= mask;
            continue;
        }
        const bool near = c.near.use(line), far = c.far.use(line);
        auto [it, first] = c.lines.try_emplace(line);
        Core::Line& l = it->second;
        c.last = line;
        c.last_line = &l;
        // Split over two lines: the one that was away is the one to explain.
        if (told || (near && !changed && end - 1 > (start | 63))) {
            l.used |= mask;
            continue;
        }
        told = true;
        Reason r;
        if (first) {
            r.why = Reason::Why::FirstUse;
            r.in_a_row = std::find(c.brought.begin(), c.brought.end(), line - 1) != c.brought.end() ||
                         std::find(c.brought.begin(), c.brought.end(), line + 1) != c.brought.end();
        } else if (changed) {
            r.why = changed & mask ? Reason::Why::Shared : Reason::Why::SharedLine;
        } else if (found == Level::L2) {
            r.why = near ? Reason::Why::SamePlace : Reason::Why::MoreSince;
        } else {
            r.why = far ? Reason::Why::SamePlace : Reason::Why::MoreSince;
            r.cache = 2;
        }
        if (l.miss != kEnd) out_[l.miss].reason.used = uint8_t(std::popcount(l.used));
        l.miss = uint32_t(out_.size());
        l.used = mask;
        out_.push_back({ref, r});
        c.brought[c.next++ % c.brought.size()] = line;
    }
}

std::vector<Miss> Reasons::finish() {
    for (auto& [core, c] : cores_)
        for (auto& [line, l] : c->lines)
            if (l.miss != kEnd) out_[l.miss].reason.used = uint8_t(std::popcount(l.used));
    cores_.clear();
    users_.clear();
    return std::move(out_);
}

}  // namespace heapray
