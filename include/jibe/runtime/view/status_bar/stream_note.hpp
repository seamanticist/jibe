#pragma once
#include <maya/widget/jibe/stream_note.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

// What the stream is going through right now, as one line beside the phase
// chip — or text-empty when the stream is simply working.
[[nodiscard]] maya::StreamNote::Config stream_note_config(const Model& m);

} // namespace jibe::ui
