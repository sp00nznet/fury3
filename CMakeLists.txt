cmake_minimum_required(VERSION 3.20)
project(fury3 C)

# Static recompilation of Fury3 (1995). Build the runtime + import bridges +
# the generated lifted code into a single host executable.
#
#   1. py -3 run_lift.py          # generate src/recomp/gen/  (if not present)
#   2. py -3 gen_imports.py       # generate src/runtime/imports_gen.c
#   3. cmake -B build -G Ninja && cmake --build build
#   4. build/fury3 <path-to-FURY3.EXE> [--run]

set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

file(GLOB GEN_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/recomp/gen/recomp_*.c")

add_executable(fury3
  src/runtime/recomp_runtime.c
  src/runtime/imports_gen.c
  src/runtime/shims_impl.c
  ${GEN_SOURCES}
)

# RECOMP_RETADDR=0u: benign dummy return address (a stray stack leak can't become a
#   multi-gigabyte size argument during bring-up).
# RECOMP_TRACE: enables the per-function entry hook (ring-buffer backtrace dumped on
#   a crash). Currently ALSO required for stability -- it masks a latent
#   uninitialized-stack read in a lifted function (see docs/PHASE7.md); the
#   un-instrumented build access-violates within seconds. Remove once that's fixed.
target_compile_definitions(fury3 PRIVATE RECOMP_RETADDR=0u RECOMP_TRACE)

target_include_directories(fury3 PRIVATE
  src/recomp
  src/recomp/gen
  src/runtime
)

# Generated code is intentionally not warning-clean; silence the noise.
target_compile_options(fury3 PRIVATE -w)

# The host process must leave the original game's VA range [0x00400000 ..] free
# so the loader can map it fixed (g_mem_base == 0). Link high + no ASLR.
if(WIN32)
  target_link_options(fury3 PRIVATE -Wl,--image-base,0x70000000)
  target_link_libraries(fury3 PRIVATE gdi32 user32 winmm comdlg32)
endif()
