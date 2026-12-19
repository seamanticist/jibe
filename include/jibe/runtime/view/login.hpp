#pragma once
#include <maya/maya.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

// Render the in-app login modal. Returns an empty text element when
// `m.ui.login` is Closed; the caller's overlay logic uses
// `ui::login::is_open` to decide whether to draw it.
[[nodiscard]] maya::Element login_modal(const Model& m);

} // namespace jibe::ui
