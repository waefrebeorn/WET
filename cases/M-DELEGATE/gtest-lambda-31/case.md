# gtest-lambda-31 — REFUSED

**Module:** M-DELEGATE
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: call: the method could not be resolved and the receiver names no type`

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

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: call: the method could not be resolved and the receiver names no type

## Notes

