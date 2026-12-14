#pragma once
// xibe::util::adopt_legacy_env — answer to the old $AGENTTY_* names.
//
// Every setting xibe reads from the environment is $XIBE_<NAME>. The product
// was called agentty, and shell profiles, CI jobs and containers still export
// $AGENTTY_<NAME>. Called once, first thing in main(), this copies each
// $AGENTTY_<NAME> that has no $XIBE_<NAME> beside it. Doing it here, rather
// than at each of the ~300 places that read one, means no reader can forget,
// and a hook or a child process sees both names. An explicit $XIBE_<NAME>
// always wins. Returns how many it adopted.

namespace xibe::util {

int adopt_legacy_env() noexcept;

}  // namespace xibe::util
