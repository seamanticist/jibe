#pragma once
// jibe::tools::spec - compile-time metadata for the tools jibe serves (D1).
// Factories copy effects, timeouts and output caps from here (native_def.hpp); the
// proofs below pin the capability rules. `question` is UI-owned and stays out.

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

#include "jibe/tool/effects.hpp"

namespace jibe::tools::spec {

enum class Kind : std::uint8_t {
    Read,
    Edit,
    Write,
    Shell,
    WebFetch,
    WebSearch,
    Skill,
};

struct ToolSpec {
    std::string_view name;            // wire identifier, unique
    Kind             kind;
    EffectSet        effects;         // capability set; drives policy and scheduling
    bool             eager_input_streaming;   // FGTS opt-in (Anthropic)
    // Watchdog deadline once Running; 0 means the tool keeps its own clock (shell).
    std::chrono::seconds max_seconds;
    // Dispatcher output cap in chars (0 = none), cut per `trunc_strategy`.
    int max_output_chars;
    enum class TruncStrategy : std::uint8_t { Head, Tail, HeadTail };
    TruncStrategy trunc_strategy;
};

namespace detail {
using sec = std::chrono::seconds;
}

// Display order matches registry.cpp: `edit` precedes `write` to nudge against full rewrites.
inline constexpr std::array kCatalog = {
    //         name          kind              effects                              eager  timeout           chars  strategy
    ToolSpec{"read",        Kind::Read,       {Effect::ReadFs},                     false, detail::sec{20},  80000, ToolSpec::TruncStrategy::Head},
    ToolSpec{"edit",        Kind::Edit,       {Effect::ReadFs, Effect::WriteFs},    true,  detail::sec{20},  40000, ToolSpec::TruncStrategy::Head},
    ToolSpec{"write",       Kind::Write,      {Effect::WriteFs},                    true,  detail::sec{20},  40000, ToolSpec::TruncStrategy::Head},
    ToolSpec{"shell",       Kind::Shell,      {Effect::Exec},                       true,  detail::sec{0},   30000, ToolSpec::TruncStrategy::Tail},
    // web_fetch: a 64,000-char page (web/tools.cpp kMaxChars) plus its header and footers.
    ToolSpec{"web_fetch",   Kind::WebFetch,   {Effect::Net},                        false, detail::sec{30},  68000, ToolSpec::TruncStrategy::Head},
    ToolSpec{"web_search",  Kind::WebSearch,  {Effect::Net},                        false, detail::sec{20},  25000, ToolSpec::TruncStrategy::HeadTail},
    // Skill bodies are capped at 64 KiB by the skills module.
    ToolSpec{"skill",       Kind::Skill,      {Effect::ReadFs},                     false, detail::sec{10},  64000, ToolSpec::TruncStrategy::Head},
};

// Wire name -> Kind; nullopt for a name outside the catalog (old threads, foreign tools).
[[nodiscard]] constexpr std::optional<Kind> kind_of(std::string_view name) noexcept {
    for (const auto& s : kCatalog) if (s.name == name) return s.kind;
    return std::nullopt;
}

[[nodiscard]] constexpr std::string_view name_of(Kind k) noexcept {
    for (const auto& s : kCatalog) if (s.kind == k) return s.name;
    return {};
}

[[nodiscard]] constexpr const ToolSpec* lookup(std::string_view name) noexcept {
    for (const auto& s : kCatalog) if (s.name == name) return &s;
    return nullptr;
}

namespace proofs {

// GCC's sanitizers instrument kCatalog and break consteval walks of it; normal builds are the gate.
#ifndef JIBE_SANITIZER_BUILD

consteval bool names_unique_and_present() {
    for (std::size_t i = 0; i < kCatalog.size(); ++i) {
        if (kCatalog[i].name.empty()) return false;
        for (std::size_t j = i + 1; j < kCatalog.size(); ++j)
            if (kCatalog[i].name == kCatalog[j].name) return false;
    }
    return true;
}
// proof: exhaustive
static_assert(names_unique_and_present());

// Each Kind has exactly one row and kind_of / name_of round-trip.
consteval bool kinds_bijective() {
    constexpr Kind kAll[] = {Kind::Read, Kind::Edit, Kind::Write, Kind::Shell,
                             Kind::WebFetch, Kind::WebSearch, Kind::Skill};
    if (std::size(kAll) != kCatalog.size()) return false;
    for (auto k : kAll) {
        int hits = 0;
        for (const auto& s : kCatalog) if (s.kind == k) ++hits;
        if (hits != 1) return false;
    }
    for (const auto& s : kCatalog) {
        const auto k = kind_of(s.name);
        if (!k || *k != s.kind || name_of(s.kind) != s.name) return false;
    }
    return true;
}
// proof: exhaustive
static_assert(kinds_bijective());
// evidence: witnesses
static_assert(lookup("shell") != nullptr && lookup("grep") == nullptr && !kind_of("task"));

// Capability rules: only shell executes, only web tools touch the network,
// nothing both writes and executes, and read/skill only read.
consteval bool capabilities_are_confined() {
    for (const auto& s : kCatalog) {
        const auto& e = s.effects;
        if (e.has(Effect::Exec) && s.kind != Kind::Shell) return false;
        if (e.has(Effect::Net) && s.kind != Kind::WebFetch && s.kind != Kind::WebSearch) return false;
        if (e.has(Effect::WriteFs) && e.has(Effect::Exec)) return false;
        if ((s.kind == Kind::Read || s.kind == Kind::Skill) && !(e == EffectSet{Effect::ReadFs})) return false;
    }
    return true;
}
// proof: exhaustive
static_assert(capabilities_are_confined());

// Only shell owns its clock; every other tool gets a watchdog in [1, 300] s.
// web_fetch must not outlive the http client's 30 s total.
consteval bool timeouts_are_bounded() {
    using std::chrono::seconds;
    for (const auto& s : kCatalog) {
        if (s.kind == Kind::Shell) {
            if (s.max_seconds != seconds{0}) return false;
            continue;
        }
        if (s.max_seconds < seconds{1} || s.max_seconds > seconds{300}) return false;
    }
    return lookup("web_fetch")->max_seconds <= seconds{30};
}
// proof: exhaustive
static_assert(timeouts_are_bounded());

// Exec output is a log (keep the tail); nothing else is, so no other tool cuts to Tail.
// Caps sit in [1000, 200000] so the elision marker leaves room for content.
consteval bool output_caps_fit_effects() {
    for (const auto& s : kCatalog) {
        if (s.max_output_chars == 0) continue;
        if (s.max_output_chars < 1000 || s.max_output_chars > 200'000) return false;
        const bool tail = s.trunc_strategy == ToolSpec::TruncStrategy::Tail;
        if (tail != s.effects.has(Effect::Exec)) return false;
    }
    return true;
}
// proof: exhaustive
static_assert(output_caps_fit_effects());

// Eager argument streaming only pays for tools with an effect.
consteval bool eager_streaming_has_effect() {
    for (const auto& s : kCatalog)
        if (s.eager_input_streaming && s.effects.empty()) return false;
    return true;
}
// proof: exhaustive
static_assert(eager_streaming_has_effect());

#endif  // JIBE_SANITIZER_BUILD

} // namespace proofs

} // namespace jibe::tools::spec
