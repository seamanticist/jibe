#pragma once
// agtest::fx — run and inspect the effects a reducer returned.
//
// A reducer describes its effects instead of performing them:
//
//     Cmd cmd = save_record(m);          // a VALUE saying "save the record"
//
// which is what makes a reducer testable without a store. Two things a test
// wants from that value:
//
//   1. ASSERT on it — "this arm saves exactly once".
//
//        CHECK(agtest::fx::count<save_settings>(cmd) == 1);
//        auto* e = agtest::fx::find<SaveSettings>(cmd);
//        REQUIRE(e); CHECK(e->settings.show_changes_strip);
//
//   2. RUN it — for tests that assert on the store afterwards, which is how
//      most of the suite was written when saving happened inside the
//      reducer. `run(cmd, store)` walks the Cmd and performs the
//      persistence effects against a plain Settings/thread sink, so those
//      tests keep asserting what they always did.
//
// Only the store effects are handled. Terminal effects (clipboard, scrollback)
// are the host's and mean nothing here; tasks and timers are the kernel's, and
// a test that wants those should drive maya::headless instead.
#ifndef JIBE_TESTS_AGTEST_FX_HPP
#define JIBE_TESTS_AGTEST_FX_HPP

#include <functional>
#include <memory>
#include <stop_token>
#include <vector>

#include <maya/runtime.hpp>   // run_tasks_inline

#include "agtest_cap.hpp"          // agtest::cap()

#include "jibe/provider/selection.hpp"
#include "jibe/auth/accounts.hpp"
#include "jibe/auth/vault.hpp"
#include "jibe/provider/credentials.hpp"
#include "jibe/runtime/app/deps.hpp"
#include "jibe/runtime/cmd.hpp"
#include "jibe/runtime/store_fx.hpp"
#include "jibe/store/store.hpp"
#include "jibe/tool/subagent.hpp"
#include "jibe/tool/web_search_policy.hpp"
#include "jibe/tool/tool_loading.hpp"
#include "jibe/tool/question_tool.hpp"
#include "jibe/tool/skills.hpp"

