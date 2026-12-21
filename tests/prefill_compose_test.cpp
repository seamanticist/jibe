// prefill_compose_test - prefill::compose() is the single prompt builder.
// The byte-identity of the refactor was checked once by diffing the old and
// new builders' output; these cases pin the properties that keep it honest.

#include "agtest.hpp"

#include "jibe/domain/prefill_config.hpp"
#include "jibe/prefill/compose.hpp"
#include "jibe/prefill/gather.hpp"
#include "jibe/prefill/policy.hpp"
#include "jibe/provider/selection.hpp"
#include "jibe/tool/file/paths.hpp"
#include "jibe/tool/memory.hpp"
#include "jibe/tool/util/fs_helpers.hpp"

#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace pf = jibe::prefill;

namespace {

auto io() { return ::jibe::IoAccess::grant(); }
// The test process's world, read once; compose() and measure() are pure over it.
pf::Inputs world() { return pf::gather(io(), pf::kAllSections); }

// A preset's text as written: everything reachable, as the gauge prices it.
pf::Composition of(pf::Profile p) {
    const auto c = pf::apply_profile({}, p);
    return {c.identity, c.sections, {}, false, pf::kReachEverything};
}
constexpr const pf::Reach& kAll = pf::kReachEverything;
// What the TUI turn would pass for a config on a provider that sends
// tool_search: its tools reachable.
pf::Reach reach(const pf::Config& c) { return pf::assumed_reach(c); }

bool has(const std::string& s, std::string_view needle) {
    return s.find(needle) != std::string::npos;
}

} // namespace

TEST_CASE("default_system_prompt is compose() over the full preset") {
    check(pf::default_system_prompt(io(), kAll) == pf::compose(of(pf::Profile::Full), world()),
          "full prompt == full preset");
}

// Every jibe-owned section is emitted exactly when its flag is on.
TEST_CASE("each tagged section follows its flag") {
    using S = pf::Section;
    for (S s : {S::FileEditing, S::Shell, S::ToolBatching, S::OutputFormatting,
                S::ContextEconomy, S::Toolbelt,
                S::InHouseLanguages, S::ConversationMemory, S::ToolRules,
                S::DoingWork, S::OutputRules, S::Environment, S::ShellNotes}) {
        const std::string open = "<" + std::string{pf::tag_name(s)} + ">\n";
        pf::Composition with{pf::Identity::None, pf::SectionSet{s}, {}, false, kAll};
        pf::Composition without = of(pf::Profile::Full);
        without.sections = without.sections | of(pf::Profile::Local).sections;
        without.sections.set(s, false);
        check(has(pf::compose(with, world()), open), std::string{pf::tag_name(s)} + " on");
        check(!has(pf::compose(without, world()), open), std::string{pf::tag_name(s)} + " off");
    }
}

// compose() is pure: built from values alone, no file is read.
TEST_CASE("compose emits the user's blocks from Inputs only") {
    pf::Inputs in;
    in.cwd = "/work/proj";
    in.agents_md = {"GLOBAL-RULES", "ROOT-RULES", "PACKAGE-RULES"};
    in.claude_user = "USER-NOTES";
    in.claude_project = "PROJECT-NOTES";
    in.claude_local = "LOCAL-NOTES";
    in.auto_memory = pf::AutoMemory{"/work/proj/.jibe/MEMORY.md", "- NOTE-LINE\n"};
    in.skills = "<skills>\nSKILL-LINE\n</skills>";
    in.sandbox = pf::SandboxFacts{jibe::sandbox_cfg::NetMode::None, {}, {"HOST-LIMIT"}};

    const pf::Composition all{pf::Identity::None, pf::kAllSections, {}, false, kAll};
    const auto text = pf::compose(all, in);
    for (std::string_view m : {"cwd: /work/proj", "GLOBAL-RULES", "ROOT-RULES", "PACKAGE-RULES",
                               "USER-NOTES", "PROJECT-NOTES", "LOCAL-NOTES", "- NOTE-LINE",
                               "The index is /work/proj/.jibe/MEMORY.md.", "SKILL-LINE",
                               "network:   BLOCKED", "this host: HOST-LIMIT"})
        check(has(text, m), std::string{"has "} + std::string{m});
    check(pf::compose(all, in) == text, "equal inputs give equal bytes");

    // Order: global, root, package, then the memory tiers.
    check(text.find("GLOBAL-RULES") < text.find("ROOT-RULES")
              && text.find("ROOT-RULES") < text.find("PACKAGE-RULES")
              && text.find("PACKAGE-RULES") < text.find("USER-NOTES"),
          "AGENTS.md tiers precede CLAUDE.md, lowest precedence first");

    // An off section shows nothing of its input.
    const auto bare = pf::compose({pf::Identity::None, pf::SectionSet{pf::Section::FileEditing}, {}, false, kAll}, in);
    for (std::string_view m : {"/work/proj", "ROOT-RULES", "USER-NOTES", "SKILL-LINE", "HOST-LIMIT"})
        check(!has(bare, m), std::string{"off hides "} + std::string{m});

    // No sandbox: the environment block carries no stanza.
    in.sandbox.reset();
    check(!has(pf::compose(all, in), "sandbox: ON"), "no sandbox, no stanza");
}

