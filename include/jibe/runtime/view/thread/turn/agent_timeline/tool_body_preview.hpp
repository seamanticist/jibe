#pragma once
#include <string>

#include <maya/widget/jibe/tool_body_preview.hpp>
#include "jibe/domain/conversation.hpp"

namespace jibe::ui {

// ToolUse → ToolBodyPreview::Config. Picks the discriminated body kind
// (BashOutput / FileRead / FileWrite / Json / EditDiff / GitDiff /
// TodoList / CodeBlock / Failure / None) based on tool name + state and
// extracts the relevant data.
[[nodiscard]] maya::ToolBodyPreview::Config tool_body_preview_config(const ToolUse& tc);

// Build-phase flag. Set true (via FrozenBuildScope) while freeze_range
// builds the frozen snapshot; false (default) while the live tail is
// built each frame.
//
// HISTORY: this used to switch the tool-card body between a FULL render
// (frozen) and a bounded head+tail WINDOW (live) to keep per-frame cost
// O(window). That was REMOVED — windowing the live card made it commit
// DIFFERENT rows to native scrollback than the full frozen card, shifting
// the committed prefix at the freeze handoff (the duplicated/wiped-card
// scrollback corruption). The body is now the FULL content in BOTH phases,
// byte-identical, so the handoff is a pure cache hit. Per-frame cost stays
// bounded a different way: every terminal tool card carries a content-
// addressed per-event hash_id (agent_timeline.cpp), so maya captures its
// painted cells once and BLITS them every subsequent frame — a tall
// settled card in the live tail is paint-once, not re-laid-out per frame.
//
// The flag is retained (still scoped by freeze_range) as a no-op-by-
// default hook: nothing branches on it for body CONTENT anymore, but it
// gives a future divergent-build path a place to key off without
// reintroducing a live/frozen body mismatch.
class FrozenBuildScope {
public:
    FrozenBuildScope() noexcept;
    ~FrozenBuildScope();
    FrozenBuildScope(const FrozenBuildScope&)            = delete;
    FrozenBuildScope& operator=(const FrozenBuildScope&) = delete;
private:
    bool prev_;
};
[[nodiscard]] bool building_frozen() noexcept;

} // namespace jibe::ui
