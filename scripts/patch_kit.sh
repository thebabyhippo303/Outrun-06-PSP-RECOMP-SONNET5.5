#!/usr/bin/env bash
# Make a private, patched copy of Nimbus Lifter Kit 07 under work/kit (the original is never modified).
# The patch lets the lifter treat a real code section that sits between import stubs (Sprani_Update, 0x08a019e0)
# as code. Only sections named .sceStub* are skipped as import stubs.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; cd "$ROOT"
SRC="${NIMBUS_LIFTER:-$(cat tools/lifter.path 2>/dev/null || echo "$HOME/nimbus-lifter-07")}"
[ -x "$SRC/nimbus-lift" ] || { echo "Nimbus Lifter Kit 07 not found; set NIMBUS_LIFTER" >&2; exit 1; }
[ -f work/kit/.patched ] && exit 0
rm -rf work/kit; mkdir -p work; cp -r "$SRC" work/kit
(cd work/kit && patch -p1 -s < "$ROOT/lifter/kit07-code-inside-stub-range.patch")
(cd work/kit && f=tools/nimbus-lifter-psp/image.py && h=$(sha256sum "$f" | cut -d' ' -f1) && \
  grep -v "  $f\$" SHA256SUMS > SHA256SUMS.new && printf '%s  %s\n' "$h" "$f" >> SHA256SUMS.new && mv SHA256SUMS.new SHA256SUMS)
touch work/kit/.patched
