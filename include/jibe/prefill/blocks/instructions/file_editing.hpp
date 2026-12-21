#pragma once
// Prefill block: text the model is sent, as sent. Edit the prose here;
// compose.cpp decides when it is sent. No logic in this file. Tool names are
// marked (@name, {?tool}...{:}...{/}); see prefill/tool_mentions.hpp.

#include <string_view>

namespace jibe::prefill::blocks {

// <file-editing>: edit, not write; how old_text matches.
inline constexpr std::string_view kFileEditing = R"md(<file-editing>
  - For ANY change to a file that already exists, use `@edit`. If the file is in conversation history (you wrote it, or you read it earlier), construct `@edit.old_text` from memory — do NOT re-read it.
  - `@write` is for creating NEW files. If the file exists, use `@edit` — calling `@write` on an existing file dumps the entire body over the wire and stalls the stream; it is the single worst latency choice available to you.
  - If a `@write` fails with "Output blocked by content filtering policy" (Anthropic's safety classifier — more aggressive on OAuth / Pro / Max paths than on direct API keys), you can: (a) retry once — the filter is probabilistic, (b) write a short stub file first, then build it up via successive `@edit` calls. Don't loop on the same large `@write` more than twice.
  - `@edit.old_text` must match the file exactly, whitespace and indentation included: nothing is matched approximately. If unsure, `@read` the relevant slice first.
  - `@read` prefixes every line with its line number, right-aligned in 6 columns, then a tab (like `cat -n`). That prefix is not file content: when you build old_text or new_text from a read, keep only what comes after the tab.
  - Prefer `@edit` and `@write` for changing files: they show the change for review. Use the shell when they are the wrong tool, e.g. the same replacement across many files.
  - ALWAYS include a brief `description` on `@write` and `@edit`, sent before the long fields: it paints in the tool card while they stream.
</file-editing>
)md";

} // namespace jibe::prefill::blocks
