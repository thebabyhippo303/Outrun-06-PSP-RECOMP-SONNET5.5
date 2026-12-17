#!/usr/bin/env bash
# Lift work/ULUS10064.elf with the seeds in lifter/seeds.tsv and compile it.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; cd "$ROOT"
LIFTER="${NIMBUS_LIFTER_PATCHED:-$ROOT/work/kit}"
scripts/patch_kit.sh
rm -rf lift.new
"$LIFTER/nimbus-lift" --profile lifter/profile.json --input work/ULUS10064.elf --out lift.new --units 64 2>&1 | tail -3
(cd lift.new/source && sha256sum --check --quiet --strict SOURCE-SHA256SUMS && make -s -j"${JOBS:-$(nproc)}" CC="${CC:-clang-20}")
rm -rf lift; mv lift.new lift
