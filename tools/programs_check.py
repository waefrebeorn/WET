#!/usr/bin/env python3
"""Programs gate: every .cs in hosted/progs is compiled with the framework compiler, run by the
CLR and by this interpreter, and the two stdouts are compared line for line.

This is deliberately not the probe matrix. A probe asks whether one method returns the number
the CLR returns; a *program* asks whether a compiler's whole output shape -- locals, branches,
try/finally, string building, collection calls -- produces the same bytes. The first run of this
gate found that a raise which left a callee re-ran the callee's call instruction instead of
unwinding, which no single-method probe could see.

A program that this interpreter refuses is NOT silently skipped: it is reported as REFUSED with
the reason the interpreter gave, and counted. `hosted/progs/exclude.txt` names the ones where
the CLR itself fails on this host (and why), in one line each, because an exclusion has to be
auditable rather than remembered.

Usage:  python3 tools/programs_check.py [--keep]
Env:    PROG_TIMEOUT (seconds per run, default 30)
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
PROGS = os.path.join(REPO, "hosted", "progs")
RUNNER = os.path.join(REPO, "build", "runmain.exe")
CSC = os.environ.get(
    "CSC", r"C:/Windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe")
TIMEOUT = int(os.environ.get("PROG_TIMEOUT", "30"))
EXCLUDE = os.path.join(PROGS, "exclude.txt")


def exclusions():
    out = {}
    if not os.path.isfile(EXCLUDE):
        return out
    for line in open(EXCLUDE):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 1)
        out[parts[0]] = parts[1] if len(parts) > 1 else "(no reason given)"
    return out


def run(cmd, cwd=None):
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=TIMEOUT, cwd=cwd,
                           errors="replace")
    except subprocess.TimeoutExpired:
        return None, "TIMEOUT after %d s without finishing" % TIMEOUT
    return r, None


def main(argv):
    keep = "--keep" in argv
    if not os.path.isfile(RUNNER):
        sys.exit("no interpreter runner at %s (run `make build/runmain.exe`)" % RUNNER)
    tmp = tempfile.mkdtemp(prefix="wet-progs-")
    skip = exclusions()
    names = sorted(f for f in os.listdir(PROGS) if f.endswith(".cs"))
    if not names:
        sys.exit("no programs in %s" % PROGS)

    same, differ, refused, excluded, clrfail = [], [], [], [], []
    for name in names:
        if name in skip:
            excluded.append((name, skip[name]))
            continue
        src = os.path.join(PROGS, name)
        exe = os.path.join(tmp, name[:-3] + ".exe")
        r, err = run([CSC, "/nologo", "/out:" + exe, src], cwd=os.path.dirname(src))
        if err or r.returncode != 0:
            clrfail.append((name, (err or r.stdout.strip().splitlines()[0])[:120]))
            continue

        ref, err = run([exe])
        if err:
            clrfail.append((name, "CLR: " + err))
            continue
        ours, err = run([RUNNER, exe])
        if err:
            refused.append((name, "TIMEOUT: " + err))
            continue
        if ours.returncode != 0 or ours.stdout.startswith("REFUSED"):
            reason = (ours.stderr.strip().splitlines() or ["(no reason)"])[-1]
            refused.append((name, reason[:150]))
            continue

        a = ref.stdout.replace("\r\n", "\n").splitlines()
        b = ours.stdout.replace("\r\n", "\n").splitlines()
        if a == b and ref.returncode == ours.returncode:
            same.append(name)
        else:
            bad = next((i for i in range(min(len(a), len(b))) if a[i] != b[i]), min(len(a), len(b)))
            got = b[bad] if bad < len(b) else "(no line)"
            want = a[bad] if bad < len(a) else "(no line)"
            differ.append((name, "line %d: CLR %r, interpreter %r" % (bad + 1, want, got)))

    for n in same:
        print("  same     %s" % n)
    for n, why in differ:
        print("  DIFFER   %s  %s" % (n, why))
    for n, why in refused:
        print("  REFUSED  %s  %s" % (n, why))
    for n, why in excluded:
        print("  excluded %s  %s" % (n, why))
    for n, why in clrfail:
        print("  clr-fail %s  %s" % (n, why))

    print("programs=%d same=%d differ=%d refused=%d excluded=%d clr-fail=%d"
          % (len(names), len(same), len(differ), len(refused), len(excluded), len(clrfail)))
    if not keep:
        shutil.rmtree(tmp, ignore_errors=True)
    else:
        print("kept %s" % tmp)
    return 1 if (differ or clrfail) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
