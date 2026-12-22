#pragma once
// jibe::util::user_root — THE single per-user storage root: ~/.jibe
//
// ─────────────────────────────────────────────────────────────────────────
// Why ONE root, and why it is NOT $XDG_CONFIG_HOME/jibe
// ─────────────────────────────────────────────────────────────────────────
// jibe's per-user footprint is config + data + secrets + cache + logs,
// tightly coupled: settings reference threads, memory feeds prompts,
// credentials gate everything. The XDG base-dir spec would scatter that
// across FOUR roots (config/data/state/cache) — and history shows what a
// multi-root layout does to this codebase: files landed by coin-flip
// (modelsdev.json — a cache — in .config; stderr.log in .config while
// jibe.log sat in ~/.jibe; a comment in main.cpp that said
// `~/.jibe` beside code that wrote config_dir()). A layout without one
// obvious answer for "where does a new file go" guarantees drift.
//
// Putting everything under $XDG_CONFIG_HOME/jibe instead would be
// worse, not better:
//   • ~/.config is what people BACK UP and SYNC as dotfiles. jibe's
//     dir holds OAuth refresh tokens and full conversation history —
//     silently syncing secrets + hundreds of MB of threads into a
//     dotfiles repo is a real harm, not a style nit.
//   • The spec itself says .config is for CONFIG. Threads are data,
//     tokens are secrets, modelsdev.json is a cache, logs are state.
//     "Technically they're all conf files" is not true, and honoring the
//     spec would mean the four-way scatter, not .config-for-everything.
//
// So jibe follows the convention of its peers (Claude Code, Ghostty's
// macOS layout, gh, aws, gcloud, cargo, rustup…): ONE app dotdir, owner-
// only, with an internal layout that tells every future file exactly
// where it belongs:
//
//   ~/.jibe/
//     settings.json, mcp.json, hooks.json, skills/, agents/, commands/
//                      ← user-facing config: top level, discoverable,
//                        the part a user might hand-edit or diff
//     threads/  memory.jsonl
//                      ← data: conversation history, learned memory
//     credentials/     ← secrets (0700 dir, 0600 files): credentials.json,
//                        accounts.json, provider OAuth files + locks
//     cache/           ← refetchable: modelsdev.json
//     logs/            ← jibe.log, stderr.log
//
// One `rm -rf ~/.jibe` resets the app. One `chmod 0700` is the whole
// security story. One directory to document. The layout matches the
// PROJECT-side .jibe (scope.hpp's dialect ladder) so "the .jibe
// dir" means the same thing at both loci.
//
// $JIBE_HOME overrides the root wholesale (tests, containers, multi-
// profile setups). $XDG_* is deliberately NOT consulted — a fixed name
// keeps `docs`, error messages, and support answers unconditional.

#include <filesystem>
#include <vector>

namespace jibe::util {

// The per-user root (~/.jibe or $JIBE_HOME). Created 0700 on first use.
[[nodiscard]] std::filesystem::path user_root();

// Subdirectory accessors — each creates its dir on first use. Use these
// instead of joining literals so the layout stays enforced in one place.
//
// ─────────────────────────────────────────────────────────────────────
// Moving the BULK off the config disk
// ─────────────────────────────────────────────────────────────────────
// $JIBE_HOME moves the whole root, which is the right answer when you
// want one jibe install somewhere else. It is the wrong answer to a
// different question users actually ask (issue #58): "keep my config on
// the system disk, put the data on a second drive."
//
// The numbers are why that question is reasonable. On a working install
// the split is roughly settings 4 KB, credentials 8 KB — against threads
// 4 MB, cache 5 MB and logs 38 MB. ~99% of the bytes are the three
// categories below, and they are exactly the ones that grow without
// bound.
//
// So every directory takes its own environment variable. Storage is set
// only through the environment; nothing in jibe writes it.
//
//   $JIBE_THREADS_DIR       conversation history
//   $JIBE_CACHE_DIR         refetchable downloads
//   $JIBE_LOGS_DIR          diagnostics
//   $JIBE_CREDENTIALS_DIR   secrets, forced 0700
//   $JIBE_STATE_DIR         approval hashes
//
// This is NOT a retreat to the XDG four-root layout the rationale above
// rejects, and the difference is the default. XDG scatters by default,
// so "where does a new file go" has four answers and files land by
// coin-flip. Here the default is still ONE root, every accessor still
// goes through this header, and an override is a deliberate per-install
// choice that changes nothing for anyone who does not set it.
//
// Relative paths are resolved against the user root rather than the
// process CWD — `JIBE_LOGS_DIR=logs2` means ~/.jibe/logs2, not
// "wherever jibe happened to be launched from", which would scatter
// logs across every directory you ever started it in.
//
// docs/website/storage.md is the user-facing map of all of this.
[[nodiscard]] std::filesystem::path user_credentials_dir();  // secrets, 0700
[[nodiscard]] std::filesystem::path user_state_dir();        // approvals
[[nodiscard]] std::filesystem::path user_cache_dir();        // refetchable
[[nodiscard]] std::filesystem::path user_logs_dir();         // diagnostics
[[nodiscard]] std::filesystem::path user_threads_dir();      // conversation history
// Where this jibe's shell output files go: cache/shell/<instance_tag>. Names it only: a session's
// launcher makes it, or outside a session the shell tool. Commands may read it (their own output).
[[nodiscard]] std::filesystem::path shell_output_dir();

// Every per-user path whose contents decide what jibe trusts or allows:
// the root itself (settings.json holds the sandbox policy; hooks.json there
// is trusted by PLACEMENT), the approval store, the credential store and the cache.
// Absolute, lexically normal, NOT created and not
// canonicalised -- this is a pure read of the environment, so a write gate can
// call it per write. Empty when there is no home and no $JIBE_HOME.
//
// The sandbox makes these read-only to anything it confines and the native
// write tools refuse them: an agent that could edit them could loosen its own
// box for the next run.
[[nodiscard]] std::vector<std::filesystem::path> trust_roots();

// The stores no command and no file tool sees, wherever $JIBE_HOME or their own variable put
// them. As named, and where a link leads. Not created.
struct HiddenStores {
    std::vector<std::filesystem::path> secrets;   // credentials and memory
    std::vector<std::filesystem::path> threads;   // past threads; a fork may read its parent's transcript
    friend bool operator==(const HiddenStores&, const HiddenStores&) = default;
};
[[nodiscard]] HiddenStores hidden_stores();

}  // namespace jibe::util
