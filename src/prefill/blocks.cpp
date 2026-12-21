// Compile-time laws over the prefill blocks (include/jibe/prefill/blocks).
// The blocks are hand-edited prose; these catch an edit that breaks the
// frame compose() relies on, or names a tool wrongly, at build time.
//
// Every law runs on one block per static_assert, parsing it once: clang and
// MSVC stop constant evaluation at 2^20 steps (GCC at 2^25), and the release
// build is clang. A law over all blocks at once does not fit.

#include "jibe/domain/prefill_config.hpp"
#include "jibe/domain/static_assert_msg.hpp"
#include "jibe/prefill/blocks/identity.hpp"
#include "jibe/prefill/blocks/instructions/auto_memory.hpp"
#include "jibe/prefill/blocks/instructions/toolbelt.hpp"
#include "jibe/prefill/blocks/no_tools.hpp"
#include "jibe/prefill/sections.hpp"
#include "jibe/prefill/tool_mentions.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace jibe::prefill {
namespace {

namespace mn = mentions;

// One tagged block: opens with "<tag>\n", closes with "</tag>\n", the close
// tag occurs once and is the last line, and the text is valid UTF-8.
constexpr bool framed(std::string_view text, Section s) {
    const std::string_view tag = tag_name(s);
    if (!text.starts_with("<") || text.size() < 2 * tag.size() + 6) return false;
    if (text.substr(1, tag.size()) != tag || text[1 + tag.size()] != '>') return false;
    if (text[2 + tag.size()] != '\n') return false;
    const std::size_t close = text.size() - tag.size() - 4;
    if (text.substr(close, 2) != "</" || text.substr(close + 2, tag.size()) != tag
        || text.substr(close + 2 + tag.size()) != ">\n") return false;
    if (close == 0 || text[close - 1] != '\n') return false;
    for (std::size_t i = 0; i + 1 < close; ++i)
        if (text[i] == '<' && text[i + 1] == '/' && text.substr(i + 2, tag.size()) == tag
            && i + 2 + tag.size() < text.size() && text[i + 2 + tag.size()] == '>')
            return false;
    return detail::valid_utf8(text);
}

// framed()'s ends only: opens with "<tag>\n" and ends with "\n</tag>\n". A
// render keeps the source's text minus dropped clauses, so with source_law
// below this is framed() of every render.
constexpr bool framed_ends(std::string_view text, Section s) {
    const std::string_view tag = tag_name(s);
    if (text.size() < 2 * tag.size() + 7) return false;
    const auto open = text.substr(0, tag.size() + 3);
    const auto close = text.substr(text.size() - tag.size() - 5);
    return open.starts_with("<") && open.substr(1, tag.size()) == tag && open.ends_with(">\n")
        && close.starts_with("\n</") && close.substr(3, tag.size()) == tag && close.ends_with(">\n");
}

// Plain lines: one paragraph ending in exactly one newline, valid UTF-8.
constexpr bool one_line(std::string_view t) {
    return !t.empty() && t.ends_with("\n") && !t.ends_with("\n\n")
        && t.find('\n') == t.size() - 1 && detail::valid_utf8(t);
}

// ── 1. Every marked text is well formed (message names block and text) ──

constexpr std::string fault_of(Section s) {
    if (auto f = mn::fault(*marked_block(s)); !f.empty()) return std::string{tag_name(s)} + ": " + f;
    return {};
}
#define JIBE_BLOCK_PARSES(S) JIBE_STATIC_ASSERT_MSG(fault_of(S).empty(), fault_of(S))
JIBE_BLOCK_PARSES(Section::FileEditing);
JIBE_BLOCK_PARSES(Section::Shell);
JIBE_BLOCK_PARSES(Section::OutputFormatting);
JIBE_BLOCK_PARSES(Section::ToolBatching);
JIBE_BLOCK_PARSES(Section::ContextEconomy);
JIBE_BLOCK_PARSES(Section::InHouseLanguages);
JIBE_BLOCK_PARSES(Section::ConversationMemory);
JIBE_BLOCK_PARSES(Section::ToolRules);
JIBE_BLOCK_PARSES(Section::DoingWork);
JIBE_BLOCK_PARSES(Section::OutputRules);
#undef JIBE_BLOCK_PARSES
JIBE_STATIC_ASSERT_MSG(mn::fault(blocks::kJibeIdentity).empty(), mn::fault(blocks::kJibeIdentity));
JIBE_STATIC_ASSERT_MSG(mn::fault(blocks::kCompactIdentity).empty(), mn::fault(blocks::kCompactIdentity));

// ── 2. Per-section laws ──

// Everything reachable except the `mask` bits clear among `tools`.
constexpr Reach all_but(const std::vector<std::string_view>& tools, std::size_t mask) {
    Reach on = kReachEverything;
    for (std::size_t j = 0; j < tools.size(); ++j)
        if (!((mask >> j) & 1u)) on.set(tools[j], false);
    return on;
}

// Every tool a rendering names comes from a mark (parse rejects an unmarked
// one), so "names only reached tools" is: every emitted mark is reached.
constexpr bool names_only_sent(const mn::Marked& m, const Reach& on) {
    for (const auto& p : m.parts)
        if (p.ref && mn::detail::emitted(m, p.guard, p.fallback, on) && !mn::sent(on, p.text))
            return false;
    return true;
}

// The tools a block may need: the ones it is about. A block that needs a
// tool is dropped without it.
constexpr bool need_allowed(Section s, std::string_view name) {
    const auto any_of = [&](std::initializer_list<std::string_view> ns) {
        for (auto n : ns) if (n == name) return true;
        return false;
    };
    switch (s) {
        case Section::FileEditing:
        case Section::DoingWork:        return any_of({"read", "write", "edit"});
        case Section::ToolRules:        return any_of({"write", "edit"});
        case Section::Shell:
        case Section::ContextEconomy:   return any_of({"shell", "read"});
        case Section::InHouseLanguages: return any_of({"shell"});
        case Section::Toolbelt:         return any_of({"shell", "read", "edit"});
        case Section::OutputFormatting:
        case Section::ToolBatching:
        case Section::ConversationMemory:
        case Section::OutputRules:
        case Section::Environment:
        case Section::SandboxStanza:
        case Section::ShellNotes:
        case Section::AgentsMd:
        case Section::ClaudeMd:
        case Section::AutoMemory:
        case Section::Skills:           return false;
    }
    return false;
}

// The tools some guard tests: the only ones that change the text once its
// needs are met.
constexpr std::vector<std::string_view> guarded(const mn::Marked& m) {
    std::vector<std::string_view> out;
    for (const auto& g : m.guards)
        for (auto n : g.tools) mn::detail::add_once(out, n);
    return out;
}

// proof: exhaustive - it needs only the tools it is about, and with them on,
// over every on/off combination of the tools its guards test, the block renders framed and names only reached tools. With a
// need off it is not sent, so no other combination reaches the model. The
// combinations are checked in slices of 4, one static_assert each, to stay
// inside clang's and MSVC's per-assert step budget.
constexpr std::size_t kSlice = 4;
constexpr bool section_law(Section s, std::size_t slice) {
    const auto m = mn::parse_checked(*marked_block(s));
    if (slice == 0)
        for (auto n : mn::needs(m))
            if (!need_allowed(s, n)) return false;
    const auto tools = guarded(m);
    if (tools.size() > 6) return false;   // 64 renders: past that, split the block
    const std::size_t end = std::size_t{1} << tools.size();
    for (std::size_t mask = slice * kSlice; mask < end && mask < (slice + 1) * kSlice; ++mask) {
        const auto on = all_but(tools, mask);
        if (!mn::sendable(m, on)) return false;
        if (!framed_ends(mn::render(m, on), s) || !names_only_sent(m, on)) return false;
    }
    return true;
}
// The parts of framed() no combination can change, checked once on the
// everything-on render: a guard only drops text, so no stray close tag or
// bad UTF-8 can appear in a smaller render that this one lacks.
constexpr bool source_law(Section s) {
    return framed(mn::render(mn::parse_checked(*marked_block(s)), kReachEverything), s);
}
static_assert(source_law(Section::FileEditing));
static_assert(source_law(Section::Shell));
static_assert(source_law(Section::OutputFormatting));
static_assert(source_law(Section::ToolBatching));
static_assert(source_law(Section::ContextEconomy));
static_assert(source_law(Section::InHouseLanguages));
static_assert(source_law(Section::ConversationMemory));
static_assert(source_law(Section::ToolRules));
static_assert(source_law(Section::DoingWork));
static_assert(source_law(Section::OutputRules));
// How many slices a section's combinations take: the macro asserts 16, and
// a section that would need more fails slices(S) <= 16.
constexpr std::size_t slices(Section s) {
    return ((std::size_t{1} << guarded(mn::parse_checked(*marked_block(s))).size()) + kSlice - 1) / kSlice;
}
#define JIBE_SECTION_LAW(S)                                              \
    static_assert(section_law(S, 0)); static_assert(section_law(S, 1));    \
    static_assert(section_law(S, 2)); static_assert(section_law(S, 3));    \
    static_assert(section_law(S, 4)); static_assert(section_law(S, 5));    \
    static_assert(section_law(S, 6)); static_assert(section_law(S, 7));    \
    static_assert(section_law(S, 8)); static_assert(section_law(S, 9));    \
    static_assert(section_law(S, 10)); static_assert(section_law(S, 11));  \
    static_assert(section_law(S, 12)); static_assert(section_law(S, 13));  \
    static_assert(section_law(S, 14)); static_assert(section_law(S, 15));  \
    static_assert(slices(S) <= 16)
JIBE_SECTION_LAW(Section::FileEditing);
JIBE_SECTION_LAW(Section::Shell);
JIBE_SECTION_LAW(Section::OutputFormatting);
JIBE_SECTION_LAW(Section::ToolBatching);
JIBE_SECTION_LAW(Section::ContextEconomy);
JIBE_SECTION_LAW(Section::InHouseLanguages);
JIBE_SECTION_LAW(Section::ConversationMemory);
JIBE_SECTION_LAW(Section::ToolRules);
JIBE_SECTION_LAW(Section::DoingWork);
JIBE_SECTION_LAW(Section::OutputRules);
#undef JIBE_SECTION_LAW

// proof: exhaustive - the per-section lists in this file cover exactly the
// sections with fixed text (checked here once; the lists are hand-written).
constexpr std::array kFixedSections{
    Section::FileEditing, Section::Shell, Section::OutputFormatting, Section::ToolBatching,
    Section::ContextEconomy, Section::InHouseLanguages, Section::ConversationMemory, Section::ToolRules,
    Section::DoingWork, Section::OutputRules,
};
constexpr bool every_marked_section_is_listed() {
    for (Section s : kSections) {
        bool listed = false;
        for (Section c : kFixedSections) listed = listed || c == s;
        if (marked_block(s).has_value() != listed) return false;
    }
    return true;
}
static_assert(every_marked_section_is_listed());

// proof: exhaustive - the identity lines need no tool and stay one line under
// every combination of the tools they mention.
constexpr bool identity_law(std::string_view text) {
    const auto m = mn::parse_checked(text);
    if (!mn::needs(m).empty()) return false;
    const auto tools = guarded(m);
    for (std::size_t mask = 0; mask < (std::size_t{1} << tools.size()); ++mask) {
        const auto on = all_but(tools, mask);
        if (!one_line(mn::render(m, on)) || !names_only_sent(m, on)) return false;
    }
    return true;
}
static_assert(identity_law(blocks::kJibeIdentity));
static_assert(identity_law(blocks::kCompactIdentity));
static_assert(one_line(blocks::kNoTools));
static_assert(mn::parse(blocks::kNoTools).parts.size() == 1);   // no marks: sent with no tools

// ── 3. The marks did not change a byte the model sees ──

// With everything reachable, each block renders to the text it had before
// the marks (FNV-1a of the pre-markup text). A prose edit re-pins its hash; a
// markup edit must not.
constexpr std::uint64_t fnv1a(std::string_view t) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (char c : t) h = (h ^ static_cast<unsigned char>(c)) * 0x100000001b3ull;
    return h;
}
constexpr bool unchanged(std::string_view marked, std::uint64_t hash) {
    return fnv1a(mn::render(mn::parse_checked(marked), kReachEverything)) == hash;
}
// proof: exhaustive - one assert per fixed section and identity line.
static_assert(unchanged(blocks::kFileEditing, 0x744ec1bb4a7116bbull));
static_assert(unchanged(blocks::kShell, 0x692be297e33708f5ull));
static_assert(unchanged(blocks::kOutputFormatting, 0x8c3c9ccd9711e965ull));
static_assert(unchanged(blocks::kToolBatching, 0x5d21096911efca6dull));
static_assert(unchanged(blocks::kContextEconomy, 0xe50f3504ebc39743ull));
static_assert(unchanged(blocks::kInHouseLanguages, 0xfcad7e875fddd35full));
static_assert(unchanged(blocks::kConversationMemory, 0xd3596b4f345720fbull));
static_assert(unchanged(blocks::kToolRules, 0x6020007c89f8921aull));
static_assert(unchanged(blocks::kDoingWork, 0x05a3717bc7788135ull));
static_assert(unchanged(blocks::kOutputRules, 0x76fb7f5570131cd3ull));
static_assert(unchanged(blocks::kJibeIdentity, 0x7db13da72a575d23ull));
static_assert(unchanged(blocks::kCompactIdentity, 0x6af83cc02ed65818ull));

