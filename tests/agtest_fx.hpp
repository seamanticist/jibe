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
#ifndef XIBE_TESTS_AGTEST_FX_HPP
#define XIBE_TESTS_AGTEST_FX_HPP

#include <functional>
#include <memory>
#include <stop_token>
#include <vector>

#include <maya/runtime.hpp>   // run_tasks_inline

#include "agtest_cap.hpp"          // agtest::cap()

#include "xibe/provider/selection.hpp"
#include "xibe/auth/accounts.hpp"
#include "xibe/auth/vault.hpp"
#include "xibe/provider/credentials.hpp"
#include "xibe/runtime/app/deps.hpp"
#include "xibe/runtime/cmd.hpp"
#include "xibe/runtime/store_fx.hpp"
#include "xibe/store/store.hpp"
#include "xibe/tool/subagent.hpp"
#include "xibe/tool/web_search_policy.hpp"
#include "xibe/tool/tool_loading.hpp"
#include "xibe/tool/question_tool.hpp"
#include "xibe/tool/skills.hpp"

namespace agtest::fx {

// Walk every leaf of a Cmd (batches flattened), in order.
template <class F>
void for_each(const xibe::Cmd& c, F&& f) {
    std::visit([&]<class X>(const X& x) {
        using U = std::remove_cvref_t<X>;
        if constexpr (std::same_as<U, typename xibe::Cmd::Batch>) {
            for (const auto& inner : x.cmds) for_each(inner, f);
        } else if constexpr (std::same_as<U, typename xibe::Cmd::None>) {
            // nothing
        } else {
            f(x);
        }
    }, c.inner);
}

/// The first payload of type `P` in the Cmd, or nullptr.
template <class P>
[[nodiscard]] const P* find(const xibe::Cmd& c) {
    const P* hit = nullptr;
    for_each(c, [&](const auto& e) {
        if constexpr (std::same_as<std::remove_cvref_t<decltype(e)>, P>)
            if (!hit) hit = &e;
    });
    return hit;
}

/// How many payloads of type `P` the Cmd carries.
template <class P>
[[nodiscard]] int count(const xibe::Cmd& c) {
    int n = 0;
    for_each(c, [&](const auto& e) {
        if constexpr (std::same_as<std::remove_cvref_t<decltype(e)>, P>) ++n;
    });
    return n;
}

/// A stand-in for the store, so a test can assert on "what reached disk".
struct Store {
    xibe::store::Settings          settings;
    std::vector<xibe::Thread>      saved_threads;
    std::vector<xibe::ThreadId>    deleted_threads;
    std::vector<xibe::RenameThread> renamed_threads;
    std::vector<std::pair<std::string, std::string>> written_files;
};

/// Perform the persistence effects in `c` against `s`, plus the publish
/// effects (tests read the globals the way off-loop code does).
///
/// This is what the HOST does in production (runtime/app/host.hpp); doing it
/// here keeps a test that asserts on the store honest about the fact that a
/// save only happens if the reducer actually returned the effect.
inline void run(const xibe::Cmd& c, Store& s) {
    for_each(c, [&](const auto& e) {
        using U = std::remove_cvref_t<decltype(e)>;
        if constexpr (std::same_as<U, xibe::SaveSettings>)
            s.settings = e.settings;
        else if constexpr (std::same_as<U, xibe::SaveThread>) {
            // Apply the delta onto the last save of the same thread, so a test
            // still sees the whole thread that reached the store.
            xibe::Thread t = e.delta.header;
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
        else if constexpr (std::same_as<U, xibe::DeleteThread>)
            s.deleted_threads.push_back(e.id);
        else if constexpr (std::same_as<U, xibe::RenameThread>)
            s.renamed_threads.push_back(e);
        else if constexpr (std::same_as<U, xibe::WriteFile>)
            s.written_files.emplace_back(e.path, e.contents);
        else if constexpr (std::same_as<U, xibe::PublishSelection>)
            xibe::provider::select(::xibe::IoAccess::grant(), e.selection);
        else if constexpr (std::same_as<U, xibe::PublishWebSearchPolicy>)
            xibe::tools::web_search_policy::install(e.policy);
        else if constexpr (std::same_as<U, xibe::PublishPasteConfig>)
            xibe::clipboard_configure(e.config);
        else if constexpr (std::same_as<U, xibe::PublishToolLoading>) {
            xibe::tools::tool_loading::install(xibe::tools::plan::loading_from(e.mode));
            xibe::tools::tool_loading::install_tui_tools(e.tools);
        }
        else if constexpr (std::same_as<U, xibe::PublishQuestions>)
            xibe::tools::question_tool::install(e.on);
        else if constexpr (std::same_as<U, xibe::PublishSkillsCap>)
            xibe::tools::skills::install_cap(e.max_skills);
        else if constexpr (std::same_as<U, xibe::InstallAuth>) {
            // Only the clear is played here: resolving would read the
            // developer's real credential files.
            if (e.clear) xibe::app::update_auth(::xibe::IoAccess::grant(), xibe::auth::AuthHeader{});
        }
        else if constexpr (std::same_as<U, xibe::PublishSubagent>) {
            namespace sa = xibe::tools::subagent;
            sa::set_model(::xibe::IoAccess::grant(), e.model);
            sa::set_provider(::xibe::IoAccess::grant(), e.provider);
            sa::set_smart(::xibe::IoAccess::grant(), e.smart);
            sa::set_candidates(::xibe::IoAccess::grant(), e.candidates);
        }
    });
}

/// Run the credential effects (AccountOp, SaveCredentials) against the real
/// credential layer, the way the host does. For tests that point
/// XIBE_HOME at a temp dir and assert on the stores afterwards.
inline void run_credentials(const xibe::Cmd& c) {
    namespace cr  = xibe::provider::credentials;
    namespace acc = xibe::auth::accounts;
    for_each(c, [&](const auto& e) {
        using U = std::remove_cvref_t<decltype(e)>;
        if constexpr (std::same_as<U, xibe::AccountOp>) {
            using K = xibe::AccountOp::Kind;
            switch (e.kind) {
                case K::Activate:    (void)cr::activate(::xibe::IoAccess::grant(), agtest::cap(), e.provider, e.label); break;
                case K::Remove:      (void)cr::remove(::xibe::IoAccess::grant(), agtest::cap(), e.provider, e.label); break;
                case K::Register:    (void)acc::snapshot_active(::xibe::IoAccess::grant(), agtest::cap(), e.provider, e.label); break;
                case K::AddKey:      (void)cr::add_key(::xibe::IoAccess::grant(), agtest::cap(), e.provider, e.key); break;
                case K::SignOut:     xibe::auth::vault::sign_out(::xibe::IoAccess::grant(), agtest::cap(), e.provider); break;
                case K::ClearActive: cr::clear_active(::xibe::IoAccess::grant(), agtest::cap(), e.provider); break;
            }
        } else if constexpr (std::same_as<U, xibe::SaveCredentials>) {
            xibe::auth::save_credentials(::xibe::IoAccess::grant(), e.creds);
        }
    });
}

/// Run every TASK in `c` inline, the way the kernel would on a worker, and
/// return the messages they sent, in order. Store effects and timers are not
/// touched (see run() / run_credentials()). For reducers that hand their IO to
/// Cmd::task / Cmd::task_isolated and fold the answer back as a Msg: a test
/// feeds what this returns into update(), and asserts on the result.
[[nodiscard]] inline std::vector<xibe::Msg> run_tasks(xibe::Cmd c) {
    return maya::run_tasks_inline(std::move(c));
}

}  // namespace agtest::fx

#endif  // XIBE_TESTS_AGTEST_FX_HPP
