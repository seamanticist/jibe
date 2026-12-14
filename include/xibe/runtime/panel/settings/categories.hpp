#pragma once
// settings_categories — the config concerns surfaced as Ctrl+K rows, each
// opening the shared settings-list picker. Just the enum + labels; the row
// data lives in settings_items.hpp, the UI state in settings_list.hpp.

#include <cstdint>

namespace xibe::settings {

// Each value is one list in the shared settings picker. General is the root
// ("Settings"): a few values plus a door row to every other pane and list.
// Form panes (Appearance, Sandbox, Smart Mode, ...) are not categories, they
// are only ever reached through a General door.
enum class Category : std::uint8_t {
    General,   // the Settings hub
    Plugins,   // MCP servers (mcp.json): list + remove
    Commands,  // slash commands: discovered list (read-only)
    Agents,    // user subagents: discovered list (read-only)
    Hooks,     // lifecycle hooks: file + approval state + approve action
};

[[nodiscard]] constexpr const char* label(Category c) noexcept {
    switch (c) {
        case Category::General:  return "Settings";
        case Category::Plugins:  return "Plugins";
        case Category::Commands: return "Commands";
        // "Subagents", not "Agents", to disambiguate from the AGENTS.md project-
        // guidance standard (agents.md). These are the task tool's delegate
        // PERSONAS (.xibe/agents/*.md); AGENTS.md is a project doc.
        case Category::Agents:   return "Subagents";
        case Category::Hooks:    return "Hooks";
    }
    return "?";
}

// A one-line subtitle for each picker (shown under the title).
[[nodiscard]] constexpr const char* subtitle(Category c) noexcept {
    switch (c) {
        case Category::General:  return "behaviour, look, safety and extensions";
        case Category::Plugins:  return "MCP servers \xc2\xb7 xibe plugin add \xe2\x80\xa6";
        case Category::Commands: return "slash commands \xc2\xb7 .xibe/commands/*.md";
        case Category::Agents:   return "subagents \xc2\xb7 .xibe/agents/*.md";
        case Category::Hooks:    return "lifecycle hooks \xc2\xb7 .xibe/hooks.json";
    }
    return "";
}

} // namespace xibe::settings
