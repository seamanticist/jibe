#pragma once
// maya::platform::select - Zero-cost backend selection
//
// The entire platform abstraction collapses to a type alias.
// No vtable. No indirection. The compiler sees the concrete type
// and generates identical code to hand-written platform-specific code.
//
// Concept verification happens HERE — if a backend doesn't satisfy
// its concept, compilation fails with a clear error at this point,
// not deep in some template instantiation.

#include "detect.hpp"
#include "concepts.hpp"

    #include "posix/terminal.hpp"

namespace maya::platform {

// ============================================================================
// Backend type aliases — the ONLY types the rest of maya uses
// ============================================================================

    using NativeTerminal     = posix::PosixTerminal;

// ============================================================================
// Compile-time contract verification
// ============================================================================
// If a backend fails to satisfy its concept, compilation stops HERE
// with a readable error — not 50 levels deep in a template.

static_assert(TerminalBackend<NativeTerminal>,
    "Native terminal backend does not satisfy TerminalBackend concept. "
    "Check that all required methods (open, enable_raw, disable_raw, "
    "write_all, write_some, read_raw, size, input_handle, output_handle) "
    "are implemented with the correct signatures.");

} // namespace maya::platform
