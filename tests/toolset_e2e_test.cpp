// toolset_e2e_test: drives every built-in tool through jibe's real
// production dispatch path (tools::find -> DynamicDispatch -> ToolOutput).
//
// The unit tests prove the tool bodies; this proves their wiring, where a
// rename, a schema drift or a broken decode would make a tool silently
// vanish for the model while every unit test stays green. One process, one
// temp workspace, zero network (web tools only on their offline refusal paths).
//
// HOME is redirected to the temp dir before any jibe code runs, so the
// memory store lands in the sandbox, never in the user's real store.

#include <maya/core/target.hpp>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>   // getpid
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "jibe/diff/diff.hpp"   // apply_accepted: hunks round-trip
#include "jibe/tool/memory_store.hpp"
#include "jibe/tool/registry.hpp"
#include "jibe/tool/spec.hpp"
#include "jibe/tool/tool.hpp"
#include "jibe/tool/util/fs_helpers.hpp"
#include "jibe/tool/util/sandbox.hpp"
#include "jibe/domain/sandbox_config.hpp"
#include "jibe/util/user_root.hpp"
#include "agtest_cap.hpp"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace jibe;

namespace {

int g_checks = 0;
int g_fails  = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (ok) { std::printf("ok:   %s\n", what.c_str()); }
    else    { std::printf("FAIL: %s\n", what.c_str()); ++g_fails; }
}

// Dispatch through the production path — exactly what cmd_factory does.
tools::ExecResult run(std::string_view name, json args) {
    const auto td = tools::find(name);
    if (!td) return std::unexpected(tools::ToolError::unknown(
        "tool not in registry: " + std::string{name}));
    return tool::DynamicDispatch::execute_with(agtest::cap(), td, name, args,
                                               jibe::tools::CallContext{});
}

std::string text_of(const tools::ExecResult& r) {
    return r ? r->text : r.error().detail;
}

bool has(const tools::ExecResult& r, std::string_view needle) {
    return r && r->text.find(needle) != std::string::npos;
}

// The exec tools run through the platform shell: /bin/sh on POSIX, cmd.exe
// on Windows. A case that exercises shell SEMANTICS picks the spelling for
// the shell that will actually run it; the assertions stay identical.
constexpr const char* posix_or_cmd(const char* posix, const char*) { return posix; }

void write_file(const fs::path& p, std::string_view body) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f << body;
}

bool git_available() {
    return std::system("git --version >/dev/null 2>&1") == 0;
}

// stdout of `git -C root <args>`, for checking what a tool committed.
std::string git_out(const fs::path& root, std::initializer_list<std::string_view> args) {
    std::string cmd = "git -C \"" + root.string() + "\"";
    for (auto a : args) { cmd += " \""; cmd += a; cmd += '"'; }
    std::string out;
    if (FILE* p = popen(cmd.c_str(), "r")) {
        char buf[4096];
        while (const auto n = std::fread(buf, 1, sizeof buf, p)) out.append(buf, n);
        pclose(p);
    }
    return out;
}

} // namespace

