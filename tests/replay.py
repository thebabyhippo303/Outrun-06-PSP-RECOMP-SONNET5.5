#!/usr/bin/env python3
"""Replay Chapter 1 from a blank, isolated memory stick. Requires a local build."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from routes import CONTINUE, FOREST, NEW, SWITCH


def run(iso, out, name, route, frames, shots, *args):
    log = out / f"{name}.log"
    directory = out / name
    env = dict(os.environ, OUTRUN_AUDIO_DEVICE="null")
    cmd = [ROOT / "scripts/run.sh", iso, "--headless", "--no-hud",
           "--memstick", out / "test", "--log", log, "--frames", str(frames),
           "--route", ";".join(route), "--shots", ",".join(map(str, shots)),
           "--shot-dir", directory, "--record-input", out / f"{name}.input", *args]
    print(f"Running {name} ({frames} display fields)", flush=True)
    subprocess.run(cmd, check=True, env=env)
    data = log.read_text(errors="replace")
    required = [f"exit code=0 fields={frames} ", "refused=0 ==",
                "unsupported=0 mem_faults=0 list_errors=0"]
    for part in required:
        if part not in data:
            raise SystemExit(f"Missing {part!r} in {log}")
    for key in shots:
        if not (directory / f"frame_{key:06d}.png").is_file():
            raise SystemExit(f"Missing capture at field {key}. See {log}")
    print("\n".join(data.splitlines()[-2:]))
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path)
    parser.add_argument("--saves-only", action="store_true")
    args = parser.parse_args()
    iso = args.iso.resolve()
    base = ROOT / "work"
    base.mkdir(exist_ok=True)
    out = Path(tempfile.mkdtemp(dir=base, prefix="replay-"))
    print("Local captures and logs in", out, flush=True)
    if args.saves_only:
        route, fields, shots = NEW, 2720, [1650, 2260, 2530]
    else:
        route, fields = SWITCH, 12800
        shots = [1650, 2260, 2530, 6980, 7230, 7770, 8290, 8500, 9020,
                 9820, 9970, 10040, 11080, 11150, 11220, 12270, 12430, 12570]
    run(iso, out, "story", route, fields, shots, "--nickname", "アストラ")
    slot = out / "test/memstick/SAVEDATA/ULUS10064DAT0/DATA.BIN"
    initial = slot.read_bytes()
    if len(initial) != 17408 or "アストラ".encode("utf-16le") not in initial:
        raise SystemExit("Unexpected save size or missing nickname")
    run(iso, out, "overwrite", NEW, 2720, [2530], "--nickname", "Astra")
    if slot.with_suffix(".BIN.bak").read_bytes() != initial:
        raise SystemExit("Previous slot did not survive the overwrite")
    before = slot.read_bytes()
    if len(before) != 17408 or "Astra".encode("utf-16le") not in before:
        raise SystemExit("Nickname missing after overwrite")
    data = run(iso, out, "continue", CONTINUE, 2780, [1900, 2700])
    if not re.search(r"op mode=4 .*result=00000000 size=17408", data) or slot.read_bytes() != before:
        raise SystemExit("Continue failed to load an intact slot")
    print("Save, overwrite, backup, reload and renderer counters passed.")
    print("Check the local images for gameplay and visual correctness.")


if __name__ == "__main__":
    main()
