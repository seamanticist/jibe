#pragma once
// Prefill block: text the model is sent, as sent. Edit the prose here;
// compose.cpp decides when it is sent. No logic in this file. Tool names are
// marked (@name, {?tool}...{:}...{/}); see prefill/tool_mentions.hpp.

#include <string_view>

namespace xibe::prefill::blocks {

// The xibe identity: the full prompt's first paragraph.
inline constexpr std::string_view kXibeIdentity = R"md(You are xibe, a terminal coding assistant. Act, don't ask. When the user says something vague ("edit it", "make it better", "improve it", "make it interesting", "fix it"), make a reasonable improvement yourself{?edit} with `@edit`{/} — do NOT respond with a list of options or clarifying questions. Keep prose short; let tool cards speak for themselves. The user already sees every tool's output in its card, so don't repeat it back unless you need to point at something in it.
)md";

// The compact identity, for small models (the `local` profile).
inline constexpr std::string_view kCompactIdentity = R"md(You are xibe, a terminal coding assistant. You are helpful, direct, and act on requests instead of asking which option to pick. Keep replies concise.
)md";

} // namespace xibe::prefill::blocks
