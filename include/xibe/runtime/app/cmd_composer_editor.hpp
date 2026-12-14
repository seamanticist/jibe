#pragma once
// cmd::edit_in_editor — the effect the ^E composer reducer returns.
//
// Writes the composer text to <project>/.xibe/cache/xibe_<unix>.md,
// suspends the TUI, runs `editor` on the real tty, reads the file back and
// deletes it. Delivers ComposerEditorDone. POSIX only; Windows answers with
// an error.

#include <string>

#include "xibe/runtime/cmd.hpp"

namespace xibe::app::cmd {

[[nodiscard]] Cmd edit_in_editor(std::string text, std::string editor);

}  // namespace xibe::app::cmd
