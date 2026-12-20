// tool_body_preview: line-oriented output (web_search).
//
// A head+tail CodeBlock preview with tail_only OFF: the output is head-heavy
// (top-ranked results first) and ends with pagination chatter, so a
// tail-anchored window would show the wrong half. Only a DONE tool produces a
// body; otherwise it returns false to fall through to the shared Failure fallback.

#include "tool_body_common.hpp"

#include "jibe/runtime/view/palette.hpp"
#include "jibe/runtime/view/thread/turn/agent_timeline/tool_args.hpp"

namespace jibe::ui::detail {

bool generic_list_body(const ToolUse& tc, maya::ToolBodyPreview::Config& out) {
    if (!tc.is_done()) return false;
    if (!card_output(tc).empty()) {
        out.kind = maya::ToolBodyPreview::Kind::CodeBlock;
        out.text = clean_output(card_output(tc));
        out.text_color = text_primary;   // plain output reads as normal text
        out.tail_only = false;
    }
    return true;
}

} // namespace jibe::ui::detail
