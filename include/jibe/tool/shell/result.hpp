// SPDX-License-Identifier: MIT
#pragma once
// What shell returns, as pure functions: the inline cut, the one status line,
// and the environment every command gets. Laws: src/tool/shell/laws.cpp.

#include "jibe/tool/util/exec.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace jibe::tools::shell {

/// Set on every command: nothing waits for a terminal, a pager or an editor.
inline constexpr std::array<std::pair<std::string_view, std::string_view>, 11> kEnv{{
    {"TERM", "dumb"},
    {"NO_COLOR", "1"},
    {"PAGER", "cat"},
    {"GIT_PAGER", "cat"},
    {"GH_PAGER", "cat"},
    {"GIT_TERMINAL_PROMPT", "0"},
    {"GIT_EDITOR", "false"},
    {"DEBIAN_FRONTEND", "noninteractive"},
    {"PIP_NO_INPUT", "1"},
    {"CARGO_TERM_PROGRESS_WHEN", "never"},
    {"JIBE", "1"},
}};

/// Inline output budget: about 5% of the context window at ~4 bytes a token,
/// within 8-30 KiB. 0 (unknown window) gets the most.
[[nodiscard]] constexpr std::size_t inline_cap(std::size_t context_tokens) {
    constexpr std::size_t lo = 8 * 1024, hi = 30 * 1024;
    if (context_tokens == 0) return hi;
    return std::clamp(context_tokens / 5, lo, hi);
}

