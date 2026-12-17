#!/usr/bin/env bash
# Prepare the user's executable in an isolated temporary home, then lift it.
set -euo pipefail
umask 077
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
WORK="${WORK:-$ROOT/work}"
TOOLS="${TOOLS_DIR:-$ROOT/tools}"
ISO="$(realpath "${1:?usage: scripts/make_core.sh /path/to/game.iso [--force]}")"
CC="${CC:-clang-20}"
command -v "$CC" >/dev/null || CC=clang
JOBS="${JOBS:-6}"
mkdir -p "$WORK" "$ROOT/work"
WORK="$(realpath "$WORK")"
python3 -IB scripts/check_disc.py "$ISO"
LIFTER="${NIMBUS_LIFTER:-$(cat "$TOOLS/lifter.path" 2>/dev/null || true)}"
LIFTER="${LIFTER:-$HOME/nimbus-lifter-07}"
"$LIFTER/nimbus-lift" --verify
stage="$(mktemp -d "$ROOT/work/.build-XXXXXXXX")"
trap 'rm -rf -- "$stage"' EXIT
ELF="$WORK/ULUS10064.elf"
check_elf() {
  test -f "$1" && test "$(sha256sum < "$1" | cut -d' ' -f1)" = 698abb3c05808d7357515707420d1992c94e2ac8756d9edbc1295f85eedc5988
}
if ! check_elf "$ELF" || [ "${2:-}" = --force ]; then
  if [ -n "${OUTRUN_ELF:-}" ]; then
    candidate="$OUTRUN_ELF"
  else
    app="${PPSSPP:-$(cat "$TOOLS/ppsspp.path" 2>/dev/null || true)}"
    [ -x "$app" ] || { echo 'Run setup.sh or set PPSSPP to the extracted AppRun' >&2; exit 1; }
    app="$(realpath "$app")"
    7z x -so "$ISO" PSP_GAME/SYSDIR/EBOOT.BIN > "$stage/EBOOT.BIN"
    mkdir -p "$stage"/{home,config,data,cache,state,tmp}
    printf '%s\n' '[General]' 'DumpFileTypes = 1' 'CheckForNewVersion = False' 'FirstRun = False' '[Sound]' 'Enable = False' > "$stage/dump.ini"
    echo 'Preparing the executable locally with PPSSPP'
    status=0
    env HOME="$stage/home" XDG_CONFIG_HOME="$stage/config" XDG_DATA_HOME="$stage/data" XDG_CACHE_HOME="$stage/cache" \
        XDG_STATE_HOME="$stage/state" TMPDIR="$stage/tmp" SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
        LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=3 DISABLE_AUTO_UPDATES=1 \
        xvfb-run -a -s '-screen 0 960x544x24 -nolisten tcp' timeout -k 3 12 "$app" --windowed --graphics=software \
        --xres 480 --yres 272 --appendconfig="$stage/dump.ini" "$stage/EBOOT.BIN" > "$WORK/dump.log" 2>&1 || status=$?
    candidate="$(find "$stage/config" -name '*_EBOOT.BIN' -type f -size +1M -print -quit)"
    [ -n "$candidate" ] || { echo "No executable dumped (status $status). See $WORK/dump.log" >&2; exit 1; }
  fi
  check_elf "$candidate" || { echo 'Unsupported executable revision. Expected the Japanese ULUS-10064 release.' >&2; exit 1; }
  cp "$candidate" "$stage/ULUS10064.elf"
  mv -f -- "$stage/ULUS10064.elf" "$ELF"
fi
# This disc supplies a fixed-address ET_EXEC. No relocated PRX file is needed.
key="$(sha256sum < "$ELF" | cut -d' ' -f1)-$(sha256sum < "$LIFTER/SHA256SUMS" | cut -d' ' -f1)"
if [ "${2:-}" != --force ] && [ -f lift/source/lifted.o ] && [ "$(cat lift/.inputs 2>/dev/null || true)" = "$key" ]; then
  (cd lift/source && sha256sum --check --quiet --strict SOURCE-SHA256SUMS)
  echo 'Reusing verified local translation.'
  exit 0
fi
"$LIFTER/nimbus-lift" --target psp --input "$ELF" --out "$stage/lift" --units 64
(cd "$stage/lift/source" && sha256sum --check --quiet --strict SOURCE-SHA256SUMS && make -s -j"$JOBS" CC="$CC")
printf '%s\n' "$key" > "$stage/lift/.inputs"
if [ -e lift ]; then
  if [ ! -f lift/result.json ] || [ -L lift ]; then echo "Please move the unrecognized lift path before building." >&2; exit 1; fi
  mv lift "$stage/previous"
fi
mv "$stage/lift" lift || { test ! -d "$stage/previous" || mv "$stage/previous" lift; exit 1; }
echo 'Built lift/source/lifted.o'
