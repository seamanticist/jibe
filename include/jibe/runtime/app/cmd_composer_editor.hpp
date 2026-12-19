#pragma once
// cmd::edit_in_editor — the effect the ^E composer reducer returns.
//
// Writes the composer text to <project>/.jibe/cache/jibe_<unix>.md,
// suspends the TUI, runs `editor` on the real tty, reads the file back and
// deletes it. Delivers ComposerEditorDone. POSIX only; Windows answers with
// an error.

#include <string>

#include "jibe/runtime/cmd.hpp"

namespace jibe::app::cmd {

[[nodiscard]] Cmd edit_in_editor(std::string text, std::string editor);

}  // namespace jibe::app::cmd
