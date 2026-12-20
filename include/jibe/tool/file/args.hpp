// SPDX-License-Identifier: MIT
#pragma once
// read / edit / write arguments, decoded, with the repairs open models need:
// a stringified `edits`, one item sent flat, other harnesses' key names.
// Each repair is named in `repairs` so the bench and logs can count them.

#include "jibe/tool/file/failure.hpp"
#include "jibe/tool/file/match.hpp"

#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace jibe::tools::file {

// Key names seen in transcripts and in the bench, canonical name first.
inline constexpr std::string_view kPathKeys[] = {"path", "file_path", "filepath", "filename", "filePath", "file",
                                                 "target_file"};
inline constexpr std::string_view kOldKeys[] = {"old_text", "old_string", "oldText", "oldString", "old_str", "oldStr"};
inline constexpr std::string_view kNewKeys[] = {"new_text", "new_string", "newText", "newString", "new_str", "newStr"};
inline constexpr std::string_view kReplaceAllKeys[] = {"replace_all", "replaceAll"};
inline constexpr std::string_view kContentKeys[] = {"content", "file_text", "text", "file_content", "contents",
                                                    "body", "data"};

struct ReadArgs {
    std::string path;
    std::size_t start_line = 0;   ///< 0: from the top
    std::size_t end_line = 0;     ///< 0: to the end
    std::string symbol;           ///< empty: none
    std::size_t tail = 0;         ///< the last this many lines (a negative start); 0: none
    friend bool operator==(const ReadArgs&, const ReadArgs&) = default;
};

struct EditArgs {
    std::string path;
    std::vector<Edit> edits;
    friend bool operator==(const EditArgs&, const EditArgs&) = default;
};

struct WriteArgs {
    std::string path;
    std::string content;
    friend bool operator==(const WriteArgs&, const WriteArgs&) = default;
};

template <class T>
struct Repaired {
    T args;
    std::vector<std::string> repairs;   ///< e.g. "edits:stringified", "old_text:old_string"
};

[[nodiscard]] std::expected<Repaired<ReadArgs>, Failure> parse_read(const nlohmann::json& args);
[[nodiscard]] std::expected<Repaired<EditArgs>, Failure> parse_edit(const nlohmann::json& args);
[[nodiscard]] std::expected<Repaired<WriteArgs>, Failure> parse_write(const nlohmann::json& args);

}  // namespace jibe::tools::file
