cmake_minimum_required(VERSION 3.20)

# FURY3_SDL=ON builds the SDL2 + Dear ImGui frontend (windowed presentation + an
# in-game menu: File/Video/Audio/Controls with keyboard + Xbox-controller binding,
# save states). OFF (default) builds the plain Win32/GDI host. The C++ menu pulls
# in the C++ language + SDL2; the recomp itself stays C.
option(FURY3_SDL "Build the SDL2 + Dear ImGui frontend (menu/controls GUI)" OFF)
if(FURY3_SDL)
  project(fury3 C CXX)
else()
  project(fury3 C)
endif()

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
# (RECOMP_TRACE is optional now -- it adds a per-function ring-buffer backtrace for
#  debugging. The FPU-stack-index bug that previously required it is fixed.)
target_compile_definitions(fury3 PRIVATE RECOMP_RETADDR=0u)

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

# ---- SDL2 + Dear ImGui frontend (opt-in) ----
if(FURY3_SDL)
  set(CMAKE_CXX_STANDARD 17)
  find_package(SDL2 REQUIRED)
  set(IMGUI ${CMAKE_SOURCE_DIR}/frontend/third_party/imgui)
  target_sources(fury3 PRIVATE
    src/runtime/menu_overlay.cpp
    ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
    ${IMGUI}/backends/imgui_impl_sdl2.cpp ${IMGUI}/backends/imgui_impl_sdlrenderer2.cpp)
  target_include_directories(fury3 PRIVATE ${IMGUI} ${IMGUI}/backends ${SDL2_INCLUDE_DIRS})
  target_compile_definitions(fury3 PRIVATE FURY3_SDL=1)
  target_link_libraries(fury3 PRIVATE ${SDL2_LIBRARIES} SDL2::SDL2)
  set_source_files_properties(
    ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
    ${IMGUI}/backends/imgui_impl_sdl2.cpp ${IMGUI}/backends/imgui_impl_sdlrenderer2.cpp
    src/runtime/menu_overlay.cpp PROPERTIES COMPILE_OPTIONS "-w")
endif()
