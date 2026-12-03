#!/bin/sh
# Sweep the corpus and record WHICH COMMIT was swept, in the output itself.
# Two sweeps in a row priced a binary one commit stale because the number was read without
# the commit beside it; a measurement without its provenance is a rumour.
set -e
cd "$(dirname "$0")/../.." 2>/dev/null || true
mkdir -p build/cache
out="$HOME/AppData/Local/hermes/cache/scratch/mg$(date +%H%M%S).txt"
{
  echo "# swept commit: $(git rev-parse --short HEAD) $(git log -1 --format=%s | cut -c1-60)"
  echo "# swept at: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
} > "$out"
rm -f build/runmain.snap.exe
WET_CORPUS=hosted/mono WET_GATE_VERBOSE=1 ./build/gate.exe programs >> "$out" 2>&1
grep -a "programs=" "$out" | tail -1
echo "$out"
