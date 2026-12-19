// SPDX-License-Identifier: MIT
#pragma once
// The few commands shell refuses before anything runs, because the sandbox
// may be off: wide recursive deletes, disk formats and writes, power, force
// pushes, fork bombs, downloads piped into a shell. A text check: it reads
// the words, not what a variable will expand to.

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace jibe::tools::shell {

/// Why `command` must not run, or nothing when it may.
[[nodiscard]] constexpr std::optional<std::string> refusal(std::string_view command);

namespace guard_detail {

using Words = std::span<const std::string>;
inline constexpr auto npos = std::string_view::npos;

constexpr bool in(std::string_view w, std::initializer_list<std::string_view> set) {
    return std::ranges::find(set, w) != set.end();
}

constexpr std::string_view base(std::string_view w) {
    if (const auto p = w.rfind('/'); p != npos) w.remove_prefix(p + 1);
    return w;
}

struct Word {
    std::string text;
    bool op = false;   ///< ; & | ( ) ` $( or a newline
};

struct Lexed {
    std::vector<Word> words;
    std::vector<std::string> nested;   ///< $(...) and `...` inside double quotes: they run too
};

// Words with quotes removed, and operators. Quoted text is data, so it never
// reaches command position.
constexpr Lexed lex(std::string_view s) {
    Lexed out;
    std::string cur;
    bool have = false;
    auto flush = [&] {
        if (have) out.words.push_back({cur, false});
        cur.clear();
        have = false;
    };
    auto op = [&](std::string o) {
        flush();
        out.words.push_back({std::move(o), true});
    };
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '\\' && i + 1 < s.size()) {
            cur += s[++i];
            have = true;
        } else if (c == '\'') {
            have = true;
            while (++i < s.size() && s[i] != '\'') cur += s[i];
        } else if (c == '"') {
            have = true;
            while (++i < s.size() && s[i] != '"') {
                if (s[i] == '\\' && i + 1 < s.size()) {
                    cur += s[++i];
                } else if (s[i] == '`') {
                    std::string body;
                    while (++i < s.size() && s[i] != '`') body += s[i];
                    out.nested.push_back(std::move(body));
                } else if (s[i] == '$' && i + 1 < s.size() && s[i + 1] == '(') {
                    std::string body;
                    ++i;
                    for (int depth = 1; ++i < s.size();) {
                        if (s[i] == '(') ++depth;
                        else if (s[i] == ')' && --depth == 0) break;
                        body += s[i];
                    }
                    out.nested.push_back(std::move(body));
                } else {
                    cur += s[i];
                }
            }
        } else if (c == ' ' || c == '\t') {
            flush();
        } else if (c == '$' && i + 1 < s.size() && s[i + 1] == '(') {
            op("$(");
            ++i;
        } else if (std::string_view{";&|()`\n"}.contains(c)) {
            op(std::string(1, c));
        } else {
            cur += c;
            have = true;
        }
    }
    flush();
    return out;
}

// Index of the command word, past assignments and run wrappers with their options.
constexpr std::size_t command_at(Words argv) {
    std::size_t k = 0;
    bool wrapped = false;
    while (k < argv.size()) {
        const std::string_view w = argv[k];
        if (const auto eq = w.find('='); eq != npos && eq > 0 && !w.substr(0, eq).contains('/')) {
            ++k;
        } else if (wrapped && w.starts_with('-')) {
            k += in(w, {"-u", "-g", "-C", "-n", "-s", "-k"}) ? 2 : 1;
        } else if (wrapped && !w.empty() && w[0] >= '0' && w[0] <= '9') {
            ++k;
        } else if (in(base(w), {"env", "sudo", "doas", "exec", "command", "builtin", "time", "nice",
                                "nohup", "timeout", "stdbuf", "ionice", "setsid", "taskset", "xargs",
                                "if", "then", "do", "else", "while", "until", "!", "{"})) {
            wrapped = true;
            ++k;
        } else {
            break;
        }
    }
    return std::min(k, argv.size());
}

constexpr bool is_shell(std::string_view w) {
    return in(base(w), {"sh", "bash", "dash", "zsh", "ash", "ksh"});
}

