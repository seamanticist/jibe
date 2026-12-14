// xibe/util/parse_num.hpp — strict, locale-free number parsing.
//
// The tree used std::stoi/stol/stoul/stof inside try { } catch (...) { } in
// ~40 places, and atoi/atof in a few more. Both families are wrong for input
// we didn't write (env vars, settings, wire fields, URLs):
//
//   * std::sto* accept leading whitespace AND trailing junk: "443abc" is 443,
//     "1@evil" is 1. A port or a budget silently becomes something the user
//     never typed.
//   * They report "not a number" by throwing, so every call site grew a
//     try/catch(...) that also swallows whatever else went wrong.
//   * atoi has no error channel at all and overflow is UB; atof/stof/stod read
//     the C locale's decimal point.
//
// parse_num<T> accepts exactly one number: optional surrounding ASCII blanks,
// an optional leading '+', and nothing else. Out of range, junk, empty -> no
// value. Never throws, never reads the locale.
#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <system_error>
#include <type_traits>

#if !(defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L)
#  include <locale>
#  include <sstream>
#  include <string>
#endif

namespace xibe::util {

namespace parse_num_detail {

[[nodiscard]] constexpr std::string_view trim_blanks(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back()  == ' ' || s.back()  == '\t')) s.remove_suffix(1);
    return s;
}

}  // namespace parse_num_detail

// Integral: `base` as for std::from_chars (10 by default, 16 for hex ids).
template <class T>
    requires std::is_integral_v<T> && (!std::is_same_v<T, bool>)
[[nodiscard]] constexpr std::optional<T> parse_num(std::string_view s, int base = 10) noexcept {
    s = parse_num_detail::trim_blanks(s);
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);   // from_chars rejects '+'
    if (s.empty() || s.front() == '+' || s.front() == ' ') return std::nullopt;
    T v{};
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v, base);
    if (ec != std::errc{} || end != s.data() + s.size()) return std::nullopt;
    return v;
}

// Floating point. Finite values only: "inf"/"nan" are not settings anyone
// means, and NaN slips through every clamp (all comparisons are false).
template <class T>
    requires std::is_floating_point_v<T>
[[nodiscard]] inline std::optional<T> parse_num(std::string_view s) noexcept {
    s = parse_num_detail::trim_blanks(s);
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);
    if (s.empty() || s.front() == '+' || s.front() == ' ') return std::nullopt;
    T v{};
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || end != s.data() + s.size()) return std::nullopt;
#else
    // Library without floating from_chars (older libc++): a classic-locale
    // stream gives the same strictness. Not noexcept-hostile: streams report
    // failure through state, and we never enable exceptions on it.
    try {
        std::istringstream in{std::string{s}};
        in.imbue(std::locale::classic());
        in >> v;
        if (in.fail() || in.peek() != std::char_traits<char>::eof()) return std::nullopt;
    } catch (...) {
        return std::nullopt;
    }
#endif
    if (!std::isfinite(v)) return std::nullopt;
    return v;
}

// A TCP port: 1..65535. 0 is "unset" everywhere we read one.
[[nodiscard]] constexpr std::optional<std::uint16_t> parse_port(std::string_view s) noexcept {
    const auto v = parse_num<unsigned>(s);
    if (!v || *v == 0 || *v > 65535u) return std::nullopt;
    return static_cast<std::uint16_t>(*v);
}

// An environment knob: unset, empty or malformed -> nullopt.
template <class T>
[[nodiscard]] inline std::optional<T> env_num(const char* name) noexcept {
    const char* v = std::getenv(name);
    if (v == nullptr || *v == '\0') return std::nullopt;
    return parse_num<T>(v);
}

// An environment knob with its default and its legal range: unset or
// malformed -> `dflt`; out of range -> clamped. The one-liner every
// `try { x = std::clamp(std::stof(getenv(...)), lo, hi); } catch (...) {}`
// was spelling out by hand.
template <class T>
[[nodiscard]] inline T env_num(const char* name, T dflt, T lo, T hi) noexcept {
    const auto v = env_num<T>(name);
    return v ? std::clamp(*v, lo, hi) : dflt;
}

#if defined(__cpp_lib_constexpr_charconv)
namespace parse_num_proofs {
static_assert(parse_num<int>("42") == 42);
static_assert(parse_num<int>(" +42\t") == 42);
static_assert(parse_num<int>("-7") == -7);
static_assert(!parse_num<int>("42abc"));
static_assert(!parse_num<int>("abc"));
static_assert(!parse_num<int>(""));
static_assert(!parse_num<int>("++1"));
static_assert(!parse_num<int>("99999999999"));
static_assert(!parse_num<unsigned>("-1"));
static_assert(parse_num<std::uint64_t>("ff", 16) == 0xffu);
static_assert(parse_port("443") == 443);
static_assert(!parse_port("0"));
static_assert(!parse_port("65536"));
static_assert(!parse_port("70000"));
static_assert(!parse_port("443@evil"));
static_assert(!parse_port(""));
}  // namespace parse_num_proofs
#endif

}  // namespace xibe::util
