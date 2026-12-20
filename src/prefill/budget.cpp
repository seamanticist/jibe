// jibe::prefill - the prefill token calculator. See budget.hpp.

#include "jibe/prefill/budget.hpp"

#include "jibe/prefill/compose.hpp"
#include "jibe/prefill/blocks/identity.hpp"
#include "jibe/prefill/sections.hpp"
#include "jibe/prefill/tool_mentions.hpp"
#include "jibe/tool/registry.hpp"
#include "jibe/tool/wire.hpp"

#include <cmath>
#include <utility>

namespace jibe::prefill {

namespace pf = prefill;
using S = pf::Section;

namespace {

// The blocks that are the user's words rather than jibe's.
[[nodiscard]] constexpr bool is_yours(S s) noexcept {
    return s == S::AgentsMd || s == S::ClaudeMd || s == S::LearnedMemory || s == S::Skills;
}

[[nodiscard]] std::size_t bytes_of(const Inputs& in, pf::Identity id, pf::SectionSet s,
                                   std::string_view custom = {}, bool no_tools = false) {
    // Every block as written: tally() renders the tool-dependent ones itself.
    return compose({id, s, custom, no_tools, pf::kReachEverything}, in).size();
}

} // namespace

std::size_t tokens_of_bytes(std::size_t bytes) noexcept {
    return static_cast<std::size_t>(std::ceil(static_cast<double>(bytes) / 3.5));
}

std::size_t PrefillTally::text_tokens() const noexcept { return tokens_of_bytes(text_bytes); }
std::size_t PrefillTally::yours_tokens() const noexcept { return tokens_of_bytes(yours_bytes); }
std::size_t PrefillTally::total_tokens() const noexcept {
    return text_tokens() + yours_tokens() + tool_tokens;
}

std::vector<PricedTool> priced_catalog() {
    std::vector<PricedTool> out;
    for (const auto& t : *tools::wire_tools()) {
        if (!t.advertise) continue;
        const bool native = t.origin == tools::ToolOrigin::Native;
        if (native && tools::withheld_by_policy(t)) continue;
        out.push_back({t.name.value, native, tools::wire::schema_tokens(t)});
    }
    return out;
}

PrefillBudget measure(const Inputs& in, const std::vector<PricedTool>& catalog,
                      std::string_view custom_identity) {
    PrefillBudget b;
    for (pf::Identity id : pf::kIdentities)
        b.identity_bytes[std::to_underlying(id)] = bytes_of(in, id, {}, custom_identity);
    // A custom identity that is not verified falls back to the jibe line.
    if (custom_identity.empty())
        b.identity_bytes[std::to_underlying(pf::Identity::Custom)] =
            b.identity_bytes[std::to_underlying(pf::Identity::Jibe)];

    for (S s : pf::kSections)
        b.section_bytes[std::to_underlying(s)] = bytes_of(in, pf::Identity::None, {s});
    const auto env = bytes_of(in, pf::Identity::None, {S::Environment});
    b.section_bytes[std::to_underlying(S::SandboxStanza)] =
        bytes_of(in, pf::Identity::None, {S::Environment, S::SandboxStanza}) - env;

    // ClaudeMd and LearnedMemory share one <memory> wrapper; this is what the
    // two separate measurements count twice (0 when either is empty).
    const auto both = bytes_of(in, pf::Identity::None, {S::ClaudeMd, S::LearnedMemory});
    b.memory_overlap_bytes = b.section_bytes[std::to_underlying(S::ClaudeMd)]
                           + b.section_bytes[std::to_underlying(S::LearnedMemory)] - both;

    const pf::SectionSet fmt{S::OutputFormatting};
    b.no_tools_bytes = bytes_of(in, pf::Identity::None, fmt, {}, true)
                     - bytes_of(in, pf::Identity::None, fmt);
    const pf::SectionSet rules{S::OutputRules};
    b.no_tools_compact_bytes = bytes_of(in, pf::Identity::None, rules, {}, true)
                             - bytes_of(in, pf::Identity::None, rules);

    for (const auto& t : catalog)
        if (t.native) b.tool_tokens += t.tokens;
    return b;
}

PrefillTally tally(const PrefillBudget& b, const pf::Config& c) {
    PrefillTally t;
    // Jibe's own text names tools, so it is rendered against the config's
    // tools (a few KB of constexpr text: cheap enough for every toggle).
    const pf::Reach reach = pf::assumed_reach(c);
    const auto id = c.identity == pf::Identity::Jibe
        ? mentions::render(blocks::kJibeIdentity, reach).size() + 1
        : c.identity == pf::Identity::Compact
        ? mentions::render(blocks::kCompactIdentity, reach).size() + 1
        : b.identity_bytes[std::to_underlying(c.identity)];
    (c.identity == pf::Identity::Custom ? t.yours_bytes : t.text_bytes) += id;

    for (S s : pf::kSections) {
        if (!c.sections.has(s)) continue;
        if (s == S::SandboxStanza && !c.sections.has(S::Environment)) continue;
        if (s == S::Skills && !pf::sends_dynamic(s, reach)) continue;
        if (pf::marked_block(s)) {
            if (const auto text = pf::fixed_text(s, reach))
                t.text_bytes += text->size() + 1;   // compose() adds a newline after each
            continue;
        }
        (is_yours(s) ? t.yours_bytes : t.text_bytes) += b.section_bytes[std::to_underlying(s)];
    }
    if (c.sections.has(S::ClaudeMd) && c.sections.has(S::LearnedMemory))
        t.yours_bytes -= b.memory_overlap_bytes;
    if (!c.tools) {
        if (c.sections.has(S::OutputFormatting)) t.text_bytes += b.no_tools_bytes;
        if (c.sections.has(S::OutputRules)) t.text_bytes += b.no_tools_compact_bytes;
    }
    if (c.tools) t.tool_tokens += b.tool_tokens;
    return t;
}

std::size_t section_tokens(const PrefillBudget& b, pf::Section s) {
    return tokens_of_bytes(b.section_bytes[std::to_underlying(s)]);
}

} // namespace jibe::prefill