// ── 4. What each preset reads ──

// proof: exhaustive - for one section, over every preset that turns it on:
// it is sent with the preset's tools, and no clause falls back (a preset with
// tools sends all of them).
constexpr bool presets_hold(Section s) {
    const auto m = mn::parse_checked(*marked_block(s));
    for (Profile p : kProfiles) {
        if (p == Profile::Custom) continue;
        const Config c = apply_profile({}, p);
        if (!c.sections.has(s)) continue;
        if (!mn::sendable(m, assumed_reach(c)) || !mn::fell_back(m, assumed_reach(c)).empty())
            return false;
    }
    return true;
}
static_assert(presets_hold(Section::FileEditing));
static_assert(presets_hold(Section::Shell));
static_assert(presets_hold(Section::OutputFormatting));
static_assert(presets_hold(Section::ToolBatching));
static_assert(presets_hold(Section::ContextEconomy));
static_assert(presets_hold(Section::InHouseLanguages));
static_assert(presets_hold(Section::ConversationMemory));
static_assert(presets_hold(Section::ToolRules));
static_assert(presets_hold(Section::DoingWork));
static_assert(presets_hold(Section::OutputRules));

// ── 5. The engine: evidence: witnesses ──

// Each fault class of the markup is rejected.
static_assert(mn::fault("use `@shell` and `@read`\n").empty());
static_assert(!mn::fault("use `@raed`\n").empty());                     // unknown tool
static_assert(!mn::fault("use `read` here\n").empty());                 // unmarked code span
static_assert(!mn::fault("call web_fetch now\n").empty());              // unmarked _ name
static_assert(!mn::fault("{?skill}fan out\n").empty());                 // unclosed guard
static_assert(!mn::fault("text{/}\n").empty());                         // stray close
static_assert(!mn::fault("a{:}b\n").empty());                           // stray else
static_assert(!mn::fault("{?skill}a{:}b{:}c{/}\n").empty());            // second else
static_assert(!mn::fault("{?skill}a{:}`@skill`{/}\n").empty());         // fallback names its tool
static_assert(!mn::fault("{?toolsearch}x{/}\n").empty());               // guard on no tool
static_assert(!mn::fault("{?}x{/}\n").empty());                         // empty guard
static_assert(mn::fault("{?web_fetch}`@web_fetch`{/}\n").empty());      // a _ name guards like any tool
static_assert(mn::fault("mail me@@example.org\n").empty());
static_assert(mn::render("mail me@@example.org", Reach{}) == "mail me@example.org");

