// SPDX-License-Identifier: MIT
#pragma once
// jibe::tools::blocks::text_of - a tool's .cpp names an argument's text by key.
// Beside blocks/, not in it: blocks/ holds text and plain data only.

#include "jibe/tool/blocks/block.hpp"

#include <exception>
#include <span>
#include <string_view>

namespace jibe::tools::blocks {

// The entry for `key`. Evaluated at compile time: a key the block does not
// list reaches std::terminate, which no constant expression may call.
[[nodiscard]] consteval ArgText text_of(std::span<const ArgText> args, std::string_view key) {
    for (const auto& a : args)
        if (a.key == key) return a;
    std::terminate();
}

} // namespace jibe::tools::blocks
