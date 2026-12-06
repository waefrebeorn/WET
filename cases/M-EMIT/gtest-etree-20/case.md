# gtest-etree-20 — REFUSED

**Module:** M-EMIT
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: GetDeclaringType on something that is not a method handle this runtime made (kind=-1 ek=0x0`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/gtest-etree-20.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/gtest-etree-20.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/gtest-etree-20.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: GetDeclaringType on something that is not a method handle this runtime made (kind=-1 ek=0x0

## Notes

