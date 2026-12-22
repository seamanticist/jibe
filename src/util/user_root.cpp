// jibe::util::user_root — impl. See the header for the single-root
// rationale (why ~/.jibe and not $XDG_CONFIG_HOME/jibe).
#include "jibe/util/user_root.hpp"
#include "jibe/util/home_dir.hpp"
#include "jibe/util/instance.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <maya/runtime.hpp>
#include <set>
#include <string>
#include <system_error>
#include <utility>

#include <sys/stat.h>   // chmod
#include <pwd.h>        // getpwuid — env-proof home for the test tripwire
#include <unistd.h>     // getuid

namespace jibe::util {

namespace fs = std::filesystem;

namespace {

// The developer's TRUE home, from the password database — not $HOME,
// which tests routinely repoint at a temp dir. Used only by the test
// tripwire below to answer "is this the real store?" in a way no env
// mutation (and no static-init ordering) can confuse. Empty on
// platforms/paths where it can't be determined, which disarms the
// guard rather than risking a false abort.
fs::path passwd_home() {
    if (const char* p = std::getenv("JIBE_TEST_FAKE_PASSWD_HOME"))
        return fs::path{p};                 // escape hatch for the guard's own test
    if (const struct passwd* pw = ::getpwuid(::getuid());
        pw && pw->pw_dir && *pw->pw_dir)
        return fs::path{pw->pw_dir};
    return {};
}

// Resolve the root: $JIBE_HOME, else ~/.jibe. No side effects.
fs::path resolve_root() {
    if (const char* h = std::getenv("JIBE_HOME"); h && *h) return fs::path{h};
    fs::path home = home_dir();
    if (home.empty()) return {};
    return home / ".jibe";
}

// Resolve one overridable subdirectory.
//
// `$env` wins when set and non-empty; otherwise `leaf` under the root.
// A RELATIVE override is resolved against the user root, never against
// the process CWD: `JIBE_LOGS_DIR=logs2` has to mean one directory,
// not a different one for every directory jibe is launched from.
//
// Failure to create the override is NOT silently papered over with the
// default. A user who points logs at an unmounted drive and gets them in
// ~/.jibe anyway has been given the wrong answer twice: the setting
// did not take, and nothing said so. Warn once, then fall back — losing
// diagnostics entirely is worse than writing them to the default place,
// but only if the user is told which happened.
fs::path subdir_under(const fs::path& root, const char* env, const char* leaf,
                      bool owner_only);

fs::path resolve_subdir(const char* env, const char* leaf, bool owner_only) {
    return subdir_under(user_root(), env, leaf, owner_only);
}

fs::path subdir_under(const fs::path& root, const char* env, const char* leaf,
                      bool owner_only) {
    (void)owner_only;
    if (root.empty()) return root;

    fs::path p;
    bool overridden = false;
    if (const char* v = std::getenv(env); v && *v) {
        fs::path given{v};
        p = given.is_absolute() ? std::move(given) : root / given;
        overridden = true;
    } else {
        p = root / leaf;
    }

    std::error_code ec;
    fs::create_directories(p, ec);
    if (overridden && !fs::is_directory(p, ec)) {
        // maya::snapshot rather than a lock: this resolver is reached from
        // anywhere (including under ranked locks) with no capability to
        // thread, and the set only ever grows. Lock-free read-then-insert;
        // two threads hitting the same broken override in the same instant
        // may both warn, which is harmless.
        static maya::snapshot<std::set<std::string>> warned;
        const std::string key{env};
        if (warned.load()->contains(key)) return root / leaf;
        (void)warned.update([](const std::set<std::string>& old, const std::string& k) {
            auto next = old;
            next.insert(k);
            return next;
        }, key);
        // create_directories() leaves `ec` CLEAR when the path already
        // exists as a non-directory -- it did not fail, it had nothing to
        // do -- so reporting ec here printed "Undefined error: 0" for the
        // single most likely mistake (pointing the override at a file).
        // Name that case directly and keep the errno text for the rest.
        std::error_code exists_ec;
        const bool in_the_way = fs::exists(p, exists_ec);
        std::fprintf(stderr,
            "jibe: warning: $%s='%s' is not usable (%s) — falling back to %s\n",
            env, p.string().c_str(),
            in_the_way ? "exists but is not a directory"
                       : (ec ? ec.message().c_str() : "cannot create"),
            (root / leaf).string().c_str());
        p = root / leaf;
        fs::create_directories(p, ec);
    }
    if (owner_only) ::chmod(p.c_str(), S_IRWXU);
    return p;
}

}  // namespace

fs::path user_root() {
    fs::path root = resolve_root();
    if (root.empty()) return root;

    // ── Test-isolation tripwire ──────────────────────────────────
    // A test binary that touches the DEVELOPER'S REAL ~/.jibe writes
    // into their live credential store, account registry and threads.
    // That is exactly what happened when the single-root consolidation
    // repointed config_dir() at JIBE_HOME while five credential tests
    // still isolated via XDG_CONFIG_HOME — their sandbox silently became
    // a no-op and the suite mutated real accounts.
    //
    // Under JIBE_UNDER_TEST (set by both test mains), abort if the
    // resolved root is the REAL one. "Real" is judged against the
    // process's actual home as recorded at first use — a test that
    // repoints $HOME at a temp dir (the common pattern for skills /
    // hooks / settings coverage) is properly isolated and must pass,
    // even though it sets no $JIBE_HOME.
    // Opt-IN (JIBE_STRICT_TEST_ROOT=1): abort if a test lands on the
    // developer's real store. The primary protection is that both test
    // mains sandbox $JIBE_HOME for the whole binary; this guard is a
    // belt-and-braces check for CI / manual audits, kept off by default
    // so a test that legitimately repoints $HOME can't be mistaken for
    // an unisolated one.
    if (const char* strict = std::getenv("JIBE_STRICT_TEST_ROOT");
        strict && *strict && *strict != '0') {
        static const fs::path real_root = [] {
            fs::path h = passwd_home();
            return h.empty() ? fs::path{} : h / ".jibe";
        }();
        if (!real_root.empty() && root == real_root) {
            std::fprintf(stderr,
                "\n[jibe] FATAL: a test reached the real user root (%s).\n"
                "Isolate it — setenv JIBE_HOME (or HOME) to a temp dir — "
                "otherwise it mutates real credentials/threads.\n\n",
                root.string().c_str());
            std::abort();
        }
    }

    // Create once per resolved root, not per call. user_root() sits on the
    // per-turn path (skills catalog, approvals, memory). The root can change mid-process (tests repoint JIBE_HOME),
    // so remember WHICH path was ensured, not just that one was. A root
    // deleted underneath a live process is recreated by the writer that
    // next needs it (every writer creates its own parent dirs). A published
    // immutable value: read lock-free every call, replaced on a change; two
    // threads racing a change both create (idempotent) and both publish.
    static maya::published<const fs::path> ensured;
    if (const auto e = ensured.current(); !e || *e != root) {
        std::error_code ec;
        fs::create_directories(root, ec);
        // Owner-only: the root holds conversation history, learned memory and
        // (post-consolidation) credentials. One chmod is the whole security
        // story of the single-root design.
        ::chmod(root.c_str(), S_IRWXU);
        if (!ec) ensured.publish(std::make_shared<const fs::path>(root));
    }
    return root;
}

fs::path user_credentials_dir() {
    return resolve_subdir("JIBE_CREDENTIALS_DIR", "credentials", /*owner_only=*/true);
}

fs::path user_state_dir() {
    return resolve_subdir("JIBE_STATE_DIR", "state", /*owner_only=*/false);
}

fs::path user_cache_dir() {
    return resolve_subdir("JIBE_CACHE_DIR", "cache", /*owner_only=*/false);
}

namespace {

// A store's folder as the environment names it: no mkdir, no fallback, no warning.
fs::path named_store(const fs::path& root, const char* env, const char* leaf) {
    const char* v = std::getenv(env);
    return v && *v ? (fs::path{v}.is_absolute() ? fs::path{v} : root / v) : root / leaf;
}

// Absolute and normal, first mention only. "/x/" is "/x".
void add_path(std::vector<fs::path>& out, fs::path p) {
    std::error_code ec;
    if (!p.is_absolute()) p = fs::absolute(p, ec);
    if (ec || p.empty()) return;
    p = p.lexically_normal();
    if (!p.has_filename()) p = p.parent_path();
    if (std::ranges::find(out, p) == out.end()) out.push_back(std::move(p));
}

}  // namespace

std::vector<fs::path> trust_roots() {
    std::vector<fs::path> out;
    const fs::path root = resolve_root();
    if (root.empty()) return out;
    add_path(out, root);
    add_path(out, named_store(root, "JIBE_STATE_DIR", "state"));
    add_path(out, named_store(root, "JIBE_CREDENTIALS_DIR", "credentials"));
    add_path(out, named_store(root, "JIBE_CACHE_DIR", "cache"));
    return out;
}

HiddenStores hidden_stores() {
    HiddenStores out;
    const fs::path root = resolve_root();
    if (root.empty()) return out;
    const auto add = [](std::vector<fs::path>& to, const fs::path& p) {
        add_path(to, p);
        std::error_code ec;
        if (auto c = fs::canonical(p, ec); !ec) add_path(to, std::move(c));   // a link hides what it names
    };
    add(out.secrets, named_store(root, "JIBE_CREDENTIALS_DIR", "credentials"));
    add(out.secrets, root / "credentials.json");
    add(out.secrets, root / "memory.jsonl");
    add(out.threads, named_store(root, "JIBE_THREADS_DIR", "threads"));
    return out;
}

fs::path shell_output_dir() {
    const fs::path cache = user_cache_dir();
    return cache.empty() ? cache : cache / "shell" / instance_tag();
}

fs::path user_logs_dir() {
    return resolve_subdir("JIBE_LOGS_DIR", "logs", /*owner_only=*/false);
}

fs::path user_threads_dir() {
    // Owner-only: conversation history is as sensitive as the credentials
    // beside it. The default inherits 0700 from the root, but an override
    // can point anywhere — including a path the user created 0755 — so
    // this is the one place the bit has to be set explicitly rather than
    // assumed.
    return resolve_subdir("JIBE_THREADS_DIR", "threads", /*owner_only=*/true);
}

}  // namespace jibe::util
