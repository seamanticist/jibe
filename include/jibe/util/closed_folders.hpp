// SPDX-License-Identifier: MIT
// Looking into folders of the user's that are closed even to the user (mode 000).
//
// A command can open such a folder with chmod and read a secret in it at once, so jibe has to find
// and hide the secret before that. A session's harness starts with CAP_DAC_READ_SEARCH for this
// (mud::Policy::carry_cap): reading only, and only files of the user's own. It sleeps except
// while a LookIntoClosed lives, in that thread. Commands and other children never get it.
#pragma once

#include <cstdint>

#include <linux/capability.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace jibe::util {

namespace closed_folders {
struct ThreadCaps {
    __user_cap_header_struct who{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct sets[2]{};
    [[nodiscard]] bool read() noexcept { return ::syscall(SYS_capget, &who, sets) == 0; }
    [[nodiscard]] bool write() noexcept { return ::syscall(SYS_capset, &who, sets) == 0; }
};
inline constexpr std::uint32_t kLook = 1u << CAP_DAC_READ_SEARCH;
}  // namespace closed_folders

// First thing in main, before any thread: what the harness runs must not start with it.
inline void put_look_to_sleep() noexcept {
    (void)::prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
    closed_folders::ThreadCaps c;
    if (!c.read() || !((c.sets[0].effective | c.sets[0].inheritable) & closed_folders::kLook)) return;
    c.sets[0].effective &= ~closed_folders::kLook;
    c.sets[0].inheritable &= ~closed_folders::kLook;
    (void)c.write();
}

// Outside a session there is nothing to wake, and closed folders stay closed.
class LookIntoClosed {
  public:
    LookIntoClosed() noexcept {
        closed_folders::ThreadCaps c;
        if (!c.read() || !(c.sets[0].permitted & closed_folders::kLook) || (c.sets[0].effective & closed_folders::kLook))
            return;
        c.sets[0].effective |= closed_folders::kLook;
        woke_ = c.write();
    }
    ~LookIntoClosed() {
        closed_folders::ThreadCaps c;
        if (!woke_ || !c.read()) return;
        c.sets[0].effective &= ~closed_folders::kLook;
        (void)c.write();
    }
    LookIntoClosed(const LookIntoClosed&) = delete;
    LookIntoClosed& operator=(const LookIntoClosed&) = delete;

  private:
    bool woke_{false};
};

}  // namespace jibe::util
