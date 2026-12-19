#pragma once
#include <maya/widget/jibe/phase_chip.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

[[nodiscard]] maya::PhaseChip::Config phase_chip_config(const Model& m);

} // namespace jibe::ui
