// SPDX-License-Identifier: MIT
// shell's arguments: see the header.

#include "jibe/tool/shell/args.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <cmath>
#include <initializer_list>
#include <optional>

namespace jibe::tools::shell {
namespace {

using json = nlohmann::json;

const json* find_any(const json& j, std::initializer_list<const char*> keys) {
    for (const char* k : keys)
        if (auto it = j.find(k); it != j.end() && !it->is_null()) return &*it;
    return nullptr;
}

// A count from a number or a numeric string; nullopt for anything else.
std::optional<double> number(const json& v) {
    if (v.is_number()) return v.get<double>();
    if (!v.is_string()) return std::nullopt;
    const auto& s = v.get_ref<const std::string&>();
    double d = 0;
    const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), d);
    if (ec != std::errc{} || p != s.data() + s.size() || !std::isfinite(d)) return std::nullopt;
    return d;
}

std::optional<bool> flag(const json& v) {
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_string()) {
        const auto& s = v.get_ref<const std::string&>();
        if (s == "true") return true;
        if (s == "false") return false;
    }
    return std::nullopt;
}

// Seconds from `timeout` (s) or `timeout_ms`; unset or not positive is the
// default, past the maximum is the maximum.
std::chrono::seconds timeout_of(const json& args) {
    std::optional<double> s;
    if (const auto* t = find_any(args, {"timeout"})) s = number(*t);
    else if (const auto* m = find_any(args, {"timeout_ms"}))
        if (auto ms = number(*m)) s = *ms / 1000.0;
    if (!s || *s <= 0) return kDefaultTimeout;
    if (*s >= static_cast<double>(kMaxTimeout.count())) return kMaxTimeout;
    return std::chrono::seconds{static_cast<long long>(std::ceil(*s))};
}

}  // namespace

std::string join_argv(const json& argv) {
    std::string out;
    for (const auto& w : argv) {
        if (!out.empty()) out += ' ';
        out += quote(w.is_string() ? w.get_ref<const std::string&>() : w.dump());
    }
    return out;
}

std::expected<Args, std::string> parse(const json& args) {
    if (!args.is_object()) return std::unexpected(std::string{"arguments must be an object"});
    const json* cmd  = find_any(args, {"command"});
    const json* stop = find_any(args, {"stop"});
    if (cmd && stop) return std::unexpected(std::string{"pass either `command` or `stop`, not both"});

    if (stop) {
        const auto n = number(*stop);
        if (!n || *n < 1 || *n > 1e9 || *n != std::floor(*n))
            return std::unexpected(std::string{"`stop` takes a job number, e.g. 3"});
        return Stop{static_cast<int>(*n)};
    }

    Run r;
    if (cmd && cmd->is_string()) r.command = cmd->get_ref<const std::string&>();
    else if (cmd && cmd->is_array()) r.command = join_argv(*cmd);
    if (r.command.find_first_not_of(" \t\r\n") == std::string::npos)
        return std::unexpected(std::string{cmd ? "`command` is empty" : "pass `command`, or `stop` with a job number"});
    if (const auto* d = find_any(args, {"cd", "workdir", "cwd", "dir_path"}); d && d->is_string())
        r.cd = d->get_ref<const std::string&>();
    r.timeout = timeout_of(args);
    if (const auto* b = find_any(args, {"background", "run_in_background", "is_background"}))
        r.background = flag(*b).value_or(false);
    return r;
}

}  // namespace jibe::tools::shell