constexpr bool recursive_flag(std::string_view t) {
    if (t == "--recursive") return true;
    return t.size() > 1 && t[0] == '-' && t[1] != '-' && t.find_first_of("rR") != npos;
}

// `.` and `..` resolved the way the kernel walks the path: `/tmp/../..` is `/`.
constexpr std::string normalize(std::string_view p) {
    const bool absolute = p.starts_with('/');
    std::vector<std::string_view> parts;
    for (std::size_t i = 0; i <= p.size();) {
        const auto j = std::min(p.find('/', i), p.size());
        const auto seg = p.substr(i, j - i);
        if (seg == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!seg.empty() && seg != ".") {
            parts.push_back(seg);
        }
        i = j + 1;
    }
    std::string out = absolute ? "/" : "";
    for (std::size_t k = 0; k < parts.size(); ++k) {
        if (k) out += '/';
        out += parts[k];
    }
    return out.empty() ? "." : out;
}

// Why deleting the tree at `raw` is too wide: the root, home, or (`dot`) the working directory.
constexpr std::optional<std::string> wide_target(std::string_view raw, bool dot) {
    std::string_view t = raw;
    if (t.size() > 1 && t.ends_with('*')) t.remove_suffix(1);   // `/*` empties the same tree
    for (const std::string_view home : {"$HOME", "${HOME}", "~"}) {
        if (!t.starts_with(home)) continue;
        const auto rest = t.substr(home.size());
        if (!rest.empty() && rest[0] != '/') continue;
        // Depth below home: -1 is its parent, -2 or less reaches the root on a usual /home/<user>.
        int depth = 0, low = 0;
        for (std::size_t i = 0; i < rest.size();) {
            const auto j = std::min(rest.find('/', i), rest.size());
            const auto seg = rest.substr(i, j - i);
            if (seg == "..") low = std::min(low, --depth);
            else if (!seg.empty() && seg != ".") ++depth;
            i = j + 1;
        }
        if (depth <= -2) return "refused: recursive delete of the filesystem root";
        if (depth == -1 || (depth == 0 && low == 0))
            return "refused: recursive delete of the home directory";
        return std::nullopt;
    }
    if (t.starts_with('$')) return std::nullopt;   // another variable: unknowable here
    const auto norm = normalize(t);
    if (norm == "/") return "refused: recursive delete of the filesystem root";
    if (dot && norm == ".")
        return "refused: recursive delete of the working directory; name what to delete";
    return std::nullopt;
}

constexpr std::optional<std::string> rm(Words args) {
    bool recursive = false, flags = true;
    std::vector<std::string_view> paths;
    for (const std::string_view t : args) {
        if (flags && t == "--") flags = false;
        else if (flags && t.size() > 1 && t[0] == '-') recursive = recursive || recursive_flag(t);
        else paths.push_back(t);
    }
    if (!recursive) return std::nullopt;
    for (const auto p : paths)
        if (auto why = wide_target(p, true)) return why;
    return std::nullopt;
}

// find from `/` or home that deletes, by -delete or by -exec of a recursive rm.
constexpr std::optional<std::string> find(Words args) {
    std::size_t k = 0;
    while (k < args.size() && in(args[k], {"-H", "-L", "-P"})) ++k;
    std::vector<std::string_view> starts;
    for (; k < args.size() && !args[k].starts_with('-') && !in(args[k], {"(", "!"}); ++k)
        starts.push_back(args[k]);
    bool deletes = false;
    for (; k < args.size(); ++k) {
        if (args[k] == "-delete") {
            deletes = true;
        } else if (in(args[k], {"-exec", "-execdir", "-ok", "-okdir"})) {
            std::size_t e = k + 1;
            while (e < args.size() && !in(args[e], {";", "+"})) ++e;
            const auto inner = args.subspan(k + 1, e - k - 1);
            const auto at = command_at(inner);
            if (at < inner.size() && base(inner[at]) == "rm"
                && std::ranges::any_of(inner.subspan(at + 1), recursive_flag))
                deletes = true;
            k = e;
        }
    }
    if (!deletes) return std::nullopt;
    for (const auto p : starts)
        if (auto why = wide_target(p, false)) return why;
    return std::nullopt;
}

