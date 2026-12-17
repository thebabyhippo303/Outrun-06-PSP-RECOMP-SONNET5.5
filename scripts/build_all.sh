#!/usr/bin/env bash
# Build everything from your own disc: scripts/build_all.sh /path/to/game.iso|.zip|.7z [--force]
# (the archive may be a ZIP or 7z holding the one ISO; it is verified and staged as work/disc.iso).
set -euo pipefail
umask 077
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export WORK="${WORK:-$ROOT/work}"
mkdir -p "$WORK"
WORK="$(realpath "$WORK")"
ISO="$(python3 -IB "$ROOT/scripts/check_disc.py" --prepare "$WORK" -- "${1:?usage: scripts/build_all.sh /path/to/game.iso|.zip|.7z [--force]}")"
cd "$ROOT"
scripts/setup.sh "${2:-}"
scripts/make_core.sh "$ISO" "${2:-}"
scripts/build_host.sh
echo 'Build complete. Use scripts/launcher.sh or scripts/run.sh /path/to/game.iso'
