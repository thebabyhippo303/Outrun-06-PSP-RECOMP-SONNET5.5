#!/usr/bin/env bash
# Clone Eye of Providence astra-6.3 from the public repository, apply this port's one renderer fix
# (host/eop/tex_decode.c: PSP DXT block layout) and build the renderer library.
#   output library: <repo>/build/renderer/base/native/sagas/libsagas_live_graphics.so
#   repo default:   $TOOLS/eye-of-providence (or EOP_DIR if already a checkout)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TOOLS="${TOOLS_DIR:-$ROOT/tools}"
JOBS="${JOBS:-4}"
PIN=482877e519db93cb70d52dd1969852e4a97da955
EOP="${EOP_DIR:-}"
if [ -z "$EOP" ]; then
  EOP="$(cat "$TOOLS/eop.path" 2>/dev/null || true)"
  [ -n "$EOP" ] && [ -d "$EOP" ] || EOP="$TOOLS/eye-of-providence"
fi
if [ ! -d "$EOP/runtime/nimbus-psp-hle/src/ge" ]; then
  if [ ! -d "$EOP/.git" ]; then
    echo "== cloning Eye of Providence (astra-6.3) from GitHub"
    mkdir -p "$(dirname "$EOP")"
    git clone --depth 1 --branch astra-6.3 https://github.com/thebabyhippo303/eye-of-providence.git "$EOP"
  fi
fi
[ -f "$EOP/runtime/nimbus-psp-hle/src/ge/ge_decoder.c" ] || { echo "Eye of Providence checkout incomplete at $EOP" >&2; exit 1; }
[ "$(git -C "$EOP" rev-parse HEAD 2>/dev/null || true)" = "$PIN" ] || {
  echo "Eye of Providence at $EOP is not the pinned astra-6.3 commit $PIN" >&2
  exit 1
}
# The renderer library links tex_decode.c too, so it needs the same DXT fix as the host.
FIX="$ROOT/host/eop/tex_decode.c"
TARGET="$EOP/runtime/nimbus-psp-hle/src/ge/tex_decode.c"
[ -f "$FIX" ] || { echo "Missing $FIX" >&2; exit 1; }
patched=0
if ! cmp -s "$FIX" "$TARGET"; then
  echo "== applying the PSP DXT block-layout fix to $TARGET"
  cp "$FIX" "$TARGET"
  patched=1
fi

DEPS="${EOP_DEPS:-$EOP/.eop-deps}"
CACHE="${EOP_CACHE:-$EOP/.eop-cache}"
WORK="${EOP_WORK:-$EOP/.eop-work}"
LIB="$EOP/build/renderer/base/native/sagas/libsagas_live_graphics.so"

if [ ! -f "$LIB" ] || [ "$patched" = 1 ]; then
  export CC="${CC:-clang-20}" CXX="${CXX:-clang++-20}"
  if [ ! -f "$DEPS/.eop-bootstrap.json" ] && [ ! -d "$DEPS/renderer" ] && [ ! -d "$DEPS/dav1d" ]; then
    echo "== bootstrapping Eye of Providence dependencies (dawn, dav1d) into $DEPS"
    (cd "$EOP" && python3 -IB tools/bootstrap.py --cache "$CACHE" --prefix "$DEPS" --work-dir "$WORK" --jobs "$JOBS")
    (cd "$EOP" && python3 -IB tools/bootstrap.py --prefix "$DEPS" --verify)
  fi
  echo "== configuring and building libsagas_live_graphics.so"
  cmake -S "$EOP" -B "$EOP/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DEOP_DEPENDENCIES="$DEPS"
  cmake --build "$EOP/build" --target sagas_live_graphics --parallel "$JOBS"
fi
[ -f "$LIB" ] || { echo "build finished but $LIB is missing" >&2; exit 1; }
echo "built: $LIB"
