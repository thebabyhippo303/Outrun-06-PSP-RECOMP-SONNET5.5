#!/usr/bin/env bash
# Fetch and build the external tooling this port links against. Nothing game-derived is stored here.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TOOLS="${TOOLS_DIR:-$ROOT/tools}"
JOBS="${JOBS:-$(nproc)}"
mkdir -p "$TOOLS"

need() { command -v "$1" >/dev/null 2>&1 || { echo "missing required command: $1" >&2; exit 1; }; }
for c in git cmake make curl 7z python3 sha256sum patch; do need "$c"; done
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
  chmod +x "$LIFTER/nimbus-lift" "$LIFTER/nimbus-probe"
fi
# Kit 07 as published: ffe72fd fixes the README line of SHA256SUMS in adb48c0
# (same lifter code), so a fresh clone passes --verify.
KIT_REV=ffe72fd97f67071c48d61cb9f290bdc61df880c3
if [ -d "$LIFTER/.git" ] && [ "$(git -C "$LIFTER" rev-parse HEAD)" != "$KIT_REV" ]; then
  git -C "$LIFTER" fetch -q origin && git -C "$LIFTER" checkout -q --detach "$KIT_REV"
fi
"$LIFTER/nimbus-lift" --verify
realpath "$LIFTER" > "$TOOLS/lifter.path"
echo "== lifter: $LIFTER"

# 3. Use the tagged PSP renderer (astra-6.3 plus this port's DXT fix) unless the caller supplied a build.
EOP="${EOP_DIR:-}"
if [ -z "$EOP" ]; then
  EOP="$(cat "$TOOLS/eop.path" 2>/dev/null || true)"
  [ -n "$EOP" ] && [ -d "$EOP" ] || EOP="$TOOLS/eye-of-providence"
fi
if [ ! -d "$EOP" ]; then EOP_DIR="$EOP" "$ROOT/scripts/build_eop.sh"; fi
if [ -f "$EOP/include/providence/eop.h" ] && [ -f "$EOP/runtime/nimbus-psp-hle/src/ge/ge_decoder.c" ]; then
  echo "== eye of providence: $EOP (public repo checkout)"
  # The renderer library links tex_decode.c, so the port's DXT fix must be in the checkout.
  if ! cmp -s "$ROOT/host/eop/tex_decode.c" "$EOP/runtime/nimbus-psp-hle/src/ge/tex_decode.c"; then
    EOP_DIR="$EOP" "$ROOT/scripts/build_eop.sh"
  fi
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
