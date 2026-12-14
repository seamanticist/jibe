#pragma once
#include <maya/widget/xibe/changes_strip.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

[[nodiscard]] maya::ChangesStrip::Config changes_strip_config(const Model& m);

} // namespace xibe::ui
