#pragma once
// jibe::dirs — WHERE jibe's bytes live, and HOW LONG they live there.
//
// The write-side peer of jibe::scope.
//
// scope made config LOOKUP total: one algebra (Locus × Dialect), provenance
// on every hit, no caller re-deriving precedence. It answers "where do I
// READ this from?".
//
// Nothing answered "where do I WRITE this to?", and that half grew the way
// config did before scope: one decision at a time, at each call site. The
// result, measured:
//
//   - memory clamps its project path to project_root()
//   - skills deliberately passes "." and carries a NOTE explaining why it
//     disagrees with memory
//
// A comment explaining why one consumer disagrees with another is the shape
// of a missing primitive.
//
// ── The contract, and why it is shaped like scope's ──────────────────────
//
// A caller hands over a Spec: which root, what leaf, which override var,
// how long it lives. dirs knows NOTHING about who its callers are — no enum
// of features, no filenames baked in here. That would invert the dependency
// and turn this primitive into a registry of everything downstream, which
// is precisely the property that makes scope::Layout work.
//
//     jibe::scope  :  Layout  →  read roots, by precedence
//     jibe::dirs   :  Spec    →  one write root, with a lifecycle
//
// Total, not partial: every resolution yields a path AND its provenance, or
// a typed error. Never an empty path that each caller re-interprets — that
// pattern is what scope-model.md calls "partial functions pretending to be
// total", and it is how the MCP "toggled the wrong file" bug happened.

#include <chrono>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace jibe::dirs {

namespace fs = std::filesystem;

// ── Root: whose tree, and therefore what it follows ──────────────────────
// Two values, not five. The long note in util/user_root.hpp argues why
// jibe has ONE user root rather than XDG's four; the same reasoning caps
// this enum. A root exists here only when it answers a genuinely different
// question about WHAT THE DATA FOLLOWS.
enum class Root {
    // ~/.jibe — follows the HUMAN. Settings, credentials, threads,
    // learned memory, logs: things that should be identical regardless of
    // which checkout you are standing in.
    User,

    // <anchor>/.jibe — follows the CODE. Retrieval indexes, feedback:
    // things that are meaningless away from the tree that produced them and
    // must not be shared between unrelated checkouts.
    Project,
};

// ── Spec: what a feature declares about its own storage ──────────────────
struct Spec {
    Root root = Root::User;

    // The leaf under the resolved root. A subdirectory name ("threads");
    // dirs only ever joins it on.
    //
    // EMPTY means "the root itself", for a caller that owns its own
    // filenames and just wants the directory. Resolution special-cases it so the
    // result has no trailing separator — `root / ""` names the same
    // directory but compares UNEQUAL to `root`, which silently breaks any
    // "did this path move?" comparison.
    std::string_view leaf;

    // Override variable, JIBE_<NAME>_DIR. Every directory has one.
    std::string_view env = {};

    // Force 0700 on the resolved directory. The default is inherited from
    // the root, which is enough for the default path and NOT enough for an
    // override that may point at a 0755 directory the user already made.
    bool owner_only = false;

    // One line on how long things live here, for `jibe config`.
    std::string_view retention = {};
};

// ── Origin: provenance, for the same reason scope tracks Source ──────────
// A user who set a variable and did not get it deserves to know, and a
// Storage pane cannot honestly report "where are my bytes" from a bare
// path. Keeping this on the result is what makes the fallback case
// debuggable instead of mysterious.
enum class Origin {
    Default,            // <root>/<leaf>
    Override,           // $env named it, and it worked
    OverrideFellBack,   // $env named it, it was unusable, we warned + defaulted
};

struct Resolved {
    fs::path path;
    Origin   origin = Origin::Default;

    // The root `path` sits under, before `leaf` was joined. Carried so a
    // caller can resolve siblings without re-deriving the root.
    fs::path root;

    [[nodiscard]] bool overridden() const noexcept {
        return origin != Origin::Default;
    }
};

// ── Error: typed, because "empty path" is not an error report ────────────
struct Error {
    enum class Kind {
        NoRoot,          // user root unresolvable (no HOME) or no project anchor
        NotWritable,     // the anchor exists but we cannot write under it
        Unusable,        // both the override AND the default failed
    };
    Kind        kind = Kind::NoRoot;
    std::string detail;
};

[[nodiscard]] std::string_view to_string(Error::Kind) noexcept;

// ── Resolution ───────────────────────────────────────────────────────────

// Resolve (and create) the directory for `spec`.
//
// Override semantics are inherited verbatim from user_root's
// resolve_subdir(), because they were already right:
//
//   - $env wins when set and NON-EMPTY. An exported-but-blank variable is a
//     common shell accident and relocates nothing.
//   - A RELATIVE override resolves against the root, never the process CWD.
//     `JIBE_LOGS_DIR=logs2` has to mean ONE directory, not a different
//     one for every directory jibe is launched from.
//   - A failed override WARNS ONCE and falls back. Silently papering over
//     it with the default tells the user the wrong thing twice: the setting
//     did not take, and nothing said so.
[[nodiscard]] std::expected<Resolved, Error> resolve(const Spec& spec);

// Resolve without creating anything, and without warning. For probes and
// for UI that wants to report a location it is not about to write to.
[[nodiscard]] std::expected<Resolved, Error> resolve_dry(const Spec& spec);

// ── The project storage anchor ───────────────────────────────────────────
//
// NOT project_root(), and the difference is load-bearing.
//
// project_root() is documented as "the process cwd, clamped inside the
// access boundary". It does not walk up. That is RIGHT for its job —
// relative tool paths must track where the user is standing, so
// `read src/foo.cpp` lands in the launched project and not at /src/foo.cpp.
//
// It is wrong for storage, because it moves. Launch from a subdirectory and
// you get a SECOND index: `cd src/ && jibe` builds its own 82 MB
// <cwd>/.jibe because current_path() moved and nothing anchored it.
//
// So storage asks a different question and gets its own answer: the nearest
// enclosing directory holding a project marker, falling back to
// project_root() when there is none. Both are then subject to scope's
// usable_project_root() guard — "/" is jibe's unrestricted-access
// sentinel and never a place to scatter state.
//
// Deliberately leaving project_root() alone. Unifying them would reintroduce
// one bug or the other.
[[nodiscard]] fs::path project_anchor();

// Markers searched for, nearest-first. Order is not significance: the walk
// stops at the first directory containing ANY of them.
[[nodiscard]] std::span<const std::string_view> project_markers() noexcept;

// Gives a project's .jibe a .gitignore of `*` when it has none, so its state
// is never committed. Never rewrites one: the user may have chosen to track part.
void ensure_self_ignored(const fs::path& dot_jibe);

}  // namespace jibe::dirs
