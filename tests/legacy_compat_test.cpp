// legacy_compat_test.cpp — everything that still answers to the name this
// product had before it was xibe (agentty). See util/legacy_names.hpp for the
// list; each block below pins one row of it.
//
//   1. ~/.agentty is MOVED to ~/.xibe on first use, and left as a link
//   2. an existing ~/.xibe is never replaced by a stale ~/.agentty
//   3. $AGENTTY_X reads as $XIBE_X, and an explicit $XIBE_X wins
//   4. a project's .agentty/<file> is found when .xibe/<file> is absent
//
// Narrow link (user_root + home_dir + legacy_env), like user_root_test: it
// repoints $HOME and the current directory.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

#include "xibe/util/legacy_env.hpp"
#include "xibe/util/legacy_names.hpp"
#include "xibe/util/user_root.hpp"

namespace fs = std::filesystem;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
}

void write_file(const fs::path& p, const std::string& body) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << body;
}

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

}  // namespace

int main() {
    const fs::path sandbox = fs::temp_directory_path() /
                             ("xibe_legacy_compat_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(sandbox, ec);
    fs::create_directories(sandbox);
    ::unsetenv("XIBE_HOME");
    ::unsetenv("XDG_CONFIG_HOME");

    // ── 1. the home directory moves ─────────────────────────────────────
    {
        const fs::path home = sandbox / "moves";
        write_file(home / ".agentty" / "settings.json", "SETTINGS");
        write_file(home / ".agentty" / "threads" / "t1.jsonl", "THREAD");
        ::setenv("HOME", home.c_str(), 1);

        const fs::path root = xibe::util::user_root();
        check(root == home / ".xibe", "root is ~/.xibe after adopting ~/.agentty");
        check(read_file(home / ".xibe" / "settings.json") == "SETTINGS", "settings moved intact");
        check(read_file(home / ".xibe" / "threads" / "t1.jsonl") == "THREAD", "threads moved intact");
        check(fs::is_symlink(home / ".agentty"), "~/.agentty is left as a link");
        check(read_file(home / ".agentty" / "settings.json") == "SETTINGS",
              "the old path still reads the same files");
    }

    // ── 2. a second call, and an existing ~/.xibe, change nothing ───────
    {
        const fs::path home = sandbox / "both";
        write_file(home / ".agentty" / "settings.json", "OLD");
        write_file(home / ".xibe" / "settings.json", "NEW");
        ::setenv("HOME", home.c_str(), 1);

        const fs::path root = xibe::util::user_root();
        check(root == home / ".xibe", "~/.xibe wins when both exist");
        check(read_file(home / ".xibe" / "settings.json") == "NEW", "~/.xibe is not overwritten");
        check(read_file(home / ".agentty" / "settings.json") == "OLD", "~/.agentty is left alone");
        check(!fs::is_symlink(home / ".agentty"), "~/.agentty is not turned into a link");
        (void)xibe::util::user_root();
        check(read_file(home / ".xibe" / "settings.json") == "NEW", "second call: still untouched");
    }

    // ── 2b. a ~/.xibe holding only logs and locks is no obstacle ─────────
    // The log sink opens before user_root() runs; whatever it (or a lock
    // probe) created in ~/.xibe must not keep the real data stranded.
    {
        const fs::path home = sandbox / "husk";
        write_file(home / ".agentty" / "settings.json", "SETTINGS");
        write_file(home / ".xibe" / "logs" / "xibe.log", "BOOT");
        write_file(home / ".xibe" / "xibe.running.lock", "");
        fs::create_directories(home / ".xibe" / "credentials");
        ::setenv("HOME", home.c_str(), 1);

        const fs::path root = xibe::util::user_root();
        check(root == home / ".xibe", "husk: root is ~/.xibe");
        check(read_file(home / ".xibe" / "settings.json") == "SETTINGS",
              "husk: the real data was adopted over it");
        check(read_file(home / ".xibe" / "logs" / "xibe.log") == "BOOT",
              "husk: what it logged is kept");
        check(!fs::exists(home / ".xibe.husk"), "husk: nothing left beside it");
    }

    // ── 3. $AGENTTY_X reads as $XIBE_X ──────────────────────────────────
    {
        ::setenv("AGENTTY_COMPAT_ONLY", "from-old", 1);
        ::setenv("AGENTTY_COMPAT_BOTH", "old-loses", 1);
        ::setenv("XIBE_COMPAT_BOTH", "new-wins", 1);
        ::unsetenv("XIBE_COMPAT_ONLY");
        const int n = xibe::util::adopt_legacy_env();
        check(n >= 1, "adopted at least one variable");
        const char* only = std::getenv("XIBE_COMPAT_ONLY");
        check(only && std::string{only} == "from-old", "$AGENTTY_X becomes $XIBE_X");
        const char* both = std::getenv("XIBE_COMPAT_BOTH");
        check(both && std::string{both} == "new-wins", "an explicit $XIBE_X wins");
        const char* kept = std::getenv("AGENTTY_COMPAT_ONLY");
        check(kept && std::string{kept} == "from-old", "the old name stays visible to children");
    }

    // ── 4. a project's .agentty/ is still read ──────────────────────────
    {
        const fs::path proj = sandbox / "proj";
        fs::create_directories(proj);
        fs::current_path(proj);
        check(xibe::util::legacy::project_file("hooks.json") == fs::path{".xibe"} / "hooks.json",
              "neither dir: the new path (where it would be written)");
        write_file(proj / ".agentty" / "hooks.json", "{}");
        check(xibe::util::legacy::project_file("hooks.json") == fs::path{".agentty"} / "hooks.json",
              "only .agentty: found there");
        write_file(proj / ".xibe" / "hooks.json", "{}");
        check(xibe::util::legacy::project_file("hooks.json") == fs::path{".xibe"} / "hooks.json",
              "both: .xibe shadows .agentty");
        fs::current_path(sandbox);
    }

    fs::remove_all(sandbox, ec);
    if (failures == 0) { std::printf("legacy_compat: ok\n"); return 0; }
    std::fprintf(stderr, "legacy_compat: %d failure(s)\n", failures);
    return 1;
}
