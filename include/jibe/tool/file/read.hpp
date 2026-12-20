// SPDX-License-Identifier: MIT
#pragma once
// The read tool: a file's numbered lines, its outline when it is large, one
// definition by `symbol`, an image as an image. Text in blocks/file.hpp;
// arguments in file/args.hpp; lines in file/lines.hpp; outline in file/outline.hpp.

#include "jibe/tool/file/lines.hpp"
#include "jibe/tool/registry.hpp"

#include <cstddef>
#include <expected>
#include <istream>
#include <string_view>

namespace jibe::tools::file {

inline constexpr std::string_view kReadName = "read";
/// A whole read of a file larger than this returns its outline.
inline constexpr std::size_t kOutlineAbove = 32 * 1024;
/// Files larger than this are streamed, never held: ranges only, no outline or symbol.
inline constexpr std::size_t kHoldAtMost = std::size_t{16} << 20;
inline constexpr std::size_t kMaxImageBytes = std::size_t{8} << 20;

[[nodiscard]] const ToolDef& read_def();

/// Lines in `in`, read to its end.
[[nodiscard]] std::size_t count_lines(std::istream& in);

/// `select` over a stream: the same lines and notes, holding only the lines shown.
[[nodiscard]] std::expected<Shown, Failure> select_stream(std::istream& in, std::size_t first, std::size_t last,
                                                          Caps caps = {});

}  // namespace jibe::tools::file