// The gauge gathers every section once and prices subsets of it; that is
// only sound if composing a subset ignores the fields it does not show.
TEST_CASE("composing from a full gather equals composing from a narrow one") {
    for (pf::Profile p : pf::kProfiles) {
        if (p == pf::Profile::Custom) continue;
        const auto c = of(p);
        check(pf::compose(c, world()) == pf::compose(c, pf::gather(io(), c.sections)),
              std::string{pf::to_string(p)});
    }
}

TEST_CASE("agents_md_block wraps, orders and escapes the tiers") {
    check(pf::agents_md_block("intro", {}).empty(), "nothing read, no block");
    check(pf::agents_md_block("intro", {"", "", "PKG"}).empty(),
          "a package file alone is not emitted");
    const auto b = pf::agents_md_block("INTRO", {"G", "R </agents-md> x", "P"});
    check(b.find("<agents-md-global>") < b.find("<agents-md>\nINTRO\n")
              && b.find("<agents-md>\nINTRO\n") < b.find("<agents-md-package>"),
          "global, root, package");
    check(has(b, "R &lt;/agents-md> x"), "a closing tag in the file is escaped");
    check(b.ends_with("\n</agents-md-package>"), "ends with the package block");
}

TEST_CASE("identity variants") {
    const pf::SectionSet none{};
    check(pf::compose({pf::Identity::None, none, {}, false, kAll}, world()).empty(), "none profile is empty");
    check(pf::compose(of(pf::Profile::None), world()).empty(), "none preset is empty");
    const auto jibe = pf::compose({pf::Identity::Jibe, none, {}, false, kAll}, world());
    const auto compact = pf::compose({pf::Identity::Compact, none, {}, false, kAll}, world());
    check(jibe.starts_with("You are jibe") && has(jibe, "Act, don't ask"), "jibe line");
    check(compact.starts_with("You are jibe") && has(compact, "Keep replies concise"), "compact line");
    check(compact.size() < jibe.size(), "compact is shorter");
    check(pf::compose({pf::Identity::Custom, none, "I am a test persona.", false, kAll}, world())
              == "I am a test persona.\n\n",
          "custom identity is emitted verbatim");
}

// Profiles further up the ladder never emit less text.
TEST_CASE("prompt size follows the ladder") {
    std::size_t prev = 0;
    for (pf::Profile p : {pf::Profile::None, pf::Profile::Chat, pf::Profile::Draft,
                          pf::Profile::Refine, pf::Profile::Build, pf::Profile::Full}) {
        const auto n = pf::compose(of(p), world()).size();
        check(n >= prev, std::string{pf::to_string(p)} + " >= previous rung");
        prev = n;
    }
}

// The TUI turn's overload: the stored config decides the text on every model,
// so the default config reproduces today's hosted prompt and `local` today's
// local one, whichever endpoint is selected.
TEST_CASE("TUI prompt follows the prefill config on every provider") {
    namespace pr = jibe::provider;
    const auto anthropic = pr::parse_selection("anthropic");
    const auto ollama = pr::parse_selection("ollama");
    const auto jibe_cfg = pf::default_config();
    const auto local_cfg = pf::apply_profile({}, pf::Profile::Local);
    check(pf::system_prompt_for(io(), anthropic, jibe_cfg, {}, kAll)
              == pf::system_prompt_for(io(), anthropic, kAll),
          "default config == today's hosted prompt");
    check(pf::system_prompt_for(io(), ollama, local_cfg, {}, kAll) == pf::system_prompt_for(io(), ollama, kAll),
          "local config == today's local prompt");
    check(pf::system_prompt_for(io(), ollama, jibe_cfg, {}, kAll) == pf::default_system_prompt(io(), kAll),
          "a local endpoint can take the full prompt");
    check(pf::system_prompt_for(io(), anthropic, pf::apply_profile({}, pf::Profile::None), {}, kAll).empty(),
          "none sends no text");
}

