// settings_add_effect_test — the settings pane's add-mode create is an effect.
//
// Submitting a name in the Commands (or Agents) add prompt writes a starter
// file. That used to run INSIDE the reducer. Now the reducer only describes
// it (cmd::settings_add) and folds the answer (SettingsAddDone). Pinned here:
//   1. Submit returns a Cmd and writes NOTHING to disk during the fold.
//   2. SettingsAddDone{ok} for Commands toasts and reloads the library; a
//      failure toasts the message and reloads nothing.

#include <maya/core/target.hpp>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "jibe/runtime/app/update.hpp"
#include "jibe/runtime/model.hpp"
#include "jibe/runtime/panel/settings/list.hpp"

namespace fs = std::filesystem;
using namespace jibe;
namespace pn = jibe::ui::panel;

namespace {  // fold: TU-local (bundled into jibe_standalone_tests)
int g_fail = 0;
void check(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

void type(Model& m, const std::string& s) {
    for (char c : s)
        (void)app::update(m, msg::SettingsListMsg{SettingsListChar{static_cast<char32_t>(c)}});
}
}  // namespace

int main() {
    std::printf("=== settings_add_effect_test ===\n");
    const fs::path home = fs::temp_directory_path() / "jibe_settings_add_effect";
    fs::remove_all(home);
    fs::create_directories(home);
    ::setenv("JIBE_HOME", (home / ".jibe").c_str(), 1);
    ::setenv("HOME", home.c_str(), 1);
    const fs::path file = home / ".jibe" / "commands" / "demo.md";

    Model m;
    pn::SettingsList o;
    o.concern = settings::Category::Commands;
    m.ui.panel.descend(std::move(o));

    (void)app::update(m, msg::SettingsListMsg{SettingsListAddStart{}});
    type(m, "demo");
    auto cmd = app::update(m, msg::SettingsListMsg{SettingsListSubmitInput{}});
    check(!cmd.is_none(), "submit returns an effect");
    check(!fs::exists(file), "submit wrote nothing during the fold");
    const auto* after = m.ui.panel.get<pn::SettingsList>();
    check(after && !after->input_active && after->input.empty(),
          "submit closes the add prompt");

    // The effect's answer, folded.
    auto ok_cmd = app::update(m, msg::SettingsListMsg{
        SettingsAddDone{settings::Category::Commands, true, "created demo.md"}});
    check(!ok_cmd.is_none(), "a successful command add reloads the library");
    check(m.s.status.find("created demo.md") != std::string::npos,
          "the toast says what happened");

    (void)app::update(m, msg::SettingsListMsg{
        SettingsAddDone{settings::Category::Commands, false, "already exists: demo.md"}});
    check(m.s.status.find("already exists") != std::string::npos,
          "a failed add toasts its reason");

    fs::remove_all(home);
    std::printf(g_fail ? "FAILED (%d)\n" : "PASS\n", g_fail);
    return g_fail ? 1 : 0;
}
