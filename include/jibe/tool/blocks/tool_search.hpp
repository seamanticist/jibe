#pragma once
// Tool block: what a model is told about `tool_search`, as sent. Registered in
// src/tool/tool_loading.cpp, which also decides per request which notes follow
// the description. No logic in this file.

#include <mcp/tools/blocks/block.hpp>

#include <string_view>

namespace jibe::tools::blocks::tool_search {

using ::mcp::tools::blocks::ArgText;

inline constexpr std::string_view kDescription = R"md(Find and load more tools. Many tools are not loaded yet to save context; search by what you want to do (any language, typos are fine), a server name, or select:<exact_name>[,<name>] to load known names. Loaded tools stay available for the rest of the conversation. Search before telling the user a capability is missing.)md";

inline constexpr ArgText kArgs[] = {
    {"query", R"md(What you need, e.g. "decompile a function", "slack", or "select:mcp__gh__list_prs".)md"},
    {"limit", R"md(How many tools to load (default 5, max 20).)md"},
};

// Paragraphs appended to the description. {} = the servers, one "\n- name (N tools): instructions" each.
inline constexpr std::string_view kServers = R"md(Servers with tools to find:{})md";
// Lean profile only. {} = the built-in tools outside the core, comma-separated.
inline constexpr std::string_view kNatives = R"md(Built-in tools you can load with select:<name>: {}.)md";
// {} = the tools whose schema was rejected, one "\n- server/tool: reason" each.
inline constexpr std::string_view kSkipped = R"md(Left out because their input schema is invalid (the server needs fixing):{})md";
// Same, appended to the first plugin tool instead when tool_search is not sent.
inline constexpr std::string_view kSkippedOnPlugin = R"md((jibe: some plugin tools were left out because their input schema is invalid:{}))md";

} // namespace jibe::tools::blocks::tool_search
