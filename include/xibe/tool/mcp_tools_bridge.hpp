#pragma once
// mcp_tools_bridge — adapts mcp-cpp's batteries-included toolset
// (mcp::tools::make_provider) back into xibe's native ToolDef surface.
//
//   The Tier-1 tool *implementations* now live in mcp-cpp (read/write/edit/
//   list_dir, bash, grep/glob/find_definition, diagnostics, git_*, web_*).
//   xibe consumes them through a cap::CapabilityProvider and re-wraps each
//   advertised tool as a ToolDef whose execute() closure dispatches into the
//   provider and reads the typed effects + FileChange off each Result back
//   into xibe's ToolOutput. The diff-review UI, changes-strip, and
//   permission policy keep seeing exactly the types they always did.
//
//   Host-coupled tools (remember/forget/wipe, todo, skill, search_docs, task)
//   are SHELLS owned by mcp-cpp; xibe injects their backends via
//   HostServices adapters built here.

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "xibe/tool/registry.hpp"
#include "xibe/tool/host_call.hpp"

namespace xibe::tools {

// Build the xibe-facing ToolDef list from the mcp-cpp provider. Called
// once by build_registry(). Constructs the HostServices adapters (memory/
// todo/skill/retriever/subagent/http), spins up make_provider(), keeps the
// provider alive for the process lifetime (its handlers are captured in the
// returned ToolDef::execute closures), and returns one ToolDef per advertised
// tool. Tool order follows the provider's list() order.
[[nodiscard]] std::vector<ToolDef> build_mcp_tool_defs();

// Stop the process sessions an owner left running, once nothing can poll
// them: a subagent run's when it returns, an ACP session's when it closes.
// TUI threads keep theirs until xibe exits.
void stop_tool_sessions_of_run(const maya::unlocked&, std::string conversation,
                               std::string reader);
void stop_tool_sessions_of_conversation(const maya::unlocked&, std::string conversation);

} // namespace xibe::tools
