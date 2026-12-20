// SPDX-License-Identifier: MIT
#pragma once
// What the file tools share at the registry boundary: a core Failure as a
// ToolError, and text made safe to send.

#include "jibe/tool/file/failure.hpp"
#include "jibe/tool/registry.hpp"
#include "jibe/tool/spec.hpp"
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

/// A jibe-owned tool's definition: its text and schema, with effects, timeout and output cap from the spec catalog.
[[nodiscard]] inline ToolDef native_def(std::string_view name, std::string_view description, nlohmann::json schema,
                                        ToolBody body) {
    ToolDef t;
    t.name.value = std::string{name};
    t.description = std::string{description};
    t.input_schema = std::move(schema);
    t.origin = ToolOrigin::Native;
    if (const auto* sp = spec::lookup(name)) {
        t.effects               = sp->effects;
        t.scheduling_effects    = spec::sched_effects(*sp);
        t.eager_input_streaming = sp->eager_input_streaming;
        t.max_output_chars      = sp->max_output_chars;
        t.timeout               = std::chrono::duration_cast<std::chrono::milliseconds>(sp->max_seconds);
    }
    t.output_truncation = OutputTruncation::Head;
    t.execute = std::move(body);
    return t;
}

}  // namespace jibe::tools::file
