// SPDX-License-Identifier: MIT
#pragma once
// Why a file tool call was refused, from the pure core (no I/O). The tools map
// it onto ToolError; the core stays free of the registry.

#include <cstdint>
#include <string>
#include <string_view>

namespace jibe::tools::file {

struct Failure {
    enum class Kind : std::uint8_t { InvalidArgs, NoMatch, Ambiguous };
    Kind kind = Kind::InvalidArgs;
    std::string text;
    std::string_view missing{};   ///< the required argument that did not arrive (a cut-off stream looks like this); empty otherwise
    friend constexpr bool operator==(const Failure&, const Failure&) = default;
};

}  // namespace jibe::tools::file
