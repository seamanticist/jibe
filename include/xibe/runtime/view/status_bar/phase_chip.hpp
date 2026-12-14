#pragma once
#include <maya/widget/xibe/phase_chip.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

[[nodiscard]] maya::PhaseChip::Config phase_chip_config(const Model& m);

} // namespace xibe::ui
