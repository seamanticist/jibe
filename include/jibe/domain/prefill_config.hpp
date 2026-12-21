#pragma once
// jibe::prefill - what an interactive TUI turn sends in front of the user's
// prompt: the identity line, each policy section, the context blocks, and how
// each native tool rides the wire (loaded, on demand or off).
//
// A profile is a named preset over these dials, the same shape as the sandbox
// posture (sandbox_config.hpp): apply_profile WRITES every dial, and
// detect_profile DERIVES the profile by comparing against the presets. Custom
// is never stored, so the label cannot disagree with the dials.
//
// Pure: no IO and no globals. Everything is constexpr; the string-returning
// helpers (escape_closing_tags, verify_identity) allocate.

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace jibe::prefill {

// Ordered by approximate prefill size, so the pane lists them in cost order.
// Custom is reported, never chosen; it must stay last (see kProfiles).
enum class Profile : std::uint8_t { None, Chat, Draft, Refine, Build, Local, Full, Custom };

// Custom reads ~/.jibe/IDENTITY.md (verified and approved elsewhere).
enum class Identity : std::uint8_t { Jibe, Compact, None, Custom };

// Every block the composer can emit, in emission order. The four Compact
// sections belong to the `local` profile's short prompt.
enum class Section : std::uint8_t {
    FileEditing, Shell, Toolbelt, OutputFormatting, ToolBatching,
    ContextEconomy, InHouseLanguages,
    ConversationMemory, ToolRules, DoingWork, OutputRules,
    Environment, SandboxStanza, ShellNotes,
    AgentsMd, ClaudeMd, AutoMemory, Skills,
};

// Hand-written enumerator lists. Each pairs with a size check on its last
// enumerator, so adding one before the end without listing it fails to build.
inline constexpr std::array kProfiles{
    Profile::None, Profile::Chat, Profile::Draft, Profile::Refine,
    Profile::Build, Profile::Local, Profile::Full, Profile::Custom,
};
inline constexpr std::array kIdentities{
    Identity::Jibe, Identity::Compact, Identity::None, Identity::Custom,
};
inline constexpr std::array kSections{
    Section::FileEditing, Section::Shell, Section::Toolbelt, Section::OutputFormatting,
    Section::ToolBatching, Section::ContextEconomy, Section::InHouseLanguages,
    Section::ConversationMemory, Section::ToolRules, Section::DoingWork,
    Section::OutputRules, Section::Environment, Section::SandboxStanza,
    Section::ShellNotes, Section::AgentsMd,
    Section::ClaudeMd, Section::AutoMemory, Section::Skills,
};
static_assert(std::to_underlying(Profile::Custom) + 1u == kProfiles.size());
static_assert(std::to_underlying(Identity::Custom) + 1u == kIdentities.size());
static_assert(std::to_underlying(Section::Skills) + 1u == kSections.size());

// A set of enumerators of E: one bool per enumerator. Every value is a valid
// set, so the fields can be public: jaal sees inside it (Sendable without an
// opt-in) and the defaulted == is set equality. Never give it a tuple
// protocol: jaal treats a tuple-like class as opaque.
template <class E, std::size_t N>
struct Flags {
    std::array<bool, N> on{};

    constexpr Flags() = default;
    constexpr Flags(std::initializer_list<E> es) noexcept {
        for (E e : es) set(e, true);
    }

    [[nodiscard]] constexpr bool has(E e) const noexcept { return on[index(e)]; }
    constexpr void set(E e, bool v) noexcept { on[index(e)] = v; }
    [[nodiscard]] constexpr bool subset_of(const Flags& o) const noexcept {
        for (std::size_t i = 0; i < N; ++i)
            if (on[i] && !o.on[i]) return false;
        return true;
    }
    [[nodiscard]] constexpr bool empty() const noexcept {
        for (bool b : on)
            if (b) return false;
        return true;
    }
    [[nodiscard]] constexpr Flags operator|(const Flags& o) const noexcept {
        Flags r;
        for (std::size_t i = 0; i < N; ++i) r.on[i] = on[i] || o.on[i];
        return r;
    }

    friend constexpr bool operator==(const Flags&, const Flags&) = default;

private:
    // Enum values only come from the enumerator lists above; one past N is a
    // broken invariant, not an input.
    [[nodiscard]] static constexpr std::size_t index(E e) noexcept {
        const auto i = static_cast<std::size_t>(std::to_underlying(e));
        if (i >= N) std::terminate();
        return i;
    }
};

using SectionSet = Flags<Section, kSections.size()>;

// The native tools jibe serves (blueprint D1). Prompt text names a tool only
// when the request carries it (prefill/tool_mentions.hpp).
inline constexpr std::array<std::string_view, 8> kTools{
    "read", "edit", "write", "shell", "web_fetch", "web_search", "question", "skill",
};

// Position of a native tool in kTools, or kTools.size() when it is not one.
[[nodiscard]] constexpr std::size_t tool_index(std::string_view name) noexcept {
    for (std::size_t i = 0; i < kTools.size(); ++i)
        if (kTools[i] == name) return i;
    return kTools.size();
}

// Which native tools a request carries. Value-initialised it reaches nothing:
// a caller that forgets to say names no tool rather than every tool.
struct Reach {
    std::array<bool, kTools.size()> on{};

    [[nodiscard]] constexpr bool has(std::string_view name) const noexcept {
        const auto i = tool_index(name);
        return i < kTools.size() && on[i];
    }
    constexpr void set(std::string_view name, bool v) noexcept {
        if (const auto i = tool_index(name); i < kTools.size()) on[i] = v;
    }
    // False when the request carries no tool, so the prompt can say so.
    [[nodiscard]] constexpr bool any() const noexcept {
        for (bool b : on)
            if (b) return true;
        return false;
    }
    friend constexpr bool operator==(const Reach&, const Reach&) = default;
};

struct Config {
    Identity identity = Identity::Jibe;
    SectionSet sections;
    bool tools = false;   // every native tool on the wire, or none

    friend constexpr bool operator==(const Config&, const Config&) = default;
};

namespace detail {

inline constexpr SectionSet kChatSections{
    Section::OutputFormatting, Section::Environment, Section::SandboxStanza,
    Section::ShellNotes, Section::AgentsMd, Section::ClaudeMd,
};
inline constexpr SectionSet kDraftSections =
    kChatSections | SectionSet{Section::FileEditing, Section::Shell, Section::Toolbelt,
                               Section::AutoMemory};
inline constexpr SectionSet kRefineSections =
    kDraftSections | SectionSet{Section::ToolBatching, Section::ContextEconomy};
inline constexpr SectionSet kBuildSections =
    kRefineSections | SectionSet{Section::InHouseLanguages};
inline constexpr SectionSet kFullSections =
    kBuildSections | SectionSet{Section::Skills};
inline constexpr SectionSet kLocalSections{
    Section::ConversationMemory, Section::ToolRules, Section::DoingWork,
    Section::OutputRules, Section::Environment, Section::AgentsMd, Section::ClaudeMd,
};

[[nodiscard]] constexpr Config make(Identity id, SectionSet s, bool tools) {
    return Config{id, s, tools};
}

// The single definition of what each profile means; nullopt for Custom.
[[nodiscard]] constexpr std::optional<Config> build_preset(Profile p) {
    switch (p) {
        case Profile::None:    return make(Identity::None, {}, false);
        case Profile::Chat:    return make(Identity::Jibe, kChatSections, false);
        case Profile::Draft:   return make(Identity::Jibe, kDraftSections, true);
        case Profile::Refine:  return make(Identity::Jibe, kRefineSections, true);
        case Profile::Build:   return make(Identity::Jibe, kBuildSections, true);
        case Profile::Local:   return make(Identity::Compact, kLocalSections, true);
        case Profile::Full:    return make(Identity::Jibe, kFullSections, true);
        case Profile::Custom:  return std::nullopt;
    }
    std::terminate();
}

// Every preset, built once, indexed by Profile; the Custom slot is unused.
inline constexpr auto kPresets = [] {
    std::array<Config, kProfiles.size()> out{};
    for (Profile p : kProfiles)
        if (auto c = build_preset(p)) out[std::to_underlying(p)] = *c;
    return out;
}();

[[nodiscard]] constexpr std::optional<Config> preset(Profile p) {
    if (p == Profile::Custom) return std::nullopt;
    return kPresets[std::to_underlying(p)];
}

} // namespace detail

// Every native tool on the wire: what each block reads as written. For the
// gauge and the proofs; a request passes what it actually carries.
inline constexpr Reach kReachEverything = [] {
    Reach r;
    r.on.fill(true);
    return r;
}();

// What the token gauge and the Prefill pane assume a config reaches.
[[nodiscard]] constexpr Reach assumed_reach(const Config& c) noexcept {
    return c.tools ? kReachEverything : Reach{};
}

// Picking a profile overwrites every dial; picking Custom changes nothing.
[[nodiscard]] constexpr Config apply_profile(const Config& c, Profile p) {
    if (const auto preset = detail::preset(p)) return *preset;
    return c;
}

// The profile this config IS, by comparison with the presets; else Custom.
[[nodiscard]] constexpr Profile detect_profile(const Config& c) {
    for (Profile p : kProfiles)
        if (auto preset = detail::preset(p); preset && *preset == c) return p;
    return Profile::Custom;
}

// What a settings file without a "prefill" key means.
[[nodiscard]] constexpr Config default_config() {
    return apply_profile(Config{}, Profile::Full);
}

[[nodiscard]] constexpr std::string_view to_string(Profile p) noexcept {
    switch (p) {
        case Profile::None:    return "none";
        case Profile::Chat:    return "chat";
        case Profile::Draft:   return "draft";
        case Profile::Refine:  return "refine";
        case Profile::Build:   return "build";
        case Profile::Local:   return "local";
        case Profile::Full:    return "full";
        case Profile::Custom:  return "custom";
    }
    std::terminate();
}

// Parses a preset name (settings, JIBE_PREFILL_PROFILE). "custom" is not a
// preset, so it does not parse; neither does anything unknown.
[[nodiscard]] constexpr std::optional<Profile> parse_profile(std::string_view s) noexcept {
    // Names saved before a rename: the brand stays out of the profile's name.
    if (s == "jibe" || s == "agentty") return Profile::Full;
    for (Profile p : kProfiles)
        if (p != Profile::Custom && to_string(p) == s) return p;
    return std::nullopt;
}

[[nodiscard]] constexpr std::string_view to_string(Identity i) noexcept {
    switch (i) {
        case Identity::Jibe: return "jibe";
        case Identity::Compact: return "compact";
        case Identity::None:    return "none";
        case Identity::Custom:  return "custom";
    }
    std::terminate();
}

[[nodiscard]] constexpr std::optional<Identity> parse_identity(std::string_view s) noexcept {
    if (s == "agentty") return Identity::Jibe;   // saved before the rename
    for (Identity i : kIdentities)
        if (to_string(i) == s) return i;
    return std::nullopt;
}

// The tag each section is emitted in, and its persisted key.
[[nodiscard]] constexpr std::string_view tag_name(Section s) noexcept {
    switch (s) {
        case Section::FileEditing:        return "file-editing";
        case Section::Shell:              return "shell";
        case Section::Toolbelt:           return "toolbelt";
        case Section::OutputFormatting:   return "output-formatting";
        case Section::ToolBatching:       return "tool-batching";
        case Section::ContextEconomy:     return "context-economy";
        case Section::InHouseLanguages:   return "in-house-languages";
        case Section::ConversationMemory: return "conversation-memory";
        case Section::ToolRules:          return "tool-rules";
        case Section::DoingWork:          return "doing-work";
        case Section::OutputRules:        return "output-rules";
        case Section::Environment:        return "environment";
        case Section::SandboxStanza:      return "sandbox";
        case Section::ShellNotes:         return "shell-notes";
        case Section::AgentsMd:           return "agents-md";
        case Section::ClaudeMd:           return "memory";
        case Section::AutoMemory:         return "auto-memory";
        case Section::Skills:             return "skills";
    }
    std::terminate();
}

[[nodiscard]] constexpr std::optional<Section> parse_section(std::string_view s) noexcept {
    // Saved before 5c.1c: their search guidance now lives in <toolbelt>.
    if (s == "search-strategy" || s == "big-codebases") return Section::Toolbelt;
    // Saved before 5d: learned memory became auto memory.
    if (s == "learned-memory") return Section::AutoMemory;
    for (Section x : kSections)
        if (tag_name(x) == s) return x;
    return std::nullopt;
}

// Tags jibe wraps user content in, besides the section tags above.
inline constexpr std::array<std::string_view, 8> kWrapperTags{
    "agents-md-global", "agents-md-package", "user-memory",
    "project-memory", "local-memory", "memory-index", "subagent", "turn-size",
};

namespace detail {
[[nodiscard]] constexpr char lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}
[[nodiscard]] constexpr bool iequal(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != lower(b[i])) return false;
    return true;
}
[[nodiscard]] constexpr bool tag_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
        || c == '-' || c == '_';
}
// Strict UTF-8: no overlongs, no surrogates, nothing past U+10FFFF.
[[nodiscard]] constexpr bool valid_utf8(std::string_view s) noexcept {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        std::size_t len = 0;
        unsigned lo = 0x80, hi = 0xBF;
        if (c < 0x80)                    len = 1;
        else if (c >= 0xC2 && c <= 0xDF) len = 2;
        else if (c == 0xE0)              { len = 3; lo = 0xA0; }
        else if (c >= 0xE1 && c <= 0xEC) len = 3;
        else if (c == 0xED)              { len = 3; hi = 0x9F; }
        else if (c >= 0xEE && c <= 0xEF) len = 3;
        else if (c == 0xF0)              { len = 4; lo = 0x90; }
        else if (c >= 0xF1 && c <= 0xF3) len = 4;
        else if (c == 0xF4)              { len = 4; hi = 0x8F; }
        else return false;
        if (i + len > s.size()) return false;
        for (std::size_t k = 1; k < len; ++k) {
            const auto b = static_cast<unsigned char>(s[i + k]);
            const unsigned min = k == 1 ? lo : 0x80, max = k == 1 ? hi : 0xBF;
            if (b < min || b > max) return false;
        }
        i += len;
    }
    return true;
}
[[nodiscard]] constexpr bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}
} // namespace detail

