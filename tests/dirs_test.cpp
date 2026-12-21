// dirs_test.cpp — jibe::dirs, the write-side storage primitive.
//
// The properties worth pinning, and the bug each one guards:
//
//   1. default resolution + provenance (Origin::Default)
//   2. an absolute override wins                      (#58's whole point)
//   3. a RELATIVE override resolves against the ROOT, not the cwd — the
//      "one directory, not one per launch dir" rule
//   4. an EMPTY override counts as unset (exported-but-blank is a common
//      shell accident and must relocate nothing)
//   5. an UNUSABLE override warns and falls back, reporting
//      Origin::OverrideFellBack rather than silently papering over it
//   6. a non-overridable Spec ignores the environment entirely (credentials
//      must not relocate because of a line in a shell profile)
//   7. owner_only forces 0700 even when the override points at a 0755 dir
//   8. project_anchor() WALKS UP to a marker — the `cd src/ && jibe`
//      duplicate-index bug (#61). This is the one project_root() cannot do,
//      since it is the cwd clamped, and the reason dirs has its own anchor.
//   9. a markerless tree falls back to the cwd, so behaviour is unchanged
//      from before this primitive existed
//  10. Root::Project hangs off <anchor>/.jibe
//  11. resolve_dry() creates nothing
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

#include "jibe/dirs/dirs.hpp"
#include "jibe/tool/util/fs_helpers.hpp"

namespace fs = std::filesystem;
using namespace jibe::dirs;

namespace {

fs::path g_sandbox;
int g_failures = 0;

void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
}

void touch(const fs::path& p) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << "x";
}

unsigned mode_of(const fs::path& p) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) return 0;
    return st.st_mode & 07777;
}

}  // namespace

