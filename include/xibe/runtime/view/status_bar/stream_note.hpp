#pragma once
#include <maya/widget/xibe/stream_note.hpp>
#include "xibe/runtime/model.hpp"

namespace xibe::ui {

// What the stream is going through right now, as one line beside the phase
// chip — or text-empty when the stream is simply working.
[[nodiscard]] maya::StreamNote::Config stream_note_config(const Model& m);

} // namespace xibe::ui
