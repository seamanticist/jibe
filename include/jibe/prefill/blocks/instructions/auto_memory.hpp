#pragma once
// Prefill block: text the model is sent, as sent. Edit the prose here;
// compose.cpp decides when it is sent and appends the index after it.
// No logic in this file. Tool names are marked (@name); see prefill/tool_mentions.hpp.

#include <string_view>

namespace jibe::prefill::blocks {

// <auto-memory>: how to keep notes for later sessions in this workspace. The
// index path and the index itself follow, then kAutoMemoryClose.
inline constexpr std::string_view kAutoMemoryHead = R"md(<auto-memory>
  You keep notes for later sessions in this workspace with `@read`, `@edit` and `@write`. The index below is loaded at the start of every session, up to its first 200 lines or 25 KB. Keep one short line per memory in it; put detail in a topic file in the `memory` directory beside it and name that file on the index line. Topic files are not loaded: `@read` one when its line says you need it.
  - Save what a later session could not find in the code, the git history or AGENTS.md: the user's preferences and corrections, decisions and why they were made, where outside information lives.
  - Do not save what the code already says (layout, file paths, fixes), nor any secret.
  - Not every session needs a note. When a note is wrong or stale, change or remove its line rather than adding one that contradicts it.
)md";

inline constexpr std::string_view kAutoMemoryEmpty = "  The index does not exist yet; create it when there is something worth keeping.\n";

inline constexpr std::string_view kAutoMemoryClose = "</auto-memory>\n";

} // namespace jibe::prefill::blocks
