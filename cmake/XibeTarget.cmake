# XibeTarget.cmake — what platform this build is for, asked of the headers.
#
# Included right after project(), before anything branches on the platform.
# The answer is jaal's one decision, re-exported by maya (maya/core/
# target.hpp), asked through maya's door (maya/cmake/MayaTarget.cmake):
# xibe → maya → jaal, and no second copy in WIN32 / APPLE / UNIX /
# CMAKE_SYSTEM_NAME. Sets, ON/OFF:
#
#   MAYA_TARGET_WINDOWS  MAYA_TARGET_APPLE    MAYA_TARGET_LINUX
#   MAYA_TARGET_ANDROID  MAYA_TARGET_POSIX    MAYA_TARGET_MINGW
#   MAYA_TARGET_GNU_LINUX  (Linux, not Android)
#   MAYA_TARGET_ELF_UNIX   (POSIX, not Apple)
#
# The one_os_cmake lint (tests: one_os_cmake) holds every other build file to
# these names. Toolchain questions -- MSVC, CMAKE_CXX_COMPILER_ID, which flags
# a compiler takes -- are a different axis and stay as they are.

include_guard(GLOBAL)

set(_xibe_maya_target ${CMAKE_SOURCE_DIR}/maya/cmake/MayaTarget.cmake)
include(${_xibe_maya_target})
maya_target_facts()
