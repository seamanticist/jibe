#pragma once
// Every xibe-owned tool block, for audits and the build-time checks in
// src/tool/blocks.cpp. mcp-cpp lists its own in <mcp/tools/blocks/all.hpp>.

#include "xibe/tool/blocks/mcp_prompts_get.hpp"
#include "xibe/tool/blocks/mcp_resources_read.hpp"
#include "xibe/tool/blocks/question.hpp"
#include "xibe/tool/blocks/tool_search.hpp"

namespace xibe::tools::blocks {

using ::mcp::tools::blocks::ToolBlock;

// question's arguments are nested (questions[].options[]); its tables are
// checked on their own in blocks.cpp.
inline constexpr ToolBlock kTools[] = {
    {"question", question::kDescription, {}},
    {"tool_search", tool_search::kDescription, tool_search::kArgs},
    {"mcp__resources__read", mcp_resources_read::kDescription, mcp_resources_read::kArgs},
    {"mcp__prompts__get", mcp_prompts_get::kDescription, mcp_prompts_get::kArgs},
};

} // namespace xibe::tools::blocks
