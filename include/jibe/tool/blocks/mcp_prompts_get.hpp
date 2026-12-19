#pragma once
// Tool block: what a model is told about `mcp__prompts__get`, as sent.
// Registered in src/mcp/bridge.cpp. No logic in this file.

#include <mcp/tools/blocks/block.hpp>

#include <string_view>

namespace jibe::tools::blocks::mcp_prompts_get {

using ::mcp::tools::blocks::ArgText;

inline constexpr std::string_view kDescription = R"md([MCP] Render an MCP prompt template provided by a server. Call with no args (or {"list":true}) to LIST every prompt, its name, and its arguments; call with {"name":"...","arguments":{...}} to render one into ready-to-use messages. Read-only.)md";

inline constexpr ArgText kArgs[] = {
    {"name", R"md(Prompt name to render. Omit to list all prompts.)md"},
    {"arguments", R"md(name→value map for the prompt's template arguments.)md"},
    {"list", R"md(List all available prompts instead of rendering.)md"},
};

} // namespace jibe::tools::blocks::mcp_prompts_get
