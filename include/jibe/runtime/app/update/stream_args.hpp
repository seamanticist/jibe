#pragma once
// jibe::app::detail — shared leaf helpers for the streaming-tool-args
// machinery. These are pure functions over (json / std::string / std::span)
// with no Model or reducer dependency; they were previously private to
// stream.cpp but are now used by BOTH the live-preview decoder
// (stream_preview.cpp) and the finalize/salvage path (stream.cpp), so they
// live here to avoid duplication or an ODR clash.
//
// `inline` (not `static`) so the two TUs share one definition — the address
// is irrelevant (nobody takes their pointer) and inlining keeps the hot
// preview path allocation-free.

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "jibe/tool/file/args.hpp"
#include "jibe/tool/spec.hpp"
#include "jibe/tool/util/call_leak.hpp"
#include "jibe/tool/util/partial_json.hpp"

namespace jibe::app::detail {

// Keys models sometimes emit in place of our canonical field name.
//
// These predate the command family below. mcp-cpp's ArgReader has its own
// alias tables now (src/tools/util/arg_reader.cpp), and read/grep/shell tidy
// more shapes there; these lists are jibe's host-side tolerance, used by
// canonify, by salvage_args and by the required-field guard below.
//
// WIDENING ONE OF THESE HAS TWO CONSUMERS, not one. The required-field guard
// only READS the table (an alias satisfies the check and nothing is rewritten),
// but salvage_args CANONIFIES through it -- `pick("old_string", kOldStrAliases)`
// copies the first alias it finds onto the canonical key. That is safe today
// for a reason worth writing down rather than rediscovering: salvage only runs
// on a TRUNCATED stream, ended_inside_string() refuses the mid-string case
// first, and every dispatcher reads both spellings anyway, so the rewrite is a
// no-op in effect. Add an alias whose canonical twin is read literally
// somewhere and that stops being true.
// The file tools' key names are theirs (tool/file/args.hpp): one list, so the
// preview, salvage and guard read a call the way the tool does.
inline constexpr const auto& kPathAliases    = tools::file::kPathKeys;
inline constexpr const auto& kOldStrAliases  = tools::file::kOldKeys;
inline constexpr const auto& kNewStrAliases  = tools::file::kNewKeys;
inline constexpr const auto& kContentAliases = tools::file::kContentKeys;
// Keys models emit for the shell tool's `command` parameter. Laguna S 2.1
// (and models cross-trained on OpenAI-style specs) reliably send `cmd`.
//
// NOT mirrored from mcp-cpp's ArgReader, despite what the comment above says
// about the older lists. ArgReader is a plain keyed reader -- str(key),
// require_str(key), raw(key) -- with no alias table at all. So
// canonification here is not a convenience that duplicates dispatch, it is
// THE mechanism: relax the guard without canonifying and a `cmd`-shaped call
// stops failing loudly and starts reaching a dispatcher that reads `command`,
// finds nothing, and runs an empty string. Guard and canonify ship together
// or not at all.
//
// Kept deliberately SHORT. Every entry is a key whose value we will hand to a
// shell, so a wrong guess does not cost a failed call -- it executes the wrong
// string. `shell` and `run` were dropped for that reason: `shell` as a key on
// a tool NAMED shell is ambiguous rather than a spelling of "the command",
// and `run` is a real jibe subcommand that a model could plausibly send
// meaning something else. Add an alias only with a
// transcript showing a model actually emitting it.
inline constexpr std::string_view kCommandAliases[] = {"command", "cmd",
                                                       "shell_command",
                                                       "script", "cmdline"};
inline constexpr std::string_view kDescriptionKey = "description";

// Hard cap on the live content preview shown during streaming. The widget
// only renders the first ~6 lines of `content` while the model is mid-write;
// re-extracting / re-laying-out a multi-KB body 8x/sec was what made big
// writes "feel" stuck even when bytes were arriving. 4 KiB covers ~50 wide
// lines — far more than the widget shows — and bounds per-tick work.
inline constexpr std::size_t kStreamingPreviewCap = 4 * 1024;

// Try each alias key in turn, returning the first field that sniffs out of the
// raw streaming buffer. `partial` selects the progressive sniffer (tolerates
// an unclosed value) vs the strict one.
[[nodiscard]] inline std::optional<std::string>
sniff_any(const std::string& raw,
          std::span<const std::string_view> keys,
          bool partial) {
    for (auto k : keys) {
        auto v = partial ? jibe::tools::util::sniff_string_progressive(raw, k)
                         : jibe::tools::util::sniff_string(raw, k);
        if (v) return v;
    }
    return std::nullopt;
}

// Rename alias keys to their canonical name IN PLACE in a parsed args
// object: for the first alias of `canon` present in the object (with
// `canon` itself absent), copy the value under `canon`. The original
// entry stays so a model re-reading its own call still finds what it sent.
// Returns true when any rename happened (callers use it to mark_args_dirty).
[[nodiscard]] inline bool canonify_alias_keys(nlohmann::json& args,
                                              std::string_view canon,
                                              std::span<const std::string_view> keys) {
    if (!args.is_object()) return false;
    bool changed = false;
    for (auto k : keys) {
        if (k == canon) continue;
        auto it = args.find(std::string{k});
        if (it == args.end() || !it->is_string()) continue;
        if (args.contains(std::string{canon})) break;   // canonical wins
        args[std::string{canon}] = *it;                 // copy: alias entry stays intact
        changed = true;
    }
    return changed;
}

// Canonify the alias keys the given built-in tool is known to receive into
// their canonical names, in place. Currently covers the `command` family
// (shell / diagnostics / test): Laguna S 2.1 and models
// cross-trained on OpenAI-style specs emit `cmd` for shell.
//
// The tools read a few aliases themselves now (mcp-cpp ArgReader), but the
// card, the permission prompt and the guard read the canonical key, so the
// rename still matters here.
//
// It also unwraps a leaked single-call `recipient_name`/`parameters` wrapper
// addressed to this tool (tool/util/call_leak.hpp), so the card, the guard
// and the executor all see the call the model meant.
//
// Returns true when anything was renamed or unwrapped.
[[nodiscard]] inline bool canonify_tool_args(std::string_view tool_name,
                                             nlohmann::json& args) {
    const bool unwrapped = jibe::tools::util::unwrap_call_wrapper(tool_name, args);
    if (tool_name == "shell" || tool_name == "diagnostics" || tool_name == "test")
        return canonify_alias_keys(args, "command", kCommandAliases) || unwrapped;
    return unwrapped;
}

// Attempt to parse the streaming buffer via the partial-JSON closer. Returns
// an object when the result is a parseable object, otherwise nullopt. Strictly
// more capable than the regex sniffer — handles nested objects
// (edits[].old_text) and escaped quotes — but callers still fall back to the
// sniffer for fields the partial closer can't yet expose (e.g. when the
// current field's value is a partial string that won't close until later).
[[nodiscard]] inline std::optional<nlohmann::json>
try_parse_partial(const std::string& raw) {
    if (raw.empty()) return std::nullopt;
    try {
        auto closed = jibe::tools::util::close_partial_json(raw);
        auto parsed = nlohmann::json::parse(closed, /*cb=*/nullptr,
                                            /*allow_exceptions=*/false);
        if (parsed.is_discarded() || !parsed.is_object()) return std::nullopt;
        return parsed;
    } catch (...) {
        return std::nullopt;
    }
}

// First alias key present as a string in a (partial-parsed) object.
[[nodiscard]] inline std::optional<std::string>
get_string_any(const nlohmann::json& obj,
               std::span<const std::string_view> keys) {
    for (auto k : keys) {
        auto it = obj.find(std::string{k});
        if (it == obj.end()) continue;
        if (it->is_string()) return it->get<std::string>();
    }
    return std::nullopt;
}

// Truncation guard: after the stream parses/salvages tool args, verify the
// minimum fields the target tool actually needs. A common failure mode is the
// wire dropping between `description`'s closing `"` and the
// `"content":` that should follow — close_partial_json then strips the
// dangling `,` and produces a well-formed but content-less object. Running the
// tool on that would silently produce an empty file and the model would retry
// on a cryptic "content required" loop. Returns the name of the first missing
// required field, or {} when all present (or the tool has none / is unknown).
[[nodiscard]] inline std::string_view
missing_required_field(std::string_view tool_name, const nlohmann::json& args) {
    if (!args.is_object()) return "(args)";
    auto is_nonempty_string_any = [&](std::span<const std::string_view> keys) {
        for (auto k : keys) {
            auto it = args.find(std::string{k});
            if (it == args.end() || !it->is_string()) continue;
            if (!it->get_ref<const std::string&>().empty()) return true;
        }
        return false;
    };
    auto is_nonempty_string = [&](std::string_view key) {
        auto it = args.find(std::string{key});
        return it != args.end() && it->is_string()
            && !it->get_ref<const std::string&>().empty();
    };

    // Closed-set dispatch via spec::Kind. Tools not in the catalog
    // (kind_of returns nullopt) get treated as "no required fields" so an
    // unknown future tool isn't blocked by this guard — the runtime
    // dispatcher will reject the unknown name with a typed error first.
    auto kind = tools::spec::kind_of(tool_name);
    if (!kind) return {};

    using K = tools::spec::Kind;
    switch (*kind) {
        // The file tools' own parser decides: a call it accepts passes, and only an argument it
        // names as absent fails here. Its other refusals (a wrong type, an empty item) come from the tool.
        case K::Write: {
            auto r = tools::file::parse_write(args);
            return r ? std::string_view{} : r.error().missing;
        }
        case K::Edit: {
            auto r = tools::file::parse_edit(args);
            return r ? std::string_view{} : r.error().missing;
        }
        case K::Read: {
            auto r = tools::file::parse_read(args);
            return r ? std::string_view{} : r.error().missing;
        }
        case K::Bash:
        case K::Diagnostics: {
            if (is_nonempty_string_any(kCommandAliases)) return {};
            // shell's `stop` ends a job and needs no command.
            if (*kind == K::Bash && args.contains("stop")) return {};
            // shell also runs a command sent as an argv list.
            auto it = args.find("command");
            if (it != args.end() && it->is_array() && !it->empty()) return {};
            return "command";
        }
        case K::Move:
            if (!is_nonempty_string("source")) return "source";
            if (!is_nonempty_string("destination")) return "destination";
            return {};
        case K::Remove:
            if (!is_nonempty_string_any(kPathAliases)) return "path";
            return {};
        case K::Grep:
            // Same spellings the tool reads (mcp-cpp ArgReader's pattern aliases).
            for (const char* k : {"pattern", "query", "q", "regex", "search", "term", "match", "pat"})
                if (is_nonempty_string(k)) return {};
            return "pattern";
        case K::FindDefinition:
            if (!is_nonempty_string("symbol")) return "symbol";
            return {};
        case K::WebFetch:
            if (!is_nonempty_string("url")) return "url";
            return {};
        case K::GitCommit:
            if (!is_nonempty_string("message")) return "message";
            return {};
        case K::GitBlame:
            if (!is_nonempty_string_any(kPathAliases)) return "path";
            return {};
        case K::Remember:
            // remember requires the `text` body. `scope` is optional.
            if (!is_nonempty_string("text")) return "text";
            return {};
        case K::Forget:
            // forget accepts either `id` or `substring` — the tool's own
            // parser surfaces the "need one of" error with a richer message
            // than this guard could, so don't gate here.
            return {};
        case K::Wipe:
            // wipe_memory requires `scope`, but the tool's own parser
            // produces a richer error message than this guard could. Defer
            // the gate to the tool layer; the `confirm` two-step protects
            // against accidental wipes regardless.
            return {};
        case K::Task:
            // task requires a `prompt`/`description` for the subagent.
            if (!is_nonempty_string("prompt")) return "prompt";
            return {};
        case K::Skill:
            // skill requires the `name` of the skill to load.
            if (!is_nonempty_string("name")) return "name";
            return {};
        case K::Glob:
            // Same reasoning: the pattern IS the query, and glob without one
            // has nothing to match. (`path` genuinely defaults to cwd.)
            if (!is_nonempty_string("pattern")) return "pattern";
            return {};
        // `path` is nice-to-have but not strictly required for these:
        // list_dir defaults to cwd, and the git tools validate per-action
        // with richer messages than this guard could produce.
        case K::ListDir:
        case K::GitDiff:
        case K::GitLog:
        case K::GitStatus:
        case K::GitShow:
        case K::GitBranch:   // `name` requirement is action-dependent; the
                             // tool's own parser gives the richer error.
        case K::GitStash:    // action-gated; parser validates per-action.
        case K::GitRebase:   // upstream required only for action=onto.
        case K::GitCherryPick: // commits required only for action=pick.
        case K::Test:
        case K::WebSearch:
        case K::RepoMap:
        case K::Todo:
            return {};
    }
    // No default: — switch is exhaustive over Kind, so a new tool Kind
    // re-triggers -Wswitch here (a build error under -Werror) rather than
    // silently falling through to "no required fields". DESIGN.md rule.
    return {};   // unreachable
}

} // namespace jibe::app::detail