namespace detail {
[[nodiscard]] constexpr std::string decimal(unsigned long long n) {
    std::string s;
    do { s.insert(s.begin(), static_cast<char>('0' + n % 10)); n /= 10; } while (n);
    return s;
}
[[nodiscard]] constexpr std::string decimal(long long n) {
    if (n >= 0) return decimal(static_cast<unsigned long long>(n));
    return "-" + decimal(0ULL - static_cast<unsigned long long>(n));
}
// Back `i` off a UTF-8 continuation byte, so a cut never splits a character.
[[nodiscard]] constexpr std::size_t char_start(std::string_view s, std::size_t i) {
    while (i > 0 && i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
    return i;
}
// One lambda per arm: a new outcome fails to compile until it is handled.
template <class... F> struct Arms : F... { using F::operator()...; };
[[nodiscard]] constexpr std::size_t newlines(std::string_view s) {
    return static_cast<std::size_t>(std::ranges::count(s, '\n'));
}
}  // namespace detail

/// `all` when it fits in `cap`; otherwise its first third and last two
/// thirds, cut on line boundaries, around a note naming the cut lines and
/// `path`. A line longer than its share is cut on a character boundary.
[[nodiscard]] constexpr std::string cut(std::string_view all, std::size_t cap, std::string_view path) {
    if (all.size() <= cap) return std::string{all};
    const std::size_t head_budget = cap / 3;
    const std::size_t tail_budget = cap - head_budget;

    std::size_t head_end = all.rfind('\n', head_budget == 0 ? 0 : head_budget - 1);
    head_end = head_end == std::string_view::npos ? detail::char_start(all, head_budget) : head_end + 1;

    const std::size_t from = all.size() - tail_budget;
    std::size_t tail_start = from == 0 ? 0 : all.find('\n', from - 1);
    tail_start = tail_start == std::string_view::npos || tail_start + 1 >= all.size()
                     ? detail::char_start(all, from)
                     : tail_start + 1;
    tail_start = std::max(tail_start, head_end);

    const std::string_view head = all.substr(0, head_end);
    const std::string_view tail = all.substr(tail_start);
    const std::size_t total = detail::newlines(all) + (all.back() == '\n' ? 0 : 1);
    const std::size_t first = detail::newlines(head) + 1;
    const std::size_t before_tail = detail::newlines(all.substr(0, tail_start));
    const bool tail_mid_line = tail_start > 0 && all[tail_start - 1] != '\n';
    const std::size_t last = before_tail + (tail_mid_line ? 1 : 0);

    std::string out{head};
    if (!out.empty() && out.back() != '\n') out += '\n';
    out += "[lines " + detail::decimal(static_cast<unsigned long long>(first)) + "-"
         + detail::decimal(static_cast<unsigned long long>(last)) + " of "
         + detail::decimal(static_cast<unsigned long long>(total)) + " cut; full output: "
         + std::string{path} + "]\n";
    out += tail;
    return out;
}

/// What exit 1 means for the command, when it means something other than
/// failure. Read off a lone simple command only: in a pipeline or a list the
/// status may come from another program.
[[nodiscard]] constexpr std::string_view exit_one_meaning(std::string_view command) {
    if (command.find_first_of("|;&\n`") != std::string_view::npos
        || command.find("$(") != std::string_view::npos)
        return {};
    const auto b = command.find_first_not_of(" \t");
    if (b == std::string_view::npos) return {};
    const auto e = command.find_first_of(" \t", b);
    std::string_view word = command.substr(b, e == std::string_view::npos ? std::string_view::npos : e - b);
    if (const auto slash = word.rfind('/'); slash != std::string_view::npos) word.remove_prefix(slash + 1);
    for (std::string_view g : {"grep", "egrep", "fgrep", "rg", "ugrep"})
        if (word == g) return "no match";
    if (word == "diff" || word == "cmp") return "files differ";
    if (word == "test" || word == "[") return "false";
    return {};
}

[[nodiscard]] constexpr std::string_view signal_name(int sig) {
    switch (sig) {
        case 1: return "SIGHUP";
        case 2: return "SIGINT";
        case 3: return "SIGQUIT";
        case 4: return "SIGILL";
        case 6: return "SIGABRT";
        case 7: return "SIGBUS";
        case 8: return "SIGFPE";
        case 9: return "SIGKILL";
        case 11: return "SIGSEGV";
        case 13: return "SIGPIPE";
        case 14: return "SIGALRM";
        case 15: return "SIGTERM";
        case 24: return "SIGXCPU";
        case 25: return "SIGXFSZ";
        default: return {};
    }
}

/// What the status line reports about one finished or moved command.
struct Status {
    std::string_view command;
    /// How it ended; nullopt: still running as `job`.
    std::optional<util::ExecOutcome> outcome;
    int job = 0;
    std::string_view log;
    std::chrono::milliseconds elapsed{0};
    bool no_output = false;
    /// It exited with children still holding its output; they were stopped.
    bool children_stopped = false;
};

/// The one line after the output, or empty when there is nothing to say.
[[nodiscard]] constexpr std::string status_line(const Status& s) {
    if (!s.outcome)
        return "[still running as job " + detail::decimal(static_cast<long long>(s.job))
             + ", output: " + std::string{s.log} + "]";
    std::string parts;
    auto add = [&parts](std::string_view p) {
        if (p.empty()) return;
        if (!parts.empty()) parts += ", ";
        parts += p;
    };
    const auto num = [](long long n) { return detail::decimal(n); };
    add(std::visit(detail::Arms{
        [&](const util::Exited& o) -> std::string {
            if (o.code == 0) return {};
            std::string e = "exit " + num(o.code);
            if (const auto m = exit_one_meaning(s.command); o.code == 1 && !m.empty())
                e += ": " + std::string{m};
            return e;
        },
        [&](const util::Signalled& o) -> std::string {
            const auto n = signal_name(o.signal);
            return "killed by " + (n.empty() ? "signal " + num(o.signal) : std::string{n}) + " ("
                 + num(128LL + o.signal) + ")";
        },
        [](const util::NotStarted& o) -> std::string { return "did not start: " + o.reason; },
        [](const util::TimedOut&) -> std::string { return "timed out"; },
        [](const util::Cancelled&) -> std::string { return "cancelled"; },
        [](const util::StoppedEarly&) -> std::string { return "stopped"; },
    }, *s.outcome));
    if (s.no_output) add("no output");
    if (s.children_stopped) add("processes it left running were stopped");
    if (s.elapsed >= std::chrono::seconds{10})
        add(detail::decimal(static_cast<long long>(
                std::chrono::duration_cast<std::chrono::seconds>(s.elapsed).count())) + " s");
    return parts.empty() ? std::string{} : "[" + parts + "]";
}

}  // namespace jibe::tools::shell
