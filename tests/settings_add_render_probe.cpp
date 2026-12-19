// settings_add_render_probe — the settings-list add-prompt, mid-edit:
//   ./jibe_standalone_tests settings_add_render_probe            short input
//   ./jibe_standalone_tests settings_add_render_probe --long     pasted long line (must WINDOW, not overflow)
//   ./jibe_standalone_tests settings_add_render_probe --mid      caret mid-string (←←←)
#include <cstdio>
#include <cstdlib>
#include <string>

#include <maya/print.hpp>
#include <maya/core/render_context.hpp>

#include "jibe/runtime/model.hpp"
#include "jibe/runtime/panel/appearance.hpp"
#include "jibe/runtime/panel/settings/list.hpp"
#include "jibe/runtime/view/panels.hpp"

using namespace jibe;
namespace pn = jibe::ui::panel;

int main(int argc, char** argv) {
    const std::string arg = argc > 1 ? argv[1] : "";
    Model m;

    if (arg == "--pane") {
        pn::Appearance ap;
        ap.pane.form = pn::build_appearance_form(m.d.ui(), m.env.terminal);
        ap.pane.form.cursor = argc > 2 ? std::atoi(argv[2]) : 0;
        m.ui.panel.descend(std::move(ap));
        int w = 86;
        if (const char* ww = std::getenv("PROBE_WIDTH"); ww) w = std::atoi(ww);
        maya::RenderContext c2{w, 40, maya::render_generation(), true};
        maya::RenderContextGuard g2(c2);
        auto e2 = ui::appearance_panel(m);
        std::fputs(maya::render_to_string(e2, w).c_str(), stdout);
        return 0;
    }

    pn::SettingsList o;
    o.concern = settings::Category::Commands;
    if (arg == "--general") {
        o.concern = settings::Category::General;
        o.index  = argc > 2 ? std::atoi(argv[2]) : 0;
        if (const char* sw = std::getenv("PROBE_SMART"); sw && *sw == '1')
            m.d.smart.enabled = true;
    } else {
        o.input_active = true;
        if (arg == "--long") {
            o.input = "git:some-very-long-namespace:and-an-even-longer-command-name-"
                      "that-will-not-fit-on-one-row-of-the-settings-pane";
            o.cursor = static_cast<int>(o.input.size());
        } else if (arg == "--mid") {
            o.input  = "git:fixup-and-squash";
            o.cursor = 9;   // just after "git:fixup"
        } else {
            o.input  = "git:fixup-and-squash";
            o.cursor = static_cast<int>(o.input.size());
        }
    }
    m.ui.panel.descend(std::move(o));

    maya::RenderContext ctx{86, 40, maya::render_generation(), true};
    int width = 86;
    if (const char* w = std::getenv("PROBE_WIDTH"); w) width = std::atoi(w);
    ctx.width = width;
    maya::RenderContextGuard g(ctx);
    auto el  = ui::settings_list_panel(m);
    auto out = maya::render_to_string(el, width);
    std::fputs(out.c_str(), stdout);
    return 0;
}
