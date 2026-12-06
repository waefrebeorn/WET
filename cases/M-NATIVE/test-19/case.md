# test-19 — REFUSED

**Module:** M-NATIVE
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: method row 15711 (SetStart) has no body: it is abstract or native (InternalCall), so there`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/test-19.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/test-19.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/test-19.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: method row 15711 (SetStart) has no body: it is abstract or native (InternalCall), so there

## Notes

