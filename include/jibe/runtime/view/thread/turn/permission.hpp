#pragma once
#include <maya/widget/jibe/permission.hpp>
#include "jibe/runtime/model.hpp"

namespace jibe::ui {

// Build the Permission widget config from the pending permission +
// the tool call it's gating. Pure data extraction — no Element work.
[[nodiscard]] maya::Permission::Config inline_permission_config(
    const PendingPermission& pp, const ToolUse& tc);

} // namespace jibe::ui
