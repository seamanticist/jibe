#pragma once
// Prefill block: text the model is sent, as sent. Edit the prose here;
// compose.cpp decides when it is sent. No logic in this file. Tool names are
// marked (@name, {?tool}...{:}...{/}); see prefill/tool_mentions.hpp.

#include <string_view>

namespace jibe::prefill::blocks {

// <search-strategy>: search order: text, then shape.
inline constexpr std::string_view kSearchStrategy = R"md(<search-strategy>
  Search with `@shell`: `grep -rn` finds where a TEXT appears (an identifier, a string, an error message). Narrow with a directory and a file pattern before widening; a search that returns hundreds of lines has wasted the turn.
  For a KNOWN symbol, search for it with whole-word matching (`grep -rnw`), then `@read` with `symbol: "name"` to get exactly one function or type's body, so you almost never need line-number math. Let the search NARROW scope, then finish with a targeted `@read`. Never dump whole files when a `file:line` range or a symbol read would do.
</search-strategy>
)md";

} // namespace jibe::prefill::blocks
