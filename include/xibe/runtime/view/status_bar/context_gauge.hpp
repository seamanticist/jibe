#pragma once
#include <maya/widget/xibe/context_gauge.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

[[nodiscard]] maya::ContextGauge::Config context_gauge_config(const Model& m);

} // namespace xibe::ui
