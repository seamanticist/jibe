// SPDX-License-Identifier: MIT
#pragma once
// The write tool: creates a file or replaces it whole. Replacing needs the
// agent to have seen the current content (file/seen.hpp). Text in blocks/file.hpp.

#include "jibe/tool/registry.hpp"

#include <string_view>

namespace jibe::tools::file {

inline constexpr std::string_view kWriteName = "write";

[[nodiscard]] const ToolDef& write_def();

}  // namespace jibe::tools::file
