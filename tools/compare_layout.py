#!/usr/bin/env python3
"""compare_layout.py -- compare wet_clilayout's sizes against the CLR's.

usage: compare_layout.py ours.tsv clr.tsv

Both files are `Full.Type.Name<TAB>size`. Only types present in both are compared; a type the
CLR refuses (or that has a bool/char field, where Marshal.SizeOf answers a different question)
is simply absent from one side. Exit code is the number of mismatches, capped at 100.
"""
import sys


def load(path):
    out = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if "\t" not in line:
                continue
            name, _, size = line.rpartition("\t")
            try:
                out[name] = int(size)
            except ValueError:
                continue
    return out


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    ours, clr = load(argv[1]), load(argv[2])
    common = sorted(set(ours) & set(clr))
    bad = [(n, ours[n], clr[n]) for n in common if ours[n] != clr[n]]
    print(f"ours={len(ours)} clr={len(clr)} compared={len(common)} "
          f"match={len(common) - len(bad)} mismatch={len(bad)}")
    for n, a, b in bad[:25]:
        print(f"  {n}: ours {a}, clr {b}")
    if not common:
        print("  nothing compared: the two files name no type in common")
        return 1
    return min(len(bad), 100)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
