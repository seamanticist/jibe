#pragma once
#include <maya/widget/jibe/status_banner.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

[[nodiscard]] maya::StatusBanner::Config status_banner_config(const Model& m);

} // namespace jibe::ui
