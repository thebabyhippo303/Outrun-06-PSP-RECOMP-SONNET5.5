#!/usr/bin/env bash
set -euo pipefail
umask 077
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export WORK="${WORK:-$ROOT/work}"
mkdir -p "$WORK"
WORK="$(realpath "$WORK")"
ISO="$(python3 -IB "$ROOT/scripts/check_disc.py" --prepare "$WORK" -- "${1:?usage: scripts/build_all.sh /path/to/game.iso [--force]}")"
cd "$ROOT"
scripts/setup.sh "${2:-}"
scripts/make_core.sh "$ISO" "${2:-}"
scripts/build_host.sh
echo 'Build complete. Use scripts/launcher.sh or scripts/run.sh /path/to/game.iso'
