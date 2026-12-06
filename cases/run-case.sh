#!/bin/sh
# Run ONE refused/differing fixture on both sides and show the difference.
# usage: sh cases/run-case.sh dtest-005
set -u
n="${1:-}"
if [ -z "$n" ]; then echo "usage: sh cases/run-case.sh <fixture-without-.cs>"; exit 2; fi
cd "$(dirname "$0")/.." || exit 2
EXE="build/cache/hosted-mono/$n.exe"
MSCORLIB='C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
[ -f "$EXE" ] || { echo "no such fixture: $EXE"; exit 2; }
echo "=== WET: $n"
timeout 60 ./build/runmain.exe "$EXE" "$MSCORLIB" 2>&1 | head -40
echo "=== CLR: $n"
timeout 60 "./$EXE" 2>&1 | head -40
