#pragma once
// jibe::app::read_launch_env — the process environment, as a value.
//
// Called once, by init(). Reducers never call it: they read Model::env.

#include "jibe/runtime/model.hpp"
#include "jibe/util/io.hpp"

namespace jibe::app {

[[nodiscard]] Model::Env read_launch_env(Io) noexcept;

}  // namespace jibe::app
