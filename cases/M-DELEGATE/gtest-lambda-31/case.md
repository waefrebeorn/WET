# gtest-lambda-31 — SAME

**Module:** M-DELEGATE
**Verdict (case runner):** `SAME`
**Detail:** WET and CLR both print `ok`, exit 0.

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/gtest-lambda-31.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/gtest-lambda-31.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/gtest-lambda-31.exe
```

## Status

- [x] symptom named
- [x] first wrong value measured (print it, do not reason from its name)
- [x] fix site identified (file:line)
- [x] fixed and measured (gate delta recorded)

## Measured

- `[noname] name='Sort' owner=0 np=2 rk=2 rrow=0 mrow=2 mimg=0` — the unresolved call is a STATIC
  `System.Array` member (`Sort`, 2 arguments) on a receiver that is an array object (kind 2, no row).
- The array branch now resolves it against the `System.Array` TypeDef (the array's runtime type), and
  the refusal moves forward to:
  `dispatch: 'Sort' with 2 argument(s) has no body on the runtime type chain; type '?' declares 0
  method(s) of that name and arity [owner=0 rtype=85 cur=1 mrow=2]`
  — i.e. the remaining gap is NAME+ARITY matching for the generic `Array.Sort<T>(T[], Comparison<T>)`
  overload, not resolution.
- Trace after the System.Array fix: `[dispatch] rtype=85` prints NO candidate lines and the
  refusal says `ntypes=2` — the caller handed dispatch the PROGRAM image's `rt` with an
  mscorlib type row, so `dispatch_once`'s chain guard (`t <= rt->ntypes`) exited before
  looking at type 85. Fixed by routing through `dispatch_in_image`, which takes the target
  image's `rt`.
- With `rt` correct the candidates exist but none match: the def spells `Comparison<T>` as
  `class#1233<!!0>` (generic-instantiation spelling, table tag dropped by `wet_sig.c`) and
  `sig_type_name` only resolved the tagged `ref#/type#/spec#` forms, so both sides stayed
  per-image row spellings and compared unequal. `wet_sig.c` now keeps the tag
  (`class type#1233<!!0>`) and `sig_type_name` resolves it by name preserving and recursively
  expanding `<args>` — after which `MethodSpec 4 -> 'Sort' row=778` exact-matches.
- Inside `Array.Sort<T>` the refusal moved to `Comparer<T>.Default`: `i_comparer_default`
  read only the type-argument stack (`ntarg=0` inside a generic METHOD) while the binding
  was in `ngbind`. It now falls back to the method binding, the same rule `decode_type_arg`
  uses for VAR/MVAR.
- Regression caught by the gate and fixed in the same commit: the explicit-interface loose
  pass compared raw def sigs against resolve-expanded site sigs. It now expands parameters
  (not the return — `ret_ok`'s `#`-wildcard is load-bearing there; expanding returns broke
  19 iterator fixtures, measured and reverted).
- Final verdict diff vs baseline: exactly this fixture REFUSED -> SAME. Corpus 507/5/31,
  suite 92/92.


REFUSED: call: the method could not be resolved and the receiver names no type

## Notes

