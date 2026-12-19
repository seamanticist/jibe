#include "jibe/runtime/view/thread/thread.hpp"

#include "jibe/runtime/view/thread/conversation.hpp"
#include "jibe/runtime/view/thread/welcome_screen.hpp"

namespace jibe::ui {

maya::Thread::Config thread_config(const Model& m) {
    maya::Thread::Config cfg;
    if (m.d.current.messages.empty()) {
        cfg.is_empty = true;
        cfg.welcome  = welcome_screen_config(m);
        return cfg;
    }
    cfg.conversation = conversation_config(m);
    return cfg;
}

} // namespace jibe::ui
