#pragma once
#include <maya/widget/xibe/token_stream_sparkline.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

[[nodiscard]] maya::TokenStreamSparkline::Config
    token_stream_sparkline_config(const Model& m);

} // namespace xibe::ui
