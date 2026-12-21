#pragma once
// Prefill block: text the model is sent, as sent. Edit the prose here;
// compose.cpp decides when it is sent. No logic in this file. Tool names are
// marked (@name, {?tool}...{:}...{/}); see prefill/tool_mentions.hpp.

#include <string_view>

namespace jibe::prefill::blocks {

// <shell>: commands for the host shell; native tools over pipes.
inline constexpr std::string_view kShell = R"md(<shell>
  - Use `@shell` to run commands. Each call runs `/bin/sh -c` in a new process at the project root, so write POSIX sh and do not rely on a `cd` or a variable from an earlier call. Explain destructive commands before running them.
  - Bound every search and listing yourself (a directory, a file filter, `| head -50`) so one call never floods the context. <toolbelt> names the programs installed for searching and transforming.
  - To look inside a file, use `@read` rather than shell idioms:
      `cat f`             -> `@read` with the path (a file over 32 KB returns its outline)
      `sed -n '10,40p' f` -> `@read` with start_line: 10, end_line: 40
      `grep -A 30 'fn foo' f` -> `@read` with `symbol: "foo"` for one function's body
  - Independent commands go in separate calls in one turn: they run in parallel and each gets its own card.
</shell>
)md";

} // namespace jibe::prefill::blocks
