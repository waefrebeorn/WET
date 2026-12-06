# test-567 — REFUSED

**Module:** M-NATIVE
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: Encoding.GetBytes: the source is neither a char[] nor a string` (was: dispatch no-body)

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

- Wall moved (neutral on the gate): with field handles modelled, the program reaches
  Console encoding. `Encoding.UTF8` markers were typed as abstract `Encoding`, so virtual
  GetByteCount dispatch cycled Encoding's own forwarders (char* copies to array, calls the
  abstract char[] overload, base forwards back) until the host stack died. Markers are now
  typed as their concrete classes (UTF8Encoding/ASCIIEncoding/UnicodeEncoding) -- measured
  correct by probe: `Encoding.UTF8.GetType()` now answers UTF8Encoding as the CLR does.
- Next wall: `Encoding.GetBytes: the source is neither a char[] nor a string` -- the
  char*/int overload MemberInfoCache.Populate drives. REFUSED, not differ: the wrong-value
  state (crash-loop) was measured mid-pass and the boundary is this refusal.

## Notes

