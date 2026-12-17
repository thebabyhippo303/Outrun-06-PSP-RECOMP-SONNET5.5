#!/usr/bin/env bash
# Launch the port. Usage: scripts/run.sh /path/to/game.iso|.zip|.7z [extra host options]
set -euo pipefail
umask 077
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${WORK:-$ROOT/work}"
source_disc="${ISO:-}"
if [[ $# -gt 0 && $1 != --* ]]; then source_disc=$1; shift; fi
[ -n "$source_disc" ] || source_disc="$WORK/disc.iso"
BIN="$ROOT/build/outrun_host"
[ -x "$BIN" ] || { echo "Build the core first using scripts/build_all.sh or the launcher" >&2; exit 1; }
if [[ $# -eq 1 && $1 = --help ]]; then exec "$BIN" --help; fi
mkdir -p "$WORK"
ISO="$(python3 -IB "$ROOT/scripts/check_disc.py" --elf "$WORK/ULUS10064.elf" --prepare "$WORK" -- "$source_disc")"
exec "$BIN" \
  --elf "$WORK/ULUS10064.elf" \
  --iso "$ISO" \
  --memstick "$WORK/memstick" \
  --log "$WORK/run.log" \
  "$@"
