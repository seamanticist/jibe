#pragma once
// Auto memory: the notes the model keeps for later sessions in this project,
// as plain files it edits with read/edit/write. `<project>/.jibe/MEMORY.md` is
// the index, loaded into the system prompt up to kIndexMaxLines /
// kIndexMaxBytes; topic files under `.jibe/memory/` are read on demand. The
// project is project() below. Memory never leaves the project: there is no user-wide store, and
// .jibe is git-ignored so notes are never committed.

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace jibe::tools::memory {

namespace fs = std::filesystem;

inline constexpr std::size_t kIndexMaxLines = 200;
inline constexpr std::size_t kIndexMaxBytes = 25 * 1024;

// The index and topic directory under a project root.
[[nodiscard]] fs::path index_path(const fs::path& project);
[[nodiscard]] fs::path topic_dir(const fs::path& project);

// The project the notes belong to, canonical: the nearest folder with a
// project marker, else the folder jibe started in. Never `/`, `~` or the folder
// holding jibe's own home (whose .jibe would make one shared memory): empty then.
[[nodiscard]] fs::path project();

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

// After a file-tool write of `path` with `content`: when `path` is one of the
// project's memory files, makes sure .jibe ignores itself in git, and returns
// the index note for the index; "" otherwise or when auto memory is off.
[[nodiscard]] std::string after_write(const fs::path& path, std::string_view content);

// The index file and topic directory as file-tool grants, when auto memory is
// on and there is a project; empty otherwise.
[[nodiscard]] std::vector<fs::path> granted_paths();

// The switch: Settings -> "Auto memory" (on by default), and JIBE_NO_AUTO_MEMORY=1,
// which wins over the setting.
[[nodiscard]] bool enabled() noexcept;
[[nodiscard]] bool off_by_env() noexcept;
void install(bool on) noexcept;

// What the prompt shows: the index path and its loaded part ("" when the
// file does not exist yet). nullopt when auto memory is off, there is no
// project, or the index is not a plain file in its place (a symlink, a
// symlinked .jibe, a masked path): its content is never followed elsewhere.
struct Loaded {
    std::string index_path;
    std::string index;
    friend bool operator==(const Loaded&, const Loaded&) = default;
};
[[nodiscard]] std::optional<Loaded> load();

} // namespace jibe::tools::memory
