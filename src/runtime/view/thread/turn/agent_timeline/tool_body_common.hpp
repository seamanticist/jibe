#pragma once
// Internal shared surface for the per-tool body-preview renderers.
//
// tool_body_preview_config() dispatches on the tool NAME to one
// `<tool>_body(...)` function per tool, each living in its own
// translation unit (edit_body.cpp, bash_body.cpp, …). This header is the
// contract between the dispatcher and those units: the shared parsing /
// windowing helpers they all reuse, plus one declaration per tool.
//
// NOT a public header — it lives next to the .cpp files and is included
// only by them and by the dispatcher. Keep it out of the public
// tool_body_preview.hpp so the tool set can grow without churning the
// widget adapter's public surface.

#include <cstddef>
#include <string>
#include <string_view>

#include <maya/widget/jibe/tool_body_preview.hpp>

#include "jibe/domain/conversation.hpp"
#include "jibe/runtime/view/thread/turn/agent_timeline/tool_args.hpp"  // card_output

namespace jibe::ui::detail {

// ── Shared windowing / parsing helpers ────────────────────────────────

// During streaming the body grows by a delta every ~120ms and the view
// rebuilds the whole Turn every frame. Handing maya the FULL content
// means an O(N) copy into the Config plus maya walking the whole body to
// render the last few tail lines. Slice to a bounded tail window on our
// side so per-frame cost is O(window), not O(file). maya's FileWrite /
// CodeBlock / FileRead renderers are tail-anchored, so the visible output
// is byte-identical to feeding the full body. Keep a generous margin so
// the widget's tail budget is always satisfied.
inline constexpr std::size_t kStreamTailLines = 64;

// Streaming-card body budget. The event HEADER row must stay inside the
// viewport while a write/edit card streams; everything below it
// (body + footer + border + composer/status chrome ≈ 15 rows) must fit
// under term_h. Returns term_rows − 15, floored at 3 (the proven-safe
// minimum at 18-row terminals). Uses query_terminal_size (not
// available_height) because tool bodies are built at VIEW-BUILD time,
// before the render pass installs the sized RenderContext.
[[nodiscard]] int stream_body_budget();

// Upper bound on the rendered height of ONE streaming tool card, in rows.
//
// The reveal seam (turn.cpp) must know how tall a not-yet-shown card will
// be BEFORE showing it: revealing a card that doesn't fit pushes the
// still-typing prose tail past the viewport top, committing half-rendered
// rows to immutable native scrollback where no repaint can fix them.
//
// Derived from stream_body_budget() — the same number edit_body/write_body
// size their tail windows with — so the estimate and the renderer cannot
// drift apart. A streaming edit card is 1 stat chip + 2×per_side diff rows
// of body, plus per-card chrome (header, borders, footer). This is a BOUND,
// not a guess: over-estimating only defers a card, while under-estimating
// strands glyphs in scrollback permanently.
[[nodiscard]] int stream_card_rows_bound();

// Keep the LAST keep_lines lines of s (tail-anchored window).
[[nodiscard]] std::string tail_window(std::string_view s,
                                      std::size_t keep_lines);

// The literal text a tool was pointing AT (a `find`, `pattern` or needle arg in
// old threads' removed tools), for in-body highlighting. Returns empty when the arg is missing,
// is a regex (regex:true, or contains regex metacharacters), or is too
// short/long to highlight usefully.
[[nodiscard]] std::string args_match_needle(const nlohmann::json& args);

// Error text with its leading `[kind]` tags removed. The card header
// already says the kind, so the body shouldn't repeat it.
[[nodiscard]] std::string_view strip_error_tags(std::string_view s);
[[nodiscard]] std::string failure_body_text(const ToolUse& tc);

// Syntax language for a tool's body, from its file path (or the first
// file in a diff). Empty when there is no path or it has no extension.
[[nodiscard]] std::string lang_for_path(std::string_view path);
[[nodiscard]] std::string lang_for_tool(const ToolUse& tc);
// Same, but sniffs the code itself when the path gives nothing.
[[nodiscard]] std::string lang_for_tool_or_content(const ToolUse& tc);

// ── Per-tool body renderers ───────────────────────────────────────────
//
// Each fills `out` (kind + data) for the tools it owns and returns true;
// returns false to let the dispatcher fall through to the next candidate
// (the shared Failure fallback, or Kind::None). `out.chrome_color` is
// pre-set by the dispatcher to the tool's category color before the call.
//
// The always-own renderers (edit/bash/write) return true
// unconditionally — they are NOT [[nodiscard]] since the dispatcher
// intentionally ignores the result. The fall-through renderers return
// false to defer to the shared Failure fallback, so THEIR result must be
// checked.

bool edit_body(const ToolUse& tc,
               maya::ToolBodyPreview::Config& out);
bool bash_body(const ToolUse& tc,
               maya::ToolBodyPreview::Config& out);
bool write_body(const ToolUse& tc,
                maya::ToolBodyPreview::Config& out);
[[nodiscard]] bool read_body(const ToolUse& tc,
                             maya::ToolBodyPreview::Config& out);
[[nodiscard]] bool web_fetch_body(const ToolUse& tc,
                                  maya::ToolBodyPreview::Config& out);
[[nodiscard]] bool generic_list_body(const ToolUse& tc,
                                     maya::ToolBodyPreview::Config& out);

} // namespace jibe::ui::detail
