#pragma once
// jibe::prefill - the system prompt's text and its assembly, used by every
// provider. compose() is pure: it takes the config and the gathered Inputs
// and touches nothing else, so equal inputs always give equal bytes. Reading
// the world is gather()'s job (gather.hpp). Per-provider divergence goes
// through prompt_overlay(), a small appended delta, rather than a fork.
// Every instruction is baked into the binary; only the user's own files are
// read at runtime, each into a tagged block of its own.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "jibe/domain/complexity.hpp"
#include "jibe/domain/prefill_config.hpp"
#include "jibe/domain/sandbox_config.hpp"

namespace jibe::prefill {

// The text parts of a prefill: who the model is and which blocks are emitted.
// Tools are not text; they are planned separately, but the text names only
// tools in `reach` (tool_mentions.hpp), so the caller composes after planning
// and passes what the plan was given and decided.
struct Composition {
    prefill::Identity identity = prefill::Identity::Jibe;
    prefill::SectionSet sections;
    // The verified IDENTITY.md body, used when identity == Custom.
    std::string_view custom_identity;
    // No tool is advertised: the formatting text that is on tells the model so.
    bool no_tools = false;
    // The native tools the request carries. Nothing by default, so a builder
    // that forgets names no tool; a request passes tools::wire::reach_of, the
    // gauge kReachEverything.
    prefill::Reach reach;
};

// Every section: what the token gauge gathers, so each row can be priced.
inline constexpr prefill::SectionSet kAllSections = [] {
    prefill::SectionSet s;
    for (prefill::Section x : prefill::kSections) s.set(x, true);
    return s;
}();

// The AGENTS.md tiers' contents, each already capped and trimmed; empty when
// the file is missing. Precedence low to high: global, root, package.
struct AgentsMd {
    std::string global;    // ~/.jibe/AGENTS.md (or ~/.agents)
    std::string root;      // <workspace>/AGENTS.md
    std::string package;   // nearest AGENTS.md between cwd and the workspace
    friend bool operator==(const AgentsMd&, const AgentsMd&) = default;
};

// The sandbox facts the <environment> stanza states. Absent: no sandbox.
struct SandboxFacts {
    sandbox_cfg::NetMode net_mode = sandbox_cfg::NetMode::Full;
    std::vector<std::string> allow_hosts;
    // One line per wall this host could not build, phrased for the model.
    std::vector<std::string> host_limits;
    friend bool operator==(const SandboxFacts&, const SandboxFacts&) = default;
};

// Auto memory as the prompt shows it: where the index lives and its loaded
// part ("" before the model first writes it).
struct AutoMemory {
    std::string index_path;
    std::string index;
    friend bool operator==(const AutoMemory&, const AutoMemory&) = default;
};

// Everything compose() needs from the world, gathered once per turn by
// prefill::gather (gather.hpp). A field compose does not emit may be empty.
struct Inputs {
    std::string cwd;                        // UTF-8; empty when it could not be read
    std::optional<SandboxFacts> sandbox;
    AgentsMd agents_md;
    std::string claude_user, claude_project, claude_local;
    std::optional<AutoMemory> auto_memory;  // nullopt: auto memory is off
    std::string skills;                     // the <skills> catalog block, or ""
    std::vector<std::string> toolbelt;      // blocks::kToolbelt binaries found, in its order
    friend bool operator==(const Inputs&, const Inputs&) = default;
};

// The <toolbelt> block for the programs `found`: the head, the POSIX line when
// no search program was found, one entry per program. A piece naming a tool
// `on` lacks is left out; "" when `shell` or the head's tools are off.
[[nodiscard]] std::string toolbelt_block(const std::vector<std::string>& found, const Reach& on);

// The <auto-memory> block: how to keep notes, the index path, the index. ""
// when auto memory is off (nullopt) or the request lacks read, edit or write.
[[nodiscard]] std::string auto_memory_block(const std::optional<AutoMemory>& m, const Reach& on);

// The single builder of the system prompt text. Blocks are emitted in a fixed
// order, each only when its section is on.
[[nodiscard]] std::string compose(const Composition&, const Inputs&);

// The AGENTS.md tiers wrapped as <agents-md-global>, <agents-md> and
// <agents-md-package>, in that order (precedence low to high), each after its
// intro line. `intro` heads the root block. "" when global and root are empty.
[[nodiscard]] std::string agents_md_block(std::string_view intro, const AgentsMd&);

// Per-provider prompt OVERLAY — a small delta appended to the shared base so a
// specific (usually "pedantic") model can get extra rules or tone tweaks
// WITHOUT forking the whole prompt. `provider_id` is the canonical provider id
// (e.g. "anthropic", "chatgpt", "openai", "ollama"); an unknown or overlay-less
// provider returns an empty string. Baked into the binary like the base.
[[nodiscard]] std::string prompt_overlay(std::string_view provider_id);

// `base` with prompt_overlay(provider_id) appended after a blank line; `base`
// unchanged when the provider has none.
[[nodiscard]] std::string with_overlay(std::string base, std::string_view provider_id);

} // namespace jibe::prefill
