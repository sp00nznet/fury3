#!/bin/sh
# Configure and build the native Linux host: the lifted C on pcrecomp's
# runtime/win32hle, a 32-bit Linux program with no Wine (src/linux,
# cmake/linux-i386.cmake).
#
#   ./build-linux.sh                       # -> build-linux/fury3
#   build-linux/fury3 --run                # with the game in ./game
#
# Needs the lift (tools/catalog.py, run_lift.py), gcc with -m32
# (gcc-multilib), cmake, ninja, and SDL2 and SDL2_ttf for i386 (README, Linux).
# The toolkit is $PCRECOMP, else ../pcrecomp.
set -e
cd "$(dirname "$0")"
BUILD_DIR=${BUILD_DIR:-build-linux}
PCRECOMP=${PCRECOMP:-$(cd .. && pwd)/pcrecomp}
if [ ! -f "$BUILD_DIR/build.ninja" ]; then
  # shellcheck disable=SC2086  # CMAKE_ARGS is a list of flags
  cmake -S . -B "$BUILD_DIR" -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/linux-i386.cmake -DPCRECOMP="$PCRECOMP" $CMAKE_ARGS
fi
cmake --build "$BUILD_DIR" "$@"
