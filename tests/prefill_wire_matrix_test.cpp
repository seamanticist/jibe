// prefill_wire_matrix_test - what the prompt names vs what the request carries.
//
// The prompt (prefill::compose) and the tool list (tools::wire::to_specs) are
// built from one pool (tools::wire::pool_of / reach_of). Codex #14046 is what
// happens when two predicates decide them: the text and the tool drift apart
// and the model gets neither. This walks the real native registry through
// every prefill preset and every single tool left out of the pool, composes
// the prompt against the same pool, and checks:
//
//   1. every tool the prompt names is on the wire
//   2. every tool on the wire resolves through the real dispatch lookup
//   3. a config that sends no tool names none and carries none
//
// One gather(), pure composes; no network, no model.

#include "agtest.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "jibe/domain/prefill_config.hpp"
#include "jibe/prefill/compose.hpp"
#include "jibe/prefill/gather.hpp"
#include "jibe/prefill/tool_mentions.hpp"
#include "jibe/provider/provider.hpp"
#include "jibe/tool/registry.hpp"
#include "jibe/tool/wire.hpp"

namespace pf = jibe::prefill;
namespace wire = jibe::tools::wire;
using jibe::tools::ToolDef;
using jibe::tools::ToolOrigin;

namespace {

auto io() { return ::jibe::IoAccess::grant(); }

// The tool names a composed prompt uses the way marks render them: `name`
// followed by a backtick, '.' or '('. User-authored blocks (AGENTS.md,
// CLAUDE.md, memory, skills) are the user's words and are cut off first, and
// <shell-notes> names host commands, not tools (Windows: "`grep`, `sed`").
std::set<std::string> named_in(std::string text) {
    if (const auto a = text.find("<shell-notes>"); a != std::string::npos)
        if (const auto b = text.find("</shell-notes>", a); b != std::string::npos) text.erase(a, b - a);
    for (auto tag : {"\n<agents-md", "\n\n<memory>", "\n\n<skills>"})
        if (const auto at = text.find(tag); at != std::string::npos) text.resize(at);
    std::set<std::string> out;
    for (std::size_t i = 0; (i = text.find('`', i)) != std::string::npos; ++i) {
        std::size_t j = i + 1;
        while (j < text.size() && (std::islower(static_cast<unsigned char>(text[j]))
                                   || std::isdigit(static_cast<unsigned char>(text[j]))
                                   || text[j] == '_'))
            ++j;
        if (j == i + 1 || j >= text.size()) continue;
        if (text[j] != '`' && text[j] != '.' && text[j] != '(') continue;
        const std::string name = text.substr(i + 1, j - i - 1);
        if (pf::mentions::known(name)) out.insert(name);
    }
    return out;
}

struct Built {
    std::string prompt;
    std::vector<std::string> wire_names;
};

// What the turn does (cmd_factory launch_stream), minus IO already gathered:
// the pool the config allows, its specs, and the prompt composed against it.
Built build(const pf::Config& cfg, const pf::Inputs& in, std::string_view drop = {}) {
    const auto& reg = jibe::tools::native_registry();
    const auto pool = wire::pool_of(reg, [&](const ToolDef& t) {
        return t.origin == ToolOrigin::Native && cfg.tools && t.name.value != drop;
    });
    Built b;
    for (const auto& s : wire::to_specs(pool)) b.wire_names.push_back(s.name);
    b.prompt = pf::compose({cfg.identity, cfg.sections, {}, !cfg.tools, wire::reach_of(pool)}, in);
    return b;
}

bool contains(const std::vector<std::string>& v, std::string_view s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

void check_build(const Built& b, const std::string& at) {
    for (const auto& n : named_in(b.prompt))
        check(contains(b.wire_names, n), at + ": the prompt names `" + n + "`, which is not on the wire");
    for (const auto& n : b.wire_names)
        check(static_cast<bool>(jibe::tools::find(n)), at + ": `" + n + "` is on the wire but does not dispatch");
}

} // namespace

TEST_CASE("wire matrix: the prompt names only tools the request carries") {
    const auto in = pf::gather(io(), pf::kAllSections);
    for (pf::Profile p : pf::kProfiles) {
        if (p == pf::Profile::Custom) continue;
        const auto cfg = pf::apply_profile({}, p);
        const auto b = build(cfg, in);
        const std::string at{pf::to_string(p)};
        check_build(b, at);
        check(cfg.tools == !b.wire_names.empty(), at + ": tools on iff the wire carries some");
    }
}

// Policy can withhold one tool (web_search off, question off): the prompt must
// follow the pool, so every single tool left out is checked against the full preset.
TEST_CASE("wire matrix: any one tool left out keeps the prompt and the wire in step") {
    const auto in = pf::gather(io(), pf::kAllSections);
    auto all = pf::apply_profile({}, pf::Profile::Full);
    for (pf::Section s : pf::kSections) all.sections.set(s, true);
    for (auto name : pf::kTools) {
        const auto b = build(all, in, name);
        check(!contains(b.wire_names, name), std::string{name} + ": left out of the pool");
        check_build(b, std::string{name} + " left out");
    }
}

// Requests that carry no tool (compaction, a model without tools, `jibe run`'s
// forced final answer) compose against an empty reach: every preset's text
// then names no tool and, where it has a formatting block, says it has none.
TEST_CASE("wire matrix: a tool-less request names no tool and says so") {
    const auto in = pf::gather(io(), pf::kAllSections);
    for (pf::Profile p : pf::kProfiles) {
        if (p == pf::Profile::Custom) continue;
        const auto cfg = pf::apply_profile({}, p);
        const auto text = pf::compose({cfg.identity, cfg.sections, {}, false, pf::Reach{}}, in);
        const std::string at{pf::to_string(p)};
        check(named_in(text).empty(), at + ": a tool-less request names a tool");
        const bool formats = cfg.sections.has(pf::Section::OutputFormatting)
                          || cfg.sections.has(pf::Section::OutputRules);
        check(!formats || text.find("No tools are available") != std::string::npos,
              at + ": a tool-less request is not told it has no tools");
        check(text.find("<tool-batching>") == std::string::npos
                  && text.find("<tool-rules>") == std::string::npos,
              at + ": a tool-less request gets advice about calling tools");
    }
}
