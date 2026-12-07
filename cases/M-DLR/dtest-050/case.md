# dtest-050 — REFUSED

**Module:** M-DLR
**Verdict (case runner):** `UNHANDLED`
**Detail:** `UNHANDLED: System.InvalidCastException`

## Reproduce

```sh
cd C:/Users/eman5/WuBu/repos/WET
./build/runmain.exe build/cache/hosted-mono/dtest-050.exe \
  'C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll'
C:/Windows/Microsoft.NET/Framework64/v4.0.30319/dtest-050.exe   # not this: use the compiled exe
```

CLR side:

```sh
./build/cache/hosted-mono/dtest-050.exe
```

## Status

- [ ] symptom named
- [ ] first wrong value measured (print it, do not reason from its name)
- [ ] fix site identified (file:line)
- [ ] fixed and measured (gate delta recorded)

## Measured

UNHANDLED: System.InvalidCastException

## Notes


## UPDATE: priming spin mechanism (measured, still REFUSED)

Reprime loop confirmed by counts in 15s: AddAggregateToSymbolTable(245) and LookupAggregate
(1927) alternate, depth oscillating 9..36. SYMTBL lookups are STABLE (same Name+parent ptrs,
FindCorrectKind hits, aggSym instances repeat across FindSymWithMatchingArity(241) calls and
arity matches via m_typeVarsAll slot21). The break: the same type (Func`1, mscorlib row69)
is primed twice (245 cnt9 and cnt14) under DIFFERENT parent namespace symbols: cnt9 parent =
NamespaceSymbol named 'System' (BSYMMGR field1603, set in BSYMMGR.ctor from US string), cnt14
parent = NamespaceSymbol named '' (the SYMTBL root). cnt14 arrives nested: 236 -> 245 -> 221
PopulateSymbolTableWithName -> 223 AddNamesOnType -> 225 CreateInheritanceHierarchyList ->
244 GetCTypeFromType -> 236 -> 238 GetConstructedType -> 244 -> 236 -> 245. SYMTBL keys are
(Name,parent): primes under 'System' are invisible to lookups under '' -> reprime recursion
that never terminates. Two SymbolTable/BSYMMGR instances (or a ClearCache re-init replacing
m_rootNamespace) are in play; on the CLR the priming parent is one stable object.
Next: print SymbolTable `this` + BSYMMGR ptr at 245 cnt9 vs cnt14 to confirm two instances;
then find who creates the second BSYMMGR/SymbolTable (BinderState per bind is expected --
the defect may be m_rootNamespace being re-read from a DIFFERENT BSYMMGR via fieldE3).
