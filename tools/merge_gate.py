#!/usr/bin/env python3
"""Merge sharded gate logs (build/gate-s*.log) into one tally.

Each shard prints detail lines (DIFFER/REFUSED/excluded/clr-fail) and one
`programs=...` summary line counting its slice. The merged summary sums the
counters; the detail lines are concatenated and sorted by program name.
Exits nonzero iff differ+refused > 0, mirroring the serial gate's refusal
to pass a corpus with open failures.
"""
import glob
import re
import sys

FIELDS = ["programs", "same", "differ", "refused", "excluded", "clr-fail", "compiled", "reused"]
tot = {f: 0 for f in FIELDS}
details = []
for path in sorted(glob.glob("build/gate-s*.log")):
    for line in open(path, encoding="utf-8", errors="replace"):
        line = line.rstrip("\n")
        m = re.match(r"programs=(\d+) same=(\d+) differ=(\d+) refused=(\d+) excluded=(\d+) clr-fail=(\d+)"
                     r"\s+\(compiled=(\d+) reused=(\d+), of (\d+)\)", line)
        if m:
            for f, v in zip(FIELDS, m.groups()[:8]):
                tot[f] += int(v)
            continue
        if line.startswith("  DIFFER") or line.startswith("  REFUSED") or \
           line.startswith("  excluded") or line.startswith("  clr-fail"):
            details.append(line)
details.sort(key=lambda s: s.split()[1] if len(s.split()) > 1 else s)
for d in details:
    print(d)
print("programs={programs} same={same} differ={differ} refused={refused} excluded={excluded} "
      "clr-fail={clr-fail}  (compiled={compiled} reused={reused}, of {programs})".format(**tot))
sys.exit(1 if tot["differ"] + tot["refused"] > 0 else 0)
