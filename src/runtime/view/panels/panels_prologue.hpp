#pragma once
// Shared prologue for the split picker view files (model_picker.cpp,
// nav_pickers.cpp, tool_pickers.cpp, misc_pickers.cpp).
//
// pickers.cpp used to be one TU with a single big include block feeding every
// picker. When the views were split into sibling files they all still need
// that same set of headers (maya widgets, the provider/auth surface, workspace
// lookups) plus the `namespace ov` alias and the shared panel_detail helpers
// in scope. Rather than copy 40 include lines into four files (and risk them
// drifting), each split file includes THIS once. Over-including is harmless;
// the win is one place to edit when the dependency set changes.

#include "jibe/runtime/view/panels.hpp"
#include "panels_common.hpp"
#include "jibe/domain/smart_mode.hpp"   // kSmartModeRows

#include <algorithm>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <string_view>
#include <variant>
#include <vector>

#include <maya/widget/jibe/panel.hpp>
#include <maya/widget/jibe/peek_card.hpp>
#include <maya/widget/jibe/plan_view.hpp>
#include <maya/widget/jibe/tool_body_preview.hpp>
#include <maya/platform/io.hpp>

#include "jibe/runtime/view/helpers.hpp"
#include "jibe/runtime/view/hints.hpp"
#include "jibe/runtime/view/palette.hpp"
#include "jibe/runtime/panel/code_blocks.hpp"  // extract_code_blocks (palette gating)
#include "jibe/runtime/view/thread/turn/agent_timeline/tool_helpers.hpp"
#include "jibe/runtime/view/thread/turn/agent_timeline/tool_args.hpp"
#include "jibe/runtime/view/thread/turn/agent_timeline/tool_body_preview.hpp"
#include "jibe/provider/registry.hpp"
#include "jibe/provider/kimi/kimi_oauth.hpp"
#include "jibe/runtime/provider_rows.hpp"
#include "jibe/runtime/fused_models.hpp"
#include "jibe/provider/auth_state.hpp"
#include "jibe/provider/credentials.hpp"
#include "jibe/provider/selection.hpp"
#include "jibe/auth/auth.hpp"          // auth::is_empty
#include "jibe/workspace/files.hpp"
#include "jibe/workspace/symbols.hpp"

namespace pn = jibe::ui::panel;

namespace jibe::ui {

// maya's widget, style and data types, by name. NOT `using namespace maya`:
// that also brings the drawing DSL (text/h/v/border…) into scope, and these
// files only fill widget Configs (tests/lint/no_ui_in_jibe.py).
using maya::Panel;
using maya::Element;
using maya::Style;
using maya::Color;
using maya::ThemeSlot;
using maya::BorderStyle;
using maya::TextWrap;
using maya::PeekCard;
using maya::TabMark;
using maya::ScrollState;
using maya::Line;
using maya::Span;
using maya::string_width;

// The shared picker helpers live in pickers_common.hpp; pull the ones the
// split files use into scope so call sites read exactly as they did in the
// original single-TU pickers.cpp.
using panel_detail::split_name_dir;
using panel_detail::parent_segment;
using panel_detail::kViewportH;
using panel_detail::kPanelNarrow;
using panel_detail::kPanelStandard;
using panel_detail::kPanelWide;
using panel_detail::kPickerChromeRows;
using panel_detail::panel_terminal_rows;
using panel_detail::panel_viewport_h;
using panel_detail::panel_terminal_cols;
using panel_detail::panel_badge_max_cols;
using panel_detail::tier_hue;
using panel_detail::reasoning_effort_footer;
using panel_detail::section_header;
using panel_detail::SectionHeader;

}  // namespace jibe::ui
