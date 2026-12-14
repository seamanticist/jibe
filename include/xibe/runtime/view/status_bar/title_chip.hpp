#pragma once
#include <maya/widget/xibe/title_chip.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

[[nodiscard]] maya::TitleChip::Config title_chip_config(const Model& m);

} // namespace xibe::ui
