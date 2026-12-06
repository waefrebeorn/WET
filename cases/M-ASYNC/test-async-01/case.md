# test-async-01 — REFUSED

**Module:** M-ASYNC
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: WaitForSingleObject(INFINITE) on an event that is not signalled: only another thread could`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/test-async-01.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/test-async-01.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/test-async-01.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: WaitForSingleObject(INFINITE) on an event that is not signalled: only another thread could

## Notes

