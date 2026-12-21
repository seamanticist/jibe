#pragma once
// Auto memory: the notes the model keeps for later sessions in this workspace,
// as plain files it edits with read/edit/write. `.jibe/MEMORY.md` is the index,
// loaded into the system prompt up to kIndexMaxLines / kIndexMaxBytes; topic
// files under `.jibe/memory/` are read on demand. Memory never leaves the
// workspace: there is no user-wide store.

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace jibe::tools::memory {

namespace fs = std::filesystem;

inline constexpr std::size_t kIndexMaxLines = 200;
inline constexpr std::size_t kIndexMaxBytes = 25 * 1024;

// The index and topic directory under a workspace root.
[[nodiscard]] fs::path index_path(const fs::path& workspace);
[[nodiscard]] fs::path topic_dir(const fs::path& workspace);

// The part of an index the prompt loads: whole lines, at most kIndexMaxLines
// and kIndexMaxBytes, never splitting a UTF-8 sequence.
[[nodiscard]] constexpr std::string_view loaded_part(std::string_view index) noexcept {
    std::size_t end = 0, lines = 0;
    while (end < index.size() && lines < kIndexMaxLines) {
        const auto nl = index.find('\n', end);
        const std::size_t next = nl == std::string_view::npos ? index.size() : nl + 1;
        if (next > kIndexMaxBytes) break;
        end = next;
        ++lines;
    }
    return index.substr(0, end);
}

// What an edit or write of the index adds to its result: nothing below 80% of
// either cap, a reminder to tighten it near a cap, a warning past one (the
// write landed; the lines past the cap are not loaded next session).
[[nodiscard]] std::string index_note(std::string_view index);

// The note for a file-tool write of `path` with `content`, when `path` is the
// workspace's index and auto memory is on; "" otherwise.
[[nodiscard]] std::string note_after_write(const fs::path& path, std::string_view content);

// The switch: Settings -> "Auto memory" (on by default), and JIBE_NO_AUTO_MEMORY=1,
// which wins over the setting.
[[nodiscard]] bool enabled() noexcept;
[[nodiscard]] bool off_by_env() noexcept;
void install(bool on) noexcept;

// What the prompt shows: the index path and its loaded part ("" when the
// file does not exist yet). nullopt when auto memory is off.
struct Loaded {
    std::string index_path;
    std::string index;
    friend bool operator==(const Loaded&, const Loaded&) = default;
};
[[nodiscard]] std::optional<Loaded> load(const fs::path& workspace);

} // namespace jibe::tools::memory