// Guards pick a branch, nest, and needs() is what no guard covers.
constexpr Reach with(std::initializer_list<std::string_view> names) {
    Reach on;
    for (auto n : names) on.set(n, true);
    return on;
}
constexpr std::string_view kNested = "`@read`{?shell}, `@shell`{?skill} and `@skill`{/}{:}, alone{/}.";
static_assert(mn::render(kNested, with({"read", "shell", "skill"})) == "`read`, `shell` and `skill`.");
static_assert(mn::render(kNested, with({"read", "shell"})) == "`read`, `shell`.");
static_assert(mn::render(kNested, with({"read", "skill"})) == "`read`, alone.");
static_assert(mn::needs(mn::parse(kNested)) == std::vector<std::string_view>{"read"});
static_assert(mn::fell_back(mn::parse(kNested), with({"read"}))
              == std::vector<std::string_view>{"shell"});
static_assert(mn::fell_back(mn::parse(kNested), with({"read", "shell"}))
              == std::vector<std::string_view>{"skill"});
static_assert(!mn::sendable(mn::parse("use `@web_fetch`"), with({"read"})));
// "@@" is a literal '@', so "@@@skill" is '@' then the tool skill, rendered bare.
static_assert(mn::fault("@@@skill\n").empty());
static_assert(mn::render("@@@skill", with({"skill"})) == "@skill");
static_assert(mn::needs(mn::parse("@@@skill")) == std::vector<std::string_view>{"skill"});

