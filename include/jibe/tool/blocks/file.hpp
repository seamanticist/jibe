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
