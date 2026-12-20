#pragma once
// Prefill block: text the model is sent, as sent. Edit the prose here;
// compose.cpp decides when it is sent. No logic in this file. Tool names are
// marked (@name, {?tool}...{:}...{/}); see prefill/tool_mentions.hpp.

#include <string_view>

namespace jibe::prefill::blocks {

// <big-codebases>: repo_map first, then go direct.
inline constexpr std::string_view kBigCodebases = R"md(<big-codebases>
  In a large or unfamiliar repository, map the layout first with cheap listings and searches (`git ls-files`, `find -name`, `grep -rl`), then go DIRECT: `@read` the outline of the files they surfaced and the specific line ranges you need, instead of paging whole files.
</big-codebases>
)md";

} // namespace jibe::prefill::blocks
