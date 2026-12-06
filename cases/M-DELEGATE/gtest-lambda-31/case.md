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

- `[noname] name='Sort' owner=0 np=2 rk=2 rrow=0 mrow=2 mimg=0` — the unresolved call is a STATIC
  `System.Array` member (`Sort`, 2 arguments) on a receiver that is an array object (kind 2, no row).
- The array branch now resolves it against the `System.Array` TypeDef (the array's runtime type), and
  the refusal moves forward to:
  `dispatch: 'Sort' with 2 argument(s) has no body on the runtime type chain; type '?' declares 0
  method(s) of that name and arity [owner=0 rtype=85 cur=1 mrow=2]`
  — i.e. the remaining gap is NAME+ARITY matching for the generic `Array.Sort<T>(T[], Comparison<T>)`
  overload, not resolution.


REFUSED: call: the method could not be resolved and the receiver names no type

## Notes

