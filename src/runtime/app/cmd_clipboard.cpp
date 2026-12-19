// cmd::read_clipboard: Ctrl+V's clipboard read, on a worker (wl-paste can wait on the compositor).

#include "xibe/runtime/app/cmd_factory.hpp"

#include "xibe/io/clipboard.hpp"

namespace xibe::app::cmd {

Cmd read_clipboard() {
    return Cmd::task_isolated([](maya::Sink<Msg> out, std::stop_token) {
        ClipboardRead r;
        auto c  = ::xibe::read_clipboard();
        r.items = std::move(c.items);
        r.miss  = c.miss;
        r.error = std::move(c.error);
        out.send(Msg{msg::ComposerMsg{std::move(r)}});
    });
}

} // namespace xibe::app::cmd
