#pragma once
// Every jibe-owned tool block, for audits and the build-time checks in
// src/tool/blocks.cpp.

#include "jibe/tool/blocks/block.hpp"
#include "jibe/tool/blocks/file.hpp"
#include "jibe/tool/blocks/question.hpp"
#include "jibe/tool/blocks/shell.hpp"
#include "jibe/tool/blocks/skill.hpp"
#include "jibe/tool/blocks/web.hpp"

namespace jibe::tools::blocks {

// question's arguments are nested (questions[].options[]); its tables are
// checked on their own in blocks.cpp.
inline constexpr ToolBlock kTools[] = {
    {"question", question::kDescription, {}},
    {"shell", shell::kDescription, shell::kArgs},
    {"read", read::kDescription, read::kArgs},
    {"edit", edit::kDescription, edit::kArgs},
    {"write", write::kDescription, write::kArgs},
    {"web_fetch", web_fetch::kDescription, web_fetch::kArgs},
    {"web_search", web_search::kDescription, web_search::kArgs},
    {"skill", skill::kDescription, skill::kArgs},
};

} // namespace jibe::tools::blocks
