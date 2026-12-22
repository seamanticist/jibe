// Session confinement: the pure parts (the home rule, the harness's rule set).
// The session itself needs namespaces and Landlock: tests/escape corpus, run on the host.
#include "agtest.hpp"
#include "jibe/session/rules.hpp"
#include "jibe/session/session.hpp"
#include "jibe/tool/util/sandbox.hpp"

#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;
namespace se = jibe::session;
namespace ac = jibe::session::access;

namespace {

const se::Rule* find(const std::vector<se::Rule>& rs, std::string_view path) {
    const auto it = std::ranges::find(rs, path, &se::Rule::path);
    return it == rs.end() ? nullptr : &*it;
}

}  // namespace

TEST_CASE("session: never at or above home") {
    const fs::path home = "/home/u";
    CHECK(se::at_or_above_home(home, home));
    CHECK(se::at_or_above_home("/home", home));
    CHECK(se::at_or_above_home("/", home));
    CHECK(se::at_or_above_home("/home/u/", home));
    CHECK_FALSE(se::at_or_above_home("/home/u/proj", home));
    CHECK_FALSE(se::at_or_above_home("/home/uu", home));
    CHECK_FALSE(se::at_or_above_home("/srv/x", home));
    CHECK_FALSE(se::at_or_above_home("/srv/x", ""));
}

TEST_CASE("session: not inside without the marker") {
    ::unsetenv(se::kEnvVar);
    CHECK_FALSE(se::inside());
}

TEST_CASE("session: a write path that reaches jibe's own config is refused, either way round") {
    namespace sb = jibe::tools::util::sandbox;
    const std::vector<fs::path> roots{"/srv/u/.jibe", "/srv/elsewhere/credentials"};
    CHECK(sb::reaches_own_config("/srv/u/.jibe", roots));
    CHECK(sb::reaches_own_config("/srv/u", roots));                 // above it
    CHECK(sb::reaches_own_config("/", roots));
    CHECK(sb::reaches_own_config("/srv/u/.jibe/skills", roots));    // inside it
    CHECK(sb::reaches_own_config("/srv/elsewhere/credentials/x", roots));
    CHECK_FALSE(sb::reaches_own_config("/srv/u/proj", roots));
    CHECK_FALSE(sb::reaches_own_config("/srv/u/.jibe2", roots));
    CHECK_FALSE(sb::reaches_own_config("/srv/u/proj", {}));
}

TEST_CASE("session: the harness rules cover every command grant") {
    se::Reach r;
    r.home = "/home/u";
    r.workspace = "/home/u/proj";
    r.commands = {{"/usr", ac::kReadExec | ac::kResolveUnix},
                  {"/home/u/proj", ac::kAll},
                  {"/home/u/.cargo/bin", ac::kReadExec},
                  {"/srv/extra", ac::kRead}};
    r.own = {"/home/u/.jibe"};
    r.project = {"/home/u/proj/.jibe"};
    r.instructions = {"/home/u/.claude/CLAUDE.md"};
    r.wayland_socket = "/run/user/1000/wayland-1";
    r.editor = {"/home/u/.config/helix"};
    r.cgroup = "/sys/fs/cgroup/user.slice/x.scope";
    const auto rules = se::harness_rules(r);

    for (const auto& c : r.commands) {
        const auto* h = find(rules, c.path);
        REQUIRE(h != nullptr);
        CHECK(((h->access & c.access) == c.access));
    }
    CHECK(std::ranges::is_sorted(rules, {}, &se::Rule::path));
    CHECK((std::ranges::adjacent_find(rules, {}, &se::Rule::path) == rules.end()));

    // The user's editor paths and the built-in editors' config are read-only; their state is not.
    REQUIRE(find(rules, "/home/u/.config/helix"));
    CHECK((find(rules, "/home/u/.config/helix")->access & ac::kWriteFile) == 0);
    REQUIRE(find(rules, "/home/u/.config/nvim"));
    CHECK((find(rules, "/home/u/.config/nvim")->access & (ac::kWriteFile | ac::kMakeReg)) == 0);
    // lazy.nvim rewrites its lockfile in place; plugin managers install into the data dir.
    REQUIRE(find(rules, "/home/u/.config/nvim/lazy-lock.json"));
    CHECK(((find(rules, "/home/u/.config/nvim/lazy-lock.json")->access & ac::kWriteFile) != 0));
    REQUIRE(find(rules, "/home/u/.local/share/nvim"));
    CHECK(((find(rules, "/home/u/.local/share/nvim")->access & ac::kMakeReg) != 0));
    REQUIRE(find(rules, "/home/u/.local/state/nvim"));
    CHECK(((find(rules, "/home/u/.local/state/nvim")->access & ac::kMakeReg) != 0));

    // The clipboard socket is reachable, nothing more.
    REQUIRE(find(rules, "/run/user/1000/wayland-1"));
    CHECK((find(rules, "/run/user/1000/wayland-1")->access == ac::kResolveUnix));
    // Instructions are read; jibe's own stores are written.
    CHECK((find(rules, "/home/u/.claude/CLAUDE.md")->access == ac::kRead));
    CHECK((find(rules, "/home/u/.jibe")->access == ac::kAll));
    // Nothing grants $HOME itself.
    CHECK(find(rules, "/home/u") == nullptr);
}

TEST_CASE("session: inside a command tree the harness never reaches more than in its own view") {
    const std::vector<se::Rule> harness{{"/", ac::kReadDir},
                                        {"/usr", ac::kReadExec},
                                        {"/home/u/proj", ac::kAll},
                                        {"/etc", ac::kRead}};
    // Landlock joins every rule on the walk up.
    CHECK(se::reach_at(harness, "/home/u/proj/src") == (ac::kAll | ac::kReadDir));
    CHECK(se::reach_at(harness, "/etc/resolv.conf/") == (ac::kRead | ac::kReadDir));
    CHECK(se::reach_at(harness, "/home/u") == ac::kReadDir);
    CHECK(se::reach_at(harness, "/usrx") == ac::kReadDir);   // component-wise

    const std::vector<se::TreeGrant> tree{{"/", ac::kReadDir, ""},
                                          {"/usr", ac::kAll, "/usr"},                // wider than the harness there
                                          {"/home/u/proj", ac::kReadExec, "/home/u/proj"},
                                          {"/srv/x", ac::kAll, "/srv/x"},            // the harness has nothing
                                          {"/dev", ac::kAll, ""}};                   // a fresh mount: the tree's own
    const auto rules = se::tree_rules(harness, tree);
    REQUIRE(find(rules, "/usr"));
    CHECK(find(rules, "/usr")->access == (ac::kReadExec | ac::kReadDir));
    CHECK(find(rules, "/home/u/proj")->access == ac::kReadExec);
    CHECK(find(rules, "/srv/x")->access == ac::kReadDir);
    CHECK(find(rules, "/dev")->access == ac::kAll);
    CHECK(find(rules, "/")->access == ac::kReadDir);
}
