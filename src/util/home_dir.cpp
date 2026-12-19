// jibe::util::home_dir — see the header for the MSYS2 split-brain rationale.
#include "jibe/util/home_dir.hpp"

#include <cstdlib>

namespace jibe::util {

namespace fs = std::filesystem;

fs::path home_dir() {
    if (auto p = home_dir_or_empty(); !p.empty()) return p;
    return fs::current_path();
}

fs::path home_dir_or_empty() {
    // Empty when $HOME is unset: the caller decides what that means.
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home);
    return {};
}

} // namespace jibe::util
