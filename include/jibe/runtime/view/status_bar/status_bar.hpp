#pragma once
#include <maya/widget/jibe/status_bar.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

[[nodiscard]] maya::StatusBar::Config status_bar_config(const Model& m);

} // namespace jibe::ui
