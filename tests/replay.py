#!/usr/bin/env python3
"""Headless boot smoke test from a blank, isolated memory stick. Requires a local build."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from routes import TITLE


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path)
    parser.add_argument("--frames", type=int, default=3000, help="display fields to run")
    parser.add_argument("--shots", default="", help="comma-separated fields to capture as PNG")
    args = parser.parse_args()
    base = ROOT / "work"
    base.mkdir(exist_ok=True)
    out = Path(tempfile.mkdtemp(dir=base, prefix="replay-"))
    log = out / "run.log"
    print("Local logs and captures in", out, flush=True)
    cmd = [ROOT / "scripts/run.sh", args.iso.resolve(), "--headless", "--no-hud",
           "--memstick", out / "test", "--log", log, "--frames", str(args.frames),
           "--route", ";".join(TITLE)]
    if args.shots:
        cmd += ["--shots", args.shots, "--shot-dir", out / "shots"]
    subprocess.run(cmd, check=True, env=dict(os.environ, OUTRUN_AUDIO_DEVICE="null"))
    data = log.read_text(errors="replace")
    for part in (f"exit code=0 fields={args.frames} ", "refused=0 ==",
                 "unsupported=0 mem_faults=0 list_errors=0"):
        if part not in data:
            raise SystemExit(f"Missing {part!r} in {log}")
    print("\n".join(data.splitlines()[-2:]))
    save = out / "test/memstick/SAVEDATA/ULUS100640000"
    print("Save slot directory:", "present" if save.is_dir() else "not created in this run")
    print("Boot counters passed. Check any captured images for visual correctness.")


if __name__ == "__main__":
    main()
