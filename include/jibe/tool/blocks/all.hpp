#pragma once
// Every jibe-owned tool block, for audits and the build-time checks in
// src/tool/blocks.cpp. mcp-cpp lists its own in <mcp/tools/blocks/all.hpp>.

#include "jibe/tool/blocks/mcp_prompts_get.hpp"
#include "jibe/tool/blocks/mcp_resources_read.hpp"
#include "jibe/tool/blocks/question.hpp"
#include "jibe/tool/blocks/tool_search.hpp"

namespace jibe::tools::blocks {

using ::mcp::tools::blocks::ToolBlock;

// question's arguments are nested (questions[].options[]); its tables are
// checked on their own in blocks.cpp.
inline constexpr ToolBlock kTools[] = {
    {"question", question::kDescription, {}},
    {"tool_search", tool_search::kDescription, tool_search::kArgs},
    {"mcp__resources__read", mcp_resources_read::kDescription, mcp_resources_read::kArgs},
    {"mcp__prompts__get", mcp_prompts_get::kDescription, mcp_prompts_get::kArgs},
};

} // namespace jibe::tools::blocks
