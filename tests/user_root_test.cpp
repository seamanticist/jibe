// user_root_test.cpp — the single per-user root (~/.jibe). See
// util/user_root.hpp for the layout this test pins down.
//
// Drives user_root() against a fabricated $HOME sandbox:
//   1. fresh install  → root created 0700, accessors inside it;
//   2. idempotence    → a second call clobbers nothing;
//   3. $JIBE_HOME     → overrides the root wholesale;
//   4. per-directory overrides.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <sys/stat.h>
#include <unistd.h>   // getpid

#include "jibe/util/user_root.hpp"

namespace fs = std::filesystem;

namespace {

fs::path g_sandbox;

void write_file(const fs::path& p, const std::string& body) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << body;
}

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

int fail(const char* what) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    return 1;
}

}  // namespace

int main() {
    // Sandbox: unique tmp home so the test never touches the real ~.
    g_sandbox = fs::temp_directory_path() /
                ("jibe_user_root_test_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(g_sandbox, ec);
    const fs::path home = g_sandbox / "home";
    fs::create_directories(home);
    ::setenv("HOME", home.c_str(), 1);
    ::unsetenv("JIBE_HOME");

    // An existing file under the root must survive user_root().
    write_file(home / ".jibe" / "credentials" / "credentials.json", "FRESH");

    const fs::path root = jibe::util::user_root();
    if (root != home / ".jibe") return fail("root != ~/.jibe");

    struct stat st{};
    if (::stat(root.c_str(), &st) != 0) return fail("root missing");
    if ((st.st_mode & 0777) != 0700) return fail("root not 0700");

    if (read_file(root / "credentials" / "credentials.json") != "FRESH")
        return fail("user_root clobbered an existing file");

    // Subdir accessors resolve inside the root, credentials 0700.
    if (jibe::util::user_credentials_dir() != root / "credentials")
        return fail("user_credentials_dir mismatch");
    if (jibe::util::user_cache_dir() != root / "cache")
        return fail("user_cache_dir mismatch");
    if (jibe::util::user_logs_dir() != root / "logs")
        return fail("user_logs_dir mismatch");
    if (::stat((root / "credentials").c_str(), &st) != 0
        || (st.st_mode & 0777) != 0700)
        return fail("credentials/ not 0700");

    // 2: idempotence — a second call must not disturb anything.
    if (jibe::util::user_root() != root) return fail("second call diverged");
    if (read_file(root / "credentials" / "credentials.json") != "FRESH")
        return fail("second call clobbered credentials");

    // 3: $JIBE_HOME overrides the root wholesale.
    const fs::path override_root = g_sandbox / "custom_root";
    ::setenv("JIBE_HOME", override_root.c_str(), 1);
    if (jibe::util::user_root() != override_root)
        return fail("JIBE_HOME override ignored");
    if (jibe::util::user_cache_dir() != override_root / "cache")
        return fail("cache dir ignores JIBE_HOME");

    // ── 6: per-category overrides (issue #58) ─────────────────────────
    // The ask is "config on the system disk, bulk on a second drive", so
    // the thing to pin is the SPLIT: the three bulk dirs move and the two
    // small ones do not.
    const fs::path drive2 = g_sandbox / "drive2";
    ::setenv("JIBE_CACHE_DIR", (drive2 / "c").c_str(), 1);
    ::setenv("JIBE_LOGS_DIR", (drive2 / "l").c_str(), 1);
    ::setenv("JIBE_THREADS_DIR", (drive2 / "t").c_str(), 1);
    if (jibe::util::user_cache_dir() != drive2 / "c")
        return fail("JIBE_CACHE_DIR ignored");
    if (jibe::util::user_logs_dir() != drive2 / "l")
        return fail("JIBE_LOGS_DIR ignored");
    if (jibe::util::user_threads_dir() != drive2 / "t")
        return fail("JIBE_THREADS_DIR ignored");
    if (!fs::is_directory(drive2 / "t"))
        return fail("override dir not created");
    // The whole point of the split: secrets and settings stay put. An
    // override that dragged credentials onto a removable drive would be
    // the opposite of what was asked for.
    if (jibe::util::user_credentials_dir() != override_root / "credentials")
        return fail("credentials followed a bulk override");
    if (jibe::util::user_root() != override_root)
        return fail("root moved under a subdir override");
    // Threads are conversation history; an override must not land them
    // world-readable just because the user pre-made the directory 0755.
    if (::stat((drive2 / "t").c_str(), &st) != 0 || (st.st_mode & 0777) != 0700)
        return fail("overridden threads dir not 0700");

    // 7: a RELATIVE override resolves against the root, not the CWD.
    // Otherwise one setting would mean a different directory for every
    // directory jibe is launched from.
    ::setenv("JIBE_LOGS_DIR", "logs2", 1);
    if (jibe::util::user_logs_dir() != override_root / "logs2")
        return fail("relative override not anchored at the root");

    // 8: an UNUSABLE override falls back to the default rather than
    // leaving the caller with no directory at all. (It also warns, which
    // is what keeps the fallback from being a silent downgrade.)
    const fs::path blocker = g_sandbox / "blocker";
    write_file(blocker, "not a directory");
    ::setenv("JIBE_CACHE_DIR", blocker.c_str(), 1);
    if (jibe::util::user_cache_dir() != override_root / "cache")
        return fail("unusable override did not fall back");

    // 9: empty means UNSET, not "use the empty path". An exported-but-
    // blank var is a common shell accident and must not relocate anything.
    ::setenv("JIBE_LOGS_DIR", "", 1);
    if (jibe::util::user_logs_dir() != override_root / "logs")
        return fail("empty override not treated as unset");

    // 10: credentials and state move only with their own variable.
    ::setenv("JIBE_CREDENTIALS_DIR", (drive2 / "secrets").c_str(), 1);
    ::setenv("JIBE_STATE_DIR", (drive2 / "st").c_str(), 1);
    if (jibe::util::user_credentials_dir() != drive2 / "secrets")
        return fail("JIBE_CREDENTIALS_DIR ignored");
    if (jibe::util::user_state_dir() != drive2 / "st")
        return fail("JIBE_STATE_DIR ignored");
    if (::stat((drive2 / "secrets").c_str(), &st) != 0 || (st.st_mode & 0777) != 0700)
        return fail("overridden credentials dir not 0700");
    ::unsetenv("JIBE_CREDENTIALS_DIR");
    ::unsetenv("JIBE_STATE_DIR");
    if (jibe::util::user_state_dir() != override_root / "state")
        return fail("state default not under the root");

    ::unsetenv("JIBE_CACHE_DIR");
    ::unsetenv("JIBE_LOGS_DIR");
    ::unsetenv("JIBE_THREADS_DIR");
    ::unsetenv("JIBE_HOME");

    fs::remove_all(g_sandbox, ec);
    std::printf("PASS: single-root layout, idempotence, "
                "JIBE_HOME override, per-category overrides\n");
    return 0;
}
