# test-567 — REFUSED

**Module:** M-NATIVE
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: dispatch found the method but it has no IL body (abstract or native)`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/test-567.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/test-567.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/test-567.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: dispatch found the method but it has no IL body (abstract or native)

## Notes

