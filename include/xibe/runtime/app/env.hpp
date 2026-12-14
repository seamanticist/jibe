#pragma once
// xibe::app::read_launch_env — the process environment, as a value.
//
// Called once, by init(). Reducers never call it: they read Model::env.

#include "xibe/runtime/model.hpp"
#include "xibe/util/io.hpp"

namespace xibe::app {

[[nodiscard]] Model::Env read_launch_env(Io) noexcept;

}  // namespace xibe::app
