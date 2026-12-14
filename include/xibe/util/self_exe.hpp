#pragma once
// xibe::util::self_exe_path — the path of the running xibe binary.
//
// Used where something else must start this same binary again: an editor's
// terminal login method, the self-updater. Empty if the OS won't say.

#include <filesystem>

namespace xibe::util {

[[nodiscard]] std::filesystem::path self_exe_path();

}  // namespace xibe::util
