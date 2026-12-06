#!/bin/sh
# tools/vm.sh <name> <secs> [host args...]: copy the farm build to the test VM,
# run it there headless and muted under the machine's netlab lock
# (tools/vmrun.ps1), and fetch its log, shots and WAV into work/runs/.
#   VM=user@host tools/vm.sh boot 60 --watchdog 55 --shot 20 title.bmp
# A --shot or --wav file is a bare name: it lands in the VM's run folder and
# comes back. NETLAB (the recomp-netlab checkout), VM (ssh target, required),
# BOX (its netlab name), VMDIR, GAME (the game folder there) override.
set -e
name=$1 secs=$2; shift 2
NETLAB=${NETLAB:-/f/projects/tools/recomp-netlab}
VM=${VM:?set VM to the test VM, as user@host}
BOX=${BOX:-testbox3}
VMDIR=${VMDIR:-C:/netlab/fury3-run}
GAME=${GAME:-C:/netlab/fury3game}
EXE=${EXE:-build-farm-fury3/fury3.exe}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/work/runs; mkdir -p "$OUT"
args=
for a in "$@"; do
  case $a in *.bmp|*.wav) a="$(printf %s "$VMDIR" | tr / '\\')\\$a" ;; esac
  args="$args $a"
done
printf '%s\n' "$args" > "$OUT/$name.args"
timeout -k 5 120 scp -q "$ROOT/$EXE" "$ROOT/tools/vmrun.ps1" "$OUT/$name.args" "$VM:$VMDIR/"
NETLAB_LOCK_TIMEOUT=${LOCKWAIT:-240} timeout -k 10 $((secs + 60 + ${LOCKWAIT:-240})) "$NETLAB/netlab" lock "$BOX" -- \
  ssh "$VM" "powershell -NoProfile -ExecutionPolicy Bypass -File $VMDIR/vmrun.ps1 -Name $name -Secs $secs -Game $GAME -Exe $VMDIR/$(basename "$EXE")" \
  > "$OUT/$name.ssh.txt" 2>&1 || echo "[vm.sh] ssh/lock exit $?"
timeout -k 5 120 scp -q "$VM:$VMDIR/$name.log" "$VM:$VMDIR/$name.log.err" "$OUT/" || true
for a in "$@"; do
  case $a in *.bmp|*.wav) timeout -k 5 120 scp -q "$VM:$VMDIR/$a" "$OUT/" || echo "[vm.sh] no $a" ;; esac
done
