// SPDX-License-Identifier: MIT
#pragma once
// Lines of a file as read shows them: numbered `%6d<TAB>`, at most kMaxLines
// lines or kMaxBytes bytes, then a note naming the line to continue from.
// Pure; laws in src/tool/file/laws.cpp.

#include "jibe/tool/file/failure.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

namespace jibe::tools::file {

inline constexpr std::size_t kMaxLines = 2000;
inline constexpr std::size_t kMaxBytes = 60'000;
/// A line longer than this is shown cut (minified code, data dumps).
inline constexpr std::size_t kLineCut = 2'000;

/// Lines in `t`: a last line without '\n' counts, "" has none.
[[nodiscard]] constexpr std::size_t line_count(std::string_view t) noexcept {
    std::size_t n = 0;
    for (char c : t) n += c == '\n';
    return n + (!t.empty() && t.back() != '\n');
}

[[nodiscard]] constexpr std::string decimal(std::size_t n) {
    std::string out;
    do {
        out.insert(out.begin(), static_cast<char>('0' + n % 10));
        n /= 10;
    } while (n != 0);
    return out;
}

/// `n` right-aligned in six columns, then a tab: the prefix every shown line has.
[[nodiscard]] constexpr std::string line_prefix(std::size_t n) {
    std::string d = decimal(n);
    return std::string(d.size() < 6 ? 6 - d.size() : 0, ' ') + d + '\t';
}

/// Longest prefix of `s` no longer than `max` that ends on a UTF-8 character boundary.
[[nodiscard]] constexpr std::string_view utf8_prefix(std::string_view s, std::size_t max) noexcept {
    if (s.size() <= max) return s;
    std::size_t k = max;
    while (k > 0 && (static_cast<unsigned char>(s[k]) & 0xC0) == 0x80) --k;
    return s.substr(0, k);
}

/// One line as shown: without its line ending, cut past kLineCut.
[[nodiscard]] constexpr std::string shown_line(std::string_view line) {
    if (line.ends_with('\n')) line.remove_suffix(1);
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (line.size() <= kLineCut) return std::string{line};
    const auto head = utf8_prefix(line, kLineCut);
    return std::string{head} + " [line cut: " + decimal(line.size() - head.size()) + " more bytes]";
}

/// How much one read shows; the defaults are read's.
struct Caps {
    std::size_t lines = kMaxLines;
    std::size_t bytes = kMaxBytes;
};

struct Shown {
    std::size_t first = 0;   ///< 1-based; the first line shown
    std::size_t last = 0;    ///< last line shown; below `first` when none is
    std::size_t total = 0;   ///< lines in the file
    std::string body;        ///< numbered lines, then a note when the file has more
    friend constexpr bool operator==(const Shown&, const Shown&) = default;
};

/// Lines `first`..`last` (1-based, inclusive) of `text`; `first` 0 is 1 and `last` 0 is the end.
[[nodiscard]] constexpr std::expected<Shown, Failure> select(std::string_view text, std::size_t first,
                                                             std::size_t last, Caps caps = {}) {
    const std::size_t total = line_count(text);
    if (first == 0) first = 1;
    if (total == 0) return Shown{1, 0, 0, {}};
    if (first > total)
        return std::unexpected(Failure{Failure::Kind::InvalidArgs,
                                       "start_line " + decimal(first) + " is past the end: the file has "
                                           + decimal(total) + " lines"});
    if (last == 0 || last > total) last = total;
    if (last < first) last = first;

    std::size_t at = 0;
    for (std::size_t n = 1; n < first; ++n) at = text.find('\n', at) + 1;
    Shown out{first, first - 1, total, {}};
    out.body.reserve(std::min(text.size() - at, caps.bytes + kLineCut) + std::min(last - first + 1, caps.lines) * 8 + 64);
    std::size_t bytes = 0;
    for (std::size_t n = first; n <= last; ++n) {
        const std::size_t nl = text.find('\n', at);
        const std::size_t end = nl == std::string_view::npos ? text.size() : nl + 1;
        const std::string_view line = text.substr(at, end - at);
        const bool room = n - first < caps.lines && bytes + line.size() <= caps.bytes;
        if (!room && n > first) break;
        out.body += line_prefix(n) + shown_line(line) + '\n';
        bytes += line.size();
        out.last = n;
        at = end;
    }
    if (out.last < total)
        out.body += "[lines " + decimal(first) + "-" + decimal(out.last) + " of " + decimal(total)
                    + "; start_line=" + decimal(out.last + 1) + " continues]\n";
    else if (first > 1)
        out.body += "[lines " + decimal(first) + "-" + decimal(out.last) + " of " + decimal(total) + "]\n";
    return out;
}

}  // namespace jibe::tools::file
