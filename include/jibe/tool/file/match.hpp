// SPDX-License-Identifier: MIT
#pragma once
// edit's matching: each old_text must occur exactly once (or replace_all), the
// edits apply in order, and one failure applies none. No fuzzy fallback: the
// bench (.research/files/bench/runs/full_replay.md) found whitespace rescues
// mostly wrote mis-indented code. Pure; laws in src/tool/file/laws.cpp.

#include "jibe/tool/file/failure.hpp"
#include "jibe/tool/file/lines.hpp"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace jibe::tools::file {

struct Edit {
    std::string old_text;
    std::string new_text;
    bool replace_all = false;
    friend constexpr bool operator==(const Edit&, const Edit&) = default;
};

/// How an edit found its text.
enum class How : std::uint8_t {
    Exact,
    Unchanged,    ///< found, and new_text is the same
    Unnumbered,   ///< found once read's line-number prefixes were taken off
};

struct Applied {
    std::string text;
    std::vector<How> how;   ///< one per edit
    friend constexpr bool operator==(const Applied&, const Applied&) = default;
};

namespace detail {

[[nodiscard]] constexpr std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

[[nodiscard]] constexpr std::vector<std::string_view> split_lines(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t at = 0;
    while (at <= s.size()) {
        const std::size_t nl = s.find('\n', at);
        if (nl == std::string_view::npos) {
            if (at < s.size()) out.push_back(s.substr(at));
            break;
        }
        out.push_back(s.substr(at, nl - at));
        at = nl + 1;
    }
    return out;
}

/// Length of read's `%6d<TAB>` prefix on `line` (spaces, digits, a tab), 0 without one.
[[nodiscard]] constexpr std::size_t prefix_len(std::string_view line) noexcept {
    std::size_t i = 0;
    while (i < line.size() && line[i] == ' ') ++i;
    const std::size_t digits = i;
    while (i < line.size() && line[i] >= '0' && line[i] <= '9') ++i;
    return i > digits && i < line.size() && line[i] == '\t' ? i + 1 : 0;
}

// Similarity of two lines by shared character pairs (Dice); true at 1/2 or more.
[[nodiscard]] constexpr bool similar(std::string_view a, std::string_view b) {
    if (a.size() < 2 || b.size() < 2) return a == b && !a.empty();
    auto pairs = [](std::string_view s) {
        std::vector<unsigned> p;
        for (std::size_t i = 0; i + 1 < s.size(); ++i)
            p.push_back(static_cast<unsigned char>(s[i]) * 256u + static_cast<unsigned char>(s[i + 1]));
        std::ranges::sort(p);
        return p;
    };
    const auto pa = pairs(a), pb = pairs(b);
    std::size_t i = 0, j = 0, shared = 0;
    while (i < pa.size() && j < pb.size()) {
        if (pa[i] == pb[j]) { ++shared; ++i; ++j; }
        else if (pa[i] < pb[j]) ++i;
        else ++j;
    }
    return 4 * shared >= pa.size() + pb.size();
}

}  // namespace detail

/// Every non-blank line of `s` carries read's line-number prefix.
[[nodiscard]] constexpr bool numbered(std::string_view s) {
    bool any = false;
    for (auto l : detail::split_lines(s)) {
        if (detail::trim(l).empty()) continue;
        if (detail::prefix_len(l) == 0) return false;
        any = true;
    }
    return any;
}

/// `s` with read's line-number prefixes taken off.
[[nodiscard]] constexpr std::string unnumber(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    std::size_t at = 0;
    while (at < s.size()) {
        const std::size_t nl = s.find('\n', at);
        const std::size_t end = nl == std::string_view::npos ? s.size() : nl + 1;
        const std::string_view line = s.substr(at, end - at);
        out += line.substr(detail::prefix_len(line));
        at = end;
    }
    return out;
}

/// Most of the file's line breaks are CRLF.
[[nodiscard]] constexpr bool crlf(std::string_view t) noexcept {
    std::size_t lf = 0, cr = 0;
    for (std::size_t i = 0; i < t.size(); ++i)
        if (t[i] == '\n') {
            ++lf;
            cr += i > 0 && t[i - 1] == '\r';
        }
    return lf > 0 && 2 * cr > lf;
}

/// `s` with every line break written CRLF.
[[nodiscard]] constexpr std::string to_crlf(std::string_view s) {
    std::string out;
    out.reserve(s.size() + s.size() / 8);
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') continue;
        if (s[i] == '\n') out += '\r';
        out += s[i];
    }
    return out;
}

/// Offsets of the non-overlapping occurrences of `needle` in `text`.
[[nodiscard]] constexpr std::vector<std::size_t> occurrences(std::string_view text, std::string_view needle) {
    std::vector<std::size_t> out;
    if (needle.empty()) return out;
    for (std::size_t at = text.find(needle); at != std::string_view::npos; at = text.find(needle, at + needle.size()))
        out.push_back(at);
    return out;
}

