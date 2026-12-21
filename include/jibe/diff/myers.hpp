#pragma once
// Myers' O((N+M)D) line diff (E. W. Myers, "An O(ND) Difference Algorithm and
// Its Variations", Algorithmica 1986): cost follows how much changed, not how
// big the file is. Laws: src/diff/laws.cpp.

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

namespace jibe::diff::myers {

struct Edit {
    enum K { Keep, Del, Ins } k;
    int a_idx;   // line in a, -1 for an insertion
    int b_idx;   // line in b, -1 for a deletion
    friend constexpr bool operator==(const Edit&, const Edit&) = default;
};

// Past this many differences the script is a wholesale rewrite: exact, not minimal.
inline constexpr int kMaxD = 2048;

// The edit script turning `a` into `b`, in order; within a run of changes the
// deletions come before the insertions (git's order).
template <class T>
[[nodiscard]] constexpr std::vector<Edit> diff(std::span<const T> a, std::span<const T> b, int max_d = kMaxD) {
    const int n = static_cast<int>(a.size()), m = static_cast<int>(b.size());
    const auto at = [](std::span<const T> s, int i) -> const T& { return s[static_cast<std::size_t>(i)]; };
    std::vector<Edit> out;

    int head = 0;
    while (head < n && head < m && at(a, head) == at(b, head)) ++head;
    int ta = n, tb = m;
    while (ta > head && tb > head && at(a, ta - 1) == at(b, tb - 1)) --ta, --tb;
    for (int i = 0; i < head; ++i) out.push_back({Edit::Keep, i, i});

    // The middle: x walks a[head..ta), y walks b[head..tb).
    const int N = ta - head, M = tb - head;
    const auto same = [&](int x, int y) { return at(a, head + x) == at(b, head + y); };
    const auto rewrite = [&] {
        for (int x = 0; x < N; ++x) out.push_back({Edit::Del, head + x, -1});
        for (int y = 0; y < M; ++y) out.push_back({Edit::Ins, -1, head + y});
    };

    // Forward greedy search: frontier[k + off] is the furthest x on diagonal k
    // (k = x - y) reachable with d changes. Each round's frontier is kept for
    // the walk back; round d needs only diagonals -d..d.
    const int limit = std::min(N + M, max_d);
    int found = -1;
    std::vector<std::vector<int>> rounds;
    if (N > 0 && M > 0) {
        const int off = N + M + 1;
        std::vector<int> frontier(static_cast<std::size_t>(2 * off + 1), 0);
        const auto f = [&](int k) -> int& { return frontier[static_cast<std::size_t>(k + off)]; };
        for (int d = 0; d <= limit && found < 0; ++d) {
            rounds.emplace_back(frontier.begin() + (off - d - 1), frontier.begin() + (off + d + 2));
            for (int k = -d; k <= d; k += 2) {
                // Step down (an insertion) from k+1, or right (a deletion) from k-1, whichever reaches further.
                const bool down = k == -d || (k != d && f(k - 1) < f(k + 1));
                int x = down ? f(k + 1) : f(k - 1) + 1;
                int y = x - k;
                while (x < N && y < M && same(x, y)) ++x, ++y;
                f(k) = x;
                if (x >= N && y >= M) { found = d; break; }
            }
        }
    }

    if (N == 0 || M == 0 || found < 0) {
        rewrite();
    } else {
        // Walk back from (N, M): each round's frontier says which neighbour the path came from.
        std::vector<Edit> rev;
        int x = N, y = M;
        for (int d = found; d > 0; --d) {
            const auto& r = rounds[static_cast<std::size_t>(d)];
            const auto prev = [&](int k) { return r[static_cast<std::size_t>(k + d + 1)]; };
            const int k = x - y;
            const bool down = k == -d || (k != d && prev(k - 1) < prev(k + 1));
            const int pk = down ? k + 1 : k - 1;
            const int px = prev(pk), py = px - pk;
            while (x > px + (down ? 0 : 1) && y > py + (down ? 1 : 0)) --x, --y, rev.push_back({Edit::Keep, head + x, head + y});
            if (down) --y, rev.push_back({Edit::Ins, -1, head + y});
            else      --x, rev.push_back({Edit::Del, head + x, -1});
        }
        while (x > 0 && y > 0) --x, --y, rev.push_back({Edit::Keep, head + x, head + y});
        std::reverse(rev.begin(), rev.end());
        // Within each run of changes: deletions, then insertions.
        for (std::size_t i = 0; i < rev.size();) {
            if (rev[i].k == Edit::Keep) { out.push_back(rev[i++]); continue; }
            const std::size_t s = i;
            while (i < rev.size() && rev[i].k != Edit::Keep) ++i;
            for (std::size_t j = s; j < i; ++j) if (rev[j].k == Edit::Del) out.push_back(rev[j]);
            for (std::size_t j = s; j < i; ++j) if (rev[j].k == Edit::Ins) out.push_back(rev[j]);
        }
    }
    for (int i = 0; ta + i < n; ++i) out.push_back({Edit::Keep, ta + i, tb + i});
    return out;
}

template <class T>
[[nodiscard]] constexpr std::vector<Edit> diff(const std::vector<T>& a, const std::vector<T>& b, int max_d = kMaxD) {
    return diff(std::span<const T>{a}, std::span<const T>{b}, max_d);
}

// Lines of `s` as views; a trailing newline leaves a final empty line.
[[nodiscard]] constexpr std::vector<std::string_view> lines_of(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t at = 0;
    for (;;) {
        const auto nl = s.find('\n', at);
        if (nl == std::string_view::npos) { out.push_back(s.substr(at)); return out; }
        out.push_back(s.substr(at, nl - at));
        at = nl + 1;
    }
}

// The part of two buffers worth splitting into lines: the common byte prefix
// and suffix are trimmed first, then the window widens to whole lines plus
// `ctx` lines each side. Window line i is file line off + i (0-based) on both sides.
struct Window {
    std::vector<std::string_view> a, b;
    int off = 0;
};

[[nodiscard]] constexpr Window window(std::string_view before, std::string_view after, int ctx = 3) {
    const std::size_t shorter = std::min(before.size(), after.size());
    std::size_t p = 0;
    while (p < shorter && before[p] == after[p]) ++p;
    std::size_t s = 0;
    while (s < shorter - p && before[before.size() - 1 - s] == after[after.size() - 1 - s]) ++s;

    // Start: back to the start of the line holding the first difference, then ctx lines more.
    std::size_t ws = p == 0 ? 0 : (before.rfind('\n', p - 1) == std::string_view::npos ? 0 : before.rfind('\n', p - 1) + 1);
    for (int k = 0; k < ctx && ws > 0; ++k) {
        const auto nl = ws >= 2 ? before.rfind('\n', ws - 2) : std::string_view::npos;
        ws = nl == std::string_view::npos ? 0 : nl + 1;
    }
    // End: forward to the end of the line where the common suffix starts, then ctx lines more.
    std::size_t we = before.size() - s;
    for (int k = 0; k <= ctx && we < before.size(); ++k) {
        const auto nl = before.find('\n', we);
        we = nl == std::string_view::npos ? before.size() : nl + 1;
    }
    const std::size_t tail = before.size() - we;

    Window w;
    w.off = static_cast<int>(std::count(before.begin(), before.begin() + static_cast<std::ptrdiff_t>(ws), '\n'));
    w.a = lines_of(before.substr(ws, we - ws));
    w.b = lines_of(after.substr(ws, after.size() - tail - ws));
    // A window ending before the end stops just after a '\n'; the empty view after it is no line.
    if (tail > 0) {
        if (!w.a.empty() && w.a.back().empty()) w.a.pop_back();
        if (!w.b.empty() && w.b.back().empty()) w.b.pop_back();
    }
    return w;
}

} // namespace jibe::diff::myers
