// The one TU compiled with -DXIBE_VERSION. See xibe/version.hpp.

#include "xibe/version.hpp"

#ifndef XIBE_VERSION
#define XIBE_VERSION "0.0.0-dev"
#endif

namespace xibe {

const char* version() noexcept { return XIBE_VERSION; }

const std::string& user_agent() {
    static const std::string ua = "xibe/" XIBE_VERSION;
    return ua;
}

}  // namespace xibe
