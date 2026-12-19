#pragma once
#include <maya/widget/jibe/conversation.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

// Build the Conversation config — list of Turn::Configs (one per
// visible message in the view window) plus an optional bottom
// in-flight indicator. Called from thread_config() when the thread
// is non-empty.
[[nodiscard]] maya::Conversation::Config conversation_config(const Model& m);

} // namespace jibe::ui
