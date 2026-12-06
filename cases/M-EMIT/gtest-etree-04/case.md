# gtest-etree-04 — REFUSED

**Module:** M-EMIT
**Verdict (case runner):** `UNHANDLED`
**Detail:** `UNHANDLED: System.ArgumentException` at row 1656 `il_001D` ("Type System.Nullable`1[Foo] contains generic parameters") — one wall past the field-handle defect below

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/gtest-etree-04.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/gtest-etree-04.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/gtest-etree-04.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

UNHANDLED: System.ArgumentException

- First wall measured and fixed (neutral on the gate): `ldtoken field` pushed the raw token as
  an I4, so mscorlib's `IsNullHandle` read `m_ptr` as null and `GetFieldFromHandle` threw
  ArgumentException at row 17896. `ldtoken` field now pushes an ek=0xFB handle (row, image,
  slots filled by name) and `FieldInfo.GetFieldFromHandle` is answered by an intrinsic mirroring
  `GetMethodFromHandle`; the castclass handle set gained the FieldInfo names. Same first wall
  on gtest-etree-08.
- Next wall: ArgumentException at row 1656 `il_001D`, "Type System.Nullable`1[Foo] contains
  generic parameters" — a Nullable<Foo> type object built from a TypeSpec is being read as an
  open generic parameter. gtest-etree-08 instead stops at GetDeclaringType's receiver shape.
- Gate delta: none (508/5/30 before and after; verdict diff empty). Mechanism kept, wall named.

## Notes

