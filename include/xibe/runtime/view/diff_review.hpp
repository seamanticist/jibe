#pragma once
#include <maya/maya.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

[[nodiscard]] maya::Element diff_review(const Model& m);

} // namespace xibe::ui
