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


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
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

    ours = parse(run([runner, fixture, MSLIB, MANIFEST]))
    clr = parse(run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", ps,
                     "-Assembly", fixture, "-Manifest", MANIFEST]))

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

    for n, a, b in differ:
        print("  DIFFER %-28s interpreter=%-12s CLR=%s" % (n, a, b))
    for n, v in missing:
        print("  MISSING %-27s %s" % (n, v))
    print("probes=%d agree=%d differ=%d missing=%d"
          % (len(names), len(agree), len(differ), len(missing)))
    return min(len(differ) + len(missing), 100)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
