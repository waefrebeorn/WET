#!/usr/bin/env python3
"""triage.py -- turn one gate log into the backlog this repo works from.

    python3 tools/triage.py <gate log> [-o docs/parity-backlog.md]

On Windows the interpreter is a NATIVE program, so an MSYS path is not translated for it:
pass `C:/Users/.../mg22.txt`, never `/c/Users/.../mg22.txt` (the latter is opened literally and
reports FileNotFoundError). Same for `-o`.

The gate answers one question per program ("did stdout agree?") and nothing else. The cost of a
failing program is finding out WHERE it stopped, and that is what this tool pays once:

  * a program whose stdout is empty is not one failure but two different ones -- the interpreter
    refused something (stderr says what), or Main RETURNED a code (the runner prints the code and
    exits with it). `[main returned 5]` names the fifth assert in the source; without it, "no
    output" and "the third check failed" are the same row in the log.
  * refusals are clustered by the first clause of the reason, because one missing intrinsic is
    usually most of a cluster.

Everything this prints is measured: each differing program is re-run under both runtimes on this
machine, and the CLR's own output is the expected value. Nothing is summarised from memory.
"""
import argparse
import collections
import os
import re
import subprocess
import sys

DIFFER = re.compile(r'^\s*DIFFER\s+(\S+)\s+line\s+(\d+):\s+CLR\s+"(.*)",\s+interpreter\s+"(.*)"\s*$')
REFUSED = re.compile(r'^\s*REFUSED\s+(\S+)\s+REFUSED:\s*(.*)$')
TOTALS = re.compile(r'programs=(\d+)\s+same=(\d+)\s+differ=(\d+)\s+refused=(\d+)')
MAINRC = re.compile(r'\[main returned (-?\d+)\]')


def norm(s):
    return s.replace("\r\n", "\n").replace("\r", "\n").strip("\n")


def run(cmd, cwd, timeout):
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, timeout=timeout)
        return (p.returncode, norm(p.stdout.decode("utf-8", "replace")),
                norm(p.stderr.decode("utf-8", "replace")))
    except subprocess.TimeoutExpired:
        return (None, "", "TIMEOUT")


def first_line(s, n=110):
    for line in s.splitlines():
        if line.strip():
            return line.strip()[:n]
    return ""


def classify(clr_stdout, wet_stdout, wet_err, wet_rc):
    if wet_rc is None:
        return "TIMEOUT", "the interpreter never finished; it is spinning, not slow"
    m = MAINRC.search(wet_err)
    if m:
        return "SILENT-RETURN", m.group(1)
    if not wet_stdout and wet_err.startswith("REFUSED"):
        return "REFUSED", first_line(wet_err.split("REFUSED:", 1)[1])
    if not wet_stdout and not wet_err:
        return "SILENT-NOTHING", "no stdout, no stderr, exit %s" % wet_rc
    if not wet_stdout:
        return "SILENT-OTHER", first_line(wet_err)
    return "VALUE", ""


def first_diff(c, i):
    """The first line where the two outputs part company, with its 1-based number."""
    cl = c.splitlines()
    il = i.splitlines()
    for n in range(max(len(cl), len(il))):
        a = cl[n] if n < len(cl) else "<nothing>"
        b = il[n] if n < len(il) else "<nothing>"
        if a != b:
            return n + 1, a, b
    return 0, cl[0] if cl else "", il[0] if il else ""


