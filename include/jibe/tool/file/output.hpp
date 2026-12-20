// SPDX-License-Identifier: MIT
#pragma once
// What the file tools share at the registry boundary: a core Failure as a
// ToolError, and text made safe to send.

#include "jibe/tool/file/failure.hpp"
#include "jibe/tool/native_def.hpp"
#include "jibe/tool/registry.hpp"
#include "jibe/tool/util/utf8.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace jibe::tools::file {

[[nodiscard]] inline ToolError tool_error(Failure f) {
    switch (f.kind) {
        case Failure::Kind::InvalidArgs: return ToolError::invalid_args(std::move(f.text));
        case Failure::Kind::NoMatch:     return ToolError::no_match(std::move(f.text));
        case Failure::Kind::Ambiguous:   return ToolError::ambiguous(std::move(f.text));
    }
    std::terminate();
}

[[nodiscard]] inline ToolOutput text_output(const std::string& text) {
    ToolOutput out;
    out.text = util::sanitize_utf8(text);
    return out;
}

[[nodiscard]] inline std::string kib(std::uintmax_t bytes) { return std::to_string(bytes / 1024) + " KB"; }

/// `shown` does not exist; names up to five similar files in its directory (src/tool/file/read.cpp).
[[nodiscard]] ToolError missing_file(const std::filesystem::path& p, std::string_view shown);

/// `p`'s status; a failure other than "no such file" is an error, not absence.
[[nodiscard]] std::expected<std::filesystem::file_status, ToolError> status_of(const std::filesystem::path& p,
                                                                             std::string_view shown);

/// The whole of `p`, refused once it passes `limit` bytes (checked while reading: a file can grow after its size is taken).
[[nodiscard]] std::expected<std::string, ToolError> read_bounded(const std::filesystem::path& p, std::string_view shown,
                                                                 std::size_t limit);

/// Said with shown text that had bytes replaced: edit matches the file's bytes, not the replacement.
inline constexpr std::string_view kNotUtf8Note =
    "[some bytes in this file are not UTF-8 and are shown as U+FFFD; an old_text that includes them cannot match]\n";

using tools::native_def;

}  // namespace jibe::tools::file
