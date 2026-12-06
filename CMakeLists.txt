# =============================================================================
# Fury3 (1995) - static recompilation host, 32-bit, on pcrecomp
#
#   py -3 tools/catalog.py && py -3 run_lift.py     # -> src/recomp/gen/
#   build.cmd                 # Windows: vcvarsall amd64_x86 + Ninja -> build/fury3.exe (runtime/native32)
#   ./build-linux.sh          # Linux: gcc -m32 + SDL2 -> build-linux/fury3 (runtime/win32hle, no Wine)
#
# The toolkit is ../pcrecomp on its main branch, or -DPCRECOMP=<checkout>
# (the setup scripts pass the PCRECOMP environment variable here).
# =============================================================================
cmake_minimum_required(VERSION 3.20)
# The C runtime linked in: a test VM has no 32-bit VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(fury3 C)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "the host must be 32-bit: build.cmd (vcvarsall amd64_x86) on Windows, build-linux.sh on Linux")
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(PCRECOMP "${CMAKE_SOURCE_DIR}/../pcrecomp" CACHE PATH "pcrecomp checkout (its main branch)")
if(NOT EXISTS "${PCRECOMP}/cmake/pcrecomp_gen.cmake")
  message(FATAL_ERROR "no pcrecomp at ${PCRECOMP}: git clone https://github.com/sp00nznet/pcrecomp next to this folder, or -DPCRECOMP=<checkout>")
endif()
include(${PCRECOMP}/cmake/pcrecomp_gen.cmake)

# ---- native Linux: the lifted C on runtime/win32hle (src/linux, cmake/linux-i386.cmake)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
  pkg_check_modules(SDL2_TTF REQUIRED IMPORTED_TARGET SDL2_ttf)
  set(HLE ${PCRECOMP}/runtime/win32hle)
  file(GLOB HLE_SOURCES CONFIGURE_DEPENDS "${HLE}/*.c")
  list(FILTER HLE_SOURCES EXCLUDE REGEX "_selftest\\.c$")   # bink and mss: stubs without HLE_WITH_FFMPEG
  add_executable(fury3 src/linux/main.c ${HLE_SOURCES})
  pcrecomp_gen_sources(fury3)
  target_include_directories(fury3 PRIVATE src/linux src/recomp/gen ${HLE} ${PCRECOMP}/runtime/recomp32)
  target_compile_definitions(fury3 PRIVATE RECOMP_RETADDR=0u RECOMP_FLAT_MEMORY RECOMP_LOCAL_REGS)
  # 64-bit file offsets: a 32-bit stat fails with EOVERFLOW on a disk with
  # 64-bit inode numbers (XFS, Btrfs, WSL's /mnt), and the game's files with it.
  set_source_files_properties(src/linux/main.c ${HLE_SOURCES} PROPERTIES COMPILE_DEFINITIONS "_FILE_OFFSET_BITS=64")
  target_compile_options(fury3 PRIVATE -fno-strict-aliasing -fwrapv)
  target_link_libraries(fury3 PRIVATE PkgConfig::SDL2 PkgConfig::SDL2_TTF pthread m)
  return()
endif()

# ---- Windows: runtime/native32 (MSVC x86 inline assembly: MSVC or clang-cl)
if(NOT MSVC)
  message(FATAL_ERROR "runtime/native32 is MSVC x86 inline assembly (MSVC or clang-cl)")
endif()
add_executable(fury3
  src/runtime/host.c
  src/runtime/pad.c
  src/runtime/sound.c
  ${PCRECOMP}/runtime/native32/native32.c
  ${PCRECOMP}/runtime/native32/modules32.c
  ${PCRECOMP}/runtime/recomp32/image_loader.c
  ${PCRECOMP}/runtime/recomp32/recomp_trace.c
)
# The generated C at /Od (-DPCRECOMP_GEN_OPT=ON for /O2).
pcrecomp_gen_sources(fury3)
# The window: the shared presenter (Direct3D 11, F10, F11, fury3-recomp.ini, the pad).
include(${PCRECOMP}/cmake/pcrecomp_present.cmake)
pcrecomp_present(fury3)
target_include_directories(fury3 PRIVATE
  src/runtime src/recomp/gen ${PCRECOMP}/runtime ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32)
target_compile_definitions(fury3 PRIVATE RECOMP_RETADDR=0u _CRT_SECURE_NO_WARNINGS
                                         RECOMP_FLAT_MEMORY RECOMP_LOCAL_REGS)
# Linked high and not relocatable, so the guest's 0x00400000.. range is free.
# /NXCOMPAT is load-bearing: a native call into guest code faults, and that
# fault is the callback trampoline. The first thread's 256 KB stack; the
# lifted code runs on a 16 MB one.
target_link_options(fury3 PRIVATE /BASE:0x60000000 /FIXED:NO /DYNAMICBASE:NO
                                  /NXCOMPAT /LARGEADDRESSAWARE /STACK:0x40000
                                  /MANIFESTUAC:NO)
set_source_files_properties(src/runtime/host.c src/runtime/pad.c src/runtime/sound.c PROPERTIES COMPILE_OPTIONS "/W3")
target_link_libraries(fury3 PRIVATE user32 gdi32 kernel32 winmm advapi32 comdlg32 dbghelp)

option(FURY3_TRACE "record a ring buffer of lifted function entries" OFF)
if(FURY3_TRACE)
  target_compile_definitions(fury3 PRIVATE RECOMP_TRACE=1)
endif()
