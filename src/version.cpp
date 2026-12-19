// The one TU compiled with -DJIBE_VERSION. See jibe/version.hpp.

#include "jibe/version.hpp"

#ifndef JIBE_VERSION
#define JIBE_VERSION "0.0.0-dev"
#endif

namespace jibe {

const char* version() noexcept { return JIBE_VERSION; }

const std::string& user_agent() {
    static const std::string ua = "jibe/" JIBE_VERSION;
    return ua;
}

}  // namespace jibe
