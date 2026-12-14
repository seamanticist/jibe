TERMUX_PKG_HOMEPAGE=https://github.com/agentty-org/agentty
TERMUX_PKG_DESCRIPTION="AI pair programming in your terminal — one binary, any model"
TERMUX_PKG_LICENSE="MIT"
TERMUX_PKG_LICENSE_FILE="LICENSE"
TERMUX_PKG_MAINTAINER="@1ay1"
TERMUX_PKG_VERSION="0.9.2"

# The RELEASE tarball, not a GitHub source archive and not a git clone.
#
# xibe vendors maya / acp-cpp / mcp-cpp / rag-cpp as git submodules, so
# `archive/refs/tags/…` is unbuildable — it contains four empty directories.
# The release artifact is assembled with submodules included, which means
# this recipe needs no network after the source step: no `git submodule
# update`, no configure-time clone.
TERMUX_PKG_SRCURL=https://github.com/agentty-org/agentty/releases/download/v${TERMUX_PKG_VERSION}/xibe-${TERMUX_PKG_VERSION}.tar.gz
TERMUX_PKG_SHA256=9dadc6130fba3a5a13ee3728d2e200b063f54fb273cadaa99e33e9439bced6c3
TERMUX_PKG_AUTO_UPDATE=true

TERMUX_PKG_DEPENDS="libc++, libnghttp2, openssl"
# nlohmann-json and simdjson are header/static deps resolved by find_package.
# xibe's CMake declares both with FIND_PACKAGE_ARGS, so a system copy is
# used when present and nothing is downloaded at configure time.
TERMUX_PKG_BUILD_DEPENDS="nlohmann-json, simdjson"

# C++26; Termux's clang handles it. Two flags are load-bearing for packaging:
#
#   XIBE_USE_MIMALLOC=OFF — mimalloc is the only dependency with no Termux
#   package and no find_package fallback, so leaving it on would fetch at
#   configure time. Bionic's allocator is fine; the mimalloc win is a
#   desktop-workload optimisation.
#
#   XIBE_STANDALONE=OFF — upstream's release binaries are fully static for
#   generic Linux. Termux wants an ordinary dynamically-linked PIE against its
#   own openssl/nghttp2, which is what OFF produces.
#
#   MAYA_NATIVE_TUNING=OFF — maya defaults to -march=native, which asks the
#   compiler about the machine it is RUNNING on. Cross-compiling for aarch64
#   from an x86_64 builder, that is the wrong CPU entirely. maya also refuses
#   native tuning when CMAKE_CROSSCOMPILING is set, but stating it here keeps
#   the package correct regardless of which maya revision gets vendored.
TERMUX_PKG_EXTRA_CONFIGURE_ARGS="
-DXIBE_AUTO_PULL_SUBMODULES=OFF
-DXIBE_BUILD_TESTS=OFF
-DXIBE_COMPILER_CACHE=OFF
-DXIBE_STANDALONE=OFF
-DXIBE_USE_MIMALLOC=OFF
-DMAYA_NATIVE_TUNING=OFF
"

termux_step_make_install() {
	install -Dm755 "$TERMUX_PKG_BUILDDIR/xibe" \
		"$TERMUX_PREFIX/bin/xibe"
}
