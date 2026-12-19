#pragma once
#include <maya/widget/jibe/token_stream_sparkline.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

[[nodiscard]] maya::TokenStreamSparkline::Config
    token_stream_sparkline_config(const Model& m);

} // namespace jibe::ui