namespace agtest::fx {

// Walk every leaf of a Cmd (batches flattened), in order.
template <class F>
void for_each(const jibe::Cmd& c, F&& f) {
    std::visit([&]<class X>(const X& x) {
        using U = std::remove_cvref_t<X>;
        if constexpr (std::same_as<U, typename jibe::Cmd::Batch>) {
            for (const auto& inner : x.cmds) for_each(inner, f);
        } else if constexpr (std::same_as<U, typename jibe::Cmd::None>) {
            // nothing
        } else {
            f(x);
        }
    }, c.inner);
}

/// The first payload of type `P` in the Cmd, or nullptr.
template <class P>
[[nodiscard]] const P* find(const jibe::Cmd& c) {
    const P* hit = nullptr;
    for_each(c, [&](const auto& e) {
        if constexpr (std::same_as<std::remove_cvref_t<decltype(e)>, P>)
            if (!hit) hit = &e;
    });
    return hit;
}

/// How many payloads of type `P` the Cmd carries.
template <class P>
[[nodiscard]] int count(const jibe::Cmd& c) {
    int n = 0;
    for_each(c, [&](const auto& e) {
        if constexpr (std::same_as<std::remove_cvref_t<decltype(e)>, P>) ++n;
    });
    return n;
}

/// A stand-in for the store, so a test can assert on "what reached disk".
struct Store {
    jibe::store::Settings          settings;
    std::vector<jibe::Thread>      saved_threads;
    std::vector<jibe::ThreadId>    deleted_threads;
    std::vector<jibe::RenameThread> renamed_threads;
    std::vector<std::pair<std::string, std::string>> written_files;
};

/// Perform the persistence effects in `c` against `s`, plus the publish
/// effects (tests read the globals the way off-loop code does).
///
/// This is what the HOST does in production (runtime/app/host.hpp); doing it
/// here keeps a test that asserts on the store honest about the fact that a
/// save only happens if the reducer actually returned the effect.
inline void run(const jibe::Cmd& c, Store& s) {
    for_each(c, [&](const auto& e) {
        using U = std::remove_cvref_t<decltype(e)>;
        if constexpr (std::same_as<U, jibe::SaveSettings>)
            s.settings = e.settings;
        else if constexpr (std::same_as<U, jibe::SaveThread>) {
            // Apply the delta onto the last save of the same thread, so a test
            // still sees the whole thread that reached the store.
            jibe::Thread t = e.delta.header;
            for (auto it = s.saved_threads.rbegin(); it != s.saved_threads.rend(); ++it)
                if (it->id == t.id) {
                    const auto keep = std::min(e.delta.from, it->messages.size());
                    t.messages.assign(it->messages.begin(),
                                      it->messages.begin() + static_cast<std::ptrdiff_t>(keep));
                    break;
                }
            for (const auto& m : e.delta.tail) t.messages.push_back(m);
            s.saved_threads.push_back(std::move(t));
        }
        else if constexpr (std::same_as<U, jibe::DeleteThread>)
            s.deleted_threads.push_back(e.id);
        else if constexpr (std::same_as<U, jibe::RenameThread>)
            s.renamed_threads.push_back(e);
        else if constexpr (std::same_as<U, jibe::WriteFile>)
            s.written_files.emplace_back(e.path, e.contents);
        else if constexpr (std::same_as<U, jibe::PublishSelection>)
            jibe::provider::select(::jibe::IoAccess::grant(), e.selection);
        else if constexpr (std::same_as<U, jibe::PublishWebSearchPolicy>)
            jibe::tools::web_search_policy::install(e.policy);
        else if constexpr (std::same_as<U, jibe::PublishToolLoading>) {
            jibe::tools::tool_loading::install(jibe::tools::plan::loading_from(e.mode));
            jibe::tools::tool_loading::install_tui_tools(e.tools);
        }
        else if constexpr (std::same_as<U, jibe::PublishQuestions>)
            jibe::tools::question_tool::install(e.on);
        else if constexpr (std::same_as<U, jibe::PublishSkillsCap>)
            jibe::tools::skills::install_cap(e.max_skills);
        else if constexpr (std::same_as<U, jibe::InstallAuth>) {
            // Only the clear is played here: resolving would read the
            // developer's real credential files.
            if (e.clear) jibe::app::update_auth(::jibe::IoAccess::grant(), jibe::auth::AuthHeader{});
        }
        else if constexpr (std::same_as<U, jibe::PublishSubagent>) {
            namespace sa = jibe::tools::subagent;
            sa::set_model(::jibe::IoAccess::grant(), e.model);
            sa::set_provider(::jibe::IoAccess::grant(), e.provider);
            sa::set_smart(::jibe::IoAccess::grant(), e.smart);
            sa::set_candidates(::jibe::IoAccess::grant(), e.candidates);
        }
    });
}

/// Run the credential effects (AccountOp, SaveCredentials) against the real
/// credential layer, the way the host does. For tests that point
/// JIBE_HOME at a temp dir and assert on the stores afterwards.
inline void run_credentials(const jibe::Cmd& c) {
    namespace cr  = jibe::provider::credentials;
    namespace acc = jibe::auth::accounts;
    for_each(c, [&](const auto& e) {
        using U = std::remove_cvref_t<decltype(e)>;
        if constexpr (std::same_as<U, jibe::AccountOp>) {
            using K = jibe::AccountOp::Kind;
            switch (e.kind) {
                case K::Activate:    (void)cr::activate(::jibe::IoAccess::grant(), agtest::cap(), e.provider, e.label); break;
                case K::Remove:      (void)cr::remove(::jibe::IoAccess::grant(), agtest::cap(), e.provider, e.label); break;
                case K::Register:    (void)acc::snapshot_active(::jibe::IoAccess::grant(), agtest::cap(), e.provider, e.label); break;
                case K::AddKey:      (void)cr::add_key(::jibe::IoAccess::grant(), agtest::cap(), e.provider, e.key); break;
                case K::SignOut:     jibe::auth::vault::sign_out(::jibe::IoAccess::grant(), agtest::cap(), e.provider); break;
                case K::ClearActive: cr::clear_active(::jibe::IoAccess::grant(), agtest::cap(), e.provider); break;
            }
        } else if constexpr (std::same_as<U, jibe::SaveCredentials>) {
            jibe::auth::save_credentials(::jibe::IoAccess::grant(), e.creds);
        }
    });
}

/// Run every TASK in `c` inline, the way the kernel would on a worker, and
/// return the messages they sent, in order. Store effects and timers are not
/// touched (see run() / run_credentials()). For reducers that hand their IO to
/// Cmd::task / Cmd::task_isolated and fold the answer back as a Msg: a test
/// feeds what this returns into update(), and asserts on the result.
[[nodiscard]] inline std::vector<jibe::Msg> run_tasks(jibe::Cmd c) {
    return maya::run_tasks_inline(std::move(c));
}

}  // namespace agtest::fx

#endif  // JIBE_TESTS_AGTEST_FX_HPP
