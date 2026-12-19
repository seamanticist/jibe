// SPDX-License-Identifier: MIT
#pragma once
// jibe::tools::blocks - what a model is told about each tool, as sent: one
// header per tool in blocks/, holding its description and the text of each
// argument. Edit the prose there. The tool's .cpp keeps the argument's type,
// limits and decoding, and names its text by key (text_of,
// jibe/tool/block_lookup.hpp), so a key the block does not list fails the
// build. blocks/all.hpp lists every block. blocks/ holds text and plain data
// only.

#include <span>
#include <string_view>

namespace jibe::tools::blocks {

// One argument's key and what the model is told about it. Empty text sends
// no description.
struct ArgText {
    std::string_view key;
    std::string_view text;
};

// One tool's block, as blocks/all.hpp lists it.
struct ToolBlock {
    std::string_view name;
    std::string_view description;
    std::span<const ArgText> args;
};

} // namespace jibe::tools::blocks
