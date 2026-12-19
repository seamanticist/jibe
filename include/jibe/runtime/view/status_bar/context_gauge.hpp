#pragma once
#include <maya/widget/jibe/context_gauge.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

[[nodiscard]] maya::ContextGauge::Config context_gauge_config(const Model& m);

} // namespace jibe::ui
