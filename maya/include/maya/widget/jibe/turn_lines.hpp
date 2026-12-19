#pragma once
// maya::turn_lines — the dense one-row lines inside jibe's synthetic turn
// cards, described as DATA. Each is exactly one terminal row at any width
// (a single truncating text node, so it can never wrap onto a second row);
// the styling of every segment is decided here, the host only fills fields.
//
//   ForkNote       prior transcript · ~/.jibe/threads/…md
//   RouteLine      → claude-sonnet-4  · effort high  · complex   <note>
//   LayerChips     ● orchestrate   ○ subagents

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../element/element.hpp"
#include "../../style/color.hpp"
#include "../../style/style.hpp"
#include "line.hpp"

namespace maya {

namespace turn_lines_detail {

// Accumulates segments into one string + its per-byte style runs.
struct Runs {
    std::string            text;
    std::vector<StyledRun> runs;
    void push(std::string_view part, Style st) {
        if (part.empty()) return;
        runs.push_back(StyledRun{text.size(), part.size(), st});
        text.append(part);
    }
    [[nodiscard]] Element build() && {
        return Line::clipped(std::move(text), std::move(runs)).build();
    }
};

inline Style ink(Color c) { return Style{}.with_fg(c); }
inline Color muted()     { return Color::slot(ThemeSlot::Muted); }
inline Color link()      { return Color::slot(ThemeSlot::Link); }

} // namespace turn_lines_detail

// "prior transcript · <path>": where a fork's parent conversation lives.
struct ForkNote {
    std::string path;

    [[nodiscard]] Element build() const {
        using namespace turn_lines_detail;
        Runs r;
        r.push("prior transcript \xc2\xb7 ", ink(muted()));
        r.push(path, ink(link()));
        return std::move(r).build();
    }
    operator Element() const { return build(); }  // NOLINT(google-explicit-constructor)
};

// "→ <model>  · effort <e>  · <complexity>   <note>": one routing decision.
// Complexity reads on the status axis: complex = warning, standard = info,
// anything simpler recedes.
struct RouteLine {
    std::string model;
    std::string effort;       // "" = "off"
    std::string complexity;
    std::string note;

    [[nodiscard]] Element build() const {
        using namespace turn_lines_detail;
        const Color cx = complexity == "complex"  ? Color::slot(ThemeSlot::Warning)
                       : complexity == "standard" ? Color::slot(ThemeSlot::Info)
                                                  : muted();
        Runs r;
        r.push("\xe2\x86\x92 ", ink(muted()));                        // →
        r.push(model, ink(link()).with_bold());
        r.push("  \xc2\xb7 effort ", ink(muted()));
        r.push(effort.empty() ? "off" : effort, ink(Color::slot(ThemeSlot::Text)));
        r.push("  \xc2\xb7 ", ink(muted()));
        r.push(complexity, ink(cx));
        if (!note.empty()) {
            r.push("   ", Style{});
            r.push(note, ink(muted()).with_italic());
        }
        return std::move(r).build();
    }
    operator Element() const { return build(); }  // NOLINT(google-explicit-constructor)
};

// "● orchestrate   ○ subagents": which layers are on (filled, success) and
// which are off (hollow, muted).
struct LayerChips {
    struct Chip { std::string name; bool on = false; };
    std::vector<Chip> chips;

    [[nodiscard]] Element build() const {
        using namespace turn_lines_detail;
        Runs r;
        for (const auto& c : chips) {
            const std::size_t s = r.text.size();
            r.text += c.on ? "\xe2\x97\x8f " : "\xe2\x97\x8b ";   // ● / ○
            r.text += c.name;
            r.text += "   ";
            r.runs.push_back(StyledRun{s, r.text.size() - s,
                ink(c.on ? Color::slot(ThemeSlot::Success) : muted())});
        }
        return std::move(r).build();
    }
    operator Element() const { return build(); }  // NOLINT(google-explicit-constructor)
};

} // namespace maya
