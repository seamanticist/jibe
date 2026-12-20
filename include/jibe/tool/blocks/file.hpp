// SPDX-License-Identifier: MIT
#pragma once
// Tool block: what a model is told about `read`, as sent (arm H of
// .research/files/bench). Registered in src/tool/file/read.cpp. No logic in this file.

#include "jibe/tool/blocks/block.hpp"

#include <string_view>

namespace jibe::tools::blocks::read {

inline constexpr std::string_view kDescription = R"md(Reads a text file and returns its lines. Each line is prefixed with its line number and a tab; the prefix is not part of the file. Without a range it returns the whole file, up to 2000 lines or 60 KB; a file over 32 KB returns an outline instead: its definitions with line numbers. start_line and end_line (1-based, inclusive) select a part; `symbol` returns one definition by name. An image file (PNG, JPEG, GIF, WebP) is returned as an image.)md";

inline constexpr ArgText kArgs[] = {
    {"path", R"md(File path, absolute or relative to the workspace.)md"},
    {"start_line", R"md(First line to return (1-based).)md"},
    {"end_line", R"md(Last line to return (inclusive).)md"},
    {"symbol", R"md(Name of a function, method or class: returns its whole definition.)md"},
    {"description", R"md(A few words on why, shown to the user, e.g. "Read the parser".)md"},
};

} // namespace jibe::tools::blocks::read

namespace jibe::tools::blocks::edit {

inline constexpr std::string_view kDescription = R"md(Edits a text file by replacing text. Each item in `edits` replaces `old_text` with `new_text`. old_text must match the file exactly, including indentation, and occur once unless replace_all is true. To insert, include a neighbouring line in old_text and repeat it in new_text. If any edit fails, nothing is written and the result says which one failed and shows the file's closest lines.)md";

// `edits` is a list of items; old_text, new_text and replace_all describe one item.
inline constexpr ArgText kArgs[] = {
    {"path", R"md(File path, absolute or relative to the workspace.)md"},
    {"edits", R"md(Edits, applied in order.)md"},
    {"old_text", R"md(Text to replace, copied from the file without line-number prefixes.)md"},
    {"new_text", R"md(Replacement text.)md"},
    {"replace_all", R"md(Replace every occurrence instead of exactly one.)md"},
    {"description", R"md(A few words on the change, shown to the user, e.g. "Fix the off-by-one".)md"},
};

} // namespace jibe::tools::blocks::edit

namespace jibe::tools::blocks::write {

inline constexpr std::string_view kDescription = R"md(Creates a file, or replaces all of its content; missing parent directories are created. Replacing an existing file needs its current content to be in this conversation already; otherwise the call is refused and shows the start of the file.)md";

inline constexpr ArgText kArgs[] = {
    {"path", R"md(File path, absolute or relative to the workspace.)md"},
    {"content", R"md(The whole new content.)md"},
    {"description", R"md(A few words on the file, shown to the user, e.g. "Add the test fixture".)md"},
};

} // namespace jibe::tools::blocks::write
