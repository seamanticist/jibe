#pragma once
#include <maya/maya.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

[[nodiscard]] maya::Element diff_review(const Model& m);

} // namespace jibe::ui
