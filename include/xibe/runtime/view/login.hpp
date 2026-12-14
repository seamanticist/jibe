#pragma once
#include <maya/maya.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

// Render the in-app login modal. Returns an empty text element when
// `m.ui.login` is Closed; the caller's overlay logic uses
// `ui::login::is_open` to decide whether to draw it.
[[nodiscard]] maya::Element login_modal(const Model& m);

} // namespace xibe::ui
