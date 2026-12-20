// SPDX-License-Identifier: MIT
#pragma once
// Tool block: what a model is told about `skill`, as sent.
// Registered in src/tool/skills.cpp. No logic in this file.

#include "jibe/tool/blocks/block.hpp"

#include <string_view>

namespace jibe::tools::blocks::skill {

inline constexpr std::string_view kDescription = R"md(Load the full instructions for a named skill. Call BEFORE attempting a task a skill covers: the catalog only lists names + summaries.)md";

inline constexpr ArgText kArgs[] = {
    {"name", R"md(Exact skill name from the catalog.)md"},
    {"description", R"md(One-line summary shown in the UI. Optional.)md"},
};

} // namespace jibe::tools::blocks::skill
