// SPDX-License-Identifier: MIT
// Auto memory: see the header.

#include "jibe/tool/memory.hpp"

#include "jibe/dirs/dirs.hpp"
#include "jibe/io/shared_file.hpp"
#include "jibe/tool/file/paths.hpp"
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/util/home_dir.hpp"
#include "jibe/util/snapshot.hpp"
#include "jibe/util/user_root.hpp"

#include <cstdlib>
#include <format>
#include <system_error>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace jibe::tools::memory {

namespace {

::jibe::util::AtomicSnapshot<bool>& slot() {
    static ::jibe::util::AtomicSnapshot<bool> s;
    return s;
}

std::size_t count_lines(std::string_view s) noexcept {
    std::size_t n = 0;
    for (char c : s) n += c == '\n';
    return n + (!s.empty() && s.back() != '\n');
}

fs::path canonical_or_same(const fs::path& p) {
    if (p.empty()) return p;
    std::error_code ec;
    auto c = fs::weakly_canonical(p, ec);
    return ec || c.empty() ? p : c;
}

// The project's .jibe ignores itself, so notes are never committed. Created
// only when absent: a user who edited it decided what git sees.
void ensure_ignored(const fs::path& project) {
    const auto ignore = project / ".jibe" / ".gitignore";
    std::error_code ec;
    if (fs::exists(ignore, ec)) return;
    (void)persistence::detail::create_in_section(ignore.string(),
        "# jibe's project state: auto memory's notes and caches stay local.\n"
        "# Delete a line to start tracking something; jibe won't rewrite this.\n"
        "*\n", 0644);
}

// The loaded part is whole lines within both caps.
constexpr std::string_view loaded(std::string_view s) { return loaded_part(s); }
// evidence: witnesses (empty, unterminated last line, exactly at and past the line cap)
static_assert(loaded("").empty() && loaded("a\nb") == "a\nb" && loaded("a\nb\n") == "a\nb\n");
constexpr bool line_cap_holds() {
    std::string s;
    for (std::size_t i = 0; i < kIndexMaxLines + 1; ++i) s += "x\n";
    const auto at = loaded_part(std::string_view{s}.substr(0, 2 * kIndexMaxLines));
    const auto past = loaded_part(s);
    return at.size() == 2 * kIndexMaxLines && past.size() == 2 * kIndexMaxLines;
}
static_assert(line_cap_holds());
// A line that would cross the byte cap is left out whole.
constexpr bool byte_cap_holds() {
    std::string s = "head\n" + std::string(kIndexMaxBytes, 'y') + "\n";
    return loaded_part(s) == "head\n";
}
static_assert(byte_cap_holds());

}  // namespace

fs::path index_path(const fs::path& project) { return project / ".jibe" / "MEMORY.md"; }
fs::path topic_dir(const fs::path& project) { return project / ".jibe" / "memory"; }

fs::path project() {
    // jibe's own home holds a .jibe too, so any folder under ~ without a marker
    // of its own would anchor at ~ and share one memory: never notes there.
    const auto shared = [](const fs::path& p) {
        return p.empty() || p == p.root_path() || p / ".jibe" == canonical_or_same(::jibe::util::user_root())
            || p == canonical_or_same(::jibe::util::home_dir_or_empty());
    };
    if (auto anchor = canonical_or_same(dirs::project_anchor()); !shared(anchor)) return anchor;
    // No project marker of its own: the folder jibe started in, unless it is ~ or /.
    auto start = canonical_or_same(util::project_root());
    return shared(start) ? fs::path{} : start;
}

std::string index_note(std::string_view index) {
    const std::size_t lines = count_lines(index), bytes = index.size();
    const auto size = std::format("{} lines, {} bytes; the prompt loads {} lines or {} bytes", lines, bytes,
                                  kIndexMaxLines, kIndexMaxBytes);
    if (lines > kIndexMaxLines || bytes > kIndexMaxBytes)
        return "\n[memory index over its limit: " + size + ". The write landed, but next session loads only "
               "the first " + std::to_string(count_lines(loaded_part(index))) + " lines. Rewrite the index now: "
               "one short line per memory, detail moved into topic files, stale entries merged or dropped.]";
    if (lines * 5 >= kIndexMaxLines * 4 || bytes * 5 >= kIndexMaxBytes * 4)
        return "\n[memory index near its limit: " + size + ". Keep one short line per memory, move detail into "
               "topic files, and merge or drop stale entries.]";
    return {};
}

std::string after_write(const fs::path& path, std::string_view content) {
    if (!enabled()) return {};
    const auto root = project();
    if (root.empty()) return {};
    const auto target = canonical_or_same(path);
    const bool index = target == index_path(root);
    if (!index && target.parent_path() != topic_dir(root)) return {};
    ensure_ignored(root);
    return index ? index_note(content) : std::string{};
}

std::vector<fs::path> granted_paths() {
    if (!enabled()) return {};
    const auto root = project();
    if (root.empty()) return {};
    return {index_path(root), topic_dir(root)};
}

bool off_by_env() noexcept {
    static const bool off = [] {
        const char* v = std::getenv("JIBE_NO_AUTO_MEMORY");
        return v != nullptr && *v != '\0' && std::string_view{v} != "0";
    }();
    return off;
}

bool enabled() noexcept {
    if (off_by_env()) return false;
    const auto v = slot().load();
    return !v || *v;
}

void install(bool on) noexcept { slot().store(on); }

std::optional<Loaded> load() {
    if (!enabled()) return std::nullopt;
    const auto root = project();
    if (root.empty()) return std::nullopt;
    const auto p = index_path(root);
    Loaded out{p.string(), {}};
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(p, ec))) return out;
    // In its place and not masked: a symlinked index or .jibe, or a masked
    // path, is never read into the prompt (a repo could point it at a key).
    if (canonical_or_same(p) != p) return std::nullopt;
    if (!file::resolve(p.string(), file::bounds_of(CallContext{}), file::PathUse::Read, "auto memory"))
        return std::nullopt;
    // O_NOFOLLOW and a regular-file check on the open descriptor: no swap
    // between the checks above and the read reaches another file.
    const int fd = ::open(p.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return std::nullopt;
    struct stat st{};
    std::string head;
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        // Only the loaded part is ever needed: read no more than the byte cap.
        head.resize(kIndexMaxBytes + 1);
        std::size_t got = 0;
        while (got < head.size()) {
            const auto n = ::read(fd, head.data() + got, head.size() - got);
            if (n <= 0) break;
            got += static_cast<std::size_t>(n);
        }
        head.resize(got);
    }
    ::close(fd);
    // Longer than the cap: the last line read may be cut, so keep whole lines only.
    if (head.size() > kIndexMaxBytes) {
        const auto nl = head.rfind('\n', kIndexMaxBytes - 1);
        head.resize(nl == std::string::npos ? 0 : nl + 1);
    }
    out.index = std::string{loaded_part(head)};
    return out;
}

} // namespace jibe::tools::memory
