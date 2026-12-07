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


## RESOLVED (gate 512/4/27): Expression<T>.Compile unbox.any

Three stacked defects, each measured:
1. `bound_var_token` skipped 0xF0 (whole-instantiation) targ entries and answered from an
   OUTER leaked targ frame's element token (0xFF000008) -- the owner-matched frame held
   grec 0xF0000001. The unbox consumer now resolves the owner-matched entry itself for
   delegates: grec klass (row,img) vs the delegate's recorded stok/simg.
2. `add_image` reset `g_ngrec = 0` on every assembly load, dangling live 0xF0 tokens in
   targ/objgen records (gngrec==1 with token 0xF0000001 live). Reset moved to VM free
   (per-VM table, like objgen); add_image only appends image indices.
3. `grec_token_for` returned the BARE index on a dedupe hit (`return gi`, 0 = failure
   sentinel at index 0); now returns the encoded token.
Plus: type_row_of_name now skips synthetic images (their placeholder System.Object TypeDef
made every real lookup ambiguous). Delegate guard tightened: a grec targ with no recorded
delegate type (stok==0) is NOT auto-accepted when a real binding exists (that false-accept
broke test-async-20 solo). Verdict: SAME (mono 512/4/27, suite 92/0/0, zero regressions).
