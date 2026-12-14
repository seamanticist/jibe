#pragma once
#include <maya/widget/xibe/welcome_screen.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

[[nodiscard]] maya::WelcomeScreen::Config welcome_screen_config(const Model& m);

} // namespace xibe::ui