// A profile with no tool says so, so a request for one gets an answer, not an
// empty turn; any advertised tool drops the line.
TEST_CASE("TUI prompt says when no tool is available") {
    namespace pr = jibe::provider;
    const auto anthropic = pr::parse_selection("anthropic");
    constexpr std::string_view note = "No tools are available";
    auto chat = pf::apply_profile({}, pf::Profile::Chat);
    check(!chat.tools, "chat sends no tools");
    check(has(pf::system_prompt_for(io(), anthropic, chat, {}, reach(chat)), note), "chat carries the line");
    const auto draft = pf::apply_profile({}, pf::Profile::Draft);
    check(!has(pf::system_prompt_for(io(), anthropic, draft, {}, reach(draft)), note), "draft does not");
    // The line lives in the formatting text; without one nothing is added.
    auto bare = pf::apply_profile({}, pf::Profile::Chat);
    bare.sections.set(pf::Section::OutputFormatting, false);
    check(!has(pf::system_prompt_for(io(), anthropic, bare, {}, reach(bare)), note), "no section, no line");
    // Compact formatting carries it inside <output-rules>.
    bare.sections.set(pf::Section::OutputRules, true);
    const auto compact = pf::system_prompt_for(io(), anthropic, bare, {}, reach(bare));
    check(has(compact, note) && compact.find(note) < compact.find("</output-rules>"),
          "compact formatting carries the line");
    check(!has(pf::default_system_prompt(io(), kAll), note), "never in the default prompt");
    // A request that reaches nothing says so too, whatever the config: the
    // compaction pass, `jibe run`'s forced final answer.
    check(has(pf::system_prompt_for(io(), anthropic, pf::default_config(), {}, pf::Reach{}), note),
          "an empty reach carries the line");
}

// The composed prompt names a tool only when it is in Composition::reach
// (tool_mentions.hpp): a whole-prompt scan, so text compose() adds at run time
// (the auto-memory head) is covered too, not only the fixed blocks.
TEST_CASE("compose names no tool outside Composition::reach") {
    const auto in = world();
    auto all = of(pf::Profile::Full);
    all.sections = all.sections | of(pf::Profile::Local).sections;
    for (auto name : pf::kTools) {
        auto c = all;
        c.reach.set(name, false);
        const auto text = pf::compose(c, in);
        // The one form every mark renders as. User-authored blocks are theirs,
        // and <shell-notes> names host commands (Windows: "`grep`, `sed`").
        const std::string named = "`" + std::string{name};
        std::size_t at = 0;
        bool stray = false;
        const auto yours = text.find("<agents-md");
        const auto notes = text.find("<shell-notes>");
        const auto notes_end = text.find("</shell-notes>");
        while ((at = text.find(named, at)) != std::string::npos) {
            const char next = at + named.size() < text.size() ? text[at + named.size()] : ' ';
            const bool whole = next == '`' || next == '.' || next == '(';
            const bool in_notes = notes != std::string::npos && at > notes && at < notes_end;
            if (whole && !in_notes && (yours == std::string::npos || at < yours)) stray = true;
            at += named.size();
        }
        check(!stray, std::string{name} + " off: the prompt does not name it");
    }
}

TEST_CASE("compose: a fallback replaces a clause, a missing need drops the block") {
    const auto in = world();
    auto c = of(pf::Profile::Full);
    const auto full = pf::compose(c, in);
    check(has(full, "`web_fetch` returns a page once"), "web_fetch on: its clause");

    c.reach.set("web_fetch", false);
    const auto no_fetch = pf::compose(c, in);
    check(has(no_fetch, "<context-economy>") && !has(no_fetch, "`web_fetch`"),
          "web_fetch off: block kept, clause gone");

    c.reach.set("edit", false);
    check(!has(pf::compose(c, in), "`edit`"), "edit off: no block names it");

    auto bare = of(pf::Profile::Full);
    bare.reach.set("shell", false);
    check(!has(pf::compose(bare, in), "<toolbelt>"),
          "a block that needs a tool is not sent without it");
}

