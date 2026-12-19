// xibe::util::adopt_legacy_env — see the header.
#include "xibe/util/legacy_env.hpp"
#include "xibe/util/legacy_names.hpp"

#include <cstdlib>
#include <stdlib.h>
#include <string>
#include <utility>
#include <vector>

extern char** environ;      // Windows: <stdlib.h> declares _environ

namespace xibe::util {

int adopt_legacy_env() noexcept {
    try {
        char** env = environ;
        if (!env) return 0;
        // Collect first: setenv() may move `environ` under the loop.
        std::vector<std::pair<std::string, std::string>> found;
        for (char** e = env; *e; ++e) {
            const std::string_view kv{*e};
            if (!kv.starts_with(legacy::kEnvPrefix)) continue;
            const auto eq = kv.find('=');
            if (eq == std::string_view::npos || eq == legacy::kEnvPrefix.size()) continue;
            found.emplace_back(std::string{kv.substr(legacy::kEnvPrefix.size(),
                                                    eq - legacy::kEnvPrefix.size())},
                               std::string{kv.substr(eq + 1)});
        }
        int adopted = 0;
        for (const auto& [name, value] : found) {
            const std::string fresh = "XIBE_" + name;
            if (std::getenv(fresh.c_str())) continue;
            if (::setenv(fresh.c_str(), value.c_str(), 0) == 0) ++adopted;
        }
        return adopted;
    } catch (...) {
        return 0;
    }
}

}  // namespace xibe::util
