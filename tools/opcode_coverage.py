#!/usr/bin/env python3
"""Opcode coverage: what the IL interpreter implements, against the CLR's own table.

The spec (ECMA-335 III.1.7) lists the opcodes, but an implementer is wrong about which ones
matter until they are counted. So the count comes from two files that are not this document:

  tools/ref/opcode.def   the CLR's master opcode table (vendored, MIT, dotnet/runtime)
  wet_ilvm.c             the interpreter's own `case` labels, split by the prefix byte

A case whose body FAILS ("... not modelled") is counted separately from one that runs: a named
refusal is a decision, and the two must not look alike in a table. Nothing here is asserted --
every number is read out of those two files on every run.

Usage:
  python tools/opcode_coverage.py [-o docs/opcode-coverage.md]
NOTE (Windows): this is native Python, so pass C:/... paths, never /c/... MSYS paths.
"""
import re
import sys
import os

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)


def spec_opcodes(path):
    """[(prefix, code, spelling, macro)] from the CLR's opcode.def."""
    out = []
    for line in open(path, encoding="utf-8"):
        if not line.strip().startswith("OPDEF("):
            continue
        m = re.match(r'OPDEF\(\s*([A-Z0-9_]+)\s*,\s*"([^"]*)"', line)
        if not m:
            continue
        hexes = [int(h, 16) for h in re.findall(r'0x[0-9A-Fa-f]+', line)]
        if len(hexes) < 2:
            continue
        if hexes[0] == 255:            # one byte
            out.append((0, hexes[-1], m.group(2), m.group(1)))
        elif hexes[0] == 254:          # the FE map
            out.append((0xFE, hexes[-1], m.group(2), m.group(1)))
    return out


def interpreter_cases(path):
    """({single-byte: {code: refusal?}}, {FE: {code: refusal?}}) from wet_ilvm.c.

    The two maps are located by their own code: the single-byte switch is the one introduced by
    `if (in.prefix == 0)`, and the FE switch is the `else` that follows its `default:`. Finding
    them by structure rather than by line number keeps this honest after an edit.
    """
    text = open(path, encoding="utf-8", errors="surrogateescape").read()
    lines = text.split("\n")
    start = None
    for i, l in enumerate(lines):
        if "if (in.prefix == 0)" in l:
            start = i
    if start is None:
        raise SystemExit("wet_ilvm.c: no `if (in.prefix == 0)` dispatch found")
    # The `else` that opens the FE map: at the dispatch's own indentation, and IMMEDIATELY
    # followed by `switch (op) {`. A bare `} else {` test also matched a nested block inside an
    # array-cast arm, which put two thirds of the one-byte map on the wrong side of the split.
    split = None
    for i in range(start, len(lines)):
        if not re.match(r"^ {8}\} else \{\s*$", lines[i]):
            continue
        j = i + 1
        while j < len(lines) and not lines[j].strip():
            j += 1
        if j < len(lines) and lines[j].strip().startswith("switch (op)"):
            split = i
            break
    if split is None:
        raise SystemExit("wet_ilvm.c: the FE dispatch's `} else {` was not found")

    def cases(chunk):
        """{code: runs?} for one map. Every `case 0xNN:` label is followed by its body, which ends
        at the NEXT label -- several labels may share a line (`case 0x02: case 0x03:`), so the
        labels are found anywhere, not only at the start of a line."""
        got = {}
        labels = [(m.start(), int(m.group(1), 16))
                  for m in re.finditer(r"case\s+(0x[0-9A-Fa-f]{2,4})\s*:", chunk)]
        for idx, (pos, code) in enumerate(labels):
            end = labels[idx + 1][0] if idx + 1 < len(labels) else len(chunk)
            body = chunk[pos:end]
            if code > 0xFF and (code >> 8) != 0xFE:
                continue
            c = code & 0xFF
            refused = "not modelled" in body
            got[c] = got.get(c, False) or (not refused)
        return got

    single = cases("\n".join(lines[start:split]))
    fe = cases("\n".join(lines[split:]))
    return single, fe


def main(argv):
    out_path = None
    if "-o" in argv:
        out_path = argv[argv.index("-o") + 1]
    spec = spec_opcodes(os.path.join(HERE, "ref", "opcode.def"))
    single, fe = interpreter_cases(os.path.join(REPO, "wet_ilvm.c"))

    # the spec's own non-opcodes: internal markers, macros and prefixes with no IL spelling
    skip = {"prefix1", "prefix2", "prefix3", "prefix4", "prefix5", "prefix6", "prefix7",
            "prefixref", "endmac", "codelabel", "illegal", "prefixtype", "arglist"}
    rows = []
    for prefix, code, spelling, macro in spec:
        if spelling in skip or macro in ("CEE_MACRO_END", "CEE_CODE_LABEL", "CEE_ILLEGAL"):
            continue
        table = single if prefix == 0 else fe
        state = "no case" if code not in table else ("runs" if table[code] else "names a refusal")
        rows.append((prefix, code, spelling, state))

    runs = [r for r in rows if r[3] == "runs"]
    refusals = [r for r in rows if r[3] == "names a refusal"]
    missing = [r for r in rows if r[3] == "no case"]

    def fmt(r):
        return "`%s` (0x%02X)" % (r[2], r[1]) if r[0] == 0 else "`%s` (0xFE%02X)" % (r[2], r[1])

    out = []
    out.append("# Opcode coverage: the interpreter against the CLR's own table\n")
    out.append("Generated by `tools/opcode_coverage.py`; do not edit. The spec side is")
    out.append("`tools/ref/opcode.def` (vendored from dotnet/runtime, MIT), the runtime side is")
    out.append("`wet_ilvm.c`'s own `case` labels, split into the one-byte map and the 0xFE map.\n")
    out.append("| | count |")
    out.append("|---|---|")
    out.append("| opcodes in the CLR table | %d |" % len(rows))
    out.append("| implemented (a case that runs) | %d |" % len(runs))
    out.append("| refused by name (a case that fails with a reason) | %d |" % len(refusals))
    out.append("| no case at all (falls to \"unsupported opcode\") | %d |" % len(missing))
    out.append("")
    if refusals:
        out.append("## Refused by name\n")
        out.append("These have a case, and that case says why it will not run. A refusal is a")
        out.append("decision the run reports, not a silent gap.\n")
        for r in refusals:
            out.append("- " + fmt(r))
        out.append("")
    if missing:
        out.append("## No case\n")
        out.append("Reaching one of these stops the run at `unsupported opcode 0xNN`.\n")
        for r in missing:
            out.append("- " + fmt(r))
        out.append("")
    text = "\n".join(out) + "\n"
    if out_path:
        open(out_path, "w", encoding="utf-8", newline="\n").write(text)
        print("wrote %s (%d rows: %d run, %d refuse, %d missing)" %
              (out_path, len(rows), len(runs), len(refusals), len(missing)))
    else:
        print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
