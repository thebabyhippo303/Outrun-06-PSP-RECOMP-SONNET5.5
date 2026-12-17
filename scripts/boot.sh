#!/usr/bin/env bash
# Quick headless boot for bring-up: scripts/boot.sh NAME [FIELDS] [host args]  -> work/NAME.log
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; cd "$ROOT"
N=${1:?name}; F=${2:-600}; shift; [ $# -gt 0 ] && shift
ISO="${ISO:-$ROOT/work/disc.iso}"
mkdir -p work/ms-$N
timeout "${TMO:-120}" ./build/outrun_host --elf work/ULUS10064.elf --iso "$ISO" --memstick work/ms-$N --log work/$N.log --headless --frames "$F" "$@" >work/$N.out 2>&1
echo "exit=$?"; grep -a 'exit code=\|TRAP\|UNHANDLED\|FATAL\|fatal' work/$N.log | head -${SHOW:-15}; grep -a 'decoder:' work/$N.log | tail -1
