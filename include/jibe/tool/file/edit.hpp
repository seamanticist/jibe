// SPDX-License-Identifier: MIT
#pragma once
// The edit tool: exact replacements in one file, all or none (file/match.hpp),
// written atomically through the trust-handoff gate. Text in blocks/file.hpp.

#include "jibe/tool/registry.hpp"

#include <string_view>

namespace jibe::tools::file {

inline constexpr std::string_view kEditName = "edit";

[[nodiscard]] const ToolDef& edit_def();

}  // namespace jibe::tools::file
