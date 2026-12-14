#pragma once
#include <maya/widget/xibe/status_bar.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

[[nodiscard]] maya::StatusBar::Config status_bar_config(const Model& m);

} // namespace xibe::ui
