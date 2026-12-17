#!/usr/bin/env bash
# Fetch and build the external tooling this port links against. Nothing game-derived is stored here.
# Use PPSSPP only for local executable preparation.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TOOLS="${TOOLS_DIR:-$ROOT/tools}"
JOBS="${JOBS:-$(nproc)}"
mkdir -p "$TOOLS"

need() { command -v "$1" >/dev/null 2>&1 || { echo "missing required command: $1" >&2; exit 1; }; }
for c in git cmake make curl 7z python3 sha256sum; do need "$c"; done
if ! command -v clang-20 >/dev/null 2>&1 && ! command -v clang >/dev/null 2>&1; then
  echo "missing clang (clang-20 recommended)" >&2; exit 1
fi

# 1. hashi-lib (PSP I/O: ISO/CSO disc reader and host file system) - https://github.com/thebabyhippo303/hashi-lib
HASHI="${HASHI_LIB:-$TOOLS/hashi-lib}"
if [ ! -d "$HASHI/.git" ]; then
  echo "== cloning hashi-lib"
  git clone https://github.com/thebabyhippo303/hashi-lib.git "$HASHI"
  git -C "$HASHI" checkout --detach 7a2ee66aabcb1857e656ccbad5ac2f5701ded2de
fi
if [ ! -f "$HASHI/build/components/psp-io/libhashi_psp_io.a" ] || [ ! -f "$HASHI/build/components/psp-cso/libhashi_psp_cso.a" ]; then
  echo "== building hashi-lib"
  cmake -S "$HASHI" -B "$HASHI/build" -DHASHI_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Release >/dev/null
  cmake --build "$HASHI/build" -j"$JOBS" >/dev/null
fi

# Standalone PPSSPP is only used to prepare a local executable. A user can
# supply an existing ELF instead. The AppImage is verified before extraction.
WORK="${WORK:-$ROOT/work}"
if [ -z "${OUTRUN_ELF:-}" ] && { [ ! -s "$WORK/ULUS10064.elf" ] || [ "${1:-}" = --force ]; }; then
  for c in xvfb-run xauth timeout; do need "$c"; done
  if [ -z "${PPSSPP:-}" ]; then
    PPSSPP="$TOOLS/ppsspp/squashfs-root/AppRun"
    if [ ! -x "$PPSSPP" ]; then
      mkdir -p "$TOOLS/ppsspp"
      (
        cd "$TOOLS/ppsspp"
        curl -fL --retry 2 -o PPSSPP.AppImage https://github.com/hrydgard/ppsspp/releases/download/v2.0.1/PPSSPP-v2.0.1-anylinux-x86_64.AppImage
        printf '%s  %s\n' 410bb04b598ff084a469d9cd77885c1c03f190510e9b6875e6a4d9fecc534a78 PPSSPP.AppImage | sha256sum -c
        chmod +x PPSSPP.AppImage
        ./PPSSPP.AppImage --appimage-extract > /dev/null
      )
    fi
  fi
  test -x "$PPSSPP"
  realpath "$PPSSPP" > "$TOOLS/ppsspp.path"
fi

# 2. Nimbus Lifter Kit 07 (official tooling, not bundled) - point NIMBUS_LIFTER at your kit checkout
LIFTER="${NIMBUS_LIFTER:-}"
if [ -z "$LIFTER" ]; then
  for cand in "$TOOLS/nimbus-lifter-07" "$HOME/nimbus-lifter-07"; do
    if [ -x "$cand/nimbus-lift" ]; then LIFTER="$cand"; break; fi
  done
fi
if [ ! -x "$LIFTER/nimbus-lift" ]; then
  if [ -n "$LIFTER" ]; then echo 'NIMBUS_LIFTER is not executable' >&2; exit 1; fi
  LIFTER="$TOOLS/nimbus-lifter-07"
  git clone https://github.com/thebabyhippo303/Nimbus-Lifter.git "$LIFTER"
  git -C "$LIFTER" checkout --detach adb48c039193a2c6a28f7df4abcf53e9278c8f44
  chmod +x "$LIFTER/nimbus-lift" "$LIFTER/nimbus-probe"
fi
"$LIFTER/nimbus-lift" --verify
realpath "$LIFTER" > "$TOOLS/lifter.path"
echo "== lifter: $LIFTER"

# 3. Use the tagged PSP renderer unless the caller supplied a build.
EOP="${EOP_DIR:-$TOOLS/eye-of-providence}"
if [ ! -d "$EOP" ]; then EOP_DIR="$EOP" "$ROOT/scripts/build_eop.sh"; fi
if [ -f "$EOP/include/providence/eop.h" ] && [ -f "$EOP/runtime/nimbus-psp-hle/src/ge/ge_decoder.c" ]; then
  echo "== eye of providence: $EOP (public repo checkout)"
  if [ ! -f "$EOP/build/renderer/base/native/sagas/libsagas_live_graphics.so" ] && [ ! -f "$EOP/install/lib/libsagas_live_graphics.so" ]; then
    EOP_DIR="$EOP" "$ROOT/scripts/build_eop.sh"
  fi
elif [ -f "$EOP/linux/lib/libsagas_live_graphics.so" ] && [ -f "$EOP/source/runtime/nimbus-psp-hle/src/ge/ge_decoder.c" ]; then
  echo "== eye of providence: $EOP (release tree layout)"
else
  echo "Eye of Providence tree at $EOP has an unknown layout" >&2; exit 1
fi
if ! grep -qs NGE_HAS_REPEAT_DISPLAY "$EOP/runtime/nimbus-psp-hle/include/nimbus_ge_decoder.h"; then
  echo 'Using a compatibility renderer. For PSP readback improvements use EOP tag astra-6.3.'
fi
realpath "$EOP" > "$TOOLS/eop.path"
echo "setup ok"