TEST_CASE("toolbelt: the head, the POSIX line without a search program, found entries in order") {
    using V = std::vector<std::string>;
    const auto none = pf::toolbelt_block({}, kAll);
    check(none.starts_with("<toolbelt>\n") && none.ends_with("</toolbelt>\n"), "framed");
    check(has(none, "  - grep and find:") && !has(none, "  - rg:"), "nothing found: POSIX line only");

    const auto some = pf::toolbelt_block(V{"jq", "rg"}, kAll);
    check(!has(some, "  - grep and find:"), "a search program found: no POSIX line");
    check(has(some, "  - rg:") && has(some, "  - jq:") && some.find("  - rg:") < some.find("  - jq:"),
          "entries follow the catalog order, not the probe's");
    check(!has(some, "  - fd:") && !has(some, "  - sd:"), "programs not found are not named");

    const auto data_only = pf::toolbelt_block(V{"jq"}, kAll);
    check(has(data_only, "  - grep and find:") && has(data_only, "  - jq:"),
          "jq is not a search program: the POSIX line stays");

    pf::Reach no_edit = kAll;
    no_edit.set("edit", false);
    const auto sd = pf::toolbelt_block(V{"rg", "sd"}, no_edit);
    check(has(sd, "  - rg:") && !has(sd, "  - sd:") && !has(sd, "`edit`"),
          "an entry naming a tool the request lacks is left out");

    pf::Reach no_shell = kAll;
    no_shell.set("shell", false);
    check(pf::toolbelt_block(V{"rg"}, no_shell).empty(), "shell off: not sent");
    check(pf::toolbelt_block(V{"rg"}, pf::Reach{}).empty(), "no tools: not sent");
}

// Provider overlays are appended after compose() and never see the tool
// selection. None exists today; one that names a tool must go through the
// marks (tool_mentions.hpp) instead, or the wire matrix cannot vouch for it.
TEST_CASE("provider overlays name no tool") {
    for (auto id : {"anthropic", "openai", "ollama", "kimi", "gemini"}) {
        const auto o = pf::prompt_overlay(id);
        for (auto name : pf::kTools)
            check(!has(o, "`" + std::string{name} + "`"),
                  std::string{id} + " overlay names `" + std::string{name} + "`");
    }
}

TEST_CASE("JIBE_PREFILL_PROFILE parsing") {
    check(!pf::parse_prefill_pin(nullptr).pinned && pf::parse_prefill_pin(nullptr).invalid.empty(),
          "unset pins nothing");
    check(!pf::parse_prefill_pin("").pinned && pf::parse_prefill_pin("").invalid.empty(),
          "empty pins nothing");
    check(pf::parse_prefill_pin("draft").pinned == pf::Profile::Draft, "draft pins draft");
    const auto bad = pf::parse_prefill_pin("custom");
    check(!bad.pinned && bad.invalid == "custom", "custom is not a preset");
    const auto typo = pf::parse_prefill_pin("Draft");
    check(!typo.pinned && typo.invalid == "Draft", "names are case-sensitive");
}

// D15: Ollama cloud models go through the local daemon but are not local.
// D9: the notice only speaks, and only when the profile is not `local`.
TEST_CASE("local prefill notice") {
    namespace pr = jibe::provider;
    const auto ollama = pr::parse_selection("ollama");
    const auto anthropic = pr::parse_selection("anthropic");
    check(pf::is_local_model(ollama, "gemma3:4b"), "an Ollama model is local");
    check(!pf::is_local_model(ollama, "gpt-oss:120b-cloud"), "-cloud is not local");
    check(!pf::is_local_model(ollama, "qwen3-coder:480b:cloud"), ":cloud is not local");
    check(!pf::is_local_model(anthropic, "claude-sonnet-4-5"), "hosted is not local");

    const auto jibe_cfg = pf::default_config();
    const auto local_cfg = pf::apply_profile({}, pf::Profile::Local);
    const auto n = pf::local_prefill_notice(ollama, "gemma3:4b", jibe_cfg, false);
    check(n.find("gemma3:4b") != std::string::npos && n.find("Settings") != std::string::npos,
          "names the model and where to change it");
    check(pf::local_prefill_notice(ollama, "gemma3:4b", jibe_cfg, true).find("JIBE_PREFILL_PROFILE")
              != std::string::npos, "under a pin, names the pin");
    check(pf::local_prefill_notice(ollama, "gemma3:4b", local_cfg, false).empty(), "silent on local");
    check(pf::local_prefill_notice(ollama, "gpt-oss:120b-cloud", jibe_cfg, false).empty(),
          "silent on a cloud model");
    check(pf::local_prefill_notice(anthropic, "claude-sonnet-4-5", jibe_cfg, false).empty(),
          "silent on hosted");
}

