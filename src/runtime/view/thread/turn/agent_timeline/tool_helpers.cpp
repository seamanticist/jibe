#include "jibe/runtime/view/thread/turn/agent_timeline/tool_helpers.hpp"
#include "jibe/util/digits.hpp"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "jibe/runtime/view/palette.hpp"
#include "jibe/runtime/view/thread/turn/agent_timeline/tool_args.hpp"
#include "jibe/domain/ui_live.hpp"   // path_roots, project agents
#include "jibe/runtime/view/look.hpp"

namespace jibe::ui {

// ── Display ─────────────────────────────────────────────────────────────

// Pretty title-case for the tool name shown as the timeline event label.
// Maps jibe's lowercase canonical names to brand TitleCase forms.
std::string tool_display_name(const std::string& n) {
    if (n == "read")            return "Read";
    if (n == "write")           return "Write";
    if (n == "edit")            return "Edit";
    if (n == "shell")           return "Shell";
    if (n == "question")        return "Ask";
    if (n == "web_fetch")       return "Fetch";
    if (n == "web_search")      return "Search";
    if (n == "skill")           return "Skill";
    // Fallback for any other name (old threads, a raw name the model emitted): Title-Case
    // it so the timeline is visually consistent — no tool ever renders as a
    // bare lowercase token. Splits on '_'/'-'/space, upcases each word's first
    // letter, and turns the separators into spaces (e.g. "foo_bar" -> "Foo Bar").
    if (n.empty()) return n;
    std::string out;
    out.reserve(n.size());
    bool at_word_start = true;
    for (char c : n) {
        if (c == '_' || c == '-' || c == ' ') {
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
            at_word_start = true;
            continue;
        }
        if (at_word_start && c >= 'a' && c <= 'z')
            out.push_back(static_cast<char>(c - 'a' + 'A'));
        else
            out.push_back(c);
        at_word_start = false;
    }
    return out;
}

// Tool category — semantic grouping for color + stats badge.
// Compressed tonal scheme so a long sequence of inspect-class tools reads
// as a calm gray list, and the meaningful actions (edit/write/bash) stand
// out as the saturated rows. Status-axis colors (green/red/yellow) are
// reserved for the ✓/✗/⊘ icons and the breathing border — never used as
// category, so green doesn't mean "execute" AND "ok" simultaneously.
//
// Every tool gets a bright, saturated category hue so the header row
// ("✓ Name detail") carries real color across the entire timeline,
// not just the saturated minority. The chrome inside the tool body
// (line gutter, pipe, elision marker) reads in the same hue — the
// tool's color identity carries top-to-bottom.
//
//   inspect (read/web/skill and any other name)   → code_path (bright cyan, "code refs")
//   execute (shell)                               → code_text (cyan, "active")
//   mutate  (edit/write)                          → role_brand (magenta)
//   ask     (question)
// The hue for each category is maya::look::ink::tool's decision; this only
// says which category a tool is in.
maya::look::ink::ToolCat tool_category(const std::string& n) {
    using C = maya::look::ink::ToolCat;
    if (n == "edit" || n == "write")  return C::Mutate;
    if (n == "shell" || n == "bash")  return C::Execute;
    if (n == "question")              return C::Ask;
    return C::Inspect;
}

maya::Color tool_category_color(const std::string& n) {
    return maya::look::ink::tool(tool_category(n));
}

std::string_view tool_category_label(const std::string& n) {
    using C = maya::look::ink::ToolCat;
    switch (tool_category(n)) {
        case C::Mutate:  return "mutate";
        case C::Execute: return "execute";
        case C::Ask:     return "ask";
        case C::Inspect: return "inspect";
        case C::Plan:    return "plan";
        case C::Agent:   return "agent";
        case C::Vcs:     return "vcs";
    }
    return "inspect";
}

// ── Status mapping ──────────────────────────────────────────────────────

// `Approved` folds into Running because both render with the same
// in-flight spinner — the widget doesn't need a separate stage.
maya::AgentEventStatus tool_event_status(const ToolUse& tc) {
    if (tc.is_running() || tc.is_approved()) return maya::AgentEventStatus::Running;
    if (tc.is_pending())                     return maya::AgentEventStatus::Pending;
    if (tc.is_done())                        return maya::AgentEventStatus::Done;
    if (tc.cancelled_by_user())              return maya::AgentEventStatus::Cancelled;
    if (tc.is_failed())                      return maya::AgentEventStatus::Failed;
    return maya::AgentEventStatus::Rejected;
}

// ── Detail line ─────────────────────────────────────────────────────────

namespace {

// Relative to the launch cwd, else "~/" under home. The roots come from
// Model::env via the per-frame publish (ui_live.hpp), never from the OS.
std::string pretty_path(std::string p) {
    if (p.empty()) return p;
    const auto roots = jibe::ui_prefs::path_roots();
    const std::string& cwd = roots.cwd;
    if (!cwd.empty() && p.size() > cwd.size()
        && p.compare(0, cwd.size(), cwd) == 0 && p[cwd.size()] == '/')
        return p.substr(cwd.size() + 1);
    const std::string& h = roots.home;
    if (!h.empty() && p.size() > h.size() && p.compare(0, h.size(), h) == 0
        && p[h.size()] == '/')
        return std::string{"~/"} + p.substr(h.size() + 1);
    return p;
}

// True line count for a `read`. count_lines(card_output(tc)) is WRONG here: a read
// output is decorated — an optional `description` line, an optional
// symbol header, and a trailing `[showing lines A-B of N ...]` / `[... of N
// ...]` hint the tool appends — so re-counting rows inflates the number and
// disagrees with the file. The tool already reports the file's real length as
// the `of N` in that hint (also `of N lines` in the outline/1-KiB fallbacks);
// read it as the authoritative count. Returns -1 when there's no such marker
// (a small file read whole, no truncation), so the caller falls back to a
// plain content-line count.
[[nodiscard]] int parse_read_total_lines(std::string_view out) {
    // read reports the file's real length in two shapes:
    //   • content / 1-KiB fallback: "[showing lines A-B of N ...]" — " of N"
    //     followed by end-of-number + (" lines" | "]" | ";" | " more").
    //   • symbol outline: "path — K definitions across N lines:" — the
    //     count sits after "across ".
    // Scan for both; the last plausible match wins (the marker is always in
    // the trailing hint / header, never earlier prose). Returns -1 when
    // neither shape is present (small file read whole).
    auto num_after = [&](std::size_t i, int& n) -> std::size_t {
        n = 0; bool got = false;
        while (i < out.size() && out[i] >= '0' && out[i] <= '9') {
            n = n * 10 + (out[i] - '0'); got = true; ++i;
        }
        return got ? i : std::string::npos;
    };
    int found = -1;
    for (std::size_t p = out.find(" of "); p != std::string::npos;
         p = out.find(" of ", p + 1)) {
        int n = 0;
        std::size_t e = num_after(p + 4, n);
        if (e == std::string::npos) continue;
        std::string_view rest{out.data() + e, out.size() - e};
        if (rest.rfind(" lines", 0) == 0 || rest.rfind("]", 0) == 0
         || rest.rfind(";", 0) == 0    || rest.rfind(" more", 0) == 0)
            found = n;
    }
    for (std::size_t p = out.find("across "); p != std::string::npos;
         p = out.find("across ", p + 1)) {
        int n = 0;
        std::size_t e = num_after(p + 7, n);
        if (e == std::string::npos) continue;
        std::string_view rest{out.data() + e, out.size() - e};
        if (rest.rfind(" lines", 0) == 0) found = n;
    }
    // jibe's outline: "path is K KB and N lines, so this is its outline: ...".
    if (const auto at = out.find(" lines, so this is its outline: "); at != std::string::npos) {
        std::size_t b = at;
        while (b > 0 && out[b - 1] >= '0' && out[b - 1] <= '9') --b;
        int n = 0;
        if (b < at && num_after(b, n) == at) found = n;
    }
    return found;
}

// The range a `read` actually returned, from its "[showing lines A-B of N"
// footer (older threads) or its last line "[lines A-B of N" (jibe). first == 0 when
// there is no such footer (a whole small file).
struct ShownRange { int first = 0, second = 0, total = 0; };
[[nodiscard]] ShownRange parse_read_shown_range(std::string_view out) {
    // At a line start only: inside jibe's output every file line starts with its number.
    std::string_view tag = "\n[showing lines ";
    auto p = out.rfind(tag);
    if (p == std::string::npos) {
        std::string_view last = out;
        while (last.ends_with('\n')) last.remove_suffix(1);
        const auto nl = last.rfind('\n');
        tag = "[lines ";
        p = nl == std::string_view::npos ? 0 : nl + 1;
        if (!last.substr(p).starts_with(tag)) p = std::string::npos;
    }
    if (p == std::string::npos) return {};
    ShownRange r;
    std::size_t i = p + tag.size();
    auto num = [&](int& v) {
        bool got = false;
        while (i < out.size() && out[i] >= '0' && out[i] <= '9') {
            v = ::jibe::util::push_digit(v, out[i]); got = true; ++i;
        }
        return got;
    };
    if (!num(r.first) || i >= out.size() || out[i] != '-') return {};
    ++i;
    if (!num(r.second)) return {};
    if (out.compare(i, 4, " of ") == 0) { i += 4; num(r.total); }
    return r;
}

} // namespace

// One-line "what this tool is doing" for the timeline. Tool-specific
// so the user can read the sequence at a glance: paths for fs ops, the
// actual command for bash, the pattern for grep, etc. When the tool
// has settled, folds in post-completion stats so the timeline doubles
// as a compact result log without expanding individual cards.
// Concise, human-readable failure reason for a Failed tool, pulled from its
// output. Tool errors render as "[kind] detail" (ToolError::render); we want
// the KIND ("invalid args", "out of workspace", "not found", …) plus a short
// slice of detail so the header tells the user WHY at a glance instead of
// looking identical to a success. Bash carries no [kind] tag — its failure is
// an "[exit code N]" / "[terminated by signal …]" trailer instead — so we sniff
// that too. Returns "" when there's nothing meaningful to show.
static std::string tool_failure_reason(const ToolUse& tc) {
    const std::string_view out = card_output(tc);
    if (out.empty()) return {};

    // "[kind] detail" — the structured ToolError shape. Several tags can
    // stack ("[unknown] [not found] …"); skip the vague `unknown` one.
    std::string_view rest = out;
    while (!rest.empty() && rest.front() == '[') {
        const auto close = rest.find(']');
        if (close == std::string_view::npos || close < 2 || close > 32) break;
        std::string kind{rest.substr(1, close - 1)};
        // A bracketed exit trailer ("[exit code 1]") is not a kind — fall
        // through to the bash sniff below.
        if (kind.rfind("exit code", 0) == 0 || kind.rfind("terminated", 0) == 0)
            break;
        if (kind != "unknown") return kind;
        rest.remove_prefix(close + 1);
        while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
    }
    if (rest.size() != out.size()) return "failed";
    // Bash-style trailer, wherever it lands in the output.
    if (out.find("[terminated by signal") != std::string::npos)
        return "terminated";
    if (auto p = out.rfind("[exit code "); p != std::string::npos) {
        auto e = out.find(']', p);
        if (e != std::string::npos)
            return std::string{out.substr(p + 1, e - p - 1)};   // "exit code N"
    }
    // Unstructured error text: take the first short line.
    if (out.starts_with("Tool call arguments look incomplete")
     || out.starts_with("tool args truncated"))
        return "args cut off";
    std::string first{out.substr(0, out.find('\n'))};
    if (first.size() > 48) first = first.substr(0, 47) + ui::mark::ellipsis;
    return first;
}

// The per-tool detail body (success-shaped). tool_timeline_detail wraps this
// to append a uniform failure summary, so no individual tool branch has to
// remember to surface its own failure — one code path owns that.
static std::string tool_timeline_detail_base(const ToolUse& tc) {
    // Streaming-aware string arg: parsed args first (authoritative once the
    // ~120 ms reparse catches up), then a scrape of the raw partial JSON so
    // the value shows the INSTANT its bytes arrive on the wire. Applied
    // uniformly here so EVERY tool's header (command, pattern, query, url,
    // ref, symbol, …) goes live during streaming instead of sitting on a bare
    // "…" — the same fix the file path got, now for all args in one place.
    auto safe = [&](const char* k) -> std::string {
        if (auto v = safe_arg(tc.args, k); !v.empty()) return v;
        return pick_streaming_string(tc.args_streaming, k);
    };
    auto path = tool_path_arg(tc);
    const auto& n = tc.name.value;
    const auto path_pp = pretty_path(path);

    if (n == "read") {
        auto detail = path_pp.empty() ? std::string{ui::mark::ellipsis} : path_pp;
        // Symbol reads are the encouraged idiom — say WHAT was read, not
        // just where. Streaming-live like every other arg via safe().
        if (auto sym = safe("symbol"); !sym.empty())
            detail += ui::mark::sep + sym + "()";
        // Both spellings of the range start (offset / Zed-style start_line).
        int off = safe_int_arg(tc.args, "offset", 0);
        if (off == 0) off = safe_int_arg(tc.args, "start_line", 0);
        if (tc.is_done()) {
            // What was SHOWN, from the tool's own "[showing lines A-B of N]"
            // footer: a 5-line read of a 349-line file reads "131–135 of
            // 349", not "349 lines", which looked like the card's own size.
            if (auto r = parse_read_shown_range(card_output(tc)); r.first > 0) {
                detail += ui::mark::gap_sep + std::to_string(r.first) + ui::mark::range
                        + std::to_string(r.second);
                if (r.total > 0) detail += " of " + std::to_string(r.total);
                return detail;
            }
            if (off > 0) detail += ":" + std::to_string(off);
            // Prefer the file's true length that read reports in its
            // "[showing lines A-B of N]" footer; only re-count the (decorated)
            // output when there's no such marker (small file read whole).
            int lines = parse_read_total_lines(card_output(tc));
            if (lines < 0) lines = count_lines(card_output(tc));
            if (lines > 1) detail += ui::mark::gap_sep + std::to_string(lines) + " lines";
        } else if (off > 0) {
            detail += ":" + std::to_string(off);
        }
        return detail;
    }
    if (n == "write") {
        // LIFECYCLE-STABLE: path only, forever — same rule as edit below.
        // The old Done-only "(N lines, X KB)" echo rewrote the committed
        // header row at settle whenever the streaming write card had
        // pushed its header above the viewport top (tail-window →
        // show_all is a net GROW at that frame → gate → HardReset). The
        // lines/bytes stats render in the settled body footer
        // (show_footer_stats), which paints below the seam.
        return path_pp.empty() ? std::string{ui::mark::ellipsis} : path_pp;
    }
    if (n == "edit") {
        if (path_pp.empty()) return ui::mark::ellipsis;
        // Header detail is LIFECYCLE-STABLE: just the path, forever. No
        // "· N edits" count and no "(…)" output echo — both appear only
        // at terminal, but this detail renders on the event HEADER row,
        // which can commit to native scrollback while the edit streams
        // (the live tail is tall; prose below pushes the card up). A
        // Done-only suffix then REWRITES the committed row on the settle
        // frame — which is a net GROW for edit (windowed hunk → show_all
        // full diff), so maya's gate can only recover by a destructive
        // HardReset (the scrollback_oracle write/edit turn caught this at
        // t*-e-post). The hunk count lives in the settled body's
        // "edit i/N" band headers; nothing is lost.
        return path_pp;
    }
    if (n == "question") {
        // The question in words (one), or how many (several). Settled, the
        // body lists question → answer; the header only adds the outcome.
        std::string asked;
        std::size_t count = 0;
        if (tc.args.is_object()) {
            if (const auto qs = tc.args.find("questions"); qs != tc.args.end()
                && qs->is_array() && !qs->empty()) {
                count = qs->size();
                asked = count > 1 ? std::to_string(count) + " questions"
                                  : safe_arg((*qs)[0], "question");
            } else {
                asked = safe("question");
                count = asked.empty() ? 0 : 1;
            }
        }
        if (asked.empty()) asked = ui::mark::ellipsis;
        if (tc.is_done()) {
            const auto& out = card_output(tc);
            if (out.starts_with("The user pressed Esc")) return asked + "  \xc2\xb7  stopped";
            if (out.find("switched clarifying questions off") != std::string::npos)
                return asked + "  \xc2\xb7  questions are off";
            return asked + "  \xc2\xb7  answered";
        }
        if (tc.is_pending()) return asked + "  \xc2\xb7  waiting for you";
        return asked;
    }
    if (n == "bash" || n == "shell") {
        auto cmd = safe("command");
        if (cmd.empty() && n == "shell" && tc.args.is_object() && tc.args.contains("stop"))
            return "stop job " + tc.args["stop"].dump();
        if (cmd.empty()) {
            // args never arrived (cancelled / cut off): say what it was for.
            auto why = safe("description");
            return why.empty() ? std::string{ui::mark::ellipsis} : why;
        }
        // show the real command, not description.
        if (auto nl = cmd.find('\n'); nl != std::string::npos)
            cmd = cmd.substr(0, nl) + std::string{" "} + ui::mark::ellipsis;
        if (tc.is_done()) {
            int rc = parse_exit_code(card_output(tc));
            if (rc != 0) cmd += "  \xc2\xb7  exit " + std::to_string(rc);
        }
        return cmd;
    }
    if (n == "web_fetch") {
        std::string detail = safe("url");
        if (tc.is_done()) {
            const std::string_view out = card_output(tc);
            auto nl = out.find('\n');
            if (nl != std::string::npos && out.starts_with("HTTP ")) {
                auto sp = out.find(' ', 5);
                if (sp != std::string::npos)
                    detail += ui::mark::gap_sep + std::string{out.substr(5, sp - 5)};
            }
        }
        return detail;
    }
    if (n == "web_search") {
        std::string detail = safe("query");
        if (tc.is_done()) {
            int hits = 0;
            const std::string_view out = card_output(tc);
            for (std::size_t p = 0; p + 1 < out.size(); ++p) {
                if ((p == 0 || out[p - 1] == '\n')
                    && std::isdigit(static_cast<unsigned char>(out[p]))
                    && (out[p+1] == '.' || (p + 2 < out.size() && out[p+2] == '.')))
                    ++hits;
            }
            if (hits > 0) detail += ui::mark::gap_sep + std::to_string(hits)
                                 + (hits == 1 ? " result" : " results");
        }
        return detail;
    }
    if (n == "skill") {
        auto name = safe("name");
        return name.empty() ? std::string{ui::mark::ellipsis} : name;
    }
    if (auto d = safe_arg(tc.args, "description"); !d.empty()) return d;
    // A tool with no description (old threads' removed tools): show its first few
    // short string args as `key value`, so the header still says what ran.
    std::string detail;
    if (tc.args.is_object()) {
        int shown = 0;
        for (auto it = tc.args.begin(); it != tc.args.end() && shown < 3; ++it) {
            if (!it->is_string() && !it->is_number() && !it->is_boolean()) continue;
            std::string v = it->is_string() ? it->get<std::string>() : it->dump();
            if (v.empty()) continue;
            if (auto nl = v.find('\n'); nl != std::string::npos) v = v.substr(0, nl) + std::string{" "} + ui::mark::ellipsis;
            if (v.size() > 40) { v.resize(39); v += ui::mark::ellipsis; }
            if (!detail.empty()) detail += ui::mark::gap_sep;
            detail += it.key() + " " + v;
            ++shown;
        }
    }
    return detail;
}

// Public entry: the success-shaped detail plus, for a Failed tool, a uniform
// "· reason" suffix so every failed tool tells the user WHY at a glance (a
// failed edit/read/bash no longer looks identical to a successful one). One
// code path owns the failure summary; individual tool branches stay
// success-only. Rejected/aborted tools are intentionally left plain — they
// weren't errors, and their glyph already says "skipped".
// "(3+ 5-)" from edit / write output, as "+3 −5". The
// minus is U+2212 so the header colouring can't confuse it with a flag.
static std::string change_stat(std::string_view out) {
    for (std::size_t p = out.find(" ("); p != std::string_view::npos;
         p = out.find(" (", p + 2)) {
        std::size_t i = p + 2, a = i;
        while (i < out.size() && out[i] >= '0' && out[i] <= '9') ++i;
        if (i == a || i + 1 >= out.size() || out[i] != '+' || out[i + 1] != ' ') continue;
        const auto add = out.substr(a, i - a);
        i += 2;
        const std::size_t r = i;
        while (i < out.size() && out[i] >= '0' && out[i] <= '9') ++i;
        if (i == r || i + 1 >= out.size() || out[i] != '-' || out[i + 1] != ')') continue;
        const auto rem = out.substr(r, i - r);
        std::string s = "+" + std::string{add};
        if (rem != "0") s += std::string{" "} + ui::mark::minus + std::string{rem};
        return s;
    }
    return {};
}

ToolUse child_as_tool_use(const ToolUse::Child& c,
                          std::chrono::steady_clock::time_point t0) {
    ToolUse kt;
    kt.id   = ToolCallId{c.id};
    kt.name = ToolName{c.name};
    kt.args = c.args;
    const auto fin = t0 + std::chrono::milliseconds{c.ms};
    using S = ToolUse::Child::State;
    if (c.state == S::Done)        kt.status = ToolUse::Done{t0, fin, c.output};
    else if (c.state == S::Failed) kt.status = ToolUse::Failed{t0, fin, c.output};
    else { ToolUse::Running r; r.started_at = t0; kt.status = std::move(r); }
    return kt;
}

std::string tool_timeline_detail(const ToolUse& tc) {
    std::string detail = tool_timeline_detail_base(tc);
    const auto& n = tc.name.value;
    if (tc.is_done() && (n == "edit" || n == "write")) {
        if (auto st = change_stat(card_output(tc)); !st.empty())
            detail += ui::mark::gap_sep + st;
    }
    if (tc.is_failed()) {
        std::string reason = tool_failure_reason(tc);
        if (reason.empty()) reason = "failed";
        // Avoid a redundant "· failed · failed" if a base branch already said it.
        if (detail.find(reason) == std::string::npos)
            detail += detail.empty() ? reason : ui::mark::gap_sep + reason;
    }
    return detail;
}

} // namespace jibe::ui
