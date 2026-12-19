// foreign_open_test — continuing a Claude Code session from ^J.
//
//   1. Sessions found on disk show as picker rows next to xibe's threads,
//      newest first, and a native reload keeps them.
//   2. Enter on one imports it: a saved thread with the session's turns, the
//      same id every time, and the row stops being a placeholder.
//   3. Re-opening after more was said in the other tool re-reads it and keeps
//      the turns added in xibe after the imported ones.
//   4. The "continued in xibe" seam sits before the first xibe turn.
//   5. Turning the setting off hides the rows.

#include "xibe/foreign/sessions.hpp"
#include "xibe/io/persistence.hpp"
#include "xibe/runtime/app/update/internal.hpp"
#include "xibe/runtime/app/deps.hpp"
#include "xibe/runtime/model.hpp"
#include "xibe/runtime/panel/common.hpp"
#include "xibe/runtime/panel/thread_filter.hpp"
#include "xibe/runtime/view/thread/seam.hpp"
#include "agtest.hpp"
#include "agtest_fx.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace pn = xibe::ui::panel;
namespace detail = xibe::app::detail;
namespace fg = xibe::foreign;
using namespace xibe;

namespace {

std::optional<Thread> g_stored;          // what load_thread returns
std::vector<Thread>   g_saved;           // what open_foreign saved

void install_stub_deps() {
    xibe::app::install_deps(xibe::app::Deps{
        .stream        = [](const maya::unlocked&, provider::Request, provider::EventSink) {},
        .save_thread   = [](const Thread& t) { g_saved.push_back(t); },
        .delete_thread = [](const ThreadId&) {},
        .load_threads  = [] { return std::vector<Thread>{}; },
        .load_thread   = [](const ThreadId&) { return g_stored; },
        .load_settings = [] { return store::Settings{}; },
        .save_settings = [](const store::Settings&) {},
        .new_thread_id = [] { return ThreadId{"fresh"}; },
        .title_from    = [](std::string_view t) { return std::string{t}; },
        .auth          = {},
    });
}

std::string claude_session(const char* id, int turns) {
    std::string s;
    const std::string sid = id;
    for (int i = 0; i < turns; ++i) {
        const std::string n = std::to_string(i);
        const std::string parent = i == 0 ? "null" : "\"a" + std::to_string(i - 1) + "\"";
        s += R"({"parentUuid":)" + parent + R"(,"isSidechain":false,"type":"user","message":{"role":"user","content":"q)"
           + n + R"("},"uuid":"u)" + n + R"(","timestamp":"2026-07-27T13:00:0)" + std::to_string(i + 1)
           + R"(.000Z","cwd":"/proj","sessionId":")" + sid + R"(","entrypoint":"cli"})" + "\n";
        s += R"({"parentUuid":"u)" + n + R"(","isSidechain":false,"type":"assistant","message":{"id":"m)" + n
           + R"(","role":"assistant","content":[{"type":"text","text":"a)" + n + R"("}]},"uuid":"a)" + n
           + R"(","timestamp":"2026-07-27T13:00:0)" + std::to_string(i + 1) + R"(.500Z","sessionId":")" + sid + R"("})" + "\n";
    }
    return s;
}

fs::path write_session(const fs::path& home, const std::string& body) {
    const fs::path dir = home / ".claude" / "projects" / "-proj";
    fs::create_directories(dir);
    const fs::path f = dir / "s1.jsonl";
    std::ofstream(f, std::ios::binary) << body;
    return f;
}

// Drive one thread-list message, run the tasks it returns inline, and feed
// their results back the same way.
void drive(Model& m, msg::ThreadListMsg msg) {
    Cmd c = detail::thread_list_update(m, std::move(msg));
    for (int round = 0; round < 4; ++round) {
        auto out = agtest::fx::run_tasks(std::move(c));
        c = Cmd::none();
        bool any = false;
        for (auto& o : out)
            if (auto* tl = std::get_if<msg::ThreadListMsg>(&o)) {
                c = Cmd::batch(std::move(c), detail::thread_list_update(m, std::move(*tl)));
                any = true;
            }
        if (!any) return;
    }
}

