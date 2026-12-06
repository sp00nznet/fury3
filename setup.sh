#!/bin/bash
# Linux setup: the same steps as Setup.cmd, built as a native Linux program
# (build-linux.sh, pcrecomp's win32hle: no Wine).
#
#   ./setup.sh --game-dir DIR  # your Fury3 folder (FURY3.EXE, system/FURY3.POD)
#   ./setup.sh                 # game/ already there, or asks
#   ./setup.sh --force         # redo every step
#
# It links game/ to your folder (nothing is copied; the game keeps its
# settings there), clones pcrecomp beside this folder if it is missing,
# catalogs and lifts FURY3.EXE, builds build-linux/fury3, and leaves
# Fury3.sh here. A rerun skips the finished steps.
set -e
cd "$(dirname "$0")"
ROOT=$PWD
FORCE=0 YES=0
GAME_ARG=""
while [ $# -gt 0 ]; do
  case "$1" in
    --force) FORCE=1 ;;
    --yes) YES=1 ;;
    --game-dir) GAME_ARG=$2; shift ;;
    *) echo "usage: ./setup.sh [--game-dir DIR] [--force] [--yes]" >&2; exit 2 ;;
  esac
  shift
done
say()  { printf '%s\n' "$*"; }
STEP=0 STEPS=5
step() { STEP=$((STEP + 1)); printf '\n\033[36m[%d/%d] %s\033[0m\n' "$STEP" "$STEPS" "$*"; }
fail() { printf '\n\033[31mSetup stopped: %s\033[0m\n' "$*" >&2; exit 1; }
done_already() { [ "$FORCE" = 0 ] && [ -e "$1" ]; }

step "Checking the tools"
need=()
for t in python3 gcc cmake ninja pkg-config git; do command -v $t >/dev/null || need+=("$t"); done
python3 -c 'import pefile, capstone' 2>/dev/null || need+=("python3-pefile python3-capstone")
echo 'int main(void){return 0;}' | gcc -m32 -x c - -o /dev/null 2>/dev/null || need+=("gcc-multilib")
PKG_CONFIG_PATH=/usr/lib/i386-linux-gnu/pkgconfig:/usr/lib32/pkgconfig pkg-config --exists sdl2 SDL2_ttf \
  || need+=("SDL2 and SDL2_ttf for i386")
if [ ${#need[@]} -gt 0 ]; then
  say "  Missing: ${need[*]}"
  say "  Debian, Ubuntu: sudo dpkg --add-architecture i386 && sudo apt update"
  say "                  sudo apt install gcc-multilib cmake ninja-build pkg-config git python3 python3-pefile python3-capstone \\"
  say "                       fonts-liberation libsdl2-dev:i386 libsdl2-ttf-dev:i386"
  say "  Fedora: sudo dnf install gcc cmake ninja-build git python3-pefile python3-capstone glibc-devel.i686 SDL2-devel.i686 SDL2_ttf-devel.i686"
  say "  Arch: sudo pacman -S gcc cmake ninja git python-pefile python-capstone lib32-sdl2 lib32-sdl2_ttf (multilib)"
  fail "install those, then run ./setup.sh again."
fi

# The toolkit: PCRECOMP, else ../pcrecomp (cloned there if it is missing).
PCRECOMP=${PCRECOMP:-$(cd .. && pwd)/pcrecomp}
if [ ! -d "$PCRECOMP/runtime/win32hle" ]; then
  say "  cloning pcrecomp into $PCRECOMP"
  git clone -q --depth 1 https://github.com/sp00nznet/pcrecomp "$PCRECOMP" || fail "could not clone pcrecomp into $PCRECOMP"
fi
grep -q u_LoadAcceleratorsA "$PCRECOMP/runtime/win32hle/user32.c" && grep -q RT_ACCELERATOR "$PCRECOMP/runtime/win32hle/user32.c" \
  || fail "$PCRECOMP is too old for Fury3 (no accelerator tables, pcrecomp#253): git -C $PCRECOMP pull"
export PCRECOMP
say "  pcrecomp: $PCRECOMP"

step "Finding Fury3"
is_f3() { [ -f "$1/FURY3.EXE" ] && { [ -f "$1/system/FURY3.POD" ] || [ -f "$1/SYSTEM/FURY3.POD" ] || [ -f "$1/FURY3.POD" ]; }; }
if ! is_f3 game || [ "$FORCE" = 1 ]; then
  found=$GAME_ARG
  if [ -z "$found" ] && [ "$YES" = 0 ]; then read -r -p "  Where is Fury3? The folder with FURY3.EXE: " found; fi
  [ -n "$found" ] && is_f3 "$found" || fail "no Fury3 there: ./setup.sh --game-dir DIR (the folder with FURY3.EXE and system/FURY3.POD)"
  ln -sfn "$(cd "$found" && pwd)" game
fi
say "  game -> $(readlink game || echo game)"

step "Cataloging FURY3.EXE (about a minute)"
done_already work/fury3.functions.json || python3 tools/catalog.py --force

step "Lifting (about a minute)"
done_already src/recomp/gen/recomp_dispatch.c || python3 run_lift.py | tail -3

step "Building (several minutes)"
sh ./build-linux.sh

cat > Fury3.sh <<EOF
#!/bin/sh
cd "$ROOT" && exec build-linux/fury3 --run "\$@"
EOF
chmod +x Fury3.sh
printf '\n\033[32mDone: ./Fury3.sh\033[0m\n'