int main() {
    std::printf("toolset_e2e_test\n");

    // ── Sandbox: everything under one temp root, BEFORE first registry()
    // touch (the registry is a process-lifetime static; workspace root and
    // HOME must be final before it is built).
    // PID-unique sandbox: CTest runs the suite with -j, and this test spawns
    // real subprocesses (shell) under a global HOME. A FIXED
    // shared path let a sibling test's teardown race our tree — the source of
    // the intermittent toolset_e2e failure under -j12. Match the rest of the
    // suite and key the root on getpid().
    auto root = fs::temp_directory_path() /
                ("jibe_toolset_e2e_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "src");
    root = fs::canonical(root);

    ::setenv("HOME",        root.c_str(), 1);
    ::unsetenv("JIBE_MCP_CONFIG");   // no external MCP servers

    tools::util::set_workspace_root(::jibe::IoAccess::grant(), root);

    // ── Registry completeness: every tool on the wire is specified and runs. ──
    {
        const auto reg = tools::wire_tools();
        for (const auto& td : *reg) {
            check(td.input_schema.is_object(), td.name.value + ": input_schema is an object");
            check(static_cast<bool>(td.execute), td.name.value + ": execute closure installed");
            if (const auto* spec = tools::spec::lookup(td.name.value))
                check(td.effects.bits() == spec->effects.bits(),
                      td.name.value + ": effects match spec catalog");
        }
        // Recall-bias ordering: read/edit lead, host shells trail.
        check(!reg->empty() && reg->front().name.value == "read",
              "wire order: 'read' listed first");

        // Roadmap step 4: there is no "retry unsandboxed" path for the model.
        // Codex and Claude Code both ship one (sandbox_permissions /
        // dangerouslyDisableSandbox), and the Ona chain used exactly that to
        // finish an escape. Here only the user changes the posture, by
        // restart. So no tool may grow an argument that asks for less of it.
        for (const auto& t : *reg) {
            const auto props = t.input_schema.contains("properties")
                ? t.input_schema["properties"] : json::object();
            for (const auto& [k, _] : props.items()) {
                std::string lk = k;
                for (auto& c : lk) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                const bool escape_hatch = lk.find("sandbox") != std::string::npos
                    || lk.find("unconfined") != std::string::npos
                    || lk.find("dangerous") != std::string::npos
                    || lk.find("escalat") != std::string::npos;
                check(!escape_hatch, t.name.value + ": argument '" + k +
                                         "' must not offer a way out of the sandbox");
            }
        }
    }

    // The model can reach native and third-party MCP executors. No exception
    // type is allowed to cross this noexcept process boundary.
    {
        tools::ToolDef throwing;
        throwing.name.value = "throwing_test_tool";
        throwing.execute = [](const maya::unlocked&, const json&, const tools::CallContext&) -> tools::ExecResult { throw 7; };
        auto guarded = tool::DynamicDispatch::execute_with(
            agtest::cap(), tools::Found::of(std::move(throwing)), "throwing_test_tool",
            json::object(), tools::CallContext{});
        check(!guarded && guarded.error().kind == tools::ErrorKind::Unknown,
              "dispatch: contains non-standard tool exceptions");
    }

    const auto file = root / "src" / "hello.txt";

    // ── write → FileChange carried ──────────────────────────────────────
    {
        auto r = run("write", {{"file_path", file.string()},
                               {"content", "alpha\nbeta\ngamma\n"}});
        check(r.has_value(), "write: succeeds");
        check(r && r->change.has_value(), "write: carries FileChange");
        check(r && r->change && r->change->added == 3, "write: 3 lines added");
    }


    // ── read ───────────────────────────────────────────────────────────────
    {
        auto r = run("read", {{"path", file.string()}});
        check(has(r, "beta"), "read: returns content");
    }
    {
        // A leaked parallel-call wrapper squeezed into read's schema (the
        // subagent screenshots): refused as invalid args that say what to
        // send, never run as a nonexistent path.
        auto r = run("read", {{"path", file.string() + "}},{"},
                              {"symbol", "recipient_name"}, {"offset", 1}});
        check(!r && r.error().kind == tools::ErrorKind::InvalidArgs
                  && text_of(r).find("own function call") != std::string::npos,
              "read: wrapper debris in path is refused with the reason");
        // One wrapped call to read is just that call.
        auto w = run("read", {{"recipient_name", "functions.read"},
                              {"parameters", {{"path", file.string()}}}});
        check(has(w, "beta"), "read: a single recipient_name wrapper is unwrapped");
    }
    {
        // #92: an unchanged re-read used to answer ONLY "File unchanged
        // since last read ... refer to that instead" -- a pointer to bytes
        // the model may no longer have (compaction, wire read-collapse,
        // subagents). A weak model obeyed by reading AGAIN, got the same
        // pointer, and looped. Every repeat must now carry the file itself.
        for (int i = 0; i < 3; ++i) {
            auto again = run("read", {{"path", file.string()}});
            check(has(again, "beta") && has(again, "gamma"),
                  "read #92: repeat " + std::to_string(i + 1) + " carries the bytes");
            check(!has(again, "refer to that instead"),
                  "read #92: repeat " + std::to_string(i + 1) + " is not a bare pointer");
        }
    }
    {
        // Reading a 0-byte file gives an explicit heads-up, not a blank result
        // the model could mistake for a failed read.
        auto empty = root / "empty_e2e.txt";
        auto made = run("write", {{"file_path", empty.string()}, {"content", ""}});
        check(made.has_value(), "read: 0-byte fixture written");
        auto r = run("read", {{"path", empty.string()}});
        check(has(r, "empty"), "read: 0-byte file is flagged as empty");
    }

    // ── edit → fuzzy splice + FileChange with hunks ──────────────────────
    {
        json e = {{"old_text", "beta"}, {"new_text", "BETA-EDITED"}};
        auto r = run("edit", {{"path", file.string()},
                              {"edits", json::array({e})}});
        check(r.has_value(), "edit: succeeds");
        check(r && r->change && !r->change->hunks.empty(),
              "edit: FileChange has recomputed hunks (diff-review feed)");
        std::ifstream f(file);
        std::string body((std::istreambuf_iterator<char>(f)),
                          std::istreambuf_iterator<char>());
        check(body.find("BETA-EDITED") != std::string::npos,
              "edit: change landed on disk");
    }
    // ── edit robustness through jibe's real disk layer (the gated atomic write) ──
    {
        const auto slurp = [](const fs::path& p) {
            std::ifstream f(p, std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        };
        const auto spit = [](const fs::path& p, const std::string& s) {
            std::ofstream f(p, std::ios::binary | std::ios::trunc); f << s;
        };
        const auto ed = [&](const fs::path& p, const std::string& o, const std::string& n) {
            (void)run("read", {{"path", p.string()}});   // fresh, so no stale guard
            return run("edit", {{"path", p.string()},
                                {"edits", json::array({{{"old_text", o}, {"new_text", n}}})}});
        };
        const auto dir = root / "edit_robust";
        fs::create_directories(dir);

        // CRLF stays CRLF; BOM stays; no trailing newline is not invented.
        spit(dir / "crlf.txt", "\xEF\xBB\xBFone\r\ntwo\r\nthree");
        check(ed(dir / "crlf.txt", "two\nthree", "2\n3").has_value(), "edit robust: CRLF+BOM edit applies");
        check(slurp(dir / "crlf.txt") == "\xEF\xBB\xBFone\r\n2\r\n3", "edit robust: CRLF, BOM and missing EOL kept");

        // Mode survives the atomic rename.
        spit(dir / "run.sh", "#!/bin/sh\necho hi\n");
        fs::permissions(dir / "run.sh", fs::perms(0755));
        check(ed(dir / "run.sh", "echo hi", "echo bye").has_value(), "edit robust: script edit applies");
        check((fs::status(dir / "run.sh").permissions() & fs::perms(0777)) == fs::perms(0755),
              "edit robust: file mode preserved");

        // Read-only is refused and untouched.
        spit(dir / "ro.txt", "locked\n");
        fs::permissions(dir / "ro.txt", fs::perms(0444));
        check(!ed(dir / "ro.txt", "locked", "open").has_value(), "edit robust: read-only file refused");
        check(slurp(dir / "ro.txt") == "locked\n", "edit robust: read-only file untouched");
        fs::permissions(dir / "ro.txt", fs::perms(0644));

        // Hard links stay linked.
        spit(dir / "h1.txt", "shared\n");
        fs::create_hard_link(dir / "h1.txt", dir / "h2.txt");
        check(ed(dir / "h1.txt", "shared", "both").has_value(), "edit robust: hard-linked edit applies");
        check(slurp(dir / "h2.txt") == "both\n" && fs::hard_link_count(dir / "h1.txt") == 2,
              "edit robust: hard link not split");

        // Through a symlink: target edited, link kept.
        spit(dir / "target.txt", "via link\n");
        // A sandbox that refuses symlink(2) fails these two checks instead of aborting the rest.
        std::error_code lec;
        fs::create_symlink("target.txt", dir / "link.txt", lec);
        check(!lec && ed(dir / "link.txt", "via link", "edited").has_value(), "edit robust: symlink edit applies");
        check(!lec && fs::is_symlink(dir / "link.txt") && slurp(dir / "target.txt") == "edited\n",
              "edit robust: symlink kept, target edited");

        // Diff-review hunks apply back to exactly the new content, on a big
        // file with an edit in the middle (exercises the windowed diff).
        std::string big;
        for (int i = 0; i < 5000; ++i) big += "line " + std::to_string(i) + "\n";
        spit(dir / "big.txt", big);
        auto br = ed(dir / "big.txt", "line 2500\nline 2501", "LINE 2500\nNEW\nLINE 2501");
        check(br && br->change && br->change->hunks.size() == 1, "edit robust: one hunk for one edit");
        if (br && br->change) {
            auto fc = *br->change;
            for (auto& h : fc.hunks) h.status = Hunk::Status::Accepted;
            check(diff::apply_accepted(fc) == slurp(dir / "big.txt"),
                  "edit robust: accepted hunks rebuild the edited file exactly");
            check(fc.hunks[0].old_start >= 2497 && fc.hunks[0].old_start <= 2501,
                  "edit robust: hunk carries file-absolute line numbers");
        }

        // No temp files left anywhere.
        int stray = 0;
        for (auto& e : fs::directory_iterator(dir))
            if (e.path().filename().string().find("-tmp-") != std::string::npos) ++stray;
        check(stray == 0, "edit robust: no temp files left behind");
    }

    // ── edit applies against the live buffer, and its diff shows it ─────
    {
        auto lf = root / "locator_e2e.txt";
        write_file(lf, "one\ntwo\nthree\nfour\nfive\n");
        auto r = run("edit", {{"path", lf.string()},
            {"edits", json::array({{{"old_text", "three"},
                                    {"new_text", "THREE-X"}}})}});
        check(has(r, "+THREE-X") && has(r, "-three"), "edit: the diff shows the change");
    }
    {
        // LIVE across a line shift: edit #1 inserts 2 lines above the target,
        // so edit #2 applies to the evolving buffer, not the original.
        auto lf = root / "locator_shift_e2e.txt";
        write_file(lf, "a\nb\nc\nd\nTARGET\nf\n");   // TARGET is line 5
        auto r = run("edit", {{"path", lf.string()}, {"edits", json::array({
            {{"old_text", "a\nb"}, {"new_text", "a\nINS1\nINS2\nb"}},  // +2 lines
            {{"old_text", "TARGET"}, {"new_text", "HIT"}},
        })}});
        check(r.has_value(), "edit: multi-edit with line shift applies");
        {
            auto t = text_of(r);
            auto hit = t.find("+HIT");
            auto ins = t.find("+INS1");
            check(hit != std::string::npos && ins != std::string::npos
                  && hit > ins,
                  "edit: second edit applied live after the first shifted lines");
        }
    }
    {
        // Two edits far apart stay separate hunks; the second one's hunk sits
        // on the new side 3 lines further down than on the old side.
        auto lf = root / "locator_far_e2e.txt";
        std::string body;
        for (int i = 1; i <= 25; ++i) body += "row" + std::to_string(i) + "\n";
        write_file(lf, body);
        auto r = run("edit", {{"path", lf.string()}, {"edits", json::array({
            {{"old_text", "row2\nrow3"}, {"new_text", "row2\nADD_A\nADD_B\nADD_C\nrow3"}}, // +3
            {{"old_text", "row20"}, {"new_text", "ROW20-HIT"}},
        })}});
        check(r.has_value(), "edit: far-apart multi-edit applies");
        // row20 is line 20 on the old side and 23 on the new: with 2 lines of
        // context its hunk starts at old 18, new 21.
        check(has(r, "@@ -18,5 +21,5 @@"), "edit: the far hunk reflects the live +3 shift");
    }

    // ── shell (sandbox off) ────────────────────────────────────────
    {
        auto r = run("shell", {{"command", "echo e2e-bash-ok"},
                              {"cd", root.string()}});
        check(has(r, "e2e-bash-ok"), "shell: runs and captures stdout");
    }
    // ── shell guard: destructive commands hidden inside substitutions,
    //    `bash -c`, and wrappers are refused before anything runs ────────
    for (const char* evil : {"echo hi && x=$(rm -rf /)", "bash -c 'ls && rm -rf ~'",
                             "sudo env A=1 rm -rf /", "find ~ -exec rm -rf {} +"}) {
        auto r = run("shell", {{"command", evil}, {"cd", root.string()}});
        check(!r.has_value(), std::string{"shell guard refuses: "} + evil);
    }
    {
        // …and ordinary work is untouched.
        auto r = run("shell", {{"command", posix_or_cmd("python3 -c 'print(40+2)'",
                                                      "python -c \"print(40+2)\"")},
                               {"cd", root.string()}});
        check(has(r, "42"), "shell guard allows `python3 -c`");
    }
    // ── legacy `bash` name canonicalises to the `shell` tool ────────────────
    // Models call the exec tool `bash` (training prior) before internalising
    // our `shell` schema; tools::find aliases it so the first-turn call works
    // instead of 404-ing and forcing a wasted retry. The match is
    // case-insensitive — Claude emits "Bash" (capital B) most often, which the
    // original exact-case alias let slip through to a hard failure.
    {
        auto r = run("bash", {{"command", "echo e2e-alias-ok"},
                              {"cd", root.string()}});
        check(has(r, "e2e-alias-ok"), "bash alias: lowercase resolves to shell");
    }
    {
        auto r = run("Bash", {{"command", "echo e2e-Bash-ok"},
                              {"cd", root.string()}});
        check(has(r, "e2e-Bash-ok"), "bash alias: capital 'Bash' resolves to shell");
    }
    // ── other harnesses' names, in other harnesses' argument names ───────────
    // Small models emit what they were trained on: Claude Code's Read/Write
    // with file_path, str_replace_editor-style edits with old_string, Cline's
    // execute_command. Each must reach the right tool and run.
    {
        const auto f = (root / "alias_probe.txt").string();
        auto w = run("Write", {{"file_path", f}, {"content", "alpha beta\n"}});
        check(!has(w, "unknown tool"), "Write (Claude Code) resolves to write");
        auto rd = run("read_file", {{"file_path", f}});
        check(has(rd, "alpha beta"), "read_file + file_path resolves to read");
        auto e = run("str_replace", {{"file_path", f}, {"old_string", "beta"},
                                     {"new_string", "gamma"}});
        check(!has(e, "unknown tool"), "str_replace resolves to edit");
        auto rd2 = run("Read", {{"file_path", f}});
        check(has(rd2, "alpha gamma"), "the edit landed (old_string/new_string)");
        if (!has(rd2, "alpha gamma"))   // fails on the macOS nightly only: say why
            std::printf("      edit said: %.400s\n      read said: %.200s\n",
                        text_of(e).c_str(), text_of(rd2).c_str());
        auto x = run("execute_command", {{"command", "echo e2e-exec-ok"}, {"cd", root.string()}});
        check(has(x, "e2e-exec-ok"), "execute_command (Cline) resolves to shell");
    }
    // ── bash failure feedback: exit-code decode + error-line digest ──────────
    {
        // 127 = command not found (cmd.exe: 9009) — the decode hint must appear.
        auto r = run("shell", {{"command", "this_binary_does_not_exist_e2e"},
                              {"cd", root.string()}});
        // cmd.exe reports 9009 at top level but 1 when /S /C wraps a chain,
        // so on Windows the decoded hint is the contract, not the number.
        check(has(r, posix_or_cmd("127", "exit code")), "bash: reports the numeric exit code");
        check(has(r, "not found"), "bash: decodes exit 127 as command-not-found");
    }
    {
        // A failing command: its output, then the exit status.
        auto r = run("shell", {{"command", posix_or_cmd(
                                   "echo 'warming up'; echo 'error: something broke'; exit 2",
                                   "echo warming up& echo error: something broke& exit /b 2")},
                              {"cd", root.string()}});
        check(has(r, "[exit 2]"), "bash: reports non-zero exit");
        check(has(r, "something broke"), "bash: the output carries the error text");
    }

    // ── bash: terminal line-discipline at the capture boundary ────────
    // A child that emits CSI/OSC escapes (SGR colors, a DECSTBM region
    // probe, an OSC title) plus CR progress rewinds must come back CLEAN:
    // no ESC/CR/BS bytes (they'd paint as stray glyphs in the tool card
    // and commit to scrollback — the "r r" corruption report), SGR text
    // preserved, and the CR progress line collapsed to its final state.
    {
        // cmd can't emit raw ESC/CR bytes by itself; PowerShell's `e and `r
        // produce the identical byte stream.
        auto r = run("shell",
            {{"command", posix_or_cmd(
              "printf 'p 1\\r'; printf 'p 2\\n';"
              " printf '\\033[1;32mgreen-e2e\\033[0m\\n';"
              " printf '\\033[3;24r'; printf '\\033]0;title\\007after-e2e\\n'",
              "powershell -NoProfile -c \"$e=[char]27; $o=[char]7; $c=[char]13; $n=[char]10; "
              "[Console]::Out.Write('p 1'+$c+'p 2'+$n+$e+'[1;32mgreen-e2e'+$e+'[0m'+$n+$e+'[3;24r'+$e+']0;title'+$o+'after-e2e'+$n)\"")},
             {"cd", root.string()}});
        const std::string body = text_of(r);
        bool clean = true;
        for (unsigned char c : body)
            if (c == 0x1b || c == '\r' || c == '\b'
                || (c < 0x20 && c != '\n' && c != '\t'))
                clean = false;
        check(clean, "bash: output free of ESC/CR/BS control bytes");
        check(has(r, "green-e2e"), "bash: SGR-wrapped text survives the strip");
        check(has(r, "after-e2e"), "bash: text after DECSTBM/OSC survives");
        check(has(r, "p 2"), "bash: CR progress collapses to final state");
        // The header echoes the COMMAND; on Windows that text literally
        // contains "`e[3;24r". Judge only what the program printed.
        const auto out_at = body.find("green-e2e");
        const std::string printed =
            out_at == std::string::npos ? body : body.substr(body.rfind('\n', out_at) + 1);
        check(printed.find("[3;24r") == std::string::npos
                  && printed.find(";24r") == std::string::npos,
              "bash: no stray CSI parameter bytes (the 'r r' glyphs)");
    }


    // ── workspace-root boundary: fs tools refuse escapes ─────────────────
    {
        auto r = run("read", {{"path", "/etc/hostname"}});
        check(!r.has_value(), "read: refuses path outside workspace root");
    }

    // ── #152: the sandbox's Also readable / Also writable reach the file
    // tools, and its masks still win inside them. ────────────────────────
    {
        namespace sb = tools::util::sandbox;
        const auto extra = fs::temp_directory_path()
            / ("jibe_toolset_e2e_extra_" + std::to_string(::getpid()));
        fs::remove_all(extra, ec);
        write_file(extra / "ro" / "notes.txt", "readable outside\n");
        write_file(extra / "ro" / "keys" / "id", "secret material\n");
        write_file(extra / "rw" / "out.txt", "before\n");
        const auto ro = fs::canonical(extra / "ro");
        const auto rw = fs::canonical(extra / "rw");

        auto r0 = run("read", {{"path", (ro / "notes.txt").string()}});
        check(!r0.has_value(), "sandbox paths: refused before they are granted");

        sb::reset_config_for_test();
        sandbox_cfg::Config cfg;
        cfg.configured = true;
        cfg.read_paths  = {ro.string()};
        cfg.write_paths = {rw.string()};
        cfg.deny_paths  = {(ro / "keys").string()};
        sb::set_config(cfg);

        auto r1 = run("read", {{"path", (ro / "notes.txt").string()}});
        check(has(r1, "readable outside"), "sandbox paths: read reaches Also readable");
        auto r2 = run("read", {{"path", (ro / "keys" / "id").string()}});
        check(!r2.has_value() && text_of(r2).find("masked") != std::string::npos,
              "sandbox paths: a masked file stays unreadable");
        auto w1 = run("write", {{"path", (ro / "new.txt").string()}, {"content", "x"}});
        check(!w1.has_value(), "sandbox paths: Also readable is not writable");
        auto r3 = run("read", {{"path", (rw / "out.txt").string()}});
        check(has(r3, "before"), "sandbox paths: read reaches Also writable");
        auto e1 = run("edit", {{"path", (rw / "out.txt").string()},
                               {"old_text", "before"}, {"new_text", "after"}});
        check(e1.has_value(), "sandbox paths: edit reaches Also writable");

        sb::reset_config_for_test();
        fs::remove_all(extra, ec);
    }

    // ── skill: unknown name → recovery hint, not a crash ─────────────────
    {
        auto r = run("skill", {{"name", "no-such-skill-xyz"}});
        check(text_of(r).find("no skill named") != std::string::npos,
              "skill: unknown name yields recovery hint");
    }

    // ── memory store: dedup polarity, forget case, supersede, concurrency ──
    {
        namespace mem = tools::memory;
        const auto U = mem::Scope::User;
        auto with = [](auto&& f) { return maya::thread_root(f); };
        (void)with([&](const maya::unlocked& c) { return mem::wipe(c, U); });
        auto a1 = with([&](const maya::unlocked& c) {
            return mem::append(c, U, "Always build with -j12"); });
        auto a2 = with([&](const maya::unlocked& c) {
            return mem::append(c, U, "Never build with -j12"); });
        check(a1.error.empty() && a2.error.empty() && !a2.deduped && a1.id != a2.id,
              "memory: negation does not dedup");
        auto a3 = with([&](const maya::unlocked& c) {
            return mem::append(c, U, "  always   BUILD with -j12. "); });
        check(a3.deduped && a3.id == a1.id,
              "memory: case/punctuation/whitespace dedup");
        auto a4 = with([&](const maya::unlocked& c) {
            return mem::append(c, U, "Do not build with -j12"); });
        check(!a4.deduped, "memory: 'do not' vs 'always' does not dedup");
        const auto before = with([&](const maya::unlocked& c) {
            return mem::load_all(c, U).size(); });
        mem::AppendOptions so; so.supersedes_id = "deadbeef";
        auto a5 = with([&](const maya::unlocked& c) {
            return mem::append(c, U, "Fresh fact about tabs", so); });
        const auto after = with([&](const maya::unlocked& c) {
            return mem::load_all(c, U).size(); });
        check(a5.error.empty() && !a5.note.empty() && after == before + 1,
              "memory: unknown supersedes writes once and notes the miss");
        const auto n = with([&](const maya::unlocked& c) {
            return mem::forget_by_substring(c, "FRESH FACT"); });
        check(n == 1, "memory: forget is case-insensitive");
        const auto pv = with([&](const maya::unlocked& c) {
            return mem::preview_forget_by_substring(c, "NEVER BUILD WITH -J12", mem::Scope::Project); });
        const auto pu = with([&](const maya::unlocked& c) {
            return mem::preview_forget_by_substring(c, "NEVER BUILD WITH -J12", U); });
        check(pv.empty() && pu.size() == 1, "memory: scoped preview skips other scope");
        // Two threads appending distinct facts lose nothing.
        (void)with([&](const maya::unlocked& c) { return mem::wipe(c, U); });
        auto worker = [&](int t) {
            for (int i = 0; i < 20; ++i)
                (void)maya::thread_root([&](const maya::unlocked& c) {
                    mem::AppendOptions o; o.no_dedup = true;
                    return mem::append(c, U, "thread " + std::to_string(t)
                                           + " record " + std::to_string(i), o);
                });
        };
        std::thread t1(worker, 1), t2(worker, 2);
        t1.join(); t2.join();
        const auto total = with([&](const maya::unlocked& c) {
            return mem::load_all(c, U).size(); });
        check(total == 40, "memory: concurrent appends lose no records (got "
                               + std::to_string(total) + ")");
        (void)with([&](const maya::unlocked& c) { return mem::wipe(c, U); });
    }

    // ── web tools: offline arg/error paths only ──────────────────────────
    {
        auto r = run("web_fetch", {{"url", "http://example.com"}});
        check(!r.has_value() || text_of(r).find("https") != std::string::npos,
              "web_fetch: refuses non-https without touching the network");
    }
    {
        auto r = run("web_fetch", {{"url", "not a url"}});
        check(!r.has_value() || !text_of(r).empty(),
              "web_fetch: malformed url yields an error, not a crash");
    }
    // ── SSRF guard: private / metadata / loopback targets are refused, incl.
    //    the IPv4-mapped IPv6 spellings that bypass a naive prefix filter.
    //    All reject before any socket, so these run fully offline.
    {
        auto blocked = [&](const char* url) {
            auto r = run("web_fetch", {{"url", url}});
            // Either a hard error, or a message that never contains fetched
            // page content — the guard must not connect. We assert the tool
            // did not return a successful body.
            return !r.has_value()
                || text_of(r).find("blocked") != std::string::npos
                || text_of(r).find("not allowed") != std::string::npos
                || text_of(r).find("private") != std::string::npos
                || text_of(r).find("refus") != std::string::npos
                || text_of(r).find("error") != std::string::npos;
        };
        check(blocked("http://169.254.169.254/latest/meta-data/"),
              "web_fetch SSRF: blocks cloud-metadata IPv4");
        check(blocked("http://127.0.0.1:8080/"),
              "web_fetch SSRF: blocks loopback");
        check(blocked("http://2130706433/"),
              "web_fetch SSRF: blocks decimal-encoded loopback");
        check(blocked("http://[::ffff:127.0.0.1]/"),
              "web_fetch SSRF: blocks IPv4-mapped IPv6 loopback");
        check(blocked("http://[::ffff:169.254.169.254]/"),
              "web_fetch SSRF: blocks IPv4-mapped IPv6 metadata");
    }

    std::printf("%d checks, %d failures\n", g_checks, g_fails);
    if (g_fails == 0) { std::printf("PASSED\n"); return 0; }
    std::printf("FAILED\n");
    return 1;
}
