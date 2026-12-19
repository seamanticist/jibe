#pragma once
#include <maya/widget/jibe/title_chip.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

[[nodiscard]] maya::TitleChip::Config title_chip_config(const Model& m);

} // namespace jibe::ui
