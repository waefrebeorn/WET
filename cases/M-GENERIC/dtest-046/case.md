# dtest-046 — REFUSED

**Module:** M-GENERIC
**Verdict (case runner):** `REFUSED`
**Detail:** `UNHANDLED: System.NullReferenceException raised in row=1588 il_0139 (UpdateAndExecute2 rule invocation)`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/dtest-046.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/dtest-046.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/dtest-046.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

REFUSED: MakeGenericMethod with a nested generic argument: not modelled
- Delegate image-pair dispatch fixed: delegate_method_image chooses between img/eimg by signature arity + declaring-type assignability (existence in both images decided nothing -- row 1588 is DateTime.Parse in mscorlib and UpdateAndExecute2 in System.Core, and the old eimg-if-valid rule picked Parse). Delegate mints stamp gin from the type token's argument pairs; invoke pushes delegate args[1..] as method-var bindings when the callsite recorded none (UpdateAndExecute2's !!vars then decode). test-async-21 returns to SAME through the correct path.
- Next wall: binder rule production -- CallSiteBinder.Bind returns a null rule delegate (NRE at UpdateAndExecute2 il_0139 / UpdateAndExecute1 il_012D endfinally). dtest-050 moves differ->refused: the accidental wrong-answer path (get_Year executed as the delegate) is gone and the real binder path is entered instead. Gate: 508 same / 4 differ / 31 refused (same count of failures, honest direction).
- Culture-data chain closed (neutral): CalendarData.nativeGetCalendarData fills by named field from GetCalendarInfoEx/EnumCalendarInfoExEx (Sunday-first day arrays, era count -> iCurrentEra); CultureData.LocaleNameToLCID via Win32; nativeEnumCultureNames via EnumSystemLocalesEx; nativeEnumTimeFormats via EnumTimeFormatsEx. QCall out-object writes follow the ObjectHandleOnStack m_ptr to the real local cell (qcall_out_slot).
- Next wall: dynamic-binder Invoke dispatch. The CallSite<Func`4> Invoke callsite resolves to DateTime.Parse (row 1588) instead of the delegate target, so TryParse receives a Signature object as its string. Gate delta: none (508/5/30, verdict diff empty).

- MakeGenericMethod nested-argument wall closed (neutral on the gate): a constructed generic Type argument (`Func<...>` minted by mk_type_token_inst as (token,image) slot pairs) is now encoded as a generic record via grec_token_for instead of refused. ECMA-335 II.23.2.1 generic instantiation: the argument is a TypeSpec, and the record is this runtime's encoding of a tokenless TypeSpec.
- Next wall: `nativeGetCalendarData` (row 11754, InternalCall) reached through culture/calendar setup. Gate delta: none (508/5/30, verdict diff empty).

## Notes

