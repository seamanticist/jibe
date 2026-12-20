// Compile-time checks over jibe's tool blocks (include/jibe/tool/blocks), by
// the laws in jibe/tool/block_laws.hpp.

#include "jibe/tool/blocks/all.hpp"
#include "jibe/tool/block_laws.hpp"

#include <mcp/tools/blocks/all.hpp>

#include <array>
#include <cstddef>
#include <iterator>
#include <string_view>
#include <utility>

namespace jibe::tools::blocks {
namespace {

using laws::args_well_formed;
using laws::names_no_other_tool;
using laws::sendable;

// mcp-cpp built-ins jibe no longer serves: its own shell, file, web, task and skill tools replace them.
constexpr std::string_view kReplaced[] = {"shell", "process_start", "process_poll", "process_stop",
                                          "read", "edit", "write", "web_fetch", "web_search",
                                          "task", "skill"};
constexpr bool replaced(std::string_view name) {
    for (auto r : kReplaced) if (r == name) return true;
    return false;
}
constexpr std::size_t kServedFromMcp = [] {
    std::size_t n = 0;
    for (const auto& m : ::mcp::tools::blocks::kTools) n += replaced(m.name) ? 0 : 1;
    return n;
}();

// No jibe tool shares a name with another jibe tool or a served mcp-cpp built-in.
constexpr bool names_unique() {
    if (!laws::unique_names(kTools)) return false;
    for (const auto& x : kTools)
        for (const auto& m : ::mcp::tools::blocks::kTools)
            if (x.name == m.name && !replaced(m.name)) return false;
    return true;
}

// Every tool a jibe request can carry: mcp-cpp's built-ins and jibe's own.
// mcp-cpp's enter without their arguments; the laws read a catalogue's names only.
constexpr auto kCatalogue = [] {
    constexpr auto& m = ::mcp::tools::blocks::kTools;
    std::array<ToolBlock, kServedFromMcp + std::size(kTools)> all{};
    std::size_t i = 0;
    for (const auto& t : m)
        if (!replaced(t.name)) all[i++] = ToolBlock{t.name, t.description, {}};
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

static_assert(names_unique(), "a jibe tool block shares a tool name");

// Every entry of kTools is well formed and names no other tool, mcp-cpp's or
// jibe's: a block added there is checked with no other edit. A failure names
// Lawful<i>, the index into kTools.
template <std::size_t I>
struct Lawful {
    static_assert(laws::lawful(kTools[I], kCatalogue),
                  "a jibe tool block breaks a law (see Lawful<i>: kTools[i])");
    static constexpr bool value = true;
};
template <std::size_t... I>
constexpr bool all_lawful(std::index_sequence<I...>) { return (Lawful<I>::value && ...); }
static_assert(all_lawful(std::make_index_sequence<std::size(kTools)>{}));

static_assert(question_items_self_contained(), "block: question's item texts name another tool");
static_assert(args_well_formed(question::kQuestionArgs), "block: question, questions[] items");
static_assert(args_well_formed(question::kOptionArgs), "block: question, options[] items");
static_assert(sendable(tool_search::kServers) && sendable(tool_search::kNatives)
              && sendable(tool_search::kSkipped) && sendable(tool_search::kSkippedOnPlugin),
              "block: tool_search, per-request paragraphs");
// The paragraphs' fixed words name no tool; kNatives' slot names on-demand
// built-ins per request, the one list a tool text carries (computed from reach).
static_assert(names_no_other_tool(tool_search::kServers, "tool_search", tool_search::kArgs, kCatalogue)
              && names_no_other_tool(tool_search::kNatives, "tool_search", tool_search::kArgs, kCatalogue)
              && names_no_other_tool(tool_search::kSkipped, "tool_search", tool_search::kArgs, kCatalogue)
              && names_no_other_tool(tool_search::kSkippedOnPlugin, "tool_search", tool_search::kArgs, kCatalogue),
              "block: tool_search, per-request paragraphs name another tool");

} // namespace jibe::tools::blocks
