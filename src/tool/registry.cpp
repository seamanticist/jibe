#include "jibe/tool/registry.hpp"

#include "jibe/tool/file/edit.hpp"
#include "jibe/tool/file/read.hpp"
#include "jibe/tool/file/write.hpp"
#include "jibe/tool/question_tool.hpp"
#include "jibe/tool/shell/tool.hpp"
#include "jibe/tool/web/tools.hpp"
#include "jibe/tool/skills.hpp"
#include "jibe/tool/web_search_policy.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace jibe::tools {

std::string_view to_string(ErrorKind k) noexcept {
    switch (k) {
        case ErrorKind::InvalidArgs:    return "invalid args";
        case ErrorKind::NotFound:       return "not found";
        case ErrorKind::NotAFile:       return "not a file";
        case ErrorKind::NotADirectory:  return "not a directory";
        case ErrorKind::TooLarge:       return "too large";
        case ErrorKind::Binary:         return "binary";
        case ErrorKind::Ambiguous:      return "ambiguous";
        case ErrorKind::NoMatch:        return "no match";
        case ErrorKind::InvalidRegex:   return "invalid regex";
        case ErrorKind::Network:        return "network";
        case ErrorKind::Spawn:          return "spawn failed";
        case ErrorKind::Subprocess:     return "subprocess failed";
        case ErrorKind::Io:             return "io";
        case ErrorKind::OutOfWorkspace: return "out of workspace";
        case ErrorKind::Denied:         return "denied";
        case ErrorKind::Unknown:        return "unknown";
    }
    return "unknown";
}

std::string ToolError::render() const {
    return std::format("[{}] {}", to_string(kind), detail);
}

std::string_view to_string(Effect e) noexcept {
    switch (e) {
        case Effect::ReadFs:  return "ReadFs";
        case Effect::WriteFs: return "WriteFs";
        case Effect::Net:     return "Net";
        case Effect::Exec:    return "Exec";
    }
    return "?";
}

std::string to_string(EffectSet e) {
    if (e.empty()) return "Pure";
    std::string out;
    auto add = [&](Effect bit) {
        if (!e.has(bit)) return;
        if (!out.empty()) out += ", ";
        out += to_string(bit);
    };
    add(Effect::Exec);
    add(Effect::WriteFs);
    add(Effect::Net);
    add(Effect::ReadFs);
    return out;
}

namespace {

// The tool set (blueprint D1), all served by jibe. Order matters: models
// favour earlier-listed tools, and `edit` ahead of `write` nudges them away
// from rewriting whole files.
std::vector<ToolDef> build_native_registry() {
    return {file::read_def(),   file::edit_def(),     file::write_def(), shell::def(),
            web::fetch_def(),   web::search_def(),    skills::tool_def(), question_tool::def()};
}

} // namespace

const std::vector<ToolDef>& native_registry() {
    static const std::vector<ToolDef> r = build_native_registry();
    return r;
}

namespace {
// The catalog never changes after its first build, so readers share one
// immutable snapshot.
struct Snapshot {
    Catalog tools;
    std::unordered_map<std::string, std::size_t> idx;   // name -> index in *tools
};

const Snapshot& snapshot() {
    static const Snapshot s = [] {
        auto tools = native_registry();
        std::unordered_map<std::string, std::size_t> idx;
        idx.reserve(tools.size());
        for (std::size_t i = 0; i < tools.size(); ++i) idx.emplace(tools[i].name.value, i);
        return Snapshot{Catalog::make(std::move(tools)), std::move(idx)};
    }();
    return s;
}
} // namespace

