#pragma once
// xibe::util::legacy — the names this product answered to before it was
// called xibe (it was "agentty"). They live HERE and nowhere else: every
// other mention of the old name in the tree is a bug in the rename.
//
// What still honours the old names, and where:
//   ~/.agentty            util/user_root.cpp  moved to ~/.xibe on first run
//   <repo>/.agentty/      scope/scope.hpp     Dialect::Legacy, read-only
//   $AGENTTY_*            util/legacy_env.hpp copied to $XIBE_* at startup
//   "agentty" settings    runtime/settings    accepted as an alias on load
//   agentty-<os>-<arch>   release assets      still published, so a build
//                                             that predates the rename can
//                                             update itself to this one
//   ~/.config/agentty     util/user_root.cpp  the older split-root layout
//   sealed credentials    io/cred_crypt.cpp   files sealed under the old key
//                                             context still open; the next
//                                             save re-seals them as xibe
//   keystore items        rag/embed_secret,   agentty:<kind>:<id> read when
//                         tool/web_search_    the xibe: item is absent
//                         secret

#include <filesystem>
#include <string_view>
#include <system_error>
namespace xibe::util::legacy {

inline constexpr std::string_view kName      = "agentty";
inline constexpr std::string_view kDirName   = ".agentty";
inline constexpr std::string_view kEnvPrefix = "AGENTTY_";

// The context bound into the credential-sealing key derivation, and the seed
// used when a machine has no id or hostname. Changing either makes every file
// sealed under the old value unopenable, so a build that predates the rename
// sealed with these and unseal must keep trying them.
inline constexpr std::string_view kCredentialsInfo = "agentty-credentials-v1";
inline constexpr std::string_view kFallbackSeed    = "agentty-fallback-seed";

// OS keystore item names were "agentty:<kind>:<id>" (now "xibe:...").
inline constexpr std::string_view kKeystorePrefix  = "agentty:";

// A project-local file: ./.xibe/<leaf>, or ./.agentty/<leaf> when only the
// old one exists (a repo that has not been moved over yet). Read paths use
// this; every write goes to .xibe.
[[nodiscard]] inline std::filesystem::path project_file(std::string_view leaf) {
    namespace fs = std::filesystem;
    const fs::path fresh = fs::path{".xibe"} / leaf;
    std::error_code ec;
    if (fs::exists(fresh, ec)) return fresh;
    const fs::path old = fs::path{kDirName} / leaf;
    return fs::exists(old, ec) ? old : fresh;
}

}  // namespace xibe::util::legacy
