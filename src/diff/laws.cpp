// Laws of the line diff (include/jibe/diff/myers.hpp).

#include "jibe/diff/myers.hpp"

#include <array>
#include <cstddef>
#include <string_view>
#include <vector>

namespace jibe::diff::myers {
namespace {

// Sequence number `code` of length `len` over {0, 1}.
constexpr std::vector<int> seq(std::size_t len, unsigned code) {
    std::vector<int> s(len);
    for (std::size_t i = 0; i < len; ++i) s[i] = static_cast<int>((code >> i) & 1u);
    return s;
}

constexpr int lcs(const std::vector<int>& a, const std::vector<int>& b) {
    std::vector<int> row(b.size() + 1, 0), next(b.size() + 1, 0);
    for (std::size_t i = a.size(); i-- > 0;) {
        for (std::size_t j = b.size(); j-- > 0;)
            next[j] = a[i] == b[j] ? row[j + 1] + 1 : std::max(row[j], next[j + 1]);
        row = next;
    }
    return row[0];
}

// The script is exact (walks both sequences in order, keeps only equal lines),
// minimal (changes = n + m - 2 LCS), and puts deletions before insertions in a run.
constexpr bool holds(const std::vector<int>& a, const std::vector<int>& b) {
    const auto e = diff(a, b);
    int x = 0, y = 0, changes = 0;
    bool in_ins = false;
    for (const auto& s : e) {
        switch (s.k) {
            case Edit::Keep:
                if (s.a_idx != x || s.b_idx != y || a[static_cast<std::size_t>(x)] != b[static_cast<std::size_t>(y)]) return false;
                ++x, ++y, in_ins = false;
                break;
            case Edit::Del:
                if (s.a_idx != x || s.b_idx != -1 || in_ins) return false;
                ++x, ++changes;
                break;
            case Edit::Ins:
                if (s.b_idx != y || s.a_idx != -1) return false;
                ++y, ++changes, in_ins = true;
                break;
        }
    }
    return x == static_cast<int>(a.size()) && y == static_cast<int>(b.size())
        && changes == static_cast<int>(a.size() + b.size()) - 2 * lcs(a, b);
}

// Every pair of binary sequences of lengths la and lb (half: only the a's of
// that half, 0 or 1; -1 for all of them).
constexpr bool holds_for(std::size_t la, std::size_t lb, int half = -1) {
    const unsigned all = 1u << la;
    const unsigned lo = half == 1 ? all / 2 : 0, hi = half == 0 ? all / 2 : all;
    for (unsigned ca = lo; ca < hi; ++ca)
        for (unsigned cb = 0; cb < (1u << lb); ++cb)
            if (!holds(seq(la, ca), seq(lb, cb))) return false;
    return true;
}
// evidence: small model (binary sequences up to length 4; one assert per length pair, for clang's step budget)
static_assert(holds_for(0, 0) && holds_for(0, 1) && holds_for(0, 2) && holds_for(0, 3) && holds_for(0, 4));
static_assert(holds_for(1, 0) && holds_for(2, 0) && holds_for(3, 0) && holds_for(4, 0));
static_assert(holds_for(1, 1) && holds_for(1, 2) && holds_for(2, 1) && holds_for(1, 3) && holds_for(3, 1));
static_assert(holds_for(1, 4) && holds_for(4, 1) && holds_for(2, 2));
static_assert(holds_for(2, 3));
static_assert(holds_for(3, 2));
static_assert(holds_for(2, 4));
static_assert(holds_for(4, 2));
static_assert(holds_for(3, 3));
static_assert(holds_for(3, 4));
static_assert(holds_for(4, 3));
static_assert(holds_for(4, 4, 0));
static_assert(holds_for(4, 4, 1));

// Past max_d the script is the wholesale rewrite: exact, not minimal.
constexpr bool capped_rewrite() {
    const std::vector<int> a{0, 1, 0, 1}, b{1, 0, 1, 0};
    const auto e = diff(a, b, 1);
    return e.size() == 8 && e[0] == Edit{Edit::Del, 0, -1} && e[4] == Edit{Edit::Ins, -1, 0};
}
// evidence: witnesses
static_assert(capped_rewrite());

// window: line numbers and the lines on each side.
constexpr bool window_is(std::string_view before, std::string_view after, int ctx, int off,
                         std::vector<std::string_view> a, std::vector<std::string_view> b) {
    const auto w = window(before, after, ctx);
    return w.off == off && w.a == a && w.b == b;
}
// evidence: witnesses (middle line, first line, last line without newline, insert at end)
static_assert(window_is("a\nb\nc\nd\ne\n", "a\nb\nX\nd\ne\n", 1, 1, {"b", "c", "d"}, {"b", "X", "d"}));
static_assert(window_is("a\nb\nc\n", "X\nb\nc\n", 0, 0, {"a"}, {"X"}));
static_assert(window_is("a\nb", "a\nc", 0, 1, {"b"}, {"c"}));
static_assert(window_is("a\nb\n", "a\nb\nc\n", 0, 2, {""}, {"c", ""}));

}  // namespace
}  // namespace jibe::diff::myers