// Legacy tool-name aliases → canonical registry name. The exec tool was renamed
// bash → shell, but `bash` is so dominant in model training data (it is Claude
// Code's actual tool name — commonly emitted as "Bash", capital B) that a model
// reliably calls it by the old name on the FIRST turn, before it internalises
// our schema. Without this the call 404s ("unknown tool: Bash"), the model
// burns a wasted failed call, then retries as `shell`. Canonicalising here —
// the ONE lookup every dispatch path (agent loop, `jibe run`, permission check) funnels through — absorbs that misfire so the legacy name
// just works.
//
// The match is CASE-INSENSITIVE and whitespace-trimmed: models emit "bash",
// "Bash", and "BASH" interchangeably, and the exact-case check was the bug that
// let "Bash" slip through to a hard failure.
[[nodiscard]] static std::string_view canonical_tool_name(std::string_view name) noexcept {
    // Trim surrounding whitespace without allocating.
    auto b = name.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) return name;
    auto e = name.find_last_not_of(" \t\r\n");
    std::string_view trimmed = name.substr(b, e - b + 1);
    auto ieq = [](std::string_view s, std::string_view lit) {
        if (s.size() != lit.size()) return false;
        for (std::size_t i = 0; i < s.size(); ++i) {
            char c = s[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (c != lit[i]) return false;
        }
        return true;
    };
    if (ieq(trimmed, "bash")) return "shell";
    // The names other harnesses train models on (Claude Code, opencode, pi,
    // Codex, Aider, SWE-agent, OpenHands). A small model reaches for the name
    // it was trained with first; a miss costs a failed call and, three in a
    // row, the run. Only names whose meaning is the same tool.
    struct Alias { std::string_view from, to; };
    static constexpr Alias kAliases[] = {
        {"run", "shell"}, {"exec", "shell"}, {"execute", "shell"},
        {"execute_command", "shell"}, {"run_command", "shell"},
        {"run_shell_command", "shell"}, {"shell_command", "shell"},
        {"terminal", "shell"}, {"execute_bash", "shell"}, {"cmd", "shell"},
        {"read_file", "read"}, {"view", "read"}, {"cat", "read"}, {"open_file", "read"},
        {"write_file", "write"}, {"create_file", "write"}, {"create", "write"},
        {"write_to_file", "write"},
        {"edit_file", "edit"}, {"str_replace", "edit"}, {"str_replace_editor", "edit"},
        {"str_replace_based_edit_tool", "edit"}, {"replace_in_file", "edit"},
        {"multiedit", "edit"}, {"multi_edit", "edit"}, {"search_replace", "edit"},
        {"webfetch", "web_fetch"}, {"fetch", "web_fetch"},
        {"websearch", "web_search"},
    };
    for (const auto& a : kAliases)
        if (ieq(trimmed, a.from)) return a.to;
    // Case alone: "Read", "Edit", "Write" (Claude Code).
    static constexpr std::string_view kSelf[] = {
        "read", "write", "edit", "shell", "web_fetch", "web_search", "skill", "question",
    };
    for (auto s : kSelf)
        if (ieq(trimmed, s)) return s;
    return name;
}

std::string unknown_tool_error(std::string_view name) {
    std::string msg = "unknown tool: " + std::string{name}
        + ". This tool is not part of jibe's toolset — if a proxy or "
          "gateway advertised it, call it through that channel, not here. "
          "Available tools:";
    for (const auto& td : *wire_tools()) {
        msg += ' ';
        msg += td.name.value;
        msg += ',';
    }
    if (msg.back() == ',') msg.pop_back();
    msg += '.';
    return msg;
}

Found find(std::string_view name) {
    const auto& snap = snapshot();
    if (auto it = snap.idx.find(std::string{name}); it != snap.idx.end())
        return Found{snap.tools, &(*snap.tools)[it->second]};
    // Miss: retry once under the canonical name so a legacy alias resolves.
    if (auto canon = canonical_tool_name(name); canon != name)
        if (auto it = snap.idx.find(std::string{canon}); it != snap.idx.end())
            return Found{snap.tools, &(*snap.tools)[it->second]};
    return Found{};
}

Catalog wire_tools() { return snapshot().tools; }

bool withheld_by_policy(const ToolDef& tool, bool web_search_enabled) {
    return withheld_by_policy(tool, web_search_enabled, question_tool::enabled());
}

bool withheld_by_policy(const ToolDef& tool, bool web_search_enabled,
                        bool questions_enabled) {
    if (tool.origin != ToolOrigin::Native) return false;
    if (!web_search_enabled && tool.name.value == "web_search") return true;
    // No one to ask (jibe run), or the user turned it off.
    if (!questions_enabled && tool.name.value == question_tool::kName) return true;
    return false;
}

bool withheld_by_policy(const ToolDef& tool) {
    return withheld_by_policy(
        tool, web_search_cfg::mode(web_search_policy::current()) != web_search_cfg::Mode::Off);
}

} // namespace jibe::tools
