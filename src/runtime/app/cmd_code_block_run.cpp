// cmd_code_block_run.cpp — the EFFECT half of the Ctrl+G code-block flow.
//
// update/code_blocks.cpp is the reducer: it decides WHICH block runs and
// returns cmd::run_code_block(...). This file is what that Cmd does when the
// runtime runs it — fork/exec on the real tty with a tee (POSIX), or the
// captured subprocess runner (Windows). It lived inside the reducer file,
// which put ~500 lines of fork, termios, signals and clock reads under
// update/: not called from a fold (it always ran as a task), but readable
// as if it were, and invisible to the elm_purity lint's file boundary.
//
// Nothing here is reached except through the Cmd. See update/code_blocks.cpp
// for the user-facing design (interactive-first, capture to the composer
// only on request, Windows degradation).

#include <maya/core/target.hpp>
#include "xibe/runtime/app/cmd_code_block_run.hpp"

#include "xibe/runtime/app/update/internal.hpp"

    #include <cerrno>
    #include <csignal>
    #include <cstdio>
    #include <cstring>
    #include <ctime>
    #include <poll.h>
    #include <sys/ioctl.h>
    #include <termios.h>
    #include <unistd.h>
    #include <maya/runtime.hpp>

#include <string>
#include <utility>

#include <maya/style/theme.hpp>
#include <maya/widget/xibe/run_transcript.hpp>

#include "xibe/runtime/panel/code_blocks.hpp"
#include "xibe/tool/util/subprocess.hpp"

