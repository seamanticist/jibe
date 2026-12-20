// SPDX-License-Identifier: MIT
#pragma once
// Which file contents each agent has seen: the bytes a read showed it, or an
// edit or write left. write refuses to replace a file whose current content the
// agent has not seen; edit notes when the file changed since. One table per
// (conversation, reader), like shell's jobs: a subagent never inherits its
// parent's view.

#include "jibe/tool/registry.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

namespace jibe::tools::file {

/// Record that the agent `ctx` serves now knows `path` holds `bytes`.
void mark_seen(const maya::unlocked&, const CallContext& ctx, const std::filesystem::path& path,
               std::string_view bytes);

/// The hash of the bytes the agent last saw in `path`; nullopt: never seen.
[[nodiscard]] std::optional<std::uint64_t> seen_hash(const maya::unlocked&, const CallContext& ctx,
                                                     const std::filesystem::path& path);

[[nodiscard]] std::uint64_t content_hash(std::string_view bytes) noexcept;

/// Drop what one agent (a finished subagent run) or a whole conversation has seen.
void forget_seen_of_run(const maya::unlocked&, std::string_view conversation, std::string_view reader);
void forget_seen_of_conversation(const maya::unlocked&, std::string_view conversation);

}  // namespace jibe::tools::file
