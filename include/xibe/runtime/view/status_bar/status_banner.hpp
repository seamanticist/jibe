#pragma once
#include <maya/widget/xibe/status_banner.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

[[nodiscard]] maya::StatusBanner::Config status_banner_config(const Model& m);

} // namespace xibe::ui
