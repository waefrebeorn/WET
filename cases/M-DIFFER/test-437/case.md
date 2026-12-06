# test-437 — DIFFER

**Module:** M-DIFFER
**Verdict (case runner):** `DIFFER`
**Detail:** `< c`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/test-437.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/test-437.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/test-437.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

< c

## Notes

