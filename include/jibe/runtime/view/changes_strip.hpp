#pragma once
#include <maya/widget/jibe/changes_strip.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

[[nodiscard]] maya::ChangesStrip::Config changes_strip_config(const Model& m);

} // namespace jibe::ui