struct HomeGuard {
    std::string saved_home, saved_claude;
    bool had_home = false, had_claude = false;
    fs::path dir;
    explicit HomeGuard(const char* leaf) {
        if (const char* h = std::getenv("HOME")) { had_home = true; saved_home = h; }
        if (const char* c = std::getenv("CLAUDE_CONFIG_DIR")) { had_claude = true; saved_claude = c; }
        dir = fs::temp_directory_path() / leaf;
        fs::remove_all(dir);
        fs::create_directories(dir);
        ::setenv("HOME", dir.string().c_str(), 1);
        ::unsetenv("CLAUDE_CONFIG_DIR");
    }
    ~HomeGuard() {
        if (had_home) ::setenv("HOME", saved_home.c_str(), 1); else ::unsetenv("HOME");
        if (had_claude) ::setenv("CLAUDE_CONFIG_DIR", saved_claude.c_str(), 1);
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

}  // namespace

TEST_CASE("foreign sessions: listed in ^J, opened, refreshed, and hideable") {
    install_stub_deps();
    HomeGuard home{"xibe_foreign_open"};
    const fs::path file = write_session(home.dir, claude_session("s1", 2));

    Model m;
    m.d.current.id = ThreadId{"native-current"};
    Thread native; native.id = ThreadId{"native-old"}; native.title = "older native";
    native.updated_at = std::chrono::system_clock::time_point{};   // 1970: oldest
    m.d.threads = {native};

    // 1. Opening the picker scans other tools' sessions too.
    drive(m, OpenThreadList{});
    REQUIRE(m.d.foreign.sessions.size() == 1);
    const ThreadId sid = fg::thread_id_for(fg::Source::ClaudeCode, "s1");
    auto row = std::ranges::find(m.d.threads, sid, &Thread::id);
    REQUIRE(row != m.d.threads.end());
    CHECK(row->foreign_only);
    CHECK(m.d.threads.front().id == sid, "newer than the native thread, so it sorts first");

    // A native reload keeps the foreign rows.
    drive(m, ThreadsLoaded{{native}});
    CHECK(std::ranges::find(m.d.threads, sid, &Thread::id) != m.d.threads.end());

    // Tab cycles all → Claude Code → all (no threads in this folder, so
    // that step is skipped); Shift+Tab goes back.
    {
        auto* pp = m.ui.panel.get<pn::ThreadList>();
        REQUIRE(pp != nullptr);
        drive(m, ThreadListScopeToggle{+1});
        CHECK(pp->only_foreign);
        const auto only = ui::visible_threads(m.d.threads, "", "", true, true);
        REQUIRE(only.size() == 1);
        CHECK(m.d.threads[static_cast<std::size_t>(only[0])].id == sid);
        drive(m, ThreadListScopeToggle{+1});
        CHECK(!pp->only_foreign);
        CHECK(pp->all_workspaces);
        drive(m, ThreadListScopeToggle{-1});
        CHECK(pp->only_foreign, "Shift+Tab steps back");
        drive(m, ThreadListScopeToggle{-1});
        CHECK(!pp->only_foreign);
        // Jump to the bottom and back to the top.
        drive(m, ThreadListJump{ThreadListJump::Where::End});
        CHECK(pp->index == 1);
        drive(m, ThreadListJump{ThreadListJump::Where::Home});
        CHECK(pp->index == 0);
    }

    // 2. Enter on it imports it.
    auto* p = m.ui.panel.get<pn::ThreadList>();
    REQUIRE(p != nullptr);
    p->index = 0;
    g_stored.reset();
    g_saved.clear();
    drive(m, ThreadListSelect{});
    CHECK(m.d.current.id == sid);
    CHECK(m.d.current.messages.size() == 4);
    REQUIRE(m.d.current.imported.has_value());
    CHECK(m.d.current.imported->messages == 4);
    CHECK(g_saved.size() == 1, "the import is saved as an xibe thread");
    row = std::ranges::find(m.d.threads, sid, &Thread::id);
    REQUIRE(row != m.d.threads.end());
    CHECK(!row->foreign_only, "the row is a real thread now");

    // 4. No seam until xibe adds a turn; then it sits right at the join.
    CHECK(ui::import_seam_index(m.d.current) == SIZE_MAX);
    Thread mine = m.d.current;
    Message u; u.role = Role::User; u.text = "mine";
    Message a; a.role = Role::Assistant; a.text = "xibe reply";
    mine.messages.push_back(u);
    mine.messages.push_back(a);
    CHECK(ui::import_seam_index(mine) == 4);

    // 3. More said in Claude Code after the import: re-read, keep xibe's turns.
    std::ofstream(file, std::ios::binary | std::ios::trunc) << claude_session("s1", 3);
    g_stored = mine;               // what's on disk for this thread
    g_saved.clear();
    m.d.current = Thread{};        // the user moved on to another thread
    m.d.current.id = ThreadId{"elsewhere"};
    m.d.threads = {persistence::thread_header(mine)};
    drive(m, OpenThreadList{});     // rescans; the session is bigger now
    p = m.ui.panel.get<pn::ThreadList>();
    REQUIRE(p != nullptr);
    p->index = 0;
    drive(m, ThreadListSelect{});
    REQUIRE(m.d.current.id == sid);
    REQUIRE(m.d.current.messages.size() == 8, "6 from Claude Code + 2 from xibe");
    CHECK(m.d.current.messages[5].text == "a2", "Claude Code's new turn is in");
    CHECK(m.d.current.messages[6].text == "mine", "xibe's turns follow");
    CHECK(m.d.current.imported->messages == 6);
    CHECK(ui::import_seam_index(m.d.current) == 6);

    // 5. Off in Appearance: the placeholder rows go.
    Thread other = fg::to_thread(fg::Source::ClaudeCode, fg::Parsed{.session_id = "other"},
                                 "/x.jsonl", 1, 1);
    other.foreign_only = true;
    m.d.foreign.sessions.push_back(other);
    m.d.ui().foreign_sessions = false;
    drive(m, ThreadsLoaded{{}});
    for (const auto& t : m.d.threads) CHECK(!t.foreign_only);
}
