#pragma once
// `xibe paste …`: `config` is xibe's (the paste.* settings); every other
// subcommand is richpaste's command line, run with those settings installed.

#include <span>
#include <string>

#include <maya/runtime.hpp>   // maya::unlocked

#include "xibe/util/io.hpp"

namespace xibe::paste_cli {

int run(Io io, const maya::unlocked& cap, std::span<const std::string> args);

}  // namespace xibe::paste_cli
