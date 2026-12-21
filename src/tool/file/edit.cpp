// SPDX-License-Identifier: MIT
// The edit tool: see the header.

#include "jibe/tool/file/edit.hpp"

#include "jibe/diff/diff.hpp"
#include "jibe/tool/block_lookup.hpp"
#include "jibe/tool/blocks/file.hpp"
#include "jibe/tool/file/args.hpp"
#include "jibe/tool/file/match.hpp"
#include "jibe/tool/file/output.hpp"
#include "jibe/tool/file/read.hpp"   // kHoldAtMost
#include "jibe/tool/file/seen.hpp"
#include "jibe/tool/file/paths.hpp"
#include "jibe/tool/memory.hpp"
#include "jibe/tool/util/handoff_gate.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>

namespace jibe::tools::file {
namespace {

namespace fs = std::filesystem;
namespace blk = blocks::edit;
using json = nlohmann::json;

/// The diff in a result: arm H's shape (.research/files/bench): 2 lines of context, no file header, at most this many bytes.
inline constexpr int kDiffContext = 2;
inline constexpr std::size_t kDiffBytes = 4000;

consteval std::string_view arg_text(std::string_view key) {
    return blocks::text_of(blk::kArgs, key).text;
}

std::string plural(std::size_t n, std::string_view one) {
    return decimal(n) + " " + std::string{one} + (n == 1 ? "" : "s");
}

// The hunks, cut at a line boundary past kDiffBytes; the file has the whole change.
std::string shown_diff(const FileChange& c) {
    std::string d = diff::render_hunks(c);
    if (!d.empty() && d.back() != '\n') d += '\n';
    if (d.size() <= kDiffBytes) return d;
    std::size_t cut = d.rfind('\n', kDiffBytes);
    cut = cut == std::string::npos ? 0 : cut + 1;
    std::size_t rest = 0;
    for (std::size_t i = cut; i < d.size(); ++i) rest += d[i] == '\n';
    d.resize(cut);
    d += "[diff cut: " + plural(rest, "more line") + "; the edits were applied in full]\n";
    return d;
}

// Per edit, how it matched. `exact` first is what lets the wire fold the diff's changed lines (wire_supersede.hpp).
std::string match_report(const Applied& a) {
    std::string out = "\n\nMatch:";
    for (std::size_t k = 0; k < a.how.size(); ++k) {
        out += "\n  edits[" + decimal(k) + "]: ";
        switch (a.how[k]) {
            case How::Exact:      out += "exact (" + plural(a.count[k], "replacement") + ")"; break;
            case How::Unchanged:  out += "exact (new_text is the same text; nothing to change)"; break;
            case How::Unnumbered: out += "found once read's line numbers were taken off (" + plural(a.count[k], "replacement") + ")"; break;
        }
    }
    return out;
}

ExecResult run(const maya::unlocked& cap, const EditArgs& a, const CallContext& ctx) {
    auto target = tool_path(a.path, ctx, PathUse::Write, kEditName);
    if (!target) return std::unexpected(std::move(target.error()));
    const fs::path& p = target->path;
    const std::string_view shown = a.path;
    if (auto v = util::handoff::check(p.string(), kEditName); !v.allowed)
        return std::unexpected(ToolError::denied(std::move(v.reason)));

    const auto st = status_of(p, shown);
    if (!st) return std::unexpected(st.error());
    if (!fs::exists(*st)) return std::unexpected(missing_file(p, shown));
    if (!fs::is_regular_file(*st)) return std::unexpected(ToolError::not_a_file(std::string{shown} + " is not a regular file"));
    auto bytes = read_bounded(p, shown, kHoldAtMost);
    if (!bytes) return std::unexpected(std::move(bytes.error()));
    const std::string& original = *bytes;
    if (original.find('\0') != std::string::npos)
        return std::unexpected(ToolError::binary(std::string{shown} + " is a binary file, not text."));

    // A leading BOM is no part of any old_text: matched without it, kept on write.
    const bool bom = std::string_view{original}.starts_with(kBom);
    auto applied = apply_edits(without_bom(original), a.edits);
    if (!applied) {
        Failure f = std::move(applied.error());
        // read showed these bytes as U+FFFD, so an old_text copied from it cannot match them.
        if (f.kind == Failure::Kind::NoMatch && !util::is_valid_utf8(original)) f.text += "\n" + std::string{kNotUtf8Note};
        return std::unexpected(tool_error(std::move(f)));
    }
    const std::string after = (bom ? std::string{kBom} : std::string{}) + applied->text;

    const auto seen = seen_hash(cap, ctx, p);
    const bool stale = seen && *seen != content_hash(original);
    std::string text;
    if (after == original) {
        text = "No change to " + std::string{shown} + ": every edit's new_text equals its old_text." + match_report(*applied);
        mark_seen(cap, ctx, p, original);
        return text_output(text);
    }
    if (auto err = write_file_gated(p, after); !err.empty())
        return std::unexpected(ToolError::io("cannot write " + std::string{shown} + ": " + err));
    mark_seen(cap, ctx, p, after);

    FileChange change = diff::compute(p.string(), original, after, kDiffContext);
    // The model's copy leaves out the BOM, as read does, so no later old_text copies it from the diff.
    const std::string shown_hunks =
        bom ? shown_diff(diff::compute(p.string(), std::string{without_bom(original)}, applied->text, kDiffContext))
            : shown_diff(change);
    text = "Edited " + std::string{shown} + " (" + std::to_string(change.added) + "+ " + std::to_string(change.removed)
           + "-): " + plural(a.edits.size(), "edit") + " applied.";
    if (stale) text += " Note: the file had changed since you last saw it; the edits matched its current content.";
    text += "\n\n```diff\n" + shown_hunks + "```" + match_report(*applied);
    text += memory::note_after_write(p, after);
    ToolOutput out = text_output(text);
    out.change = std::move(change);
    return out;
}

}  // namespace

const ToolDef& edit_def() {
    static const ToolDef d = native_def(
        kEditName, blk::kDescription,
        {
            {"type", "object"},
            {"properties", {
                {"path", {{"type", "string"}, {"description", arg_text("path")}}},
                {"edits", {
                    {"type", "array"},
                    {"description", arg_text("edits")},
                    {"items", {
                        {"type", "object"},
                        {"properties", {
                            {"old_text", {{"type", "string"}, {"description", arg_text("old_text")}}},
                            {"new_text", {{"type", "string"}, {"description", arg_text("new_text")}}},
                            {"replace_all", {{"type", "boolean"}, {"description", arg_text("replace_all")}}},
                        }},
                        {"required", {"old_text", "new_text"}},
                    }},
                }},
                {"description", {{"type", "string"}, {"description", arg_text("description")}}},
            }},
            {"required", {"path", "edits"}},
        },
        [](const maya::unlocked& cap, const json& args, const CallContext& ctx) -> ExecResult {
            auto a = parse_edit(args);
            if (!a) return std::unexpected(tool_error(std::move(a.error())));
            return run(cap, a->args, ctx);
        });
    return d;
}

}  // namespace jibe::tools::file