constexpr bool force_push(Words args) {
    const auto push = std::ranges::find(args, std::string_view{"push"});
    if (push == args.end()) return false;
    return std::any_of(push + 1, args.end(), [](std::string_view t) {
        return t == "--force" || t.starts_with('+')
            || (t.size() > 1 && t[0] == '-' && t[1] != '-' && t.contains('f'));
    });
}

constexpr std::optional<std::string> judge(Words argv) {
    const auto at = command_at(argv);
    if (at >= argv.size()) return std::nullopt;
    const std::string_view cmd = base(argv[at]);
    const auto args = argv.subspan(at + 1);
    if (is_shell(cmd)) {
        for (std::size_t k = 0; k + 1 < args.size(); ++k)
            if (args[k].size() > 1 && args[k][0] == '-' && args[k][1] != '-' && args[k].ends_with('c'))
                return refusal(args[k + 1]);
        return std::nullopt;
    }
    if (cmd == "eval") {
        std::string script;
        for (const auto& a : args) script += a + " ";
        return refusal(script);
    }
    if (cmd == "rm") return rm(args);
    if (cmd == "find") return find(args);
    if (cmd.starts_with("mkfs")) return "refused: formatting a filesystem";
    if (cmd == "dd"
        && std::ranges::any_of(args, [](std::string_view a) {
               return a.starts_with("of=/dev/") && !a.starts_with("of=/dev/fd/")
                   && !in(a, {"of=/dev/null", "of=/dev/stdout", "of=/dev/stderr"});
           }))
        return "refused: dd onto a device";
    if (in(cmd, {"shutdown", "reboot", "poweroff", "halt"})
        || (cmd == "systemctl"
            && std::ranges::any_of(args, [](std::string_view a) {
                   return in(a, {"reboot", "poweroff", "halt", "kexec"});
               })))
        return "refused: powering off or rebooting the machine";
    if (cmd == "git" && force_push(args))
        return "refused: force push; --force-with-lease is allowed";
    return std::nullopt;
}

// name(){ name|name& }: spaces removed, any function that pipes itself into itself in the background.
constexpr bool fork_bomb(std::string_view s) {
    std::string t;
    for (const char c : s)
        if (!std::string_view{" \t\n"}.contains(c)) t += c;
    for (auto p = t.find("(){"); p != npos; p = t.find("(){", p + 1)) {
        std::size_t b = p;
        while (b > 0 && !std::string_view{";&|{}()"}.contains(t[b - 1])) --b;
        const std::string name = t.substr(b, p - b);
        if (!name.empty() && t.find(name + "|" + name + "&", p) != npos) return true;
    }
    return false;
}

}  // namespace guard_detail

constexpr std::optional<std::string> refusal(std::string_view command) {
    using namespace guard_detail;
    if (fork_bomb(command)) return "refused: a fork bomb";
    Lexed lx = lex(command);
    for (const auto& n : lx.nested)
        if (auto why = refusal(n)) return why;

    struct Simple {
        std::vector<std::string> argv;
        bool piped = false;   ///< reads the previous command's output
    };
    std::vector<Simple> simples(1);
    std::string ops;
    for (auto& w : lx.words) {
        if (w.op) {
            ops += w.text;
            continue;
        }
        if (!ops.empty()) simples.push_back({{}, ops == "|" || ops == "|&"});
        ops.clear();
        simples.back().argv.push_back(std::move(w.text));
    }
    for (std::size_t i = 0; i < simples.size(); ++i) {
        const Words argv = simples[i].argv;
        if (auto why = judge(argv)) return why;
        if (i == 0 || !simples[i].piped) continue;
        const Words prev = simples[i - 1].argv;
        const auto p = command_at(prev), at = command_at(argv);
        if (p < prev.size() && in(base(prev[p]), {"curl", "wget"}) && at < argv.size()
            && is_shell(argv[at]))
            return "refused: a download piped into a shell; save it, read it, then run it";
    }
    return std::nullopt;
}

}  // namespace jibe::tools::shell