// True when `name` is a tag jibe itself emits, in any letter case.
[[nodiscard]] constexpr bool is_emitted_tag(std::string_view name) noexcept {
    for (Section s : kSections)
        if (detail::iequal(tag_name(s), name)) return true;
    for (std::string_view w : kWrapperTags)
        if (detail::iequal(w, name)) return true;
    return false;
}

// Neutralises closing tags of jibe's own blocks inside user text, so an
// AGENTS.md containing `</agents-md>` cannot end its block early and make the
// rest read as jibe's instructions. `</agents-md>` becomes
// `&lt;/agents-md>`; any other markup (`</div>`) is left alone.
[[nodiscard]] constexpr std::string escape_closing_tags(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '<' && i + 1 < text.size() && text[i + 1] == '/') {
            std::size_t start = i + 2;
            while (start < text.size() && detail::is_space(text[start])) ++start;
            std::size_t end = start;
            while (end < text.size() && detail::tag_char(text[end])) ++end;
            if (end > start && is_emitted_tag(text.substr(start, end - start))) {
                out += "&lt;/";
                i += 2;
                continue;
            }
        }
        out += text[i];
        ++i;
    }
    return out;
}

// What a custom identity file may fail on, in the order it is checked. The
// pane shows the reason; the turn then sends the jibe identity instead.
enum class IdentityError : std::uint8_t {
    Missing,       // no such file, or not a regular file
    OutsideRoot,   // resolves (through a symlink) outside the user root
    Unreadable,
    TooLarge,      // over kIdentityMaxBytes
    NotUtf8,
    Empty,         // nothing but whitespace
    NotApproved,   // these exact bytes were never approved
    Changed,       // approval only: the file changed after it was reviewed
};

