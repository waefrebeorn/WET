#!/bin/sh
# Run EVERY case module on both sides and write cases/STATUS.txt.
# The verdict is computed from the WHOLE output, not the first line: several fixtures print correct
# lines first and only then diverge or refuse, which a first-line comparison calls SAME
# (measured: test-async-55, gtest-iter-14, test-437, test-async-02 all looked SAME that way).
# usage: sh cases/run-all.sh
cd "$(dirname "$0")/.." || exit 2
MSCORLIB='C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
OUT=cases/STATUS.txt
: > "$OUT"
printf '%-26s %-9s %s\n' fixture verdict detail > "$OUT"
for d in cases/M-*/*/; do
  n=$(basename "$d")
  EXE="build/cache/hosted-mono/$n.exe"
  [ -f "$EXE" ] || { printf '%-26s %-9s %s\n' "$n" "NOEXE" "-" >> "$OUT"; continue; }
  wet=$(timeout 90 ./build/runmain.exe "$EXE" "$MSCORLIB" 2>&1)
  clr=$(timeout 90 "./$EXE" 2>&1)
  if printf '%s\n' "$wet" | grep -q 'REFUSED:'; then
    v=REFUSED; det=$(printf '%s\n' "$wet" | grep -m1 'REFUSED:')
  elif printf '%s\n' "$wet" | grep -q 'UNHANDLED:'; then
    v=UNHANDLED; det=$(printf '%s\n' "$wet" | grep -m1 'UNHANDLED:')
  elif [ "$wet" = "$clr" ]; then
    v=SAME; det="-"
  else
    v=DIFFER
    clrfile=$(mktemp)
    printf '%s\n' "$clr" > "$clrfile"
    det=$(printf '%s\n' "$wet" | diff - "$clrfile" 2>/dev/null | grep -m1 '^[<>]')
    rm -f "$clrfile"
    [ -z "$det" ] && det=$(printf '%s\n' "$wet" | head -1)
  fi
  printf '%-26s %-9s %s\n' "$n" "$v" "$(printf '%s' "$det" | cut -c1-100)" >> "$OUT"
done
cat "$OUT"
