# An external corpus: Mono's compiler test suite

`hosted/progs` is hand-written: every program there exists because a specific interpreter defect was
found, measured and fixed, so it is a *regression* corpus and it is shaped by the interpreter's own
history. That is a weakness as a coverage measurement — it can only contain what someone already
thought of.

This directory is the opposite. The programs come from **Mono's own C# compiler test suite**
(`mono/mono`, `mcs/tests`), the suite a second independent C# implementation used to check itself:

    https://github.com/mono/mono/tree/main/mcs/tests     (MIT)

2742 programs in the directory (the git tree, not a paginated listing — the contents API stops at
1000 entries and would have silently given a corpus that never reached `test-*.cs`). **170 are here**:
the first 991 were filtered and 170 survived; the rest are not yet downloaded. They are copied
unmodified.

## How a program earned its place

Nothing is curated by hand and nothing is trusted. A program is kept only if, on **this machine's
desktop CLR**:

1. `csc` compiles it (`/nologo /unsafe`), and
2. running it **twice** produces **identical** stdout, and
3. that output is non-empty and at most 60 lines, and
4. neither run prints a path, a source file name, or a stack frame (`C:\`, `/usr/`, `at System.`).

(2) throws out every program that prints a time, a random value, a thread id or an address; (4)
throws out the ones that print a stack trace, whose text belongs to the CLR and not to the language.
Everything else is a program with a **deterministic observable answer**, which is the only kind this
gate can use.

The expected output is **never stored**. `gate programs` runs the same executable under the CLR and
under `build/runmain.exe` and compares the two, so the oracle is produced at run time and cannot go
stale. The `.out` files are only the filter's evidence, not the gate's input.

## Running it

    mingw32-make CC=gcc mono

which is `WET_CORPUS=hosted/mono ./build/gate.exe programs`. The compile cache is per corpus
(`build/cache/hosted-mono`), so switching between this set and `hosted/progs` does not recompile the
other one.

This set is **allowed to refuse** — it is a coverage measurement, not a promise. `hosted/progs` is
the one that must stay at zero refusals; here the count of refusals is the number worth driving down,
and every refusal it reports is a real, reproducible gap with a name and a reason.

## Refresh

    curl -s "https://api.github.com/repos/mono/mono/contents/mcs/tests?ref=main" > /tmp/monotests.json
    # download every .cs, then keep the ones that pass the four rules above

The filter is deliberately mechanical; re-running it after Mono changes will add and remove programs,
and the gate does not care which.

## Where it stands (measured)

    170 programs: 54 identical, 29 differ, 87 refused, 0 lost

Two of those numbers were once much worse for a reason that had nothing to do with the interpreter:
the runner looked for a method named `Program.Main`, and a hung program took its whole batch with it
(49 programs reported "no section"). Both are fixed — see `docs/net-parity.md`, "A program's entry
point is a token, and a type's name is its nesting".

The remaining refusals are named and reproducible. The largest single block is reflection
(`GetMethods`, `GetMethodImpl`, `get_IsByRef`), then array/`byref` TypeSpecs in `ldtoken`, then
`unbox.any` on a value that is not a box. Each is a real gap with a reason, which is the point of
keeping a corpus that was not written for this interpreter.
