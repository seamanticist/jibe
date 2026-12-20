#pragma once
// What is left of the mcp-cpp bridge until 5c.2/5c.3: the file tools' path
// bounds, the gated write, and per-run cleanup of tool state.

#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "jibe/tool/registry.hpp"

namespace jibe::tools {

// The file a file tool acts on, under the call's bounds (mcp-cpp's private-file, mask and root rules until 5c); a `file:A-B` suffix comes back as lines.
struct ToolPath {
    std::filesystem::path path;
    std::size_t line_from = 0;
    std::size_t line_to = 0;
};
enum class PathUse : std::uint8_t { Read, Write };
[[nodiscard]] std::expected<ToolPath, ToolError> tool_path(std::string_view raw, const CallContext& ctx, PathUse use,
                                                           std::string_view tool);

// Write `bytes` to `p` atomically, keeping its mode, through the trust-handoff and own-config gates; "" on success, else why not.
[[nodiscard]] std::string write_file_gated(const std::filesystem::path& p, std::string_view bytes);

// Stop the process sessions an owner left running, once nothing can poll
// them: a `jibe run`'s when it returns. TUI threads keep theirs until jibe exits.
void stop_tool_sessions_of_run(const maya::unlocked&, std::string conversation,
                               std::string reader);
void stop_tool_sessions_of_conversation(const maya::unlocked&, std::string conversation);

} // namespace jibe::tools