// The system prompt is cached right after the tools, so a change to it
// re-bills the whole conversation. The pinned gather keeps a thread's files
// and memory index as they were when it started or last compacted.
TEST_CASE("a pinned prompt keeps the memory index it started with") {
    namespace fs = std::filesystem;
    namespace mem = jibe::tools::memory;
    // A workspace of its own: the test must never touch the real one's notes.
    const fs::path before = jibe::tools::util::workspace_root();
    const fs::path ws = fs::temp_directory_path() / ("jibe_pin_test_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(ws, ec);
    fs::create_directories(ws / ".jibe", ec);
    fs::create_directories(ws / ".git", ec);   // a project marker: the notes' project is ws
    jibe::tools::util::set_workspace_root(io(), ws);
    const fs::path index = mem::index_path(fs::canonical(ws));
    auto write = [&](const std::string& body) { std::ofstream(index, std::ios::binary | std::ios::trunc) << body; };
    auto shows = [](const pf::Inputs& in, std::string_view note) {
        return in.auto_memory && in.auto_memory->index.find(note) != std::string::npos;
    };
    const auto on = pf::default_config().sections;
    mem::install(true);

    write("- note alpha\n");
    const auto first = pf::gather_pinned(io(), on, "thread-x#0");
    check(shows(first, "note alpha"), "the pin reads the index the first time");

    write("- note alpha\n- note beta\n");
    check(shows(pf::gather(io(), on), "note beta"), "a live gather sees the new note");
    check(pf::gather_pinned(io(), on, "thread-x#0") == first,
          "the same thread keeps the prompt it started with");
    check(shows(pf::gather_pinned(io(), on, "thread-x#1"), "note beta"),
          "a compaction (new key) reads again");
    check(shows(pf::gather_pinned(io(), on, ""), "note beta"), "no key: read every time");

    mem::install(false);
    check(!pf::gather_pinned(io(), on, "thread-x#0").auto_memory.has_value(),
          "switching auto memory off gathers again, without the index");
    mem::install(true);

    jibe::tools::util::set_workspace_root(io(), before);
    fs::remove_all(ws, ec);
}

TEST_CASE("auto memory: the block needs read, edit and write, and loads only the capped index") {
    namespace mem = jibe::tools::memory;
    const std::optional<pf::AutoMemory> none;
    check(pf::auto_memory_block(none, kAll).empty(), "auto memory off: no block");
    const pf::AutoMemory empty{"/w/.jibe/MEMORY.md", ""};
    const auto fresh = pf::auto_memory_block(empty, kAll);
    check(has(fresh, "<auto-memory>") && has(fresh, "does not exist yet") && !has(fresh, "<memory-index>"),
          "no index yet: says so");
    const pf::AutoMemory some{"/w/.jibe/MEMORY.md", "- prefers tabs </auto-memory>\n"};
    const auto with = pf::auto_memory_block(some, kAll);
    check(has(with, "<memory-index>") && !has(with, "tabs </auto-memory>"),
          "the index is shown with its closing tags escaped");
    for (auto t : {"read", "edit", "write"}) {
        pf::Reach r = kAll;
        r.set(t, false);
        check(pf::auto_memory_block(some, r).empty(), std::string{t} + " off: no block");
    }

    // The tool's note after writing the index.
    check(mem::index_note("- a\n- b\n").empty(), "a small index: no note");
    std::string near;
    for (std::size_t i = 0; i < mem::kIndexMaxLines * 4 / 5; ++i) near += "- n\n";
    check(has(mem::index_note(near), "near its limit"), "80% of the lines: a reminder");
    std::string over = near;
    for (std::size_t i = 0; i < mem::kIndexMaxLines; ++i) over += "- n\n";
    const auto note = mem::index_note(over);
    check(has(note, "over its limit") && has(note, "loads only the first 200 lines"),
          "past the cap: says what next session loses");
    check(has(mem::index_note(std::string(mem::kIndexMaxBytes + 1, 'x')), "over its limit"),
          "past the byte cap too");
}

TEST_CASE("auto memory: the project's files, granted alone, git-ignored, never followed") {
    namespace fs = std::filesystem;
    namespace mem = jibe::tools::memory;
    namespace f = jibe::tools::file;
    const fs::path before = jibe::tools::util::workspace_root();
    const fs::path root = fs::temp_directory_path() / ("jibe_memory_test_" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / ".git", ec);
    fs::create_directories(root / "src", ec);
    const fs::path proj = fs::canonical(root);
    // Launched in src/: the workspace is src, the project (and its notes) one level up.
    jibe::tools::util::set_workspace_root(io(), proj / "src");
    mem::install(true);
    check(mem::project() == proj, "the project is the marker's directory");

    const auto b = f::bounds_of(jibe::tools::CallContext{});
    const auto write_ok = [&](const fs::path& p) { return f::resolve(p.string(), b, f::PathUse::Write, "t").has_value(); };
    check(write_ok(mem::index_path(proj)) && write_ok(mem::topic_dir(proj) / "role.md"),
          "the index and topic files are granted above the workspace");
    check(!write_ok(proj / ".jibe" / "hooks.json") && !write_ok(proj / "README.md"),
          "nothing else above the workspace is");
    const auto refusal = f::resolve((proj / "README.md").string(), b, f::PathUse::Write, "t");
    check(!refusal && !has(refusal.error().render(), "MEMORY.md"), "a refusal does not advertise the memory grants");

    check(mem::after_write(proj / "README.md", "x").empty() && !fs::exists(proj / ".jibe" / ".gitignore"),
          "an ordinary write leaves .jibe alone");
    std::string over;
    for (std::size_t i = 0; i < mem::kIndexMaxLines + 1; ++i) over += "- n\n";
    check(has(mem::after_write(mem::index_path(proj), over), "over its limit"), "the index write gets its note");
    std::ifstream ignore(proj / ".jibe" / ".gitignore");
    const std::string rules{std::istreambuf_iterator<char>{ignore}, {}};
    check(has(rules, "\n*\n"), "a memory write makes .jibe ignore itself: notes are never committed");

    // A symlinked index is never read into the prompt. The sandbox here may refuse symlink(2).
    fs::create_directories(proj / ".jibe", ec);
    std::ofstream(proj / "secret.txt") << "TOKEN\n";
    fs::remove(mem::index_path(proj), ec);
    fs::create_symlink(proj / "secret.txt", mem::index_path(proj), ec);
    if (!ec) check(!mem::load().has_value(), "a symlinked index loads nothing");

    mem::install(false);
    check(!mem::load().has_value() && mem::granted_paths().empty(), "auto memory off: nothing loaded or granted");
    mem::install(true);

    // jibe's own home holds a .jibe: a folder under it without a marker keeps
    // its own notes instead of sharing one memory at the home, and the home has none.
    const char* had = std::getenv("JIBE_HOME");
    const std::string saved = had ? had : "";
    fs::create_directories(proj / "home" / ".jibe", ec);
    fs::create_directories(proj / "home" / "notes", ec);
    ::setenv("JIBE_HOME", (proj / "home" / ".jibe").c_str(), 1);
    fs::remove_all(proj / ".git", ec);
    jibe::tools::util::set_workspace_root(io(), proj / "home" / "notes");
    check(mem::project() == proj / "home" / "notes", "under jibe's home: the starting folder, not the home");
    jibe::tools::util::set_workspace_root(io(), proj / "home");
    check(mem::project().empty() && !mem::load().has_value(), "the home itself: no notes");
    if (had) ::setenv("JIBE_HOME", saved.c_str(), 1); else ::unsetenv("JIBE_HOME");

    jibe::tools::util::set_workspace_root(io(), before);
    fs::remove_all(root, ec);
}
