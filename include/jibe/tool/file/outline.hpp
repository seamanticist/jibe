// SPDX-License-Identifier: MIT
#pragma once
// Definitions in a source file (functions, methods, classes), for read's outline
// of a large file and its `symbol` argument. Code is parsed with tree-sitter
// under a budget (a hostile file can cost hundreds of MiB per MiB of input:
// .research/files/bench/runs/ts_cost.jsonl); Markdown headings are read from
// the text. Pure parts are constexpr; laws in src/tool/file/laws.cpp.

#include "jibe/tool/file/lines.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace jibe::tools::file {

/// The languages read can outline: a closed universe, one grammar each (Markdown needs none).
enum class Lang : std::uint8_t { C, Cpp, Python, Rust, Go, TypeScript, Tsx, JavaScript, Lua, Bash, Markdown };

/// The language of `path` by its extension; nullopt: no outline for it.
[[nodiscard]] constexpr std::optional<Lang> lang_of(std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    const std::string_view base = slash == std::string_view::npos ? path : path.substr(slash + 1);
    const std::size_t dot = base.find_last_of('.');
    if (dot == std::string_view::npos || dot == 0) return std::nullopt;
    const std::string_view ext = base.substr(dot + 1);
    struct Row { std::string_view ext; Lang lang; };
    constexpr Row kRows[] = {
        {"c", Lang::C},           {"h", Lang::Cpp},        {"cc", Lang::Cpp},        {"cpp", Lang::Cpp},
        {"cxx", Lang::Cpp},       {"hpp", Lang::Cpp},      {"hh", Lang::Cpp},        {"hxx", Lang::Cpp},
        {"ipp", Lang::Cpp},       {"py", Lang::Python},    {"pyi", Lang::Python},    {"rs", Lang::Rust},
        {"go", Lang::Go},         {"ts", Lang::TypeScript}, {"mts", Lang::TypeScript}, {"cts", Lang::TypeScript},
        {"tsx", Lang::Tsx},       {"js", Lang::JavaScript}, {"mjs", Lang::JavaScript}, {"cjs", Lang::JavaScript},
        {"jsx", Lang::JavaScript}, {"lua", Lang::Lua},     {"sh", Lang::Bash},       {"bash", Lang::Bash},
        {"md", Lang::Markdown},   {"markdown", Lang::Markdown},
    };
    for (const auto& r : kRows)
        if (r.ext == ext) return r.lang;
    return std::nullopt;
}

struct Definition {
    std::size_t first = 0;   ///< 1-based line where it starts (a Python decorator included)
    std::size_t last = 0;    ///< 1-based line where it ends
    std::size_t depth = 0;   ///< definitions it sits inside
    std::string name;
    std::string head;        ///< its first line, trimmed, cut at kHeadBytes
    friend constexpr bool operator==(const Definition&, const Definition&) = default;
};

inline constexpr std::size_t kHeadBytes = 120;
inline constexpr std::size_t kMaxEntries = 400;

/// What one parse may cost. Over it, no outline: the file is still readable by range.
struct Budget {
    std::size_t max_input = std::size_t{16} << 20;
    std::size_t memory = std::size_t{256} << 20;   ///< bytes the parser holds at once
    std::chrono::milliseconds time{2000};
};

enum class Unparsed : std::uint8_t { TooLarge, OverBudget };

/// Definitions of `text` in file order. Markdown: its headings.
[[nodiscard]] std::expected<std::vector<Definition>, Unparsed> definitions(std::string_view text, Lang lang,
                                                                           const Budget& budget = {});

/// Markdown headings outside code fences; depth is the level less one.
[[nodiscard]] constexpr std::vector<Definition> headings(std::string_view text) {
    std::vector<Definition> out;
    bool fence = false;
    std::size_t at = 0, n = 0;
    while (at < text.size()) {
        const std::size_t nl = text.find('\n', at);
        const std::size_t end = nl == std::string_view::npos ? text.size() : nl;
        const std::string_view line = text.substr(at, end - at);
        ++n;
        if (line.starts_with("```") || line.starts_with("~~~")) fence = !fence;
        else if (!fence && line.starts_with('#')) {
            std::size_t level = 0;
            while (level < line.size() && line[level] == '#') ++level;
            if (level <= 6 && level < line.size() && line[level] == ' ') {
                std::string_view title = line.substr(level + 1);
                while (!title.empty() && (title.back() == ' ' || title.back() == '\r')) title.remove_suffix(1);
                std::string_view head = line;
                while (!head.empty() && (head.back() == ' ' || head.back() == '\r')) head.remove_suffix(1);
                out.push_back({n, n, level - 1, std::string{title}, std::string{utf8_prefix(head, kHeadBytes)}});
            }
        }
        at = end + 1;
    }
    return out;
}

/// The outline as read shows it: `[L<first>] <head>`, indented two spaces per depth.
[[nodiscard]] constexpr std::string render(std::span<const Definition> defs, std::size_t max_entries = kMaxEntries) {
    std::string out;
    const std::size_t shown = defs.size() < max_entries ? defs.size() : max_entries;
    for (std::size_t i = 0; i < shown; ++i) {
        const auto& d = defs[i];
        out += std::string(2 * d.depth, ' ') + "[L" + decimal(d.first) + "] " + d.head + '\n';
    }
    if (shown < defs.size()) out += "... " + decimal(defs.size() - shown) + " more definitions\n";
    return out;
}

/// Last part of a qualified name: `a::b` and `a.b` are `b`.
[[nodiscard]] constexpr std::string_view last_part(std::string_view name) noexcept {
    const std::size_t at = name.find_last_of(".:");
    return at == std::string_view::npos ? name : name.substr(at + 1);
}

/// Definitions named `name`: exactly, else by the last part of a qualified name.
[[nodiscard]] constexpr std::vector<Definition> find(std::span<const Definition> defs, std::string_view name) {
    std::vector<Definition> out;
    for (const auto& d : defs)
        if (d.name == name) out.push_back(d);
    if (!out.empty() || name.empty()) return out;
    for (const auto& d : defs)
        if (last_part(d.name) == last_part(name)) out.push_back(d);
    return out;
}

}  // namespace jibe::tools::file
