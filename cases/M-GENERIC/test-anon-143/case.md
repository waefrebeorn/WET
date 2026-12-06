# test-anon-143 — REFUSED

**Module:** M-GENERIC
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: ldtoken of a type parameter with no binding in flight: this runtime resolves a generic type`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/test-anon-143.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/test-anon-143.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/test-anon-143.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: ldtoken of a type parameter with no binding in flight: this runtime resolves a generic type

## Notes

