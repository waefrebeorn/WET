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

## UPDATE: priming works; predefined-method matching fails in SubstEqualTypes

Measured end-to-end (probe-and2 = bool&&dynamic): priming completes through Expression's
Lambda overloads (gpdbg GetParameters flood), single SymbolTable/BSYMMGR throughout, parents
are the types' own namespace syms (/System, /System/Reflection, /System/Linq/Expressions...).
The failure is downstream: PredefinedMembers.GetMethod(PM_EXPRESSION_LAMBDA=49) ->
LoadMethod(936) -> LookupMethodWhileLoading(937): candidates ARE found (LookupAggMember
chain walk visits primed Lambda method syms; access=5 PUBLIC, isStatic=1, slot30 methKind/
isVirtual=0, typeVars.Size=1 all match) but SubstEqualTypes(1874) rejects every candidate on
the RETURN type: candidate RetType._associatedSystemType = Expression`1 (row581) vs expected
from signature [102,141,0,2,103,142,109] = PT102 aggSym + [stdMethTyVar0]. a2's
_associatedSystemType slot is null for the constructed CType (expected). Next: dump
SubstEqualTypes/EqualTypesInternal(1876) norm-8 path and TypeParameterType.Equals for
primed-tyvar vs std-meth-tyvar (AssociatedSystemType of GetStdMethTypeVar(0) vs primed
TDelegate tyvar). Also queued: priming speed (each prime ~0.3-1s interpreter time; pairs
saturate but slow -- gate 30s budget).
