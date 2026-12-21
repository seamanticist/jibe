// SPDX-License-Identifier: MIT
// Auto memory: see the header.

#include "jibe/tool/memory.hpp"

#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/util/snapshot.hpp"

#include <cstdlib>
#include <format>
#include <fstream>
#include <system_error>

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

fs::path index_path(const fs::path& workspace) { return workspace / ".jibe" / "MEMORY.md"; }
fs::path topic_dir(const fs::path& workspace) { return workspace / ".jibe" / "memory"; }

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

std::string note_after_write(const fs::path& path, std::string_view content) {
    if (!enabled()) return {};
    std::error_code ec;
    const auto index = fs::weakly_canonical(index_path(util::workspace_root()), ec);
    if (ec) return {};
    const auto target = fs::weakly_canonical(path, ec);
    if (ec || target != index) return {};
    return index_note(content);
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

std::optional<Loaded> load(const fs::path& workspace) {
    if (!enabled() || workspace.empty()) return std::nullopt;
    const auto p = index_path(workspace);
    std::error_code ec;
    Loaded out{p.string(), {}};
    if (!fs::is_regular_file(p, ec)) return out;
    // Only the loaded part is ever needed: read no more than the byte cap.
    std::ifstream in{p, std::ios::binary};
    std::string head(kIndexMaxBytes + 1, '\0');
    in.read(head.data(), static_cast<std::streamsize>(head.size()));
    head.resize(static_cast<std::size_t>(in.gcount()));
    // Longer than the cap: the last line read may be cut, so keep whole lines only.
    if (head.size() > kIndexMaxBytes) head.resize(head.rfind('\n', kIndexMaxBytes - 1) + 1);
    out.index = std::string{loaded_part(head)};
    return out;
}

} // namespace jibe::tools::memory
