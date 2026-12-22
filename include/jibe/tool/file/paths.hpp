#pragma once
// Where the file tools may reach, and the file a model's path means. The pure
// parts (unquoting, line suffixes, containment) carry laws in
// src/tool/file/laws.cpp; resolve() and bounds_of() read the disk.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "jibe/tool/registry.hpp"

namespace jibe::tools::file {

namespace fs = std::filesystem;

// The reach of one call. Roots are canonical; each deny entry comes as written
// and canonical, so checking needs no disk access.
struct Bounds {
    fs::path workspace;                      // the access boundary
    fs::path project;                        // where relative paths resolve, inside workspace
    fs::path home;                           // `~` expands to it; empty leaves `~` literal
    std::vector<fs::path> read_roots;        // also readable (skills, sandbox read grants)
    std::vector<fs::path> write_roots;       // also readable and writable (sandbox write grants)
    fs::path tmp;                            // the session's /tmp: like write_roots, minus what is mounted inside it
    std::vector<fs::path> memory;            // auto memory's index and topic dir: like write_roots, never listed in refusals
    std::vector<fs::path> deny_roots;        // masks: refused for every use, inside the workspace too
    std::vector<fs::path> threads;           // like deny_roots, but a file read_roots names itself is readable (a fork's parent)
};

// Surrounding whitespace and one pair of matching quotes or backticks removed.
[[nodiscard]] constexpr std::string_view unquote(std::string_view s) noexcept {
    constexpr auto space = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    while (!s.empty() && space(s.front())) s.remove_prefix(1);
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    if (s.size() >= 2 && s.front() == s.back() && (s.front() == '"' || s.front() == '\'' || s.front() == '`'))
        s = s.substr(1, s.size() - 2);
    return s;
}

// A line range written after a path: `f:12`, `f:3-9`, `f:3,9`, `f#L3-L9`,
// `f:12:5` (line and column). `to` is 0 for a single line.
struct LineSuffix {
    std::string_view base;
    std::size_t from = 0;
    std::size_t to = 0;
    friend constexpr bool operator==(const LineSuffix&, const LineSuffix&) = default;
};

namespace detail {
// Digits at s[i..], advancing i; nullopt when there are none or they overflow.
[[nodiscard]] constexpr std::optional<std::size_t> digits(std::string_view s, std::size_t& i) noexcept {
    const std::size_t start = i;
    std::size_t v = 0;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
        if (v > (SIZE_MAX - 9) / 10) return std::nullopt;
        v = v * 10 + static_cast<std::size_t>(s[i++] - '0');
    }
    if (i == start) return std::nullopt;
    return v;
}
} // namespace detail

// The rightmost well-formed range whose base `accept` takes (the caller: "names
// a file"), so `a.cpp:12:5` falls back to line 12 when `a.cpp:12` is no file.
template <class Accept>
[[nodiscard]] constexpr std::optional<LineSuffix> line_suffix(std::string_view raw, Accept accept) {
    for (std::size_t cut = raw.size(); cut-- > 1;) {
        const char c = raw[cut];
        if (c != ':' && c != '#') continue;
        const std::string_view tail = raw.substr(cut + 1);
        std::size_t i = 0;
        if (c == '#' && i < tail.size() && (tail[i] == 'L' || tail[i] == 'l')) ++i;
        const auto from = detail::digits(tail, i);
        if (!from || *from == 0) continue;
        std::size_t to = 0;
        if (i < tail.size() && (tail[i] == '-' || tail[i] == ',' || tail[i] == ':')) {
            const bool range = tail[i] != ':';
            ++i;
            if (range && i < tail.size() && (tail[i] == 'L' || tail[i] == 'l')) ++i;
            const auto second = detail::digits(tail, i);
            if (!second) continue;
            if (range && *second >= *from) to = *second;
        }
        if (i != tail.size() || !accept(raw.substr(0, cut))) continue;
        return LineSuffix{raw.substr(0, cut), *from, to};
    }
    return std::nullopt;
}

// Component-wise: `child` is `parent` or inside it. Both canonical or both lexically normal.
[[nodiscard]] bool at_or_under(const fs::path& child, const fs::path& parent);

// `~` expanded and a relative path anchored at the project, lexically normal. No disk access.
[[nodiscard]] fs::path absolute_in(std::string_view path, const Bounds& b);

// The file a file tool acts on; a `file:A-B` suffix comes back as lines (0 when absent).
struct ToolPath {
    fs::path path;
    std::size_t line_from = 0;
    std::size_t line_to = 0;
};
// Edit writes, but also shows the file (a miss prints its closest lines), so it
// is refused private names like a read.
enum class PathUse : std::uint8_t { Read, Edit, Write };

// The model's path checked against `b`. Deny roots (masks) win everywhere, the
// workspace included. Private names are refused, as spelled and as resolved (a
// symlink to .env is .env), except a write creating one. A read may reach the workspace, read
// roots and write roots; an edit or write the workspace and write roots.
[[nodiscard]] std::expected<ToolPath, ToolError> resolve(std::string_view raw, const Bounds& b, PathUse use,
                                                         std::string_view tool);

// The bounds of a call: the process workspace (or the call's), the skill roots,
// the sandbox's read, write and deny paths, the call's extra roots, and auto
// memory's files when they sit outside the workspace.
[[nodiscard]] Bounds bounds_of(const CallContext& ctx);

[[nodiscard]] inline std::expected<ToolPath, ToolError> tool_path(std::string_view raw, const CallContext& ctx,
                                                                  PathUse use, std::string_view tool) {
    return resolve(raw, bounds_of(ctx), use, tool);
}

// Write `bytes` to `p` atomically, keeping its mode, through the trust-handoff
// and own-config gates; "" on success, else why not.
[[nodiscard]] std::string write_file_gated(const fs::path& p, std::string_view bytes);

} // namespace jibe::tools::file
