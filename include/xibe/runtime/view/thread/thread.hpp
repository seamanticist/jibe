#pragma once
#include <maya/widget/xibe/thread.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

// Build the Thread widget config from Model. Pure data extraction —
// the widget owns all rendering chrome (welcome screen, conversation
// layout, in-flight indicator, per-turn rail).
[[nodiscard]] maya::Thread::Config thread_config(const Model& m);

} // namespace xibe::ui
