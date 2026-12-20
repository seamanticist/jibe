#pragma once
// jibe::tools::headless: the provider seam `jibe run` drives its loop through.
//
// The loop lives in the tool layer and must not depend on the runtime, so
// main() installs the credential, model and stream here before the run.

#include <chrono>
#include <cstddef>
#include <memory>
#include <stop_token>
#include <string>

#include "jibe/auth/auth.hpp"
#include "jibe/provider/provider.hpp"
#include "jibe/util/callback.hpp"

namespace jibe::tools::headless {

struct Config {
    auth::AuthHeader auth;       // wire credential for the run
    std::string      model;      // model id for every turn
    bool             installed = false;
    // The same provider dispatch the TUI uses (routes on provider::active()).
    // Null: the Anthropic transport. Runs on the caller's thread with its `unlocked`.
    ::jibe::util::Callback<provider::StreamResult(const maya::unlocked&,
                                          provider::Request,
                                          provider::EventSink)> stream;
};

// Install the config (once, at startup, after auth resolves).
void install(Config cfg);

// Snapshot the installed config. `installed == false` until install() runs.
[[nodiscard]] Config current();

// Default turn ceiling and wall clock: stop a looping run. --max-turns and
// --timeout replace them.
inline constexpr int kMaxTurns = 80;
inline constexpr std::chrono::minutes kDefaultWall{15};

} // namespace jibe::tools::headless
