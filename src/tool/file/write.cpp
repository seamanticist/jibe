// SPDX-License-Identifier: MIT
// The write tool: see the header.

#include "jibe/tool/file/write.hpp"

#include "jibe/diff/diff.hpp"
#include "jibe/tool/block_lookup.hpp"
#include "jibe/tool/blocks/file.hpp"
#include "jibe/tool/file/args.hpp"
#include "jibe/tool/file/match.hpp"    // crlf, to_crlf
#include "jibe/tool/file/output.hpp"
#include "jibe/tool/file/read.hpp"     // kHoldAtMost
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
namespace blk = blocks::write;
using json = nlohmann::json;

/// Lines of the current file a refused replace shows.
inline constexpr std::size_t kRefusalHead = 10;

consteval std::string_view arg_text(std::string_view key) {
    return blocks::text_of(blk::kArgs, key).text;
}

// A replace keeps the file's conventions: a CRLF file stays CRLF and a BOM stays, so the diff is the change.
std::string in_conventions_of(std::string_view original, std::string_view content) {
    std::string out = crlf(original) ? to_crlf(content) : std::string{content};
    if (original.starts_with(kBom) && !out.starts_with(kBom)) out.insert(0, kBom);
    return out;
}

std::string head_of(std::string_view text) {
    std::size_t at = 0;
    for (std::size_t n = 0; n < kRefusalHead && at < text.size(); ++n) {
        const std::size_t nl = text.find('\n', at);
        at = nl == std::string_view::npos ? text.size() : nl + 1;
    }
    std::string out{text.substr(0, at)};
    if (!out.empty() && out.back() != '\n') out += '\n';
    return out;
}

ExecResult run(const maya::unlocked& cap, const WriteArgs& a, const CallContext& ctx) {
    auto target = tool_path(a.path, ctx, PathUse::Write, kWriteName);
    if (!target) return std::unexpected(std::move(target.error()));
    const fs::path& p = target->path;
    const std::string_view shown = a.path;
    if (auto v = util::handoff::check(p.string(), kWriteName); !v.allowed)
        return std::unexpected(ToolError::denied(std::move(v.reason)));
    if (a.content.size() > kHoldAtMost)
        return std::unexpected(ToolError::too_large("the content is " + kib(a.content.size()) + "; write at most "
                                                    + kib(kHoldAtMost) + " at once."));

    const auto st = status_of(p, shown);
    if (!st) return std::unexpected(st.error());
    const bool exists = fs::exists(*st);
    if (exists && !fs::is_regular_file(*st))
        return std::unexpected(ToolError::not_a_file(std::string{shown} + " exists and is not a regular file"));
    std::error_code ec;
    if (const auto parent = p.parent_path(); fs::exists(parent, ec) && !fs::is_directory(parent, ec))
        return std::unexpected(ToolError::not_a_directory(parent.string() + " exists and is not a directory"));

    std::string original;
    std::string content = a.content;
    // Over kHoldAtMost the file cannot be compared with what the agent saw (no read held it): replaced unchecked.
    ec.clear();
    const std::uintmax_t size = exists ? fs::file_size(p, ec) : 0;
    if (ec) return std::unexpected(ToolError::io("cannot read " + std::string{shown} + ": " + ec.message()));
    const bool compared = exists && size <= kHoldAtMost;
    if (compared) {
        auto bytes = read_bounded(p, shown, kHoldAtMost);
        if (!bytes) return std::unexpected(std::move(bytes.error()));
        original = *std::move(bytes);
        const auto seen = seen_hash(cap, ctx, p);
        if (!seen || *seen != content_hash(original))
            return std::unexpected(ToolError::denied(
                std::string{shown} + " exists (" + decimal(line_count(original)) + " lines) and you have not seen "
                "its current content; read it first. It starts:\n" + head_of(original)));
        content = in_conventions_of(original, content);
        if (content == original) return text_output("No change: " + std::string{shown} + " already has this content.");
    }
    if (auto err = write_file_gated(p, content); !err.empty())
        return std::unexpected(ToolError::io("cannot write " + std::string{shown} + ": " + err));
    mark_seen(cap, ctx, p, content);

    const std::string lines = decimal(line_count(content)) + " lines)";
    ToolOutput out = text_output(!exists   ? "Created " + std::string{shown} + " (" + lines + "."
                                 : compared ? "Replaced " + std::string{shown} + " (" + decimal(line_count(original)) + " -> " + lines + "."
                                            : "Replaced " + std::string{shown} + " (now " + lines + ".");
    out.change = diff::compute(p.string(), original, content);
    out.text += memory::note_after_write(p, content);
    return out;
}

}  // namespace

const ToolDef& write_def() {
    static const ToolDef d = native_def(
        kWriteName, blk::kDescription,
        {
            {"type", "object"},
            {"properties", {
                {"path", {{"type", "string"}, {"description", arg_text("path")}}},
                {"content", {{"type", "string"}, {"description", arg_text("content")}}},
                {"description", {{"type", "string"}, {"description", arg_text("description")}}},
            }},
            {"required", {"path", "content"}},
        },
        [](const maya::unlocked& cap, const json& args, const CallContext& ctx) -> ExecResult {
            auto a = parse_write(args);
            if (!a) return std::unexpected(tool_error(std::move(a.error())));
            return run(cap, a->args, ctx);
        });
    return d;
}

}  // namespace jibe::tools::file