namespace xibe::app::cmd {

namespace cbp = xibe::code_blocks;

namespace {
// the real terminal with a stdout/stderr tee — fully interactive, output
// captured. Windows: non-interactive captured runner (subprocess), same
// as the bash tool.

// Run `command` via /bin/sh -c on the REAL terminal (we're inside maya's
// suspend: cooked tty, TUI escapes torn down). stdin is inherited — the
// actual tty — so line editing / password reads behave; sudo talks to
// /dev/tty directly either way. stdout+stderr are dup2'd onto a pipe the
// parent tees: each read chunk is written straight to the tty (live
// output) and appended to the capture buffer. Returns the finished Msg.
// The run's chrome (frames, pinned status row, title, colour) is
// maya::RunTranscript's: it returns the bytes for each moment and this file
// only writes them. Colour honours NO_COLOR / TERM=dumb through the same
// detector the renderer uses, so the answer is consistent across the suspend
// boundary; off a colour tty the transcript is plain words.
namespace runner_ui {
    inline bool tty() {
        static const bool on = ::isatty(STDOUT_FILENO) == 1
            && maya::theme::detect_tier(/*tty=*/true)
                   != maya::theme::ColorTier::Mono;
        return on;
    }
    inline void emit(const std::string& s) {
        if (!s.empty()) (void)!::write(STDOUT_FILENO, s.data(), s.size());
    }
    inline int term_rows() {
        struct winsize ws{};
        if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 2)
            return ws.ws_row;
        return 0;   // unknown / too small: no pinned status row
    }
}

[[nodiscard]] CodeBlockRunFinished run_on_real_tty(const std::string& command) {
    namespace ui = runner_ui;
    CodeBlockRunFinished fin;
    fin.command = command;
    const maya::RunTranscript chrome{{.styled = ui::tty(), .rows = ui::term_rows()}};

    // No clear here. maya's suspend erases exactly the frame's on-screen
    // rows and leaves the cursor at their top, so the run starts where the
    // frame was. A screen clear (ESC[2J ESC[H) on top of that erased shell
    // output above a short frame, and on terminals with scroll-on-clear
    // (tmux) pushed the screen into history.

    // Framed run header: a clearly-delimited banner so the user can see at
    // a glance WHERE the run started (the TUI just tore down, so a bare
    // "$ cmd" line was easy to lose) and, crucially, that Ctrl-C stops it.
    // The command still reads like a shell prompt so the transcript is
    // copy-paste-faithful.
    ui::emit(chrome.header(command));

    // Started by jaal: no inherited descriptors, default signals in the
    // child. It stays in OUR session and keeps our stdin, because it is a
    // foreground job on the user's terminal: Ctrl-C at the tty has to reach
    // it, and an interactive command has to be able to read keys.
    namespace pf = maya::platform;
    pf::process_spec spec;
    spec.argv         = {"/bin/sh", "-c", command};
    spec.stdin_from   = pf::stream_to::inherit;
    spec.stdout_to    = pf::stream_to::pipe;
    spec.merge_stderr = true;
    spec.new_session  = false;
    auto spawned = pf::posix_process::spawn(spec);
    if (!spawned) {
        fin.output    = std::string{"[failed to start: "} + std::strerror(spawned.error().native) + "]";
        fin.exit_code = -1;
        return fin;
    }
    auto& proc = *spawned;
    const int out_fd  = proc.stdout_handle()->get();
    const int exit_fd = proc.exit_handle().get();

    // ── Parent ── classic system() semantics: ignore INT/QUIT while the
    // child runs so Ctrl+C kills only the command, not xibe.
    struct sigaction ign{}, old_int{}, old_quit{};
    ign.sa_handler = SIG_IGN;
    ::sigaction(SIGINT,  &ign, &old_int);
    ::sigaction(SIGQUIT, &ign, &old_quit);

    // Tee loop: live to the tty, captured to the buffer. Bounded capture
    // (2 MB) so a runaway command can't OOM the composer — the SCREEN
    // still shows everything; only the buffer stops growing.
    //
    // We poll(2) with a 1s timeout instead of a bare blocking read so a
    // SILENT command (npm install fetching, a network wait, a `sleep`)
    // still shows a heartbeat — "⠿ running… 12s (Ctrl-C to stop)" redrawn
    // in place — instead of a frozen-looking screen. The heartbeat is
    // TTY-only and is wiped the instant real output or the exit status
    // arrives, so it never pollutes the captured buffer or piped output.
    constexpr std::size_t kCaptureMax = 2u * 1024 * 1024;
    bool truncated = false;
    char buf[8192];
    const auto started = ::time(nullptr);
    long last_status_secs = -1;
    int  spin = 0;
    // Short command label for the timers (first token, clipped).
    std::string label = command.substr(0, command.find_first_of(" \t\n"));
    if (label.size() > 24) label.resize(24);

    // Two always-on elapsed readouts, belt-and-suspenders so SOMETHING is
    // visible regardless of terminal quirks:
    //   1. OSC-2 window title — non-intrusive, but some multiplexers drop it.
    //   2. A DECSTBM-pinned bottom status row — universal; output scrolls
    //      above it. Enabled only when we can read the terminal height.
    ui::emit(chrome.begin_status());
    auto tick = [&] {
        const long secs = static_cast<long>(::time(nullptr) - started);
        if (secs == last_status_secs) return;
        last_status_secs = secs;
        ui::emit(chrome.tick(secs, label, spin++));
    };
    tick();
    // Exit conditions, in the order they matter:
    //   • EOF on the pipe — the normal case (child exited, no survivors).
    //   • CHILD DEAD + PIPE QUIET — the hang-proof case. EOF requires
    //     EVERY write end closed, and a grandchild the command left
    //     behind (`npm run dev &`, a daemonizing build, a watcher)
    //     inherits stdout/stderr and can hold the pipe open FOREVER
    //     after the child exits. Without this arm the TUI stayed
    //     suspended indefinitely — the reported "^G sometimes hangs".
    //     So: reap the child without blocking inside the loop; once it
    //     is dead and a full poll interval passes with no data, stop.
    //     A still-attached background survivor that writes later gets
    //     EPIPE/SIGPIPE — the price of restoring the UI; a command that
    //     WANTS a survivor should redirect its output (`… > log &`).
    bool child_dead = false;
    for (;;) {
        struct pollfd pfds[2] = {{out_fd, POLLIN, 0}, {exit_fd, POLLIN, 0}};
        const int pr = ::poll(pfds, child_dead ? 1 : 2, 1000);
        tick();   // refresh timers whether or not output arrived this tick
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (!child_dead && (pfds[1].revents & (POLLIN | POLLHUP))) child_dead = true;
        if (!(pfds[0].revents & (POLLIN | POLLHUP))) {
            if (child_dead && pr <= 1) break;   // dead + quiet ≥ 1s → done
            continue;
        }
        const ssize_t n = ::read(out_fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            break;
        }
        if (n == 0) break;
        (void)!::write(STDOUT_FILENO, buf, static_cast<std::size_t>(n));
        if (fin.output.size() < kCaptureMax) {
            const auto room = kCaptureMax - fin.output.size();
            fin.output.append(buf, std::min(static_cast<std::size_t>(n), room));
            if (static_cast<std::size_t>(n) > room) truncated = true;
        } else {
            truncated = true;
        }
    }
    ui::emit(chrome.end_status());

    if (!child_dead) {
        pollfd pe{exit_fd, POLLIN, 0};
        while (::poll(&pe, 1, -1) < 0 && errno == EINTR) {}
    }
    const auto status = proc.reap();
    ::sigaction(SIGINT,  &old_int,  nullptr);
    ::sigaction(SIGQUIT, &old_quit, nullptr);

    // Distinguish a user interrupt (Ctrl-C / Ctrl-\) from a genuine
    // command failure — "failed exit 130" reads like the command broke
    // when the user actually stopped it on purpose.
    bool interrupted = false;
    if (!status) {
        fin.exit_code = -1;
    } else if (status->how == pf::exit_status::kind::exited) {
        fin.exit_code = status->code;
    } else {
        interrupted = (status->code == SIGINT || status->code == SIGQUIT);
        fin.exit_code = 128 + status->code;
    }
    if (truncated) fin.output += "\n[capture truncated at 2 MB — full output was shown on screen]";

    // Completion footer: a colour-coded status line so success/failure/
    // interrupt is unmistakable at a glance, with elapsed time.
    {
        const long secs = static_cast<long>(::time(nullptr) - started);
        using O = maya::RunTranscript::Outcome;
        const O o = interrupted ? O::Stopped : fin.exit_code == 0 ? O::Done : O::Failed;
        ui::emit(chrome.footer(o, fin.exit_code, secs));
    }

    // Keypress-to-continue: hold the transcript on screen until the user
    // acknowledges, so a fast command's output isn't repainted away before
    // it can be read. Only when stdout AND stdin are a real terminal (so
    // we can actually read a key); piped/redirected runs skip it. The
    // prompt is on its own line and cleared afterward so the restored TUI
    // starts on a clean row. Any key continues.
    if (ui::tty() && ::isatty(STDIN_FILENO) == 1) {
        ui::emit(chrome.continue_prompt());
        // Best-effort raw single-key read: disable canonical mode + echo
        // so a lone keypress (no Enter) continues, then restore.
        struct termios oldt{}, raw{};
        const bool have_termios = (::tcgetattr(STDIN_FILENO, &oldt) == 0);
        if (have_termios) {
            raw = oldt;
            raw.c_lflag &= ~(ICANON | ECHO);
            raw.c_cc[VMIN]  = 1;
            raw.c_cc[VTIME] = 0;
            ::tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        }
        char c;
        // EINTR retries; EOF (0) and real errors (EIO after a hangup) fall
        // through to the restore path — this gate can stall only for a live
        // tty with a human who hasn't pressed a key yet, which is its job.
        while (::read(STDIN_FILENO, &c, 1) < 0 && errno == EINTR) {}
        if (have_termios) ::tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
        ui::emit(chrome.clear_line());
    }
    return fin;
}

[[nodiscard]] Cmd run_block_cmd(std::string command, cbp::BlockShell /*shell*/) {
    return Cmd::suspend(
        [cmd = std::move(command)]() -> Msg {
            return Msg{run_on_real_tty(cmd)};
        });
}

} // namespace

Cmd run_code_block(std::string command, cbp::BlockShell shell) {
    return run_block_cmd(std::move(command), shell);
}

} // namespace xibe::app::cmd
