// prefill_budget_test - the token calculator agrees with what is sent.

#include "agtest.hpp"

#include "jibe/domain/prefill_config.hpp"
#include "jibe/prefill/budget.hpp"
#include "jibe/prefill/compose.hpp"
#include "jibe/prefill/gather.hpp"
#include "jibe/tool/registry.hpp"
#include "jibe/tool/wire.hpp"

#include <string>
#include <vector>

namespace pf = jibe::prefill;
namespace tools = jibe::tools;

namespace {
auto io() { return ::jibe::IoAccess::grant(); }
// The test process's world, read once; compose() and measure() are pure over it.
pf::Inputs world() { return pf::gather(io(), pf::kAllSections); }

// The native registry priced the way priced_catalog() prices the live one.
std::vector<pf::PricedTool> natives() {
    std::vector<pf::PricedTool> out;
    for (const auto& t : tools::native_registry())
        if (t.advertise && !tools::withheld_by_policy(t))
            out.push_back({t.name.value, true, tools::wire::schema_tokens(t)});
    return out;
}
}

// The text bytes of the tally are exactly the composed prompt's, for every
// preset, with this session's real AGENTS.md, CLAUDE.md, memory and skills.
TEST_CASE("prefill budget: text bytes equal compose() for every preset") {
    const auto b = pf::measure(world(), natives());
    for (pf::Profile p : pf::kProfiles) {
        if (p == pf::Profile::Custom) continue;
        const auto c = pf::apply_profile({}, p);
        const auto t = pf::tally(b, c);
        const auto sent = pf::compose({c.identity, c.sections, {}, !c.tools, pf::assumed_reach(c)},
                                      world()).size();
        check(t.text_bytes + t.yours_bytes == sent, std::string{pf::to_string(p)} + " text matches");
    }
    // Both memory tiers on and off, sandbox without environment: the two
    // corrections hold off the presets too.
    pf::Config odd = pf::apply_profile({}, pf::Profile::Full);
    odd.sections.set(pf::Section::Environment, false);
    odd.sections.set(pf::Section::ClaudeMd, false);
    const auto t = pf::tally(b, odd);
    check(t.text_bytes + t.yours_bytes == pf::compose({odd.identity, odd.sections, {}, false, pf::assumed_reach(odd)}, world()).size(),
          "custom mix matches");
    // Chat sends no tool, so its text carries the no-tools line.
    pf::Config chat = pf::apply_profile({}, pf::Profile::Chat);
    check(b.no_tools_bytes > 0, "the no-tools line is measured");
    chat.tools = true;
    const auto sent = pf::tally(b, chat);
    const auto text = pf::compose({chat.identity, chat.sections, {}, false, pf::assumed_reach(chat)}, world());
    check(sent.text_bytes + sent.yours_bytes == text.size()
              && text.find("No tools are available") == std::string::npos,
          "sending the tools drops the line");
    // Compact formatting with no tools: the tally still equals what is sent.
    pf::Config small = pf::apply_profile({}, pf::Profile::Chat);
    small.sections.set(pf::Section::OutputFormatting, false);
    small.sections.set(pf::Section::OutputRules, true);
    check(b.no_tools_compact_bytes > 0, "the compact no-tools line is measured");
    const auto st = pf::tally(b, small);
    check(st.text_bytes + st.yours_bytes
              == pf::compose({small.identity, small.sections, {}, true, pf::assumed_reach(small)}, world()).size(),
          "compact formatting without tools matches");

}

TEST_CASE("prefill budget: custom identity is the user's, and counted") {
    const std::string persona = "You are a terse reviewer.";
    const auto b = pf::measure(world(), {}, persona);
    pf::Config c{};
    c.identity = pf::Identity::Custom;
    const auto t = pf::tally(b, c);
    check(t.text_bytes == 0, "no jibe text");
    check(t.yours_bytes == pf::compose({pf::Identity::Custom, {}, persona, false, pf::kReachEverything}, world()).size(),
          "persona bytes counted as yours");
    // Unverified: the turn sends the jibe line, so the calculator does too.
    const auto fallback = pf::measure(world(), {});
    check(pf::tally(fallback, c).yours_bytes
              == pf::compose({pf::Identity::Jibe, {}, {}, false, pf::kReachEverything}, world()).size(),
          "fallback priced as the jibe line");
}

TEST_CASE("prefill budget: tools follow the selection") {
    const auto cat = natives();
    const auto b = pf::measure(world(), cat);
    std::size_t all = 0;
    for (const auto& t : cat) all += t.tokens;

    const auto full = pf::apply_profile({}, pf::Profile::Full);
    check(pf::tally(b, full).tool_tokens == all, "full prices every advertised native");
    check(pf::tally(b, pf::apply_profile({}, pf::Profile::Chat)).tool_tokens == 0, "chat has no tools");

    auto off = full;
    off.tools = false;
    check(pf::tally(b, off).tool_tokens == 0, "tools off: no schema rides");

    // The ladder costs more at every rung.
    std::size_t prev = 0;
    for (pf::Profile p : {pf::Profile::Chat, pf::Profile::Draft, pf::Profile::Refine,
                          pf::Profile::Build, pf::Profile::Full}) {
        const auto n = pf::tally(b, pf::apply_profile({}, p)).total_tokens();
        check(n >= prev, std::string{pf::to_string(p)} + " costs at least the rung below");
        prev = n;
    }
}
