// jibe::dirs — the write-side storage primitive. See dirs.hpp for the
// contract and for why it is shaped like scope's.
//
// This file is the impure edge: it reads the environment, stats the disk and
// creates directories. The Spec/Lifecycle types stay pure and testable.

#include <maya/core/target.hpp>
#include "jibe/dirs/dirs.hpp"

#include <maya/runtime.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>
#include <utility>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/util/logx.hpp"
#include "jibe/io/shared_file.hpp"
#include "jibe/util/user_root.hpp"

namespace jibe::dirs {

namespace {

// Markers that identify a project tree. `.git` first because it is the
// overwhelmingly common case and the walk stops at the first hit, so order
// is a cheap latency win rather than a statement about significance.
//
// `.jibe` is included on purpose: a tree that already has jibe state
// IS the anchor, which makes the anchor stable across the migration in
// step 2 (an existing <cwd>/.jibe keeps being found) rather than
// stranding the very files the sweep would then collect.
constexpr std::array<std::string_view, 5> kMarkers{
    ".git", ".jibe", ".agentty", ".hg", ".svn",
};

// "/" (and "C:\") is jibe's unrestricted-access-boundary sentinel, never
// a place to scatter state. Matches scope::usable_project_root() exactly;
// the two must agree or a path readable by scope becomes unwritable here.
[[nodiscard]] bool usable_project_root(const fs::path& p) noexcept {
    if (p.empty()) return false;
    return p != p.root_path();
}

[[nodiscard]] bool dir_is_writable(const fs::path& p) noexcept {
    std::error_code ec;
    if (!fs::is_directory(p, ec)) return false;
    return ::access(p.c_str(), W_OK) == 0;
}

// Warn at most once per variable, process-wide.
//
// Repeating it per call would be worse than silence: these resolvers are
// called from render and retrieval paths, so a broken override would print
// on every frame and bury the one line that mattered.
//
// maya::snapshot, not a lock: these resolvers run from render paths and
// from inside other locks' callers with no capability in hand, and the set
// only ever grows. A lock-free read-mostly value fits that exactly. Two
// threads hitting the same broken override for the first time at the same
// instant could both print -- a duplicated warning line, never a lost one.
void warn_once(std::string_view env, const fs::path& bad,
               const fs::path& fallback, const std::error_code& ec) {
    using Seen = std::set<std::string, std::less<>>;
    static maya::snapshot<Seen> warned;
    if (warned.load()->contains(env)) return;
    // Captureless and owned-value arguments: update() may retry.
    (void)warned.update([](const Seen& old, const std::string& k) {
        Seen next = old;
        next.insert(k);
        return next;
    }, std::string{env});

    // create_directories() leaves `ec` CLEAR when the path already exists
    // as a non-directory -- it did not fail, it had nothing to do -- so
    // reporting ec here printed "Undefined error: 0" for the single most
    // likely mistake (pointing the override at a file). Name that case
    // directly and keep the errno text for everything else. Inherited from
    // user_root's resolve_subdir, which learned it the hard way.
    std::error_code exists_ec;
    const bool in_the_way = fs::exists(bad, exists_ec);
    // Hold the message in a named string: ec.message() returns BY VALUE, so
    // calling .c_str() on the temporary inside a ternary leaves a dangling
    // pointer the moment the full-expression ends.
    const std::string ec_text = ec ? ec.message() : std::string{"cannot create"};
    const std::string why = in_the_way ? std::string{"exists but is not a directory"}
                                       : ec_text;

    std::fprintf(stderr,
                 "jibe: warning: $%.*s='%s' is not usable (%s) — falling back to %s\n",
                 static_cast<int>(env.size()), env.data(),
                 bad.string().c_str(), why.c_str(), fallback.string().c_str());

    AGT_LOG(Persist, Warn, "dirs",
            "override ${} unusable ({}): {} -> falling back to {}",
            env, why, bad.string(), fallback.string());
}

// 8 hex chars identifying a path, for keeping two projects apart under one
// override directory.
//
// FNV-1a rather than std::hash: this lands in a PERSISTED directory name,
// and std::hash is only required to be stable within one run of one program.
// A libstdc++/libc++ difference would silently orphan every index.
[[nodiscard]] std::string path_tag(const fs::path& p) {
    std::uint64_t h = 1469598103934665603ull;
    for (unsigned char c : p.string()) {
        h ^= c;
        h *= 1099511628211ull;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx",
                  static_cast<unsigned long long>(h));
    return std::string{buf, 8};
}

// Resolve the root a Spec hangs off, without touching `leaf`.
[[nodiscard]] std::expected<fs::path, Error> root_for(Root r) {
    switch (r) {
        case Root::User: {
            fs::path p = ::jibe::util::user_root();
            if (p.empty())
                return std::unexpected(Error{Error::Kind::NoRoot,
                                             "no user root (HOME unresolvable)"});
            return p;
        }
        case Root::Project: {
            fs::path a = project_anchor();
            if (a.empty())
                return std::unexpected(Error{Error::Kind::NoRoot,
                                             "no usable project anchor"});

            // $JIBE_PROJECT_DIR moves this root wholesale, the way
            // $JIBE_HOME moves the user one.
            if (const char* v = std::getenv("JIBE_PROJECT_DIR"); v && *v) {
                fs::path given{v};
                // Relative resolves against the anchor, never the cwd: one
                // directory per checkout, not one per launch dir.
                if (given.is_relative()) given = a / given;
                // One override, many projects -- so give each its own
                // subdirectory. Without this two checkouts land on the same
                // filenames, and the index meta's root guard turns that into
                // a full re-index on every switch (#61). Basename to stay
                // readable, hash to disambiguate.
                return given / (a.filename().string() + "-" + path_tag(a));
            }

            if (!dir_is_writable(a))
                return std::unexpected(Error{Error::Kind::NotWritable,
                                             "project anchor is not writable: "
                                                 + a.string()});
            return a / ".jibe";
        }
    }
    return std::unexpected(Error{Error::Kind::NoRoot, "unknown root"});
}

// The shared core. `create` distinguishes resolve() from resolve_dry().
[[nodiscard]] std::expected<Resolved, Error> resolve_impl(const Spec& spec,
                                                          bool create) {
    auto root = root_for(spec.root);
    if (!root) return std::unexpected(root.error());

    // An EMPTY leaf means "the root itself" — a caller that owns its own
    // filename and wants the directory.
    //
    // Must not go through operator/: joining an empty path appends a
    // trailing separator, so `root / ""` compares UNEQUAL to `root` even
    // though it names the same directory. That inequality is invisible
    // until something compares two resolved paths, which is exactly what a
    // "did this move?" check does.
    const fs::path dflt = spec.leaf.empty() ? *root
                                            : *root / fs::path{spec.leaf};

    // $env wins when set and NON-EMPTY. An exported-but-blank variable is a
    // common shell accident and must relocate nothing.
    fs::path chosen = dflt;
    bool overridden = false;
    if (!spec.env.empty()) {
        // getenv needs a NUL-terminated string; Spec carries a view.
        const std::string env_name{spec.env};
        if (const char* v = std::getenv(env_name.c_str()); v && *v) {
            fs::path given{v};
            // A RELATIVE override resolves against the ROOT, never the
            // process CWD: JIBE_LOGS_DIR=logs2 has to mean one
            // directory, not a different one per launch directory.
            chosen = given.is_absolute() ? std::move(given) : *root / given;
            // An absolute override for PROJECT data is shared by every
            // project, so each gets its own subfolder, the same way
            // $JIBE_PROJECT_DIR does. Otherwise two repos fight over one
            // index file and rebuild it on every switch.
            if (spec.root == Root::Project && fs::path{v}.is_absolute()) {
                const fs::path a = project_anchor();
                if (!a.empty()) chosen /= a.filename().string() + "-" + path_tag(a);
            }
            overridden = true;
        }
    }

    Resolved out;
    out.root = *root;
    out.path = chosen;
    out.origin = overridden ? Origin::Override : Origin::Default;

    if (!create) {
        // PREDICT what the creating path would do, without doing it.
        //
        // This early return used to skip every viability check below, so a
        // dry resolve happily reported `$JIBE_HOME/threads` even when
        // $JIBE_HOME named a FILE -- a path that can never exist. The
        // writer warns "will not persist this session" and falls back; the
        // observer stated the broken path as fact.
        //
        // That gap is the whole reason `jibe config` exists to be
        // trustworthy: a tool that describes the program is worthless if it
        // can disagree with it. So mirror the decisions, cheaply -- an
        // existence probe instead of a mkdir.
        // A path is creatable when it is already a directory, OR when the
        // nearest EXISTING ancestor is a directory. Checking only `chosen`
        // itself is not enough: `$JIBE_HOME=/tmp/afile` makes
        // `/tmp/afile/threads` merely absent, which reads as "fine, we'll
        // make it" while mkdir would fail on the file in its path.
        auto creatable = [](fs::path p) {
            std::error_code ec;
            if (fs::is_directory(p, ec)) return true;
            if (fs::exists(p, ec))      return false;   // exists, not a dir
            for (fs::path up = p.parent_path(); !up.empty();
                 up = up.parent_path()) {
                if (fs::is_directory(up, ec)) return true;
                if (fs::exists(up, ec))       return false;  // a FILE in the way
                if (up == up.parent_path())   break;
            }
            return false;
        };
        if (!creatable(chosen)) {
            if (!overridden)
                return std::unexpected(Error{Error::Kind::Unusable,
                                             "cannot create " + chosen.string()});
            // Same fallback the writer takes, reported the same way, so the
            // Origin a caller prints matches the one it would really get.
            out.path   = dflt;
            out.origin = Origin::OverrideFellBack;
            if (!creatable(dflt))
                return std::unexpected(
                    Error{Error::Kind::Unusable,
                          "neither override nor default usable: " + dflt.string()});
        }
        return out;
    }

    std::error_code ec;
    fs::create_directories(chosen, ec);

    if (!fs::is_directory(chosen, ec)) {
        if (!overridden) {
            // The DEFAULT is unusable. Nothing to fall back to, so this is
            // a hard error rather than a warning -- returning a path we
            // know does not work is how callers end up reporting
            // "Undefined error: 0" from somewhere else entirely.
            return std::unexpected(Error{Error::Kind::Unusable,
                                         "cannot create " + chosen.string()});
        }
        warn_once(spec.env, chosen, dflt, ec);
        chosen = dflt;
        std::error_code dec;
        fs::create_directories(chosen, dec);
        if (!fs::is_directory(chosen, dec))
            return std::unexpected(Error{Error::Kind::Unusable,
                                         "neither override nor default usable: "
                                             + dflt.string()});
        out.path = chosen;
        out.origin = Origin::OverrideFellBack;
    }

    // The default inherits 0700 from the root; an override can point
    // anywhere, including a 0755 directory the user already created. This
    // is the one place the bit has to be set explicitly rather than assumed.
    if (spec.owner_only) ::chmod(chosen.c_str(), S_IRWXU);

    // Make the PROJECT root self-ignoring, once, when we create it.
    //
    // <project>/.jibe holds derived state -- a 33 MB retrieval index in
    // this very repo -- next to a user's source tree. jibe's own
    // .gitignore lists it, but that protects nobody else: in any OTHER
    // checkout the first `git add -A` after a warm index stages tens of
    // megabytes of binary, and the author finds out at review time.
    //
    // Shipping the rule INSIDE the directory makes it structural rather
    // than something every user must know to write. The file ignores its own
    // directory, so it is also the only thing in there git can see.
    //
    // Best-effort and never overwritten: a user who deliberately commits
    // part of .jibe (a shared skills/ dir is a real use) edits this file,
    // and a tool that rewrites it every launch would be a tool that argues.
    if (spec.root == Root::Project && !out.root.empty()) {
        // Created only if absent (an exclusive create, so two jibe
        // starting together can't half-write it or clobber the user's).
        const fs::path ignore = out.root / ".gitignore";
        std::error_code gec;
        if (!fs::exists(ignore, gec))
            (void)persistence::detail::create_in_section(ignore.string(),
                "# jibe's project state. Derived data (retrieval indexes, caches)\n"
                "# lives here and should not be committed.\n"
                "# Delete a line to start tracking something; jibe won't rewrite this.\n"
                "*\n", 0644);
    }

    AGT_LOG(Persist, Debug, "dirs", "resolved {} -> {} ({})",
            spec.leaf, out.path.string(),
            out.origin == Origin::Default         ? "default"
            : out.origin == Origin::Override      ? "override"
                                                  : "override-fell-back");
    return out;
}

}  // namespace

std::string_view to_string(Error::Kind k) noexcept {
    switch (k) {
        case Error::Kind::NoRoot:      return "no-root";
        case Error::Kind::NotWritable: return "not-writable";
        case Error::Kind::Unusable:    return "unusable";
    }
    return "unknown";
}

std::span<const std::string_view> project_markers() noexcept {
    return {kMarkers.data(), kMarkers.size()};
}

fs::path project_anchor() {
    // Start from project_root() -- the cwd, already clamped inside the
    // access boundary -- so the walk can never begin outside the sandbox.
    fs::path start = ::jibe::tools::util::project_root();
    if (start.empty()) return {};

    std::error_code ec;
    fs::path cur = fs::weakly_canonical(start, ec);
    if (ec) cur = start;

    // Walk up to the nearest marker. Stops at the root path, so a tree with
    // no marker at all falls through to the clamped cwd rather than
    // escaping to "/".
    for (fs::path p = cur; usable_project_root(p); p = p.parent_path()) {
        for (std::string_view m : kMarkers) {
            std::error_code mec;
            if (fs::exists(p / fs::path{m}, mec)) {
                AGT_LOG(Persist, Debug, "dirs", "anchor {} (marker {})",
                        p.string(), m);
                return p;
            }
        }
        if (p == p.parent_path()) break;  // defensive: no infinite loop
    }

    // No marker anywhere above us. Fall back to the clamped cwd, which is
    // what every consumer did before this existed -- so a markerless tree
    // behaves exactly as it does today instead of refusing to store.
    if (!usable_project_root(cur)) return {};
    AGT_LOG(Persist, Debug, "dirs", "anchor {} (no marker, cwd fallback)",
            cur.string());
    return cur;
}

std::expected<Resolved, Error> resolve(const Spec& spec) {
    return resolve_impl(spec, /*create=*/true);
}

std::expected<Resolved, Error> resolve_dry(const Spec& spec) {
    return resolve_impl(spec, /*create=*/false);
}

}  // namespace jibe::dirs
