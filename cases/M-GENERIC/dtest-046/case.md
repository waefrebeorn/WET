# dtest-046 — REFUSED

**Module:** M-GENERIC
**Verdict (case runner):** `REFUSED`
**Detail:** `REFUSED: NullReferenceException (String.Length on a null string) -- DateTime.Parse dispatch receives a Signature object (dynamic Invoke mis-dispatch)`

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
- Culture-data chain closed (neutral): CalendarData.nativeGetCalendarData fills by named field from GetCalendarInfoEx/EnumCalendarInfoExEx (Sunday-first day arrays, era count -> iCurrentEra); CultureData.LocaleNameToLCID via Win32; nativeEnumCultureNames via EnumSystemLocalesEx; nativeEnumTimeFormats via EnumTimeFormatsEx. QCall out-object writes follow the ObjectHandleOnStack m_ptr to the real local cell (qcall_out_slot).
- Next wall: dynamic-binder Invoke dispatch. The CallSite<Func`4> Invoke callsite resolves to DateTime.Parse (row 1588) instead of the delegate target, so TryParse receives a Signature object as its string. Gate delta: none (508/5/30, verdict diff empty).

- MakeGenericMethod nested-argument wall closed (neutral on the gate): a constructed generic Type argument (`Func<...>` minted by mk_type_token_inst as (token,image) slot pairs) is now encoded as a generic record via grec_token_for instead of refused. ECMA-335 II.23.2.1 generic instantiation: the argument is a TypeSpec, and the record is this runtime's encoding of a tokenless TypeSpec.
- Next wall: `nativeGetCalendarData` (row 11754, InternalCall) reached through culture/calendar setup. Gate delta: none (508/5/30, verdict diff empty).

## Notes

