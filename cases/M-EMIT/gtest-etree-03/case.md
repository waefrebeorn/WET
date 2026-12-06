# gtest-etree-03 — REFUSED

**Module:** M-EMIT
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: method row 4651 (_GetMetadataImport) has no body: abstract or native (InternalCall) [called from row=18481 img=1]`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/gtest-etree-03.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/gtest-etree-03.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/gtest-etree-03.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: GetDeclaringType on something that is not a method handle this runtime made (kind=-1 ek=0x0

- GetDeclaringType wall closed systemically (neutral on the gate): handle unwrapping no longer assumes slot 0 anywhere in the handle paths. One core (`method_handle_row_img` / `field_handle_row_img` / `type_handle_row_img`) resolves handle box, managed pointer, framework handle struct (slot found BY NAME: m_handle/m_value/m_ptr/m_type) and packed IntPtr; FD/FB boxes fill their IntPtr slots by name at mint time (m_handle in both reflection layouts, m_fieldHandle); the five arbitrary `slots > 63` mint clamps are gone (n is int32 over flexible-array storage). Same advance on etree-05/08/20.
- Measured chain that produced the struct: CallSite row18481 `GetMethodDef -> IsNullToken -> RuntimeMethodHandle.GetDeclaringType (IL 4691) -> get_Value (17663: new RuntimeMethodHandleInternal(m_handle)) -> GetDeclaringType intrinsic (4690)`. The FD box's m_handle slot was never filled, so the struct carried a null IntPtr.
- Next wall: `_GetMetadataImport` (mscorlib row 4651, InternalCall) called from the same CallSite code. Gate delta: none (508/5/30, verdict diff empty).

## Notes

