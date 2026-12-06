# test-async-07 — REFUSED

**Module:** M-ASYNC
**Verdict (case runner):** `UNHANDLED`
**Detail:** `UNHANDLED: System.ApplicationException`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/test-async-07.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/test-async-07.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/test-async-07.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

UNHANDLED: System.ApplicationException

## Notes

