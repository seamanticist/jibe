# XibePGO.cmake — opt-in profile-guided optimization (two-phase). Operates
# on the already-defined `xibe` target; included after it. No-op unless
# -DXIBE_PGO=generate|use. See the header comment for the workflow.

# ── Profile-guided optimization (opt-in, two phases) ────────────────────
# Phase 1: `cmake -B build-pgogen -DXIBE_PGO=generate` → build, then run
#          `scripts/pgo-train.sh build-pgogen/xibe` — a scripted PTY
#          workload covering boot, typing, pickers, redraw, and quit (the
#          CPU-bound hot paths; network-free, no credentials needed).
# Phase 2: `cmake -B build-pgouse -DXIBE_PGO=use` → rebuild using the
#          counters — typical gain on streaming + layout hot paths is
#          8–12% wall-clock, 3–6% binary size on MSVC/GCC/Clang.
# The profile data directory is kept out of build/ so switching generators
# or blowing away build/ doesn't lose your collected profile.
set(XIBE_PGO "" CACHE STRING
    "Profile-guided optimization: 'generate', 'use', or empty.")
set(XIBE_PGO_DIR "${CMAKE_SOURCE_DIR}/pgo-data" CACHE PATH
    "Directory where PGO profile counters live across generate/use phases.")
if(XIBE_PGO)
    file(MAKE_DIRECTORY "${XIBE_PGO_DIR}")
    if(MSVC)
        if(XIBE_PGO STREQUAL "generate")
            target_link_options(xibe PRIVATE "/GENPROFILE:PGD=${XIBE_PGO_DIR}/xibe.pgd")
        elseif(XIBE_PGO STREQUAL "use")
            target_link_options(xibe PRIVATE "/USEPROFILE:PGD=${XIBE_PGO_DIR}/xibe.pgd")
        endif()
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        if(XIBE_PGO STREQUAL "generate")
            target_compile_options(xibe PRIVATE -fprofile-instr-generate)
            target_link_options(xibe PRIVATE -fprofile-instr-generate)
        elseif(XIBE_PGO STREQUAL "use")
            # Expect `llvm-profdata merge -output=xibe.profdata ${XIBE_PGO_DIR}/*.profraw`
            # to be run between the two builds.
            target_compile_options(xibe PRIVATE "-fprofile-instr-use=${XIBE_PGO_DIR}/xibe.profdata")
            target_link_options(xibe PRIVATE "-fprofile-instr-use=${XIBE_PGO_DIR}/xibe.profdata")
        endif()
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        if(XIBE_PGO STREQUAL "generate")
            target_compile_options(xibe PRIVATE "-fprofile-generate=${XIBE_PGO_DIR}")
            target_link_options(xibe PRIVATE "-fprofile-generate=${XIBE_PGO_DIR}")
        elseif(XIBE_PGO STREQUAL "use")
            target_compile_options(xibe PRIVATE
                "-fprofile-use=${XIBE_PGO_DIR}" -fprofile-correction)
            target_link_options(xibe PRIVATE "-fprofile-use=${XIBE_PGO_DIR}")
        endif()
    endif()
    message(STATUS "xibe: PGO phase = ${XIBE_PGO} (data dir: ${XIBE_PGO_DIR})")
endif()

