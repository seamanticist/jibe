#pragma once
#include <maya/widget/jibe/thread.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

// Build the Thread widget config from Model. Pure data extraction —
// the widget owns all rendering chrome (welcome screen, conversation
// layout, in-flight indicator, per-turn rail).
[[nodiscard]] maya::Thread::Config thread_config(const Model& m);

} // namespace jibe::ui