// The pane notes: a block is shorter only when a tool it guards is not sent.
constexpr std::string note(Section s, const Reach& on) {
    return fixed_note(mn::parse_checked(*marked_block(s)), on);
}
constexpr Reach everything_but(std::string_view tool) {
    Reach r = kReachEverything;
    r.set(tool, false);
    return r;
}
static_assert(note(Section::ContextEconomy, assumed_reach(apply_profile({}, Profile::Build))).empty());
static_assert(note(Section::ContextEconomy, everything_but("web_fetch")) == "`web_fetch` off: shorter");
static_assert(note(Section::ContextEconomy, assumed_reach(apply_profile({}, Profile::Full))).empty());
static_assert(!sends_dynamic(Section::Skills, everything_but("skill")));
static_assert(!sends_dynamic(Section::Toolbelt, everything_but("shell")));

// ── 6. <toolbelt>: built per process from pieces, so each piece is checked ──

// One piece's marks are well formed and it needs only shell, read and edit.
constexpr std::string toolbelt_fault(std::string_view text) {
    if (auto f = mn::fault(text); !f.empty()) return f;
    for (auto n : mn::needs(mn::parse_checked(text)))
        if (!need_allowed(Section::Toolbelt, n)) return "needs `" + std::string{n} + "`";
    return {};
}
JIBE_STATIC_ASSERT_MSG(toolbelt_fault(blocks::kToolbeltHead).empty(), toolbelt_fault(blocks::kToolbeltHead));
JIBE_STATIC_ASSERT_MSG(toolbelt_fault(blocks::kToolbeltPosix).empty(), toolbelt_fault(blocks::kToolbeltPosix));
constexpr std::string toolbelt_entries_fault() {
    for (const auto& e : blocks::kToolbelt)
        if (auto f = toolbelt_fault(e.text); !f.empty()) return std::string{e.binary} + ": " + f;
    return {};
}
JIBE_STATIC_ASSERT_MSG(toolbelt_entries_fault().empty(), toolbelt_entries_fault());