int main() {
    g_sandbox = fs::temp_directory_path() /
                ("jibe_dirs_test_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(g_sandbox, ec);

    const fs::path home = g_sandbox / "home";
    fs::create_directories(home);
    ::setenv("HOME", home.c_str(), 1);
    ::unsetenv("JIBE_HOME");
    ::unsetenv("XDG_CONFIG_HOME");
    ::unsetenv("JIBE_TEST_DIR");

    const fs::path root = home / ".jibe";

    // ── 1. default resolution ────────────────────────────────────────────
    {
        const Spec s{.root = Root::User, .leaf = "widgets", .env = "JIBE_TEST_DIR"};
        auto r = resolve(s);
        check(r.has_value(), "default: resolved");
        if (r) {
            check(r->path == root / "widgets", "default: path under root");
            check(r->origin == Origin::Default, "default: origin");
            check(!r->overridden(), "default: not overridden");
            check(fs::is_directory(r->path), "default: created");
            check(r->root == root, "default: root reported");
        }
    }

    // ── 2. absolute override wins ────────────────────────────────────────
    {
        const fs::path elsewhere = g_sandbox / "elsewhere";
        ::setenv("JIBE_TEST_DIR", elsewhere.c_str(), 1);
        const Spec s{.root = Root::User, .leaf = "widgets", .env = "JIBE_TEST_DIR"};
        auto r = resolve(s);
        check(r.has_value(), "abs override: resolved");
        if (r) {
            check(r->path == elsewhere, "abs override: path honoured");
            check(r->origin == Origin::Override, "abs override: origin");
            check(fs::is_directory(elsewhere), "abs override: created");
        }
    }

    // ── 3. a relative override resolves against the ROOT, not the cwd ────
    // The rule that makes an override mean ONE directory rather than a
    // different one for every directory jibe is launched from.
    {
        ::setenv("JIBE_TEST_DIR", "widgets2", 1);
        const fs::path cwd_before = fs::current_path();
        fs::create_directories(g_sandbox / "unrelated");
        fs::current_path(g_sandbox / "unrelated");

        const Spec s{.root = Root::User, .leaf = "widgets", .env = "JIBE_TEST_DIR"};
        auto r = resolve(s);
        check(r.has_value(), "rel override: resolved");
        if (r) {
            check(r->path == root / "widgets2", "rel override: under root, not cwd");
            check(r->path.parent_path() != g_sandbox / "unrelated",
                  "rel override: did NOT resolve against cwd");
        }
        fs::current_path(cwd_before);
    }

    // ── 4. empty means unset ─────────────────────────────────────────────
    {
        ::setenv("JIBE_TEST_DIR", "", 1);
        const Spec s{.root = Root::User, .leaf = "widgets", .env = "JIBE_TEST_DIR"};
        auto r = resolve(s);
        check(r.has_value(), "empty override: resolved");
        if (r) {
            check(r->path == root / "widgets", "empty override: treated as unset");
            check(r->origin == Origin::Default, "empty override: origin is Default");
        }
    }

    // ── 5. unusable override warns + falls back, and SAYS so ─────────────
    // A file in the way is the single most likely mistake. The warning text
    // is checked by eye; what the test pins is that we fall back AND report
    // it, rather than silently serving the default as if nothing happened.
    {
        const fs::path blocker = g_sandbox / "a-file-not-a-dir";
        touch(blocker);
        ::setenv("JIBE_TEST_DIR", blocker.c_str(), 1);
        const Spec s{.root = Root::User, .leaf = "widgets", .env = "JIBE_TEST_DIR"};
        auto r = resolve(s);
        check(r.has_value(), "bad override: still resolves");
        if (r) {
            check(r->path == root / "widgets", "bad override: fell back to default");
            check(r->origin == Origin::OverrideFellBack,
                  "bad override: origin records the fallback");
            check(r->overridden(), "bad override: overridden() is true");
        }
        ::unsetenv("JIBE_TEST_DIR");
    }

    // ── 6. a non-overridable Spec ignores the environment ────────────────
    {
        ::setenv("JIBE_TEST_DIR", (g_sandbox / "ignored").c_str(), 1);
        const Spec s{.root = Root::User, .leaf = "secrets"};  // no .env
        auto r = resolve(s);
        check(r.has_value(), "no-env: resolved");
        if (r) {
            check(r->path == root / "secrets", "no-env: env ignored");
            check(r->origin == Origin::Default, "no-env: origin is Default");
        }
        ::unsetenv("JIBE_TEST_DIR");
    }

    // ── 7. owner_only forces 0700 on an override we did not create ───────
    {
        const fs::path loose = g_sandbox / "loose";
        fs::create_directories(loose);
        ::chmod(loose.c_str(), 0755);
        check(mode_of(loose) == 0755, "owner_only: precondition is 0755");

        ::setenv("JIBE_TEST_DIR", loose.c_str(), 1);
        const Spec s{.root = Root::User, .leaf = "private",
                     .env = "JIBE_TEST_DIR", .owner_only = true};
        auto r = resolve(s);
        check(r.has_value(), "owner_only: resolved");
        if (r) check(mode_of(r->path) == 0700, "owner_only: tightened to 0700");
        ::unsetenv("JIBE_TEST_DIR");
    }

    // ── 8. the anchor WALKS UP to a marker ───────────────────────────────
    // The #61 duplicate-index bug, and the whole reason this is not
    // project_root(): launch from a subdir and the anchor must NOT move.
    {
        const fs::path proj = g_sandbox / "proj";
        const fs::path deep = proj / "src" / "runtime";
        fs::create_directories(deep);
        fs::create_directories(proj / ".git");

        const fs::path cwd_before = fs::current_path();

        fs::current_path(proj);
        jibe::tools::util::set_workspace_root(::jibe::IoAccess::grant(), proj);
        const fs::path from_top = project_anchor();

        fs::current_path(deep);
        jibe::tools::util::set_workspace_root(::jibe::IoAccess::grant(), deep);
        const fs::path from_deep = project_anchor();

        check(from_top == fs::weakly_canonical(proj), "anchor: found from top");
        check(from_deep == fs::weakly_canonical(proj),
              "anchor: WALKED UP from src/runtime to the .git root");
        check(from_top == from_deep,
              "anchor: stable regardless of launch dir (the #61 fix)");

        // And the storage path that follows from it.
        const Spec s{.root = Root::Project, .leaf = "rag"};
        auto r = resolve(s);
        check(r.has_value(), "project: resolved");
        if (r) {
            check(r->path == fs::weakly_canonical(proj) / ".jibe" / "rag",
                  "project: <anchor>/.jibe/<leaf>");
            check(fs::is_directory(r->path), "project: created");
        }

        fs::current_path(cwd_before);
    }

    // ── 9. a markerless tree falls back to the cwd ───────────────────────
    // Behaviour must be unchanged from before this primitive existed, so a
    // tree with no .git still stores rather than refusing.
    {
        const fs::path bare = g_sandbox / "bare";
        fs::create_directories(bare);
        const fs::path cwd_before = fs::current_path();

        // The premise is "no marker anywhere above". The sandbox lives in
        // the temp dir, so a marker on one of ITS ancestors (a dev box with
        // TEMP=C:\Develop\Temp next to C:\Develop\.jibe) makes the
        // walk-up legitimately stop there; that's the environment, not a
        // bug, so the case can't be built and is skipped.
        fs::path marked_ancestor;
        for (fs::path p = fs::weakly_canonical(bare); ; p = p.parent_path()) {
            for (std::string_view m : project_markers()) {
                std::error_code mec;
                if (fs::exists(p / fs::path{m}, mec)) { marked_ancestor = p; break; }
            }
            if (!marked_ancestor.empty() || p == p.parent_path()) break;
        }

        fs::current_path(bare);
        jibe::tools::util::set_workspace_root(::jibe::IoAccess::grant(), bare);
        const fs::path a = project_anchor();
        if (marked_ancestor.empty())
            check(a == fs::weakly_canonical(bare), "markerless: falls back to cwd");
        else
            std::fprintf(stderr, "skip: markerless case -- %s carries a project "
                                 "marker above the temp dir\n",
                         marked_ancestor.string().c_str());

        fs::current_path(cwd_before);
    }

    // ── 10. resolve_dry creates nothing ──────────────────────────────────
    {
        const Spec s{.root = Root::User, .leaf = "never-made"};
        auto r = resolve_dry(s);
        check(r.has_value(), "dry: resolved");
        if (r) {
            check(r->path == root / "never-made", "dry: path computed");
            check(!fs::exists(r->path), "dry: nothing created");
        }
    }

    // ── 11. an empty-leaf Spec with an override ─────────────────────────
    // An empty leaf wants the .jibe root itself (the caller adds
    // its own filename). Pinned here because an
    // empty leaf is an easy thing to break with a stray path join, and
    // because this is the exact shape #61's fix ships.
    {
        const fs::path proj = g_sandbox / "idxproj";
        const fs::path deep = proj / "src" / "idx";
        fs::create_directories(deep);
        fs::create_directories(proj / ".git");
        const fs::path cwd_before = fs::current_path();

        const Spec idx{.root = Root::Project, .leaf = "", .env = "JIBE_INDEX_DIR"};

        fs::current_path(proj);
        jibe::tools::util::set_workspace_root(::jibe::IoAccess::grant(), proj);
        auto top = resolve(idx);

        fs::current_path(deep);
        jibe::tools::util::set_workspace_root(::jibe::IoAccess::grant(), deep);
        auto sub = resolve(idx);

        check(top.has_value() && sub.has_value(), "index spec: resolved from both");
        if (top && sub) {
            check(top->path == fs::weakly_canonical(proj) / ".jibe",
                  "index spec: empty leaf yields the .jibe root itself");
            check(top->path == sub->path,
                  "index spec: ONE index dir from root and from src/idx (#61)");
        }

        // And the override relocates it, which is the #61 feature half.
        const fs::path moved = g_sandbox / "idxmoved";
        ::setenv("JIBE_INDEX_DIR", moved.c_str(), 1);
        auto over = resolve(idx);
        check(over.has_value(), "index spec: override resolved");
        if (over) {
            check(over->path.parent_path() == moved, "index spec: $JIBE_INDEX_DIR honoured");
            check(over->path.filename().string().starts_with("idxproj-"),
                  "index spec: each project gets its own subfolder under the override");
            check(over->origin == Origin::Override, "index spec: origin is Override");
        }
        // A second project under the same override must not share it.
        {
            const fs::path other = g_sandbox / "otherproj";
            fs::create_directories(other / ".git");
            fs::current_path(other);
            jibe::tools::util::set_workspace_root(::jibe::IoAccess::grant(), other);
            auto o = resolve(idx);
            check(o && over && o->path != over->path,
                  "index spec: two projects never share one override folder");
        }
        ::unsetenv("JIBE_INDEX_DIR");

        fs::current_path(cwd_before);
    }

    // ── resolve_dry agrees with resolve ─────────────────────────────────
    //
    // The observer must predict the writer. `jibe config` resolves dry so
    // that asking where the logs go does not MAKE a logs directory -- but a
    // dry resolve that skips the viability checks reports a path the writer
    // would reject, which is worse than creating the directory: the user is
    // told a location that can never exist.
    //
    // The case that caught it: $JIBE_HOME naming a FILE. `<file>/threads`
    // is merely ABSENT, which reads as "fine, we'll create it" unless you
    // walk up to the nearest existing ancestor and find a file in the way.
    {
        const fs::path base = g_sandbox / "dry";
        fs::create_directories(base);
        const fs::path afile = base / "a-file";
        { std::ofstream f(afile); f << "x"; }

        const Spec s{.root = Root::User, .leaf = "threads",
                     .env = "JIBE_TEST_DRY"};

        // Override points at a FILE -> the writer warns and falls back, so
        // the dry answer must be the fallback, flagged as such.
        ::setenv("JIBE_TEST_DRY", afile.string().c_str(), 1);
        auto dry = resolve_dry(s);
        auto wet = resolve(s);
        check(dry.has_value() && wet.has_value(), "dry: both resolve");
        if (dry && wet) {
            check(dry->path == wet->path,
                  "dry: the path matches what the writer chose");
            check(dry->origin == wet->origin,
                  "dry: the origin matches too (fell-back, not override)");
            check(dry->origin == Origin::OverrideFellBack,
                  "dry: a file-valued override is reported as fallen back");
        }
        ::unsetenv("JIBE_TEST_DRY");

        // And a dry resolve still creates NOTHING -- that is the whole
        // reason it exists.
        const fs::path probe = base / "never-made";
        const Spec q{.root = Root::User, .leaf = "", .env = "JIBE_TEST_DRY2"};
        ::setenv("JIBE_TEST_DRY2", probe.string().c_str(), 1);
        (void)resolve_dry(q);
        check(!fs::exists(probe), "dry: resolves without creating");
        ::unsetenv("JIBE_TEST_DRY2");
    }

    // ── the project root ignores itself ───────────────────────────────
    //
    // <project>/.jibe holds derived state -- tens of MB of retrieval index
    // -- next to a user's source. jibe's own .gitignore protects jibe's
    // repo and nobody else's: in any other checkout, the first `git add -A`
    // after a warm index stages the lot. Shipping the rule INSIDE the
    // directory makes it structural instead of folklore.
    {
        const fs::path proj = g_sandbox / "ignoreproj";
        fs::create_directories(proj / ".git");
        const fs::path cwd_before = fs::current_path();
        fs::current_path(proj);
        jibe::tools::util::set_workspace_root(::jibe::IoAccess::grant(), proj);

        const Spec s{.root = Root::Project, .leaf = ""};
        auto d = resolve(s);
        check(d.has_value(), "ignore: project spec resolves");
        if (d) {
            const fs::path ig = d->root / ".gitignore";
            check(fs::exists(ig), "ignore: .gitignore written on creation");
            std::ifstream in(ig);
            std::string body((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
            check(body.find("\n*\n") != std::string::npos
                      || body.rfind("*\n") != std::string::npos,
                  "ignore: the rule ignores everything in here");

            // NEVER clobbered. A user who wants to commit part of .jibe
            // (a shared skills/ dir is a real use) edits this file, and a
            // tool that rewrote it every launch would be a tool that argues.
            {
                std::ofstream out(ig, std::ios::trunc);
                out << "# mine\n*.ragdb\n";
            }
            (void)resolve(s);
            std::ifstream again(ig);
            std::string after((std::istreambuf_iterator<char>(again)),
                               std::istreambuf_iterator<char>());
            check(after == "# mine\n*.ragdb\n",
                  "ignore: a user-edited file is left alone");
        }

        // The USER root gets no such file -- ~/.jibe is not inside a
        // repository, so the rule would be noise.
        const Spec u{.root = Root::User, .leaf = "threads"};
        if (auto ud = resolve(u))
            check(!fs::exists(ud->root / ".gitignore"),
                  "ignore: user root is left alone");

        fs::current_path(cwd_before);
    }

    // ── one override location, many projects ────────────────────────────
    //
    // #61's worry: point two checkouts at one directory and they land on
    // the same filenames. Nothing corrupts -- the index meta records its
    // corpus root and refuses a foreign one -- but each switch then costs a
    // full re-index, which is worse than the disk it saved.
    {
        const fs::path p1 = g_sandbox / "shareda";
        const fs::path p2 = g_sandbox / "sharedb";
        const fs::path shared = g_sandbox / "onedir";
        fs::create_directories(p1 / ".git");
        fs::create_directories(p2 / ".git");
        const fs::path cwd_before = fs::current_path();

        const Spec s{.root = Root::Project, .leaf = "cache"};
        ::setenv("JIBE_PROJECT_DIR", shared.string().c_str(), 1);

        fs::current_path(p1);
        jibe::tools::util::set_workspace_root(::jibe::IoAccess::grant(), p1);
        auto a = resolve(s);

        fs::current_path(p2);
        jibe::tools::util::set_workspace_root(::jibe::IoAccess::grant(), p2);
        auto b = resolve(s);

        ::unsetenv("JIBE_PROJECT_DIR");
        check(a.has_value() && b.has_value(), "shared: both resolve");
        if (a && b) {
            check(a->path != b->path,
                  "two projects under one override get separate directories");
            check(a->path.string().find("shareda-") != std::string::npos,
                  "the basename stays readable");
        }

        // And the DEFAULT keeps no hash -- each project already has its own
        // .jibe, so there is nothing to disambiguate.
        fs::current_path(p1);
        jibe::tools::util::set_workspace_root(::jibe::IoAccess::grant(), p1);
        if (auto d = resolve(s)) {
            // Canonical on both sides: on macOS the temp dir lives under
            // /var, a symlink to /private/var, and the resolver canonicalises.
            std::error_code ec1, ec2;
            const auto want = fs::weakly_canonical(p1 / ".jibe" / "cache", ec1);
            const auto got  = fs::weakly_canonical(d->path, ec2);
            check(got == want, "the default path is plain");
        }

        fs::current_path(cwd_before);
    }

    // ── markers are non-empty and include the common case ────────────────
    {
        auto m = project_markers();
        check(!m.empty(), "markers: non-empty");
        bool has_git = false;
        for (auto s : m) if (s == ".git") has_git = true;
        check(has_git, "markers: .git present");
    }

    fs::remove_all(g_sandbox, ec);

    if (g_failures == 0) {
        std::fprintf(stderr, "all dirs checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "%d dirs check(s) failed\n", g_failures);
    return 1;
}
