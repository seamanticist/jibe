#pragma once
// xibe::util::home_dir: ONE resolution of the user's home directory, shared
// by every path root (data_dir, config_dir, ~ expansion in tool arguments):
// $HOME, else current_path() so we never throw.
//
// Returning the SAME directory from every caller is the whole point; do not
// reintroduce a second precedence order in any path root.
//
// ── WHICH `util` IS THIS? ──────────────────────────────────────────
// This is xibe::util — APP-WIDE PLUMBING with no notion of a tool call:
// logging, home/root resolution, base64, teardown ordering, the self-updater,
// the models.dev cache. Callable from anywhere.
//
// The other one is xibe::tools::util (include/xibe/tool/util/), the TOOL
// BOUNDARY: workspace clamping, subprocess spawning, the sandbox, the trust
// handoff gate, argument parsing. Its unifying property is UNTRUSTED INPUT —
// it is the set of walls between a model's request and the machine.
//
// The dependency runs ONE WAY: tools::util may use util (fs_helpers calls
// home_dir() below), never the reverse. Verified: nothing under src/util/ or
// include/xibe/util/ mentions tools::util, and nothing here should start,
// because a wall that depends on the thing it is protecting is not a wall.
// The fuller version of this note lives in tool/util/fs_helpers.hpp.

#include <filesystem>

namespace xibe::util {

// The user's home directory (see header comment for precedence). Never throws;
// falls back to the current working directory if nothing is set.
std::filesystem::path home_dir();

// Same, but returns an EMPTY path (not the cwd) when $HOME is unset. This is the contract for callers that treat "no
// home" as "skip this optional feature" — e.g. loading ~/.xibe/hooks.json
// or writing a user-level plugin config: falling back to the cwd there would
// scatter dotfiles into whatever directory xibe happened to launch from.
// Use home_dir() when you need a guaranteed-usable path; use this when empty
// is a meaningful "unavailable" signal.
std::filesystem::path home_dir_or_empty();

} // namespace xibe::util
