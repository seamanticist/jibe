#pragma once
#include <maya/widget/jibe/welcome_screen.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

[[nodiscard]] maya::WelcomeScreen::Config welcome_screen_config(const Model& m);

} // namespace jibe::ui
