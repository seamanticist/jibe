// SPDX-License-Identifier: MIT
// `jibe run -o FILE`, written by P0 after the session. P0 is not confined and the text is the
// model's, so FILE's folder is opened before any command runs: a command that later swaps the
// folder for a link cannot send the result anywhere else.
#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "mudbin/core/fd.hpp"

namespace jibe::session {

class RunOutput {
  public:
    [[nodiscard]] static std::expected<RunOutput, std::string> open(const std::filesystem::path& file);
    // Replace FILE whole, keeping its mode.
    [[nodiscard]] std::expected<void, std::string> write(std::string_view body) const;

  private:
    RunOutput(::mud::OwnedFd dir, std::filesystem::path file) : dir_(std::move(dir)), file_(std::move(file)) {}
    ::mud::OwnedFd dir_;
    std::filesystem::path file_;   // absolute
};

// The regular file `name` in `dir`, not through a link.
[[nodiscard]] std::optional<std::string> read_plain_file(int dir, const char* name);

}  // namespace jibe::session
