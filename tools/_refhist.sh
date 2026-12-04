#!/bin/sh
cd C:/Users/eman5/WuBu/repos/WET || exit 1
M="C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll"
: > C:/Users/eman5/AppData/Local/hermes/cache/scratch/refuse_hist.txt
for p in "$@"; do
  n=$(basename "$p" .cs)
  msg=$(./build/runmain.exe "build/cache/hosted-mono/$n.exe" "$M" 2>&1 | grep -a -m1 "REFUSED\|UNHANDLED" | tr '\r' ' ' | cut -c1-160)
  echo "$n|$msg" >> C:/Users/eman5/AppData/Local/hermes/cache/scratch/refuse_hist.txt
done
