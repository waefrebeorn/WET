# test-async-55 — REFUSED

**Module:** M-ASYNC
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: ldind on a value that is not a managed pointer (kind=4 ek=0x00 type_row=0 img=-1 obj=0 objk`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/test-async-55.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/test-async-55.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/test-async-55.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: ldind on a value that is not a managed pointer (kind=4 ek=0x00 type_row=0 img=-1 obj=0 objk

## Notes

