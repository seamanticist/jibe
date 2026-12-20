#pragma once
// mcp_tools_bridge — adapts mcp-cpp's batteries-included toolset
// (mcp::tools::make_provider) back into jibe's native ToolDef surface.
//
//   The Tier-1 tool *implementations* now live in mcp-cpp (read/write/edit/
//   list_dir, bash, grep/glob/find_definition, diagnostics, git_*, web_*).
//   jibe consumes them through a cap::CapabilityProvider and re-wraps each
//   advertised tool as a ToolDef whose execute() closure dispatches into the
//   provider and reads the typed effects + FileChange off each Result back
//   into jibe's ToolOutput. The diff-review UI, changes-strip, and
//   permission policy keep seeing exactly the types they always did.
//
//   Host-coupled tools (remember/forget/wipe, todo, skill, task)
//   are SHELLS owned by mcp-cpp; jibe injects their backends via
//   HostServices adapters built here.

#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "jibe/tool/registry.hpp"
#include "jibe/tool/host_call.hpp"

namespace jibe::tools {

// Build the jibe-facing ToolDef list from the mcp-cpp provider. Called
// once by build_registry(). Constructs the HostServices adapters (memory/
// todo/skill/subagent/http), spins up make_provider(), keeps the
// provider alive for the process lifetime (its handlers are captured in the
// returned ToolDef::execute closures), and returns one ToolDef per advertised
// tool. Tool order follows the provider's list() order.
[[nodiscard]] std::vector<ToolDef> build_mcp_tool_defs();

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
// them: a subagent run's when it returns, an ACP session's when it closes.
// TUI threads keep theirs until jibe exits.
void stop_tool_sessions_of_run(const maya::unlocked&, std::string conversation,
                               std::string reader);
void stop_tool_sessions_of_conversation(const maya::unlocked&, std::string conversation);

} // namespace jibe::tools
