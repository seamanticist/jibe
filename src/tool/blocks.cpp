// Compile-time checks over xibe's tool blocks (include/xibe/tool/blocks), by
// the laws mcp-cpp applies to its own (mcp/tools/block_laws.hpp).

#include "xibe/tool/blocks/all.hpp"

#include <mcp/tools/blocks/all.hpp>
#include <mcp/tools/block_laws.hpp>

#include <array>
#include <cstddef>

namespace xibe::tools::blocks {
namespace {

using ::mcp::tools::blocks::laws::args_well_formed;
using ::mcp::tools::blocks::laws::names_no_other_tool;
using ::mcp::tools::blocks::laws::self_contained;
using ::mcp::tools::blocks::laws::sendable;
using ::mcp::tools::blocks::laws::well_formed;

// No xibe tool shares a name with another xibe tool or an mcp-cpp built-in.
constexpr bool names_unique() {
    if (!::mcp::tools::blocks::laws::unique_names(kTools)) return false;
    for (const auto& x : kTools)
        for (const auto& m : ::mcp::tools::blocks::kTools)
            if (x.name == m.name) return false;
    return true;
}

// Every tool a xibe request can carry: mcp-cpp's built-ins and xibe's own.
constexpr auto kCatalogue = [] {
    constexpr auto& m = ::mcp::tools::blocks::kTools;
    std::array<ToolBlock, std::size(m) + std::size(kTools)> all{};
    std::size_t i = 0;
    for (const auto& t : m) all[i++] = t;
    for (const auto& t : kTools) all[i++] = t;
    return all;
}();

// question's nested item texts (questions[], options[]), which kTools does not list.
constexpr bool question_items_self_contained() {
    for (const auto& a : question::kQuestionArgs)
        if (!names_no_other_tool(a.text, "question", question::kQuestionArgs, kCatalogue)) return false;
    for (const auto& a : question::kOptionArgs)
        if (!names_no_other_tool(a.text, "question", question::kOptionArgs, kCatalogue)) return false;
    return true;
}

} // namespace

static_assert(names_unique(), "a xibe tool block shares a tool name");

// R2: a tool text names no other tool, mcp-cpp's or xibe's.
static_assert(self_contained(kTools[0], kCatalogue) && self_contained(kTools[1], kCatalogue)
              && self_contained(kTools[2], kCatalogue) && self_contained(kTools[3], kCatalogue),
              "a xibe tool block names another tool");
static_assert(question_items_self_contained(), "block: question's item texts name another tool");

static_assert(well_formed(question::kDescription, {}), "block: question");
static_assert(args_well_formed(question::kQuestionArgs), "block: question, questions[] items");
static_assert(args_well_formed(question::kOptionArgs), "block: question, options[] items");
static_assert(well_formed(tool_search::kDescription, tool_search::kArgs), "block: tool_search");
static_assert(sendable(tool_search::kServers) && sendable(tool_search::kNatives)
              && sendable(tool_search::kSkipped) && sendable(tool_search::kSkippedOnPlugin),
              "block: tool_search, per-request paragraphs");
static_assert(well_formed(mcp_resources_read::kDescription, mcp_resources_read::kArgs), "block: mcp__resources__read");
static_assert(well_formed(mcp_prompts_get::kDescription, mcp_prompts_get::kArgs), "block: mcp__prompts__get");

} // namespace xibe::tools::blocks