// proof: exhaustive - every entry is one bullet line naming its program, and
// the program and its alternate are plain file names, unique: probed as /usr/bin/<name>.
constexpr bool toolbelt_entries_hold() {
    const auto& t = blocks::kToolbelt;
    for (std::size_t i = 0; i < t.size(); ++i) {
        const auto b = t[i].binary;
        for (auto n : {b, t[i].alt})
            if (n.find('/') != std::string_view::npos || n.starts_with(".")) return false;
        if (b.empty()) return false;
        for (const auto& u : t)
            if (!t[i].alt.empty() && u.binary == t[i].alt) return false;   // an alternate is no other entry's name
        const auto line = mn::render(mn::parse_checked(t[i].text), kReachEverything);
        if (!line.starts_with("  - " + std::string{b} + ": ") || !one_line(line)) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (t[j].binary == b) return false;
    }
    return one_line(mn::render(mn::parse_checked(blocks::kToolbeltPosix), kReachEverything));
}
static_assert(toolbelt_entries_hold());

// The block with every piece, everything reachable: framed like a fixed
// section. Any subset only drops whole lines between head and close.
constexpr std::string toolbelt_everything() {
    std::string out = mn::render(mn::parse_checked(blocks::kToolbeltHead), kReachEverything);
    out += mn::render(mn::parse_checked(blocks::kToolbeltPosix), kReachEverything);
    for (const auto& e : blocks::kToolbelt) out += mn::render(mn::parse_checked(e.text), kReachEverything);
    return out + std::string{blocks::kToolbeltClose};
}
// proof: exhaustive - the head, the close and the full block.
static_assert(framed(toolbelt_everything(), Section::Toolbelt));
static_assert(blocks::kToolbeltClose == "</toolbelt>\n");

// A prose edit re-pins this hash (see section 3).
static_assert(fnv1a(toolbelt_everything()) == 0x8946e8bf9d834c3bull);

// ── 7. <auto-memory>: a head, the index (the user's), a close ──────────────

// The head needs read, edit and write (compose sends it only with all three)
// and names no other tool; empty and close lines are plain text.
constexpr bool auto_memory_pieces_hold() {
    const auto m = mn::parse_checked(blocks::kAutoMemoryHead);
    for (auto n : mn::needs(m))
        if (n != "read" && n != "edit" && n != "write") return false;
    if (!m.guards.empty()) return false;
    if (!mn::fault(blocks::kAutoMemoryEmpty).empty() || !mn::needs(mn::parse(blocks::kAutoMemoryEmpty)).empty())
        return false;
    const std::string whole = mn::render(m, kReachEverything) + std::string{blocks::kAutoMemoryEmpty}
                            + std::string{blocks::kAutoMemoryClose};
    return whole.starts_with("<auto-memory>\n") && whole.ends_with("</auto-memory>\n")
        && one_line(std::string{blocks::kAutoMemoryEmpty});
}
// proof: exhaustive (every piece)
static_assert(auto_memory_pieces_hold());
static_assert(fnv1a(mn::render(mn::parse_checked(blocks::kAutoMemoryHead), kReachEverything)) == 0xe26495c9e819e047ull);

} // namespace
} // namespace jibe::prefill
