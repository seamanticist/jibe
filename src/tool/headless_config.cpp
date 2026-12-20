#include "jibe/tool/headless.hpp"

#include "jibe/util/sendable.hpp"   // maya::published

namespace jibe::tools::headless {

namespace {
// Installed once before the run; a published slot so reads need no lock.
maya::published<const Config>& cfg() {
    static maya::published<const Config> c;
    return c;
}
} // namespace

void install(Config c) {
    c.installed = true;
    cfg().publish(std::make_shared<const Config>(std::move(c)));
}

Config current() {
    auto c = cfg().current();
    return c ? *c : Config{};
}

} // namespace jibe::tools::headless
