#!/usr/bin/env bash
# Verify the user's disc, relocate BOOT.BIN to the fixed-address executable the host loads, then lift it.
set -euo pipefail
umask 077
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
WORK="${WORK:-$ROOT/work}"
TOOLS="${TOOLS_DIR:-$ROOT/tools}"
ISO="$(realpath "${1:?usage: scripts/make_core.sh /path/to/game.iso [--force]}")"
CC="${CC:-clang-20}"
command -v "$CC" >/dev/null || CC=clang
mkdir -p "$WORK" "$ROOT/work"
WORK="$(realpath "$WORK")"
python3 -IB scripts/check_disc.py "$ISO"
LIFTER="${NIMBUS_LIFTER:-$(cat "$TOOLS/lifter.path" 2>/dev/null || true)}"
LIFTER="${LIFTER:-$HOME/nimbus-lifter-07}"
"$LIFTER/nimbus-lift" --verify
stage="$(mktemp -d "$ROOT/work/.build-XXXXXXXX")"
trap 'rm -rf -- "$stage"' EXIT
ELF="$WORK/ULUS10064.elf"
ELF_SHA=02c1c502c7e01819c248327c38a0cd29cdbebda8f9d7f250e2e853890e7e2aaa
check_elf() {
  test -f "$1" && test "$(sha256sum < "$1" | cut -d' ' -f1)" = "$ELF_SHA"
}
if ! check_elf "$ELF" || [ "${2:-}" = --force ]; then
  # BOOT.BIN is a plain relocatable PRX. The kit's own relocator places it at the fixed base 0x08804000.
  echo 'Relocating BOOT.BIN with the Nimbus Lifter kit'
  python3 -IB scripts/check_disc.py "$ISO" --extract-boot "$WORK/ULUS10064_BOOT.BIN" >/dev/null
  python3 -I "$LIFTER/tools/nimbus-lifter-psp/prx_reloc.py" "$WORK/ULUS10064_BOOT.BIN" "$stage/ULUS10064.elf" >/dev/null
  check_elf "$stage/ULUS10064.elf" || { echo 'Unsupported executable revision. Expected the US ULUS-10064 release.' >&2; exit 1; }
  mv -f -- "$stage/ULUS10064.elf" "$ELF"
fi
[ "$ELF" -ef work/ULUS10064.elf ] || ln -sf "$ELF" work/ULUS10064.elf
key="$(sha256sum < "$ELF" | cut -d' ' -f1)-$(sha256sum < "$LIFTER/SHA256SUMS" | cut -d' ' -f1)-$(cat lifter/profile.json lifter/seeds.tsv lifter/kit07-code-inside-stub-range.patch | sha256sum | cut -d' ' -f1)"
if [ "${2:-}" != --force ] && [ -f lift/source/lifted.o ] && [ "$(cat lift/.inputs 2>/dev/null || true)" = "$key" ]; then
  (cd lift/source && sha256sum --check --quiet --strict SOURCE-SHA256SUMS)
  echo 'Reusing verified local translation.'
  exit 0
fi
# relift.sh makes a patched private copy of the kit (work/kit), lifts the relocated ELF and compiles lift/source.
CC="$CC" JOBS="${JOBS:-$(nproc)}" NIMBUS_LIFTER="$LIFTER" scripts/relift.sh
printf '%s\n' "$key" > lift/.inputs
echo 'Built lift/source/lifted.o'
