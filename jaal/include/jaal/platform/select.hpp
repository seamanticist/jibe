#pragma once
#include <jaal/meta/target.hpp>
// jaal::platform::native_reactor / native_signals / native_file_lock — the
// backends jibe runs on.
//
// On Linux: epoll_reactor + posix_signals + posix_file_lock + posix_process
// + posix_pty. Everything above this names native_reactor and native_signals.

#include "concepts.hpp"
#include "file_lock.hpp"
#include "process.hpp"
#include "local_socket.hpp"
#include "pty.hpp"
#include "session.hpp"
#include "signal.hpp"

#include "linux/epoll_reactor.hpp"
#include "posix/file_lock.hpp"
#include "posix/process.hpp"
#include "posix/pty.hpp"
#include "posix/signals.hpp"

namespace jaal::platform {
using native_reactor   = epoll_reactor;
using native_signals   = posix_signals;
using native_file_lock = posix_file_lock;
using native_process   = posix_process;
using native_pty       = posix_pty;
}  // namespace jaal::platform

namespace jaal::platform {
static_assert(Reactor<native_reactor>);
static_assert(SignalSource<native_signals>);
static_assert(FileLock<native_file_lock>);
static_assert(Process<native_process>);
static_assert(Pty<native_pty>);
}  // namespace jaal::platform
