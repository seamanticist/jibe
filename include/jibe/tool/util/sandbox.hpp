#pragma once
// jibe::tools::util::sandbox — OS-native sandbox layer for the bash /
// diagnostics tools.
//
// The workspace boundary in fs_helpers.cpp gates *declared* paths (the
// `path` arg to `read`, `write`, `edit`, etc.). It can't gate what a
// shell command actually does at runtime — `bash "cd /etc && cat passwd"`
// declares no path, runs through `Effect::Exec`, and (under Ask) prompts
// the user once for "this bash call." That's the wrong granularity:
// after one approval the model can do anything inside the OS process
// boundary.
//
// This module wraps the shell command in an OS-native sandbox so even
// an approved bash call is constrained to the workspace + system libs
// + network. The engine is mudbin (vendored library, no binary to install):
// user namespaces where available, plus landlock, seccomp-bpf and cgroup2.
//
// The module is opt-in via `--sandbox=on` / opt-out via `--sandbox=off`
// / smart-default `--sandbox=auto` (use if available, warn otherwise).
// An unset CLI flag is auto.
//
// Tools call `run_shell_command(...)` instead of `run_command_s(...)`
// directly — same SubprocessResult shape, but the shell command is
// transparently wrapped when sandbox is active. `is_active()` /
// `describe_state()` are exposed for status surfaces (banner, "jibe
// status", README docs).

#include <maya/core/target.hpp>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>   // shared_ptr — config_snapshot's return type
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "jibe/domain/sandbox_config.hpp"
#include "jibe/tool/util/sandbox_mudbin.hpp"
#include "jibe/tool/util/subprocess.hpp"

namespace jibe::tools::util::handoff { struct TrustedSnapshot; }

