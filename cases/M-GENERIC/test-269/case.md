# test-269 — REFUSED

**Module:** M-GENERIC
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: call to member 'AddABunchOfInts' names a type token kind 0x06 (a generic instantiation is 0`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/test-269.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/test-269.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/test-269.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: call to member 'AddABunchOfInts' names a type token kind 0x06 (a generic instantiation is 0

## Notes

