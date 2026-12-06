# test-811 — REFUSED

**Module:** M-MISC
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: typed references (mkrefany) are not modelled`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/test-811.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/test-811.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/test-811.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: typed references (mkrefany) are not modelled

## Notes

