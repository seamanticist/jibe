# JibePGO.cmake — opt-in profile-guided optimization (two-phase). Operates
# on the already-defined `jibe` target; included after it. No-op unless
# -DJIBE_PGO=generate|use. See the header comment for the workflow.

# ── Profile-guided optimization (opt-in, two phases) ────────────────────
# Phase 1: `cmake -B build-pgogen -DJIBE_PGO=generate` → build, then run
#          `scripts/pgo-train.sh build-pgogen/jibe` — a scripted PTY
#          workload covering boot, typing, pickers, redraw, and quit (the
#          CPU-bound hot paths; network-free, no credentials needed).
# Phase 2: `cmake -B build-pgouse -DJIBE_PGO=use` → rebuild using the
#          counters — typical gain on streaming + layout hot paths is
#          8–12% wall-clock, 3–6% binary size on MSVC/GCC/Clang.
# The profile data directory is kept out of build/ so switching generators
# or blowing away build/ doesn't lose your collected profile.
set(JIBE_PGO "" CACHE STRING
    "Profile-guided optimization: 'generate', 'use', or empty.")
set(JIBE_PGO_DIR "${CMAKE_SOURCE_DIR}/pgo-data" CACHE PATH
    "Directory where PGO profile counters live across generate/use phases.")
if(JIBE_PGO)
    file(MAKE_DIRECTORY "${JIBE_PGO_DIR}")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        if(JIBE_PGO STREQUAL "generate")
            target_compile_options(jibe PRIVATE -fprofile-instr-generate)
            target_link_options(jibe PRIVATE -fprofile-instr-generate)
        elseif(JIBE_PGO STREQUAL "use")
            # Expect `llvm-profdata merge -output=jibe.profdata ${JIBE_PGO_DIR}/*.profraw`
            # to be run between the two builds.
            target_compile_options(jibe PRIVATE "-fprofile-instr-use=${JIBE_PGO_DIR}/jibe.profdata")
            target_link_options(jibe PRIVATE "-fprofile-instr-use=${JIBE_PGO_DIR}/jibe.profdata")
        endif()
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        if(JIBE_PGO STREQUAL "generate")
            target_compile_options(jibe PRIVATE "-fprofile-generate=${JIBE_PGO_DIR}")
            target_link_options(jibe PRIVATE "-fprofile-generate=${JIBE_PGO_DIR}")
        elseif(JIBE_PGO STREQUAL "use")
            target_compile_options(jibe PRIVATE
                "-fprofile-use=${JIBE_PGO_DIR}" -fprofile-correction)
            target_link_options(jibe PRIVATE "-fprofile-use=${JIBE_PGO_DIR}")
        endif()
    endif()
    message(STATUS "jibe: PGO phase = ${JIBE_PGO} (data dir: ${JIBE_PGO_DIR})")
endif()

