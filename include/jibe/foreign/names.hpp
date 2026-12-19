#pragma once
// jibe::foreign — names for the tools whose sessions jibe can open.
// Pure: safe for views and reducers.

#include <optional>
#include <string>
#include <string_view>

namespace jibe::foreign {

// Sessions imported from Codex by older builds keep their "codex" key and
// display as such; they can no longer be re-read.
enum class Source : std::uint8_t { ClaudeCode };

[[nodiscard]] constexpr std::string_view key_of(Source s) noexcept {
    (void)s;
    return "claude";
}
[[nodiscard]] constexpr std::string_view name_of(Source s) noexcept {
    (void)s;
    return "Claude Code";
}
[[nodiscard]] constexpr std::optional<Source> parse_source(std::string_view k) noexcept {
    if (k == "claude") return Source::ClaudeCode;
    return std::nullopt;
}
// Display name for a stored key, or the key itself when unknown.
[[nodiscard]] inline std::string display_name(std::string_view k) {
    if (auto s = parse_source(k)) return std::string{name_of(*s)};
    return std::string{k};
}

}  // namespace jibe::foreign
