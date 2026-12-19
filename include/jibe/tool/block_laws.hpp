// SPDX-License-Identifier: MIT
#pragma once
// The laws every tool block keeps, as constexpr predicates, asserted in
// src/tool/blocks.cpp.

#include "jibe/tool/blocks/block.hpp"

#include <cstddef>
#include <span>
#include <string_view>

namespace jibe::tools::blocks::laws {

// Well-formed UTF-8: no overlong forms, no surrogates, nothing past U+10FFFF.
// A JSON encoder rejects anything else.
[[nodiscard]] constexpr bool valid_utf8(std::string_view s) {
    std::size_t i = 0;
    while (i < s.size()) {
        const auto b = static_cast<unsigned char>(s[i]);
        std::size_t n = 0;
        char32_t cp = 0, min = 0;
        if (b < 0x80) { ++i; continue; }
        else if ((b & 0xE0) == 0xC0) { n = 1; cp = b & 0x1F; min = 0x80; }
        else if ((b & 0xF0) == 0xE0) { n = 2; cp = b & 0x0F; min = 0x800; }
        else if ((b & 0xF8) == 0xF0) { n = 3; cp = b & 0x07; min = 0x10000; }
        else return false;
        if (i + n >= s.size()) return false;
        for (std::size_t k = 1; k <= n; ++k) {
            const auto c = static_cast<unsigned char>(s[i + k]);
            if ((c & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (c & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += n + 1;
    }
    return true;
}

[[nodiscard]] constexpr bool space(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }

// Text as sent: valid UTF-8 and no stray whitespace at either end.
[[nodiscard]] constexpr bool sendable(std::string_view s) {
    return valid_utf8(s) && (s.empty() || (!space(s.front()) && !space(s.back())));
}

// A JSON property name a model can spell: lowercase snake_case.
[[nodiscard]] constexpr bool key_ok(std::string_view k) {
    if (k.empty() || k.front() < 'a' || k.front() > 'z') return false;
    for (char c : k)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

// Each key well formed and listed once, each text sendable (empty sends none).
[[nodiscard]] constexpr bool args_well_formed(std::span<const ArgText> args) {
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (!key_ok(args[i].key) || !sendable(args[i].text)) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (args[j].key == args[i].key) return false;
    }
    return true;
}

// The description is present and at most 1500 bytes: past ~1200 a
// description costs more than it teaches.
[[nodiscard]] constexpr bool well_formed(std::string_view description, std::span<const ArgText> args) {
    return !description.empty() && description.size() <= 1500 && sendable(description)
        && args_well_formed(args);
}

// No two blocks in `tools` share a tool name.
[[nodiscard]] constexpr bool unique_names(std::span<const ToolBlock> tools) {
    for (std::size_t i = 0; i < tools.size(); ++i)
        for (std::size_t j = 0; j < i; ++j)
            if (tools[j].name == tools[i].name) return false;
    return true;
}

[[nodiscard]] constexpr bool word_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

// `text` names no tool in `catalogue` other than `self` or one of `own` keys.
// A tool text is sent whatever else the request carries, so a name in it can
// point at a tool the request lacks. A token counts as a name when it is
// snake_case, follows a backtick, is quoted whole ("grep"), or is called like
// `name(`; a bare English word (read the file) does not.
[[nodiscard]] constexpr bool names_no_other_tool(std::string_view text, std::string_view self,
                                                 std::span<const ArgText> own,
                                                 std::span<const ToolBlock> catalogue) {
    std::size_t i = 0;
    while (i < text.size()) {
        if (!word_char(text[i])) { ++i; continue; }
        const std::size_t start = i;
        while (i < text.size() && word_char(text[i])) ++i;
        const std::string_view tok = text.substr(start, i - start);
        const char before = start > 0 ? text[start - 1] : '\0';
        const char after  = i < text.size() ? text[i] : '\0';
        const bool marked = tok.find('_') != std::string_view::npos
                         || before == '`' || after == '('
                         || ((before == '"' || before == '\'') && after == before);
        if (!marked || tok == self) continue;
        bool own_key = false;
        for (const auto& a : own) own_key = own_key || a.key == tok;
        if (own_key) continue;
        for (const auto& t : catalogue)
            if (t.name == tok) return false;
    }
    return true;
}

// The description and every argument text of `b` name no other tool.
[[nodiscard]] constexpr bool self_contained(const ToolBlock& b, std::span<const ToolBlock> catalogue) {
    if (!names_no_other_tool(b.description, b.name, b.args, catalogue)) return false;
    for (const auto& a : b.args)
        if (!names_no_other_tool(a.text, b.name, b.args, catalogue)) return false;
    return true;
}

// Every law a block keeps, for one block of `catalogue`.
[[nodiscard]] constexpr bool lawful(const ToolBlock& b, std::span<const ToolBlock> catalogue) {
    return well_formed(b.description, b.args) && self_contained(b, catalogue);
}

} // namespace jibe::tools::blocks::laws
