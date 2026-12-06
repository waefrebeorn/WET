# gtest-linq-23 — SAME

**Module:** M-DLR
**Verdict (case runner):** `SAME`
**Detail:** WET and CLR both print `b, 37, 1` / `b, 37, 2` / `ok`, exit 0.

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/gtest-linq-23.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/gtest-linq-23.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/gtest-linq-23.exe
```

## Status

- [x] symptom named
- [x] first wrong value measured (print it, do not reason from its name)
- [x] fix site identified (file:line)
- [x] fixed and measured (gate delta recorded)

## Measured

UNHANDLED: System.NullReferenceException

- Chain measured by trace: `Sort(3109) -> QuickSort(3110) -> CompareKeys(3114) x3 ->
  GenericComparer<T>.Compare(14892)`, NRE at `il_0019` (`constrained. callvirt
  IComparable<T>.CompareTo`), third key level only.
- At that call `[constr] vtok=0x02000002` (Foo, program TypeDef 2) where the two int levels
  read `0xFF000008`: `!0` inside `GenericComparer<int>` resolved against the CALLER's
  EnumerableSorter frame. `[enter]` showed the comparer frame push missing at the third
  level only (`ntarg=8` staying 8), and `WET_ILVM_GENSTACK` was 8: frame 9 was refused
  silently by `targ_push_owned`, so `!0` fell through to the sorter frame's `t[0]` (Foo).
- The `8` conflated args-per-frame (`t[4]`) with frame DEPTH; ECMA-335 sets no call-nesting
  limit for generic instantiations. Raised to 64 in `wet_ilvm.h`. (Makefile trap measured:
  the header is not a listed dependency of `build/runmain.exe`, so a header-only change needs
  a touch of a listed source or the old binary runs.)
- Final verdict diff vs previous gate: exactly this fixture REFUSED -> SAME. Corpus 508/5/30,
  suite 92/92.

## Notes

