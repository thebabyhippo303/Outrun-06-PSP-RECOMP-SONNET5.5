#!/usr/bin/env python3
"""Append runtime NO_ENTRY traps from host logs to lifter/seeds.tsv (the relift loop).
usage: tools/seeds_from_log.py lifter/seeds.tsv work/boot.log [...]   exit 0 = new seeds added, 1 = none."""
import re, sys
TRAP = re.compile(r"\[TRAP\] kind=5 pc=([0-9a-f]{8}) word=([0-9a-f]{8}) ra=([0-9a-f]{8})")
seeds = sys.argv[1]
have = set()
try:
    for l in open(seeds):
        f = l.split("\t")
        if not l.startswith("#") and len(f) > 1: have.add(f[0].lower())
except FileNotFoundError:
    open(seeds, "w").write("# address\tregion\tkind\tnote\n")
new = []
for log in sys.argv[2:]:
    for l in open(log, errors="replace"):
        m = TRAP.search(l)
        if m and m.group(1) not in have:
            have.add(m.group(1)); new.append((m.group(1), m.group(3)))
with open(seeds, "a") as o:
    for pc, ra in new: o.write("%s\tmain\thost-missing-entry\tcaller ra %s\n" % (pc, ra))
print("added %d seeds" % len(new), [a for a, _ in new])
sys.exit(0 if new else 1)
