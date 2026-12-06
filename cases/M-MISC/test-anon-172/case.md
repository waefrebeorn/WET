# test-anon-172 — REFUSED

**Module:** M-MISC
**Verdict (case runner):** `UNHANDLED`
**Detail:** `UNHANDLED: System.NullReferenceException`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/test-anon-172.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/test-anon-172.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/test-anon-172.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

UNHANDLED: System.NullReferenceException

## Notes