inline constexpr std::size_t kIdentityMaxBytes = 64u * 1024u;
inline constexpr std::string_view kIdentityFileName = "IDENTITY.md";

[[nodiscard]] constexpr std::string_view to_string(IdentityError e) noexcept {
    switch (e) {
        case IdentityError::Missing:     return "missing";
        case IdentityError::OutsideRoot: return "outside the jibe home";
        case IdentityError::Unreadable:  return "unreadable";
        case IdentityError::TooLarge:    return "over 64 KiB";
        case IdentityError::NotUtf8:     return "not valid UTF-8";
        case IdentityError::Empty:       return "empty";
        case IdentityError::NotApproved: return "not approved";
        case IdentityError::Changed:     return "changed since review";
    }
    std::terminate();
}


// The checks that need only the bytes. `approved` is whether the store holds
// their content hash. On success: the text to send, trailing whitespace
// trimmed and closing tags escaped like any other user content.
[[nodiscard]] constexpr std::expected<std::string, IdentityError>
verify_identity(std::string_view bytes, bool approved) {
    if (bytes.size() > kIdentityMaxBytes) return std::unexpected(IdentityError::TooLarge);
    if (!detail::valid_utf8(bytes))       return std::unexpected(IdentityError::NotUtf8);
    std::size_t end = bytes.size();
    while (end > 0 && detail::is_space(bytes[end - 1])) --end;
    std::size_t begin = 0;
    while (begin < end && detail::is_space(bytes[begin])) ++begin;
    if (begin == end)                     return std::unexpected(IdentityError::Empty);
    if (!approved)                        return std::unexpected(IdentityError::NotApproved);
    return escape_closing_tags(bytes.substr(0, end));
}

} // namespace jibe::prefill