/// 1-based line holding byte `off` of `t`.
[[nodiscard]] constexpr std::size_t line_of(std::string_view t, std::size_t off) noexcept {
    std::size_t n = 1;
    for (std::size_t i = 0; i < off && i < t.size(); ++i) n += t[i] == '\n';
    return n;
}

/// The file's lines nearest to `needle`, numbered as read shows them; "" when none is close.
[[nodiscard]] constexpr std::string closest(std::string_view text, std::string_view needle) {
    std::vector<std::string_view> want;
    for (auto l : detail::split_lines(needle)) want.push_back(detail::trim(l));
    while (!want.empty() && want.front().empty()) want.erase(want.begin());
    while (!want.empty() && want.back().empty()) want.pop_back();
    if (want.empty()) return {};
    const auto lines = detail::split_lines(text);
    std::vector<std::string_view> have;
    for (auto l : lines) have.push_back(detail::trim(l));

    // The window sharing the most lines with the needle; else the line most like its first line.
    std::size_t best = 0, score = 0;
    for (std::size_t i = 0; i < have.size(); ++i) {
        std::size_t s = 0;
        for (std::size_t j = 0; j < want.size() && i + j < have.size(); ++j)
            s += !want[j].empty() && have[i + j] == want[j];
        if (s > score) { score = s; best = i; }
    }
    if (score == 0) {
        bool found = false;
        for (std::size_t i = 0; i < have.size() && !found; ++i)
            if (detail::similar(have[i], want.front())) { best = i; found = true; }
        if (!found) return {};
    }
    const std::size_t lo = best >= 2 ? best - 2 : 0;
    const std::size_t hi = std::min({lines.size(), best + want.size() + 2, lo + 30});
    std::string out = "Closest lines in the file:\n";
    for (std::size_t i = lo; i < hi; ++i) out += line_prefix(i + 1) + shown_line(lines[i]) + '\n';
    return out;
}

namespace detail {

[[nodiscard]] constexpr std::expected<How, Failure> apply_one(std::string& text, const Edit& e, std::size_t k,
                                                              bool cr) {
    const std::string at = "edits[" + decimal(k) + "]";
    if (e.old_text.empty())
        return std::unexpected(Failure{Failure::Kind::InvalidArgs,
                                       at + " has no old_text. To insert, include a neighbouring line in "
                                            "old_text and repeat it in new_text."});
    std::string old_t = cr ? to_crlf(e.old_text) : e.old_text;
    std::string new_t = cr ? to_crlf(e.new_text) : e.new_text;
    How how = How::Exact;
    auto hits = occurrences(text, old_t);
    if (hits.empty() && numbered(old_t)) {
        auto bare = occurrences(text, unnumber(old_t));
        if (!bare.empty()) {
            hits = std::move(bare);
            old_t = unnumber(old_t);
            if (numbered(new_t)) new_t = unnumber(new_t);
            how = How::Unnumbered;
        }
    }
    if (hits.empty()) {
        std::string msg = at + ": old_text was not found.";
        if (auto near = closest(text, e.old_text); !near.empty()) msg += "\n" + near;
        return std::unexpected(Failure{Failure::Kind::NoMatch, std::move(msg)});
    }
    if (hits.size() > 1 && !e.replace_all) {
        std::string where;
        for (std::size_t i = 0; i < hits.size() && i < 5; ++i)
            where += (i ? ", " : "") + decimal(line_of(text, hits[i]));
        if (hits.size() > 5) where += ", ...";
        return std::unexpected(Failure{Failure::Kind::Ambiguous,
                                       at + ": old_text occurs " + decimal(hits.size()) + " times, at lines "
                                           + where + "; add surrounding lines to make it unique, or set "
                                                     "replace_all."});
    }
    if (old_t == new_t) return How::Unchanged;
    std::string out;
    out.reserve(text.size() + hits.size() * new_t.size());
    std::size_t from = 0;
    for (std::size_t h : hits) {
        out.append(text, from, h - from);
        out += new_t;
        from = h + old_t.size();
    }
    out.append(text, from, std::string::npos);
    text = std::move(out);
    return how;
}

}  // namespace detail

/// `edits` applied in order to `text`; the first that fails fails them all.
[[nodiscard]] constexpr std::expected<Applied, Failure> apply_edits(std::string_view text, std::span<const Edit> edits) {
    if (edits.empty())
        return std::unexpected(Failure{Failure::Kind::InvalidArgs,
                                       "`edits` is empty: pass at least one {old_text, new_text} item."});
    const bool cr = crlf(text);
    Applied out{std::string{text}, {}};
    for (std::size_t k = 0; k < edits.size(); ++k) {
        auto how = detail::apply_one(out.text, edits[k], k, cr);
        if (!how) {
            Failure f = std::move(how.error());
            if (edits.size() > 1) f.text += "\nNone of the " + decimal(edits.size()) + " edits were applied.";
            return std::unexpected(std::move(f));
        }
        out.how.push_back(*how);
    }
    return out;
}

}  // namespace jibe::tools::file
