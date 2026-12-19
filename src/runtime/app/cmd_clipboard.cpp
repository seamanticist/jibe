// cmd::read_clipboard: Ctrl+V's clipboard read, on a worker (wl-paste can wait on the compositor).

#include "jibe/runtime/app/cmd_factory.hpp"

#include "jibe/io/clipboard.hpp"

namespace jibe::app::cmd {

Cmd read_clipboard() {
    return Cmd::task_isolated([](maya::Sink<Msg> out, std::stop_token) {
        ClipboardRead r;
        auto c  = ::jibe::read_clipboard();
        r.items = std::move(c.items);
        r.miss  = c.miss;
        r.error = std::move(c.error);
        out.send(Msg{msg::ComposerMsg{std::move(r)}});
    });
}

} // namespace jibe::app::cmd
