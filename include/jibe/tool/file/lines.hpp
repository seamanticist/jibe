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

/// A UTF-8 byte-order mark: no part of any line, so read never shows it and edit never matches it.
inline constexpr std::string_view kBom = "\xEF\xBB\xBF";

[[nodiscard]] constexpr std::string_view without_bom(std::string_view t) noexcept {
    if (t.starts_with(kBom)) t.remove_prefix(kBom.size());
    return t;
}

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

/// One line as shown, from its first bytes `head` and its `length`, both without the line ending.
[[nodiscard]] constexpr std::string shown_line(std::string_view head, std::size_t length) {
    if (length <= kLineCut) return std::string{head.substr(0, length)};
    const auto cut = utf8_prefix(head, kLineCut);
    return std::string{cut} + " [line cut: " + decimal(length - cut.size()) + " more bytes]";
}

/// One line as shown: without its line ending, cut past kLineCut.
[[nodiscard]] constexpr std::string shown_line(std::string_view line) {
    if (line.ends_with('\n')) line.remove_suffix(1);
    if (line.ends_with('\r')) line.remove_suffix(1);
    return shown_line(line, line.size());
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

/// The lines one read shows, fed in order from `first`; the same rules whether the file is held or streamed.
class Window {
public:
    constexpr Window(std::size_t first, Caps caps) : caps_{caps}, out_{first, first - 1, 0, {}} {}

    /// Line `n` (`head`, `length`: without its ending; `size`: with it); false once the caps are reached.
    constexpr bool take(std::size_t n, std::string_view head, std::size_t length, std::size_t size) {
        const bool room = n - out_.first < caps_.lines && bytes_ + size <= caps_.bytes;
        if (!room && n > out_.first) return false;
        out_.body += line_prefix(n) + shown_line(head, length) + '\n';
        bytes_ += size;
        out_.last = n;
        return true;
    }

    /// The lines taken, then a note: where to continue, or which part of the file this is.
    [[nodiscard]] constexpr Shown finish(std::size_t total) && {
        out_.total = total;
        const std::string span = "[lines " + decimal(out_.first) + "-" + decimal(out_.last) + " of " + decimal(total);
        if (out_.last < total) out_.body += span + "; start_line=" + decimal(out_.last + 1) + " continues]\n";
        else if (out_.first > 1) out_.body += span + "]\n";
        return std::move(out_);
    }

private:
    Caps caps_;
    Shown out_;
    std::size_t bytes_ = 0;
};

/// The refusal for a start past the end of a file of `total` lines.
[[nodiscard]] constexpr Failure past_end(std::size_t first, std::size_t total) {
    return Failure{Failure::Kind::InvalidArgs,
                   "start_line " + decimal(first) + " is past the end: the file has " + decimal(total) + " lines"};
}

/// Lines `first`..`last` (1-based, inclusive) of `text`; `first` 0 is 1 and `last` 0 is the end. A leading BOM is not shown.
[[nodiscard]] constexpr std::expected<Shown, Failure> select(std::string_view text, std::size_t first,
                                                             std::size_t last, Caps caps = {}) {
    text = without_bom(text);
    const std::size_t total = line_count(text);
    if (first == 0) first = 1;
    if (total == 0) return Shown{1, 0, 0, {}};
    if (first > total) return std::unexpected(past_end(first, total));
    if (last == 0 || last > total) last = total;
    if (last < first) last = first;

    std::size_t at = 0;
    for (std::size_t n = 1; n < first; ++n) at = text.find('\n', at) + 1;
    Window w{first, caps};
    for (std::size_t n = first; n <= last; ++n) {
        const std::size_t nl = text.find('\n', at);
        const std::size_t end = nl == std::string_view::npos ? text.size() : nl + 1;
        std::string_view line = text.substr(at, end - at);
        const std::size_t size = line.size();
        if (line.ends_with('\n')) line.remove_suffix(1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (!w.take(n, line, line.size(), size)) break;
        at = end;
    }
    return std::move(w).finish(total);
}

}  // namespace jibe::tools::file
