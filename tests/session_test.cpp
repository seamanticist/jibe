// Session confinement: the pure parts (the home rule, the harness's rule set).
// The session itself needs namespaces and Landlock: tests/escape corpus, run on the host.
#include "agtest.hpp"
#include "jibe/session/rules.hpp"
#include "jibe/session/run_output.hpp"
#include "jibe/session/session.hpp"
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/util/held_dir.hpp"
#include "jibe/util/instance.hpp"
#include "jibe/util/user_root.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace se = jibe::session;
namespace ac = jibe::session::access;
namespace ju = jibe::util;

namespace {

const se::Rule* find(const std::vector<se::Rule>& rs, std::string_view path) {
    const auto it = std::ranges::find(rs, path, &se::Rule::path);
    return it == rs.end() ? nullptr : &*it;
}

// A scratch folder of the test's own, with `victim/keep` standing for the user's files.
struct Scratch {
    fs::path root;
    Scratch() {
        std::string t = (fs::canonical(fs::temp_directory_path()) / "jibe-session-XXXXXX").string();
        REQUIRE(::mkdtemp(t.data()) != nullptr);
        root = t;
        fs::create_directories(root / "victim");
        write(root / "victim" / "keep", "mine");
    }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    static void write(const fs::path& p, std::string_view text) { std::ofstream(p) << text; }
    static std::string read(const fs::path& p) {
        std::ifstream f(p);
        return {std::istreambuf_iterator<char>(f), {}};
    }
};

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

// The session's folders. P0 is not confined, so nothing may steer it.

TEST_CASE("session folders: private, and never through a link") {
    Scratch t;
    const auto dir = ju::open_private_dir(t.root / "cache", "jibe/tmp");
    REQUIRE(dir);
    CHECK(ju::path_of(*dir) == t.root / "cache/jibe/tmp");
    struct ::stat st{};
    REQUIRE(::fstat(dir->get(), &st) == 0);
    CHECK((st.st_mode & 07777) == 0700);

    // The user's own ~/.cache may be a link; ours below it may not, at either level.
    fs::create_directory_symlink(t.root / "cache", t.root / "linked");
    CHECK(ju::open_private_dir(t.root / "linked", "jibe/tmp"));
    fs::create_directories(t.root / "bad/jibe");
    fs::create_directory_symlink(t.root / "victim", t.root / "bad/jibe/tmp");
    CHECK_FALSE(ju::open_private_dir(t.root / "bad", "jibe/tmp"));
    fs::create_directories(t.root / "worse");
    fs::create_directory_symlink(t.root / "victim", t.root / "worse/jibe");
    CHECK_FALSE(ju::open_private_dir(t.root / "worse", "jibe/tmp"));
    CHECK_FALSE(fs::exists(t.root / "victim/tmp"));
}

TEST_CASE("session folders: removed whole, whatever a command left inside") {
    Scratch t;
    const auto parent = ju::open_private_dir(t.root, "p");
    REQUIRE(parent);
    fs::path at;
    {
        auto dir = ju::HeldDir::create(*parent, "one");
        REQUIRE(dir);
        at = dir->path();
        CHECK_FALSE(ju::HeldDir::create(*parent, "one"));   // taken
        fs::create_directory_symlink(t.root / "victim", at / "link");
        fs::create_directories(at / "ro/x/y");
        fs::create_directory_symlink(t.root / "victim", at / "ro/link");
        Scratch::write(at / ".up-0", "a name the cleanup uses itself");
        REQUIRE(::mkfifo((at / "fifo").c_str(), 0600) == 0);
        // Deeper than the open files a process may hold.
        ::mud::OwnedFd in{::open(at.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        for (int i = 0; i < 5000; ++i) {
            REQUIRE(::mkdirat(in.get(), "d", 0700) == 0);
            in = ::mud::OwnedFd{::openat(in.get(), "d", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        }
        fs::permissions(at / "ro/x", fs::perms::none);
        fs::permissions(at / "ro", fs::perms::owner_read | fs::perms::owner_exec);
    }
    CHECK_FALSE(fs::exists(fs::symlink_status(at)));
    CHECK(Scratch::read(t.root / "victim/keep") == "mine");
}

TEST_CASE("session folders: a sweep takes what nobody holds, by name, and no link") {
    Scratch t;
    const auto parent = ju::open_private_dir(t.root, "p");
    REQUIRE(parent);
    const fs::path p = t.root / "p";
    const auto live = ju::HeldDir::create(*parent, "old-live");
    REQUIRE(live);
    fs::create_directories(p / "old-dead/sub");
    fs::create_directories(p / "2024-photos");
    fs::create_directory_symlink(t.root / "victim", p / "old-link");
    ju::sweep_held_dirs(*parent, [](std::string_view name) { return name.starts_with("old-"); });
    CHECK(fs::exists(p / "old-live"));
    CHECK_FALSE(fs::exists(p / "old-dead"));
    CHECK(fs::exists(p / "2024-photos"));
    CHECK(Scratch::read(t.root / "victim/keep") == "mine");

    // A folder that is already there can be held too, and one that is gone cannot.
    fs::create_directories(p / "old-held");
    const auto held = ju::hold_dir(parent->get(), "old-held");
    CHECK(held.valid());
    CHECK_FALSE(ju::hold_dir(parent->get(), "old-dead").valid());
    ju::sweep_held_dirs(*parent, [](std::string_view name) { return name == "old-held"; });
    CHECK(fs::exists(p / "old-held"));
}

TEST_CASE("session folders: every jibe's leftovers are swept, whatever pid they name") {
    Scratch t;
    const auto parent = ju::open_private_dir(t.root, "p");
    REQUIRE(parent);
    const std::string mine = std::to_string(::getpid());   // a live pid: reused, after a reboot
    for (const std::string& n : {std::string{"999999999"}, mine, mine + "-0123456789abcdef"})
        fs::create_directories(t.root / "p" / n / "sub");
    const auto held = ju::HeldDir::create(*parent, "12-0123456789abcdef");
    REQUIRE(held);
    for (const char* n : {"keep", "2024-photos", "12-0123", "0"}) fs::create_directories(t.root / "p" / n);
    ju::sweep_held_dirs(*parent, ju::is_instance_name);
    std::vector<std::string> left;
    for (const auto& e : fs::directory_iterator(t.root / "p")) left.push_back(e.path().filename().string());
    std::ranges::sort(left);
    const std::vector<std::string> want{"0", "12-0123", "12-0123456789abcdef", "2024-photos", "keep"};
    CHECK((left == want));
}

TEST_CASE("session folders: naming the shell output folder does not make it") {
    const auto d = ju::shell_output_dir();
    CHECK(d.filename() == ju::instance_tag());
    std::error_code ec;
    fs::remove(d, ec);   // an earlier test's shell call may have made it
    (void)ju::shell_output_dir();
    CHECK_FALSE(fs::exists(d));
}

TEST_CASE("run -o: the result goes to the folder that was there before the session") {
    Scratch t;
    fs::create_directories(t.root / "ws/out");
    Scratch::write(t.root / "ws/out/config", "old");
    fs::permissions(t.root / "ws/out/config", fs::perms{0640});
    const auto out = se::RunOutput::open(t.root / "ws/out/config");
    REQUIRE(out);
    CHECK(out->write("first"));
    CHECK(Scratch::read(t.root / "ws/out/config") == "first");
    CHECK(fs::status(t.root / "ws/out/config").permissions() == fs::perms{0640});

    // FILE itself turned into a link: replaced, not followed.
    fs::remove(t.root / "ws/out/config");
    fs::create_symlink(t.root / "victim/keep", t.root / "ws/out/config");
    CHECK(out->write("second"));
    CHECK(Scratch::read(t.root / "ws/out/config") == "second");

    // Its folder turned into a link: the text stays in the old folder, and that is said.
    fs::rename(t.root / "ws/out", t.root / "ws/moved");
    fs::create_directory_symlink(t.root / "victim", t.root / "ws/out");
    CHECK_FALSE(out->write("third"));
    CHECK_FALSE(fs::exists(t.root / "victim/config"));
    CHECK(Scratch::read(t.root / "ws/moved/config") == "third");
    CHECK(Scratch::read(t.root / "victim/keep") == "mine");
}

TEST_CASE("run -o: the harness's result is a plain file or nothing") {
    Scratch t;
    const ::mud::OwnedFd dir{::open(t.root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    Scratch::write(t.root / "plain", "answer");
    fs::create_symlink(t.root / "victim/keep", t.root / "link");
    REQUIRE(::mkfifo((t.root / "fifo").c_str(), 0600) == 0);
    CHECK(se::read_plain_file(dir.get(), "plain") == "answer");
    CHECK_FALSE(se::read_plain_file(dir.get(), "link"));
    CHECK_FALSE(se::read_plain_file(dir.get(), "fifo"));
    CHECK_FALSE(se::read_plain_file(dir.get(), "absent"));
}

TEST_CASE("session: a pin that is no mount any more is lost, gone or replaced alike") {
    namespace mb = jibe::tools::util::sandbox::mudbin_backend;
    Scratch t;
    const ::mud::OwnedFd root{::open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)};
    const std::string plain = (t.root / "victim/keep").string();
    CHECK_FALSE(mb::lost_pin(root.get(), {}));
    if (const int fd = mb::open_in_tree(root.get(), "/proc"); fd >= 0) {
        ::close(fd);
    } else {
        MESSAGE("NOT CHECKED: openat2 is refused here (jibe's own command sandbox does that)");
        return;
    }
    CHECK_FALSE(mb::lost_pin(root.get(), {"/proc"}));   // a mount everywhere this runs
    CHECK(mb::lost_pin(root.get(), {"/proc", plain, "/absent"}) == plain);
    CHECK(mb::lost_pin(root.get(), {"/proc", "/absent"}) == "/absent");
}

TEST_CASE("session: what the launcher says about /tmp survives the environment") {
    const se::TmpClaim c{.dev = 66306, .ino = 18446744073709551615u, .hidden = "/home/u/.cache/jibe: x/tmp"};
    CHECK(se::from_env(se::to_env(c)) == c);
    for (const char* bad : {"", "1", "1:2", "1:2:", "1:2:relative", "x:2:/a", "1::/a", "-1:2:/a"})
        CHECK_FALSE(se::from_env(bad));
}
