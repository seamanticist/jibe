#pragma once
// Tool block: what a model is told about `question`, as sent. Registered in
// src/tool/question_tool.cpp. No logic in this file.

#include <mcp/tools/blocks/block.hpp>

#include <string_view>

namespace xibe::tools::blocks::question {

using ::mcp::tools::blocks::ArgText;

// When to use it is most of the description: a model that asks about
// everything is worse than one that never asks. {} = kMaxQuestions, kMaxOptions.
inline constexpr std::string_view kDescription = R"md(Ask the user one or more multiple-choice questions and wait for the answers. Use it only when the request is genuinely ambiguous or a decision is the user's to make and costly to get wrong (which of two designs, whether to delete data, which of several matching files they meant). Do not use it for things you can find out yourself by reading the code, for confirmation of what you are about to do anyway, or for small choices you can make and mention. Ask everything you need in ONE call (up to {} questions). Give 2-{} short, distinct options per question and mark the one you would choose as recommended; the user can always type their own answer instead, so do not add an "Other" option. The result is the user's answers. If they press Esc instead, the turn stops and their next message is the reply.)md";

// questions[] items.
inline constexpr ArgText kQuestionArgs[] = {
    {"question", R"md(The full question, ending in '?'.)md"},
    {"header", R"md(A 1-3 word label for it, e.g. "Database".)md"},
    {"multiple", R"md(True when more than one option may be chosen.)md"},
};

// questions[].options[] items.
inline constexpr ArgText kOptionArgs[] = {
    {"label", R"md(The choice, 1-5 words.)md"},
    {"description", R"md(What picking it means, one short sentence.)md"},
    {"recommended", R"md(Your suggestion; at most one per question. The picker starts on it.)md"},
};

} // namespace xibe::tools::blocks::question
