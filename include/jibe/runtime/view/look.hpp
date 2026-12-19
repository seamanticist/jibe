#pragma once
// jibe::ui::{ink, tone, mark} — the only words jibe's view code has
// for how something looks. Each is an alias of maya::look, which lives in
// the jibe folder of maya (widget/jibe/look.hpp) and is the one place
// that decides colour, weight and symbol, and of maya::rows (rows.hpp),
// which decides the layout of every kind of pane row. jibe names roles
// and kinds; the folder decides.

#include <maya/widget/jibe/look.hpp>
#include <maya/widget/jibe/rows.hpp>

namespace jibe::ui {
namespace ink  = maya::look::ink;
namespace tone = maya::look::tone;
namespace mark = maya::look::mark;
namespace pane = maya::rows;   // a pane row, by what it is: pane::Rule{}, pane::Position{…}
} // namespace jibe::ui
