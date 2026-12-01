#!/usr/bin/env python3
"""probe_matrix.py -- the differential gate: every fixture probe, CLR vs interpreter.

Expected values are never written down. For each probe in the manifest this asks the CLR
(via Reflection on the same assembly) and the interpreter (tools/probe_run) for the same
method, then compares the two numbers.

    python3 tools/probe_matrix.py                     # build/objmodel.dll
    python3 tools/probe_matrix.py path/to/fixture.dll

Exit code is the number of probes that disagree, capped at 100.
"""
import importlib.util
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
MANIFEST = os.path.join(REPO, "hosted", "fixtures", "probes.txt")
# Probes whose disagreement is a KNOWN, stated gap rather than a regression. They are still
# run and still printed, but they do not make the gate red: a gate that is always red gets
# ignored, and a probe deleted to make the gate green hides the gap instead of naming it.
KNOWN = os.path.join(REPO, "hosted", "fixtures", "known-gaps.txt")
MSLIB = "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll"

CLR_PS = r"""
param([string]$Assembly, [string]$Manifest)
$a = [Reflection.Assembly]::LoadFrom($Assembly)
foreach ($line in Get-Content $Manifest) {
    if ($line -match '^\s*#' -or $line.Trim() -eq '') { continue }
    $parts = $line.Trim() -split '\s+'
    if ($parts.Count -lt 3) { continue }
    $t = $a.GetType($parts[1])
    if ($null -eq $t) { "$($parts[1]).$($parts[2])=ERR:no such type"; continue }
    $mi = $t.GetMethod($parts[2])
    if ($null -eq $mi) { "$($parts[1]).$($parts[2])=ERR:no such method"; continue }
    try { "$($parts[1]).$($parts[2])=$($mi.Invoke($null, @()))" }
    catch { "$($parts[1]).$($parts[2])=ERR:$($_.Exception.InnerException.Message)" }
}
"""


# A matrix that can hang is worse than one that fails: an interpreter defect that loops used to
# stall this whole run with no output at all (FormatProbe, before it was implemented), and the
# probe that hung could not even be named. Each side now gets a wall clock, and a timeout is
# reported per probe like any other difference.
PROBE_TIMEOUT = int(os.environ.get("PROBE_TIMEOUT", "60"))


def run(cmd, **kw):
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=PROBE_TIMEOUT * 4, **kw)
    except subprocess.TimeoutExpired:
        sys.exit("timed out after %d s: %s" % (PROBE_TIMEOUT * 4, " ".join(cmd)))
    if r.returncode not in (0, 1):
        sys.exit("command failed (%d): %s\n%s" % (r.returncode, " ".join(cmd), r.stderr[-2000:]))
    return r.stdout


def parse(text):
    out = {}
    for line in text.splitlines():
        line = line.strip()
        if "=" not in line:
            continue
        k, _, v = line.partition("=")
        out[k] = v
    return out


def main(argv):
    fixture = argv[1] if len(argv) > 1 else os.path.join(REPO, "build", "objmodel.dll")
    if not os.path.isfile(fixture):
        sys.exit("no fixture at %s (run `make fixture`)" % fixture)

    runner = os.path.join(REPO, "build", "probe_run.exe")
    if not os.path.isfile(runner):
        sys.exit("no interpreter runner at %s (run `make probe-run`)" % runner)

    tmp = tempfile.mkdtemp(prefix="wet-matrix-")
    ps = os.path.join(tmp, "clr.ps1")
    with open(ps, "w") as f:
        f.write(CLR_PS)

    # The runner takes the whole manifest at once, which is fast but cannot say WHICH probe hung.
    # So a timeout is retried probe by probe, with the slow one named: a matrix that reports
    # "timed out" and nothing else is how a hang hides.
    try:
        ours = parse(run([runner, fixture, MSLIB, MANIFEST]))
    except SystemExit as e:
        if "timed out" not in str(e):
            raise
        print("the interpreter run timed out; retrying probe by probe to name it")
        ours = {}
        for line in open(MANIFEST):
            line = line.strip()
            if not line or line.startswith("#") or len(line.split()) < 3:
                continue
            name = ".".join(line.split()[1:3])
            one = os.path.join(tempfile.mkdtemp(prefix="wet-one-"), "one.txt")
            with open(one, "w") as f:
                f.write(line + "\n")
            try:
                r = subprocess.run([runner, fixture, MSLIB, one], capture_output=True, text=True,
                                   timeout=PROBE_TIMEOUT)
                ours.update(parse(r.stdout))
            except subprocess.TimeoutExpired:
                ours[name] = "ERR:TIMEOUT after %d s (the interpreter did not finish)" % PROBE_TIMEOUT
    clr = parse(run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", ps,
                     "-Assembly", fixture, "-Manifest", MANIFEST]))

    known = set()
    if os.path.isfile(KNOWN):
        for line in open(KNOWN):
            line = line.strip()
            if line and not line.startswith("#"):
                known.add(line.split()[0])

    names = sorted(set(ours) | set(clr))
    agree, differ, missing = [], [], []
    for n in names:
        a, b = ours.get(n), clr.get(n)
        if a is None:
            missing.append((n, b))
        elif b is None:
            missing.append((n, a))
        elif a == b:
            agree.append(n)
        else:
            differ.append((n, a, b))

    known_hit, red = [], []
    for n, a, b in differ:
        if n in known:
            known_hit.append(n)
            print("  KNOWN  %-28s interpreter=%-12s CLR=%s" % (n, a, b))
        else:
            red.append(n)
            print("  DIFFER %-28s interpreter=%-12s CLR=%s" % (n, a, b))
    for n, v in missing:
        print("  MISSING %-27s %s" % (n, v))
    stale = sorted(known - set(known_hit))   # listed as a gap but no longer differing
    for n in stale:
        print("  STALE  %-28s listed as a known gap but agrees (or does not exist)" % n)
    print("probes=%d agree=%d differ=%d known=%d missing=%d"
          % (len(names), len(agree), len(red), len(known_hit), len(missing)))
    return min(len(red) + len(missing) + len(stale), 100)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
