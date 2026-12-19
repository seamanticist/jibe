// SPDX-License-Identifier: MIT
#pragma once
// shell's arguments, decoded. The tool's text is in blocks/shell.hpp; this
// is what the call means. Keys arrive canonified (cmd -> command) by the
// dispatcher; the rest of the names other harnesses use are read here.

#include <nlohmann/json_fwd.hpp>

#include <chrono>
#include <expected>
#include <string>
#include <string_view>
#include <variant>

namespace jibe::tools::shell {

inline constexpr std::chrono::seconds kDefaultTimeout{120};
inline constexpr std::chrono::seconds kMaxTimeout{600};

/// Run a command. A timeout leaves it running as a job; background starts it as one.
struct Run {
    std::string command;
    std::string cd;   ///< empty: the project root
    std::chrono::seconds timeout = kDefaultTimeout;
    bool background = false;
    friend bool operator==(const Run&, const Run&) = default;
};

/// Stop a job, or report how a finished one ended.
struct Stop {
    int job = 0;
    friend constexpr bool operator==(const Stop&, const Stop&) = default;
};

using Args = std::variant<Run, Stop>;

/// The call, or what is wrong with it (naming only shell's own arguments).
[[nodiscard]] std::expected<Args, std::string> parse(const nlohmann::json& args);

/// argv joined into one sh command line, each word single-quoted when it
/// needs to be: a model trained on argv-style tools may send a list.
[[nodiscard]] std::string join_argv(const nlohmann::json& argv);

/// `s` as one sh word.
[[nodiscard]] constexpr std::string quote(std::string_view s) {
    constexpr std::string_view kSafe =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789@%+=:,./-_";
    if (!s.empty() && s.find_first_not_of(kSafe) == std::string_view::npos) return std::string{s};
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    return out + "'";
}

}  // namespace jibe::tools::shell