namespace jibe::tools::util::sandbox {

enum class Mode : std::uint8_t {
    Off,    // explicitly disabled: no session, no harness confinement, never wrap
    On,     // the default: session + confined harness + wrapped commands, or refuse to start
};

// Install the user's saved sandbox policy. Call ONCE, at startup, before
// init(): the policy decides what the probe should be checking, so a config
// asking for a wall this kernel cannot build is caught at startup where it
// can be reported, rather than per-command where it looks like a broken tool.
//
// SEALED after the first call -- a later call is ignored and logs a warning.
// The sandbox policy is the one setting in jibe that is NOT live, and that
// is a deliberate trade rather than an implementation limit.
//
// A boundary that can move mid-session only ever moves usefully in the
// WEAKENING direction. The weakening is invisible (loosening a policy
// silently drops a seccomp rule, a cgroup cap, or a secret mask) and it
// cannot be undone, because re-tightening does not un-read a key that
// already left. It also makes the sandbox unauditable: two commands in one
// session get two different walls, with nothing recording which got which.
//
// So the pane writes to disk for the NEXT launch, and restart is the apply
// step. Every other setting in jibe stays live.
void set_config(const sandbox_cfg::Config& cfg);

// Has the policy been sealed (i.e. has set_config already run)? The Sandbox
// pane asks so it can tell the user that edits apply on restart, not now.
[[nodiscard]] bool config_sealed() noexcept;

// Break the seal. TESTS ONLY -- production code has no business calling this.
//
// Worth being precise about what the seal is and isn't, so this hook is not
// mistaken for a hole in it. The seal defends against a specific, real bug:
// the settings reducer calling set_config() on a live process, which is how
// the pane shipped and which silently moved the boundary mid-session. It is
// an invariant enforced in code because the same rule as a comment lasted one
// day.
//
// It is NOT a defence against arbitrary in-process code. Anything that can
// call jibe's own functions has already won -- it could spawn without the
// sandbox entirely. So a clearly-named test hook costs nothing against the
// threat this actually addresses, and the alternative (a fresh process per
// case) would make the sealing behaviour itself untestable.
//
// Named for_test like mudbin_posture_for_test below, so a grep for
// `_for_test` finds every seam that exists only for the suite.
void reset_config_for_test() noexcept;

// The policy in force. Read by the settings pane to seed its form, and by
// anything that wants to report the posture.
//
// BY VALUE, not by reference, and not optional: the policy is republished
// (see set_config) while tool threads are reading it, so a reference into
// the live value would be a dangling pointer with a delay on it. Callers are
// form builders and status lines; the copy is three small vectors.
[[nodiscard]] sandbox_cfg::Config config();

// The policy as a shared, immutable snapshot.
//
// This is what anything on a WORKER thread should use, and what the spawn
// path uses: take one snapshot at the top of a command and read the whole
// policy from it. That is cheaper than config() (a refcount, no copy) and it
// is the only way to get a coherent read -- a save landing halfway through
// building a posture would otherwise mix two policies into one sandbox.
//
// Never null; before anyone calls set_config it is the default config, which
// is the posture mudbin builds when nobody has tightened anything.
[[nodiscard]] std::shared_ptr<const sandbox_cfg::Config> config_snapshot() noexcept;

// Set the requested mode (from --sandbox CLI flag) and probe the
// host for mudbin. Idempotent; the result is cached.
// Returns false when mode == On and mudbin cannot confine the shipped
// posture here; main.cpp fails loud rather than dropping isolation.
[[nodiscard]] bool init(Mode requested);

[[nodiscard]] Mode requested_mode() noexcept;

// True when the sandbox is both requested AND mudbin can confine the shipped
// posture here, i.e. when commands are actually wrapped.
[[nodiscard]] bool is_active() noexcept;

// A failed command's output that looks like the sandbox refused it, and the
// note telling the model so. The note starts with kDenialTag on its own line.
inline constexpr std::string_view kDenialTag = "[sandbox] ";
[[nodiscard]] bool looks_like_denial(std::string_view out);
[[nodiscard]] std::string denial_note();

// The paths a failed command's output names as refused ("cat: /x: Permission
// denied", "touch: cannot touch '/x': Read-only file system", python's
// "Permission denied: '/x'"). Relative names are resolved against `cwd` and
// kept only if they exist. Pure apart from that; at most 8.
[[nodiscard]] std::vector<std::string> denied_paths(std::string_view out,
                                                    std::string_view cwd);

// Put the sandbox's file denials in the blocked-activity feed, which until
// now only saw brokered syscalls. A path is recorded only when the HOST user
// could have done what the command could not (access(2), read and write, or
// creating it in its directory): then the refusal came from the box, not from
// the file's own permissions. The kernel's landlock audit records say the
// same thing exactly, but reading them needs root; this needs nothing.
void record_denials(std::string_view out, std::string_view cwd);

// Is the workspace the user's home directory? Then every dotfile is writable
// to sandboxed commands (login files, ~/.local/bin). The Sandbox pane warns.
[[nodiscard]] bool workspace_is_home();

// Single-line describe of current state for the startup banner / status
// command. Examples:
//   "sandbox: active (mudbin)"
//   "sandbox: active (mudbin) · read-only paths: tool gate only ·
//    processes: not isolated (no user namespaces)"
//   "sandbox: off"
//   "sandbox: requested but mudbin cannot start (needs Landlock ABI 12, ...)"
[[nodiscard]] std::string describe_state();

// A load-bearing wall that the SHIPPED posture builds below full strength on
// this host, from the compile init() ran. Empty when every one is strong or
// there is no mudbin posture. The banner, the settings row and the model's
// stanza all read this one list, so they cannot disagree about the host.
struct DegradedWall {
    std::string wall;        // mudbin's name: "network.isolation"
    std::string strength;    // "partial" | "none"
    std::string mechanism;   // what mudbin used instead, or why not
};
[[nodiscard]] std::vector<DegradedWall> degraded_walls();
// Why the host falls short, when it is one fact: "no user namespaces".
// Empty when the walls fall short for different reasons.
[[nodiscard]] std::string degraded_reason();
// The banner phrase ("network: shared with this host") and what it means for
// a command, phrased for the model ("...; do not probe local services").
// Pure: tests drive them with any wall.
[[nodiscard]] std::string degraded_phrase(const DegradedWall& w);
[[nodiscard]] std::string degraded_meaning(const DegradedWall& w);

// Run a shell command, wrapping it in the active sandbox when one
// exists. Same shape as util::run_command_s — drop-in replacement for
// the bash tool. When sandbox is Off / unavailable, falls through to
// the normal subprocess runner so behavior is preserved.
[[nodiscard]] SubprocessResult run_shell_command(
    std::string_view cmd,
    std::size_t max_bytes,
    std::chrono::seconds timeout);

// The same, with bytes fed to the command's stdin and stderr kept apart in
// SubprocessResult::err. For hooks, which read a JSON payload on stdin and
// answer with JSON on stdout. No denial note: the caller decides what the
// model sees.
[[nodiscard]] SubprocessResult run_shell_command_io(
    std::string_view cmd,
    std::string stdin_data,
    std::size_t max_bytes,
    std::chrono::seconds timeout);

// argv-form variant for callers that already build a typed argv (e.g.
// `diagnostics` invoking `cmake --build build`). Same wrap policy as
// the shell variant: the sandbox applied when active, no-op otherwise.
// Wraps without going through `sh -c`, preserving exact argv semantics
// that matter for things like commit messages with quotes / `$vars`.
[[nodiscard]] SubprocessResult run_argv(
    const std::vector<std::string>& argv,
    std::size_t max_bytes,
    std::chrono::seconds timeout);

// jibe's OWN git calls (file signals, checkpoints): `git <args>` over the
// repo at `repo_root`. A repository's config can name programs git runs
// (core.fsmonitor, filters, diff drivers), so these never run unconfined
// while a sandbox exists: confined with `repo_root` standing in for the
// workspace, so a repo above the workspace stays writable and its hooks and
// config stay read-only. No denial note and no blocked-feed records: the
// output is parsed, and a refusal here is jibe's, not the agent's.
// Without a sandbox, runs on the host with every program-naming key jibe
// can override turned off. `env` adds variables (GIT_INDEX_FILE).
// `sandbox_root`, when set, is the sandbox's workspace instead of `repo_root`:
// git runs in `repo_root` (a subdirectory, so its output is relative to it)
// while the sandbox covers the whole repo, .git included.
// `trusted`, when it walked `sandbox_root`, is reused instead of a fresh walk,
// so several calls in a row cost one walk.
[[nodiscard]] SubprocessResult run_git_confined(
    const std::string& repo_root,
    const std::vector<std::string>& args,
    std::size_t max_bytes,
    std::chrono::seconds timeout,
    const std::vector<std::pair<std::string, std::string>>& env = {},
    const std::string& sandbox_root = {},
    const handoff::TrustedSnapshot* trusted = nullptr);

// Escape a path for safe interpolation into the macOS sandbox-exec (SBPL)
// profile string. Exposed for testing the injection-hardening: `\` and `"`
// are backslash-escaped; a path containing a control character (which SBPL
// string literals can't represent) yields an EMPTY string so the caller
// omits the clause and fails closed. A path with no special chars is returned
// unchanged. On non-Apple builds this is a trivial passthrough of the same
// rules (kept cross-platform so the test compiles everywhere).
[[nodiscard]] std::string sbpl_escape(std::string_view path);

// Spawn `argv` inside the active sandbox, with both streams on `out_fd`.
//
// The posture is built HERE rather than handed out, because building it is
// the sandbox's job and a caller that assembles its own would be a second
// policy. exec.cpp used to reach for mudbin_posture_for_test() to do this,
// which worked and was a lie: a `_for_test` seam in the production path.
//
// `cwd` is applied as a real directory change by the sandbox, not as a
// `cd ... &&` prefix on a shell string -- the prefix is re-parsed by the
// shell and denied by the boundary, which is how a background session died
// with "cd: Operation not permitted" while the identical foreground command
// worked.
//
// Returns started=false with a reason when no mudbin backend is active.
// `extra_roots` are writable on top of the workspace (an editor session's
// additional folders). `trusted`, when the caller already took a snapshot of
// the workspace's trusted paths, is reused for the read-only binds instead of
// walking the tree again.
[[nodiscard]] mudbin_backend::SpawnResult spawn_in_sandbox(
    const std::vector<std::string>& argv, std::string_view cwd, int out_fd,
    const std::vector<std::string>& extra_roots = {},
    const handoff::TrustedSnapshot* trusted = nullptr,
    const std::vector<std::pair<std::string, std::string>>& env = {},
    int err_fd = -1,    // -1: stderr shares out_fd
    int in_fd = -1);    // -1: stdin is /dev/null


// Testing hook: the REAL mudbin posture this process would build from the
// sealed config snapshot right now, including the non-configurable masks and
// workspace sweep in sandbox.cpp. Empty/default on non-Linux builds.
[[nodiscard]] mudbin_backend::Posture mudbin_posture_for_test();

// The configured write paths that reach jibe's own config. Commands never get
// them; startup names them so the user knows why.
[[nodiscard]] std::vector<std::string> write_paths_over_own_config();
// Is `path` one of `roots`, above one, or inside one (as spelled and as resolved)?
[[nodiscard]] bool reaches_own_config(std::string_view path, const std::vector<std::filesystem::path>& roots);
// The shipped posture over `root` (the workspace when empty): the session takes its trust pins.
[[nodiscard]] mudbin_backend::Posture session_posture(std::string_view root = {});
// Every grant any command may hold (the workspace posture, plus jibe's own git
// over `repo_root`). The session harness's Landlock rules must cover them all.
[[nodiscard]] std::vector<mudbin_backend::Grant> command_reach(std::string_view repo_root);
// The namespaces and capabilities a command's setup uses, under the shipped
// posture. The session harness's Landlock layer allows exactly these.
[[nodiscard]] mudbin_backend::SetupNeeds command_setup_needs();

// True when a command runs a JIT runtime (node, npm, deno, bun, java, ...)
// that needs RWX pages. Below Strict such a command gets W^X lifted, since
// it cannot start otherwise. Matches any word of a shell string by basename.
[[nodiscard]] bool command_needs_jit(std::string_view cmd) noexcept;

} // namespace jibe::tools::util::sandbox
