# dtest-046 — REFUSED

**Module:** M-GENERIC
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: MakeGenericMethod with a nested generic argument: not modelled`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/dtest-046.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/dtest-046.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/dtest-046.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: MakeGenericMethod with a nested generic argument: not modelled

## Notes