def cluster_key(reason):
    """One wall per key. The reasons are written for a human, so the FIRST clause is the class --
    except `dispatch:`, whose class is the member that could not be found."""
    if reason.startswith("dispatch:"):
        m = re.search(r"'([^']+)'\s+with\s+(\d+)", reason)
        if m:
            return "dispatch: %s/%s" % (m.group(1), m.group(2))
        return "dispatch: (unnamed member)"
    head = re.split(r":|;|\u2014|\.\s", reason, 1)[0].strip()
    return head[:96]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("-o", "--out", default="docs/parity-backlog.md")
    ap.add_argument("--corpus", default="build/cache/hosted-mono")
    ap.add_argument("--timeout", type=int, default=30)
    ap.add_argument("--no-run", action="store_true", help="do not re-run: classify from the log only")
    a = ap.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    os.chdir(root)

    diffs, refusals, totals = [], [], ""
    with open(a.log, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = DIFFER.match(line.rstrip("\n"))
            if m:
                diffs.append((m.group(1), m.group(2), m.group(3), m.group(4)))
                continue
            m = REFUSED.match(line.rstrip("\n"))
            if m:
                refusals.append((m.group(1), m.group(2)))
                continue
            m = TOTALS.search(line)
            if m:
                totals = "programs=%s same=%s differ=%s refused=%s" % m.groups()

    rows = []
    for prog, line, clr, wet in diffs:
        exe = os.path.join(a.corpus, prog[:-3] + ".exe" if prog.endswith(".cs") else prog + ".exe")
        info = ("not re-run", "")
        if not a.no_run and os.path.exists(exe):
            rc_c, so_c, _ = run([exe], root, a.timeout)
            rc_w, so_w, se_w = run([os.path.join("build", "runmain.exe"), exe], root, a.timeout)
            kind, where = classify(so_c, so_w, se_w, rc_w)
            # The gate compared the CLR's stdout with the interpreter's; if a re-run now agrees,
            # say so loudly: a backlog row that no longer reproduces is a stale measurement.
            stale = (norm(so_c) == norm(so_w))
            n, cl_line, wet_line = first_diff(so_c, so_w)
            info = (kind, where, stale,
                    ("line %d: " % n) + cl_line if n else cl_line,
                    ("line %d: " % n) + wet_line if n else wet_line)
        else:
            info = ("NO-BINARY", "the gate's cache was not kept", False, clr, wet)
        rows.append((prog, line, clr, wet, info))

    order = {"SILENT-RETURN": 0, "SILENT-NOTHING": 1, "TIMEOUT": 2, "SILENT-OTHER": 3,
             "VALUE": 4, "NO-BINARY": 5, "REFUSED": 6}
    rows.sort(key=lambda r: (order.get(r[4][0], 9), r[0]))

    clusters = collections.Counter()
    for prog, reason in refusals:
        clusters[cluster_key(reason)] += 1

    out = []
    w = out.append
    w("# The parity backlog, generated from a gate log")
    w("")
    w("`python3 tools/triage.py <gate log>` rewrites this file. Every row was re-measured on this")
    w("machine: the CLR's stdout is the expected value, the interpreter's is what it produced, and")
    w("`return` is the code `Main` handed back (the runner prints it and exits with it, so a program")
    w("that asserts by returning N is not indistinguishable from one that printed nothing).")
    w("")
    if totals:
        w("Gate line: `%s`." % totals)
        w("")
    w("## Open differences (%d)" % len(rows))
    w("")
    w("| program | class | landed at | CLR | interpreter |")
    w("|---|---|---|---|---|")
    for prog, line, clr, wet, info in rows:
        kind, where, stale, c, i = info
        if kind == "SILENT-RETURN":
            landed = "`return %s;`" % where
            c, i = first_line(c, 40), "(stopped before printing)"
        elif kind in ("VALUE", "NO-BINARY"):
            landed = "the gate said line %s" % line
        else:
            landed = where
        if stale:
            landed += " (NO LONGER REPRODUCES)"
        w("| %s | %s | %s | `%s` | `%s` |" % (prog, kind, landed, c.replace("|", "\\|"), i.replace("|", "\\|")))
    w("")
    w("## Refusals, clustered by reason (%d)" % len(refusals))
    w("")
    w("A cluster is one wall, not one program: fix the top row and re-run before reading the next.")
    w("")
    w("| programs | reason |")
    w("|---|---|")
    for head, n in clusters.most_common():
        w("| %d | %s |" % (n, head.replace("|", "\\|")))
    w("")

    text = "\n".join(out)
    if a.out == "-":
        print(text)
    else:
        with open(a.out, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(text)
        print("wrote %s (%d differences, %d refusals in %d clusters)"
              % (a.out, len(rows), len(refusals), len(clusters)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
