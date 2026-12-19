// util/self_exe.cpp — see the header.

#include <maya/core/target.hpp>
#include "xibe/util/self_exe.hpp"

#include <unistd.h>

namespace xibe::util {

std::filesystem::path self_exe_path() {
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    return std::filesystem::path{std::string{buf, static_cast<std::size_t>(n)}};
}

}  // namespace xibe::util
