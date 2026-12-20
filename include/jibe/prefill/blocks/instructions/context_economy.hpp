#pragma once
// Prefill block: text the model is sent, as sent. Edit the prose here;
// compose.cpp decides when it is sent. No logic in this file. Tool names are
// marked (@name, {?tool}...{:}...{/}); see prefill/tool_mentions.hpp.

#include <string_view>

namespace jibe::prefill::blocks {

// <context-economy>: small reads, the cache, spilled output.
inline constexpr std::string_view kContextEconomy = R"md(<context-economy>
  Every byte you ingest stays in context for the rest of the session and pushes the conversation toward auto-compaction. Be deliberate:
  - `@read` without a range returns the whole file, or its outline when it is over 32 KB. Read the slice you need with start_line/end_line or `symbol`, and don't re-read a file you already have unless it changed.
  - Search before you read: a `grep -rn` hit gives the file and line to read.
  - `@shell` shows the start and end of long output and keeps all of it in a file named in the result. For the middle, `@read` that file with start_line/end_line; don't re-run the command.
{?web_fetch}  - `@web_fetch` returns a page once; for a long page, keep what you need from it instead of fetching the same URL again within a turn.
{/}  - Don't ask for output you don't need. `ls -laR` of a deep tree, a 50 K-line build log, or `find . -type f` in node_modules will land in your context as one big tool result and shorten the session for everyone.
  - Old tool results FADE: once a result is more than a handful of tool calls back, only a ~2 KB head+tail of it stays on the wire (errors and recent results stay full). So when a large output tells you something you'll need later, act on it or note the key fact NOW rather than assuming you can re-scroll the full dump ten calls from now.
</context-economy>
)md";

} // namespace jibe::prefill::blocks
