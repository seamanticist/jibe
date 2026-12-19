#pragma once
// Tool block: what a model is told about `mcp__resources__read`, as sent.
// Registered in src/mcp/bridge.cpp. No logic in this file.

#include <mcp/tools/blocks/block.hpp>

#include <string_view>

namespace jibe::tools::blocks::mcp_resources_read {

using ::mcp::tools::blocks::ArgText;

inline constexpr std::string_view kDescription = R"md([MCP] Read the contents of an MCP resource by URI. Resources are server-provided documents/data (files, DB rows, API docs). Call with no args (or {"list":true}) to LIST every available resource and its URI; call with {"uri":"..."} to read one. Read-only.)md";

inline constexpr ArgText kArgs[] = {
    {"uri", R"md(Resource URI to read. Omit to list all resources.)md"},
    {"list", R"md(List all available resources instead of reading.)md"},
};

} // namespace jibe::tools::blocks::mcp_resources_read
