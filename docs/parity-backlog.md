# The parity backlog, generated from a gate log

`python3 tools/triage.py <gate log>` rewrites this file. Every row was re-measured on this
machine: the CLR's stdout is the expected value, the interpreter's is what it produced, and
`return` is the code `Main` handed back (the runner prints it and exits with it, so a program
that asserts by returning N is not indistinguishable from one that printed nothing).

Gate line: `programs=545 same=358 differ=4 refused=183`.

## Open differences (4)

| program | class | landed at | CLR | interpreter |
|---|---|---|---|---|
| test-anon-124.cs | TIMEOUT | the interpreter never finished; it is spinning, not slow | `line 1: OK` | `line 1: <nothing>` |
| gtest-anontype-11.cs | VALUE | the gate said line 1 | `line 1: hash = -2099011756` | `line 1: hash = 1992580592` |
| test-437.cs | VALUE | the gate said line 1 | `line 1: d` | `line 1: b` |
| test-621.cs | VALUE | the gate said line 1 | `line 1: b1: 120` | `line 1: b1: 0` |

## Refusals, clustered by reason (159)

A cluster is one wall, not one program: fix the top row and re-run before reading the next.

| programs | reason |
|---|---|
| 14 | callvirt on a string |
| 8 | dispatch: GetMethods/1 |
| 7 | dispatch: GetCustomAttributes/1 |
| 6 | newobj delegate |
| 5 | Console.Write of an object with no type row and no known formatting |
| 5 | castclass/isinst |
| 5 | method row 55 (CreateEvent) has no body |
| 5 | method row 342 (RoGetActivationFactory) has no body |
| 4 | castclass/isinst of an array to 'System.Collections.Generic.ICollection`1[Microsoft.CSharp.Runti |
| 4 | dispatch: get_IsByRef/0 |
| 4 | dispatch: GetCustomAttributes/2 |
| 4 | dispatch: StartNew/1 |
| 3 | ToString on an object whose type row is not in any loaded image's metadata (kind=4 row=0 img=0 e |
| 3 | dispatch: CreateInstanceDefaultCtor/4 |
| 3 | method row 1571 (GetSystemTimeAsFileTime) has no body |
| 3 | method row 15754 (GetFastDomainInternal) has no body |
| 3 | dispatch: GetField/2 |
| 3 | dispatch: GetAttributeFlagsImpl/0 |
| 3 | method row 98 (GetStdHandle) has no body |
| 3 | Array.GetUpperBound |
| 2 | dispatch: GetGenericArguments/0 |
| 2 | dispatch: get_MemberType/0 |
| 2 | dispatch: GetMethod/1 |
| 2 | Decimal.FCallCompare on something that is not a decimal |
| 2 | constrained |
| 2 | StringBuilder.Append of a reference this runtime cannot lay out as characters |
| 2 | ldtoken !T |
| 2 | dispatch: get_Attributes/0 |
| 2 | dispatch: get_IsAbstract/0 |
| 2 | dispatch: get_Module/0 |
| 2 | method row 15792 (MemoryBarrier) has no body |
| 2 | Type.FindMembers |
| 1 | dispatch: GetMember/1 |
| 1 | ldflda through an address that is already the field |
| 1 | CompareInfo.Compare on a null string |
| 1 | generic method instantiation names an argument this interpreter does not model (only concrete va |
| 1 | GetType on an object with no type row |
| 1 | Type.get_BaseType |
| 1 | Type.GetGenericArguments on an open generic definition |
| 1 | IFormattable.ToString without a format and a provider |
| 1 | dispatch: get_IsValueType/0 |
| 1 | ldtoken of a token kind 0x0A |
| 1 | ldtoken of a token kind 0x06 |
| 1 | dispatch: IsDefined/2 |
| 1 | call to member 'Get' names a type token kind 0x1B (a generic instantiation is 0x1B) that this in |
| 1 | method row 23950 (GetHashCode) has no body |
| 1 | castclass/isinst of an array to 'System.Collections.Generic.ICollection`1[OrderByTests+Data]' (t |
| 1 | dispatch: CompareTo/1 |
| 1 | dispatch: get_DefaultValue/0 |
| 1 | Convert.ToInt32 of something that is not a string |
| 1 | stind on a value that is not a managed pointer |
| 1 | ToString on an object whose type row is not in any loaded image's metadata (kind=6 row=0 img=0 e |
| 1 | dispatch: Add/2 |
| 1 | method row 8 (Invoke) has no body |
| 1 | call to member 'AddABunchOfInts' names a type token kind 0x06 (a generic instantiation is 0x1B)  |
| 1 | new array with fewer arguments than dimensions |
| 1 | dispatch: GetProperties/0 |
| 1 | ldobj on a value that is not a managed pointer |
| 1 | dispatch: GetFields/0 |
| 1 | method row 15762 (BeginCriticalRegion) has no body |
| 1 | dispatch: get_CallingConvention/0 |
| 1 | dispatch: GetMethodImplementationFlags/0 |
| 1 | newobj on a type outside this assembly |
| 1 | System.Math.Acos is declared native (InternalCall/abstract) in image 1 |
| 1 | typed references (mkrefany) are not modelled |
| 1 | method row 4683 (_GetCurrentMethod) has no body |
| 1 | dispatch: GetMethod/2 |
| 1 | dispatch: GetFields/1 |
| 1 | NullReferenceException (ToString on null) |
| 1 | method row 13060 (get_IsAttached) has no body |
| 1 | generic method instantiation forwards !T but the type in flight has no binding for it (call 'Cre |
| 1 | call |

## Known infinite loop (manual note — not one of the rows above; the generated tables are stale)

`dtest-collectioninit-01` spins forever (runmain watchdog: "interpreter is spinning", exit 3, at
30 s and at 90 s). It is a **runtime-binder** bug, **not** a `GetHashCode` cycle. The trigger is
the collection-initializer-on-a-`dynamic`-property object initializer
`new Wrap { Numbers = { 3, 9 } }` where `Numbers` is `dynamic`; the binder loops in type
resolution (`type_key_of` → `type_name_of_token` → `wet_netmeta_type_full_name` / `type_implements`
→ `wet_netmeta_interfaces` → `rd_idx`, stack via gdb). Minimized reproducer (prints `A ok` under
the CLR, never under WET):

```csharp
using System; using System.Collections.Generic;
class Wrap { List<short> numbers = new List<short>();
  public dynamic Numbers { get { return numbers; } } }
class P { static int Main() { var a = new Wrap() { Numbers = { 3, 9 } }; Console.WriteLine("A ok"); return 0; } }
```

A non-dynamic property with the same shape works; a dynamic *index* (`a.Numbers[1]`) instead
refuses on the InternalCall `_GetPropertyProps`. So the hang is specifically collection-init on a
dynamic property.

**The earlier "pd8 is a parent-walking GetHashCode cycle" diagnosis is not supported.** A
reentrancy guard in `run_body` (fire only on a same-(method,receiver) `GetHashCode` re-entry) was
built, A/B'd, and **reverted**: it fixed zero mono hangs (the only mono hang is this one, which it
does not touch) and changed no terminating result — so no mono hang is a `GetHashCode` re-entry.
The backlog's `test-anon-124.cs` (TIMEOUT) and `gtest-anontype-11.cs` (VALUE) rows are also stale —
both now pass (`OK` / the CLR hash).

## Open in the 149-program corpus (`make gatefast`, measured 2026-12-19)

One program differs (148/149 pass); it is interpreter-side, not a CLR failure.

1. `zzgen159.cs` line 3 — timeout after 30 s (`d2 += (byte)1` on a
   `MyEnumUlong?`). Minimized to: a DYNAMIC arithmetic overflow inside a closure
   (`checked { dynamic d = 5; d += int.MaxValue; }` in a lambda), then a dynamic `MyType`
   `+=`, then the nullable-enum `+=`. The trigger is specific: a STATIC overflow in the
   closure (no dynamic) works; a generic (non-overflow) exception in the closure works; a
   main-body dynamic overflow works; binary `+` instead of `+=` works; non-nullable enum
   works. So it is the DYNAMIC int addition overflowing inside the closure that leaves the
   binder in a state the later nullable `+` re-enters and spins on. The dict model is
   ruled out (WET_NO_DICTMODEL=1 still spins), and it is not the SymbolTable.Lookup
   fresh-minted-key class of the `dict_key_eq` comment (wet_ilvm.c:18734) in the obvious
   way — the spin is the binder re-entering its own method resolution.

   gdb backtrace of the spinning thread: run_body(1287) -> type_declares9(136,
   "getThisType") -> methods_of -> wet_netmeta_methods -> heap_str, under a ~30-deep
   run_body/do_call recursion with repeated binder rows (a cycle, not a finite chain). The
   closure's dynamic arithmetic overflow leaves the binder's method/type resolution
   (getThisType) re-entering instead of terminating. Not fixed.

### Fixed 2026-12-19: nested generic instantiation carries the flat argument vector

`gennames.cs` line 14 (`typeof(Foo<int>.Bar<string>).ToString()`) and the instance
`new Foo<int>.Bar<string>()` case. A nested generic is ONE GENERICINST over the INNERMOST
class with the flat concatenation of every enclosing argument (ECMA-335 II.22); the old
code truncated that list to the innermost arity from the front, so the instance's gin
carried one argument and ToString printed `Foo`1+Bar`1[System.Int32]`. Fixed by rebuilding
c.ta/c.nta from the TypeSpec when it is longer (newobj), recording the full flat vector as
the typeof Type's gin, reading a slot-form Type's v[] args in obj_full_name, and using
that name for Type.ToString instead of the aq+trim route (which dropped the second
argument). Verified on the instance, the typeof ToString, and the 149-program corpus
(148/149; only zzgen159 remains).

### Fixed 2026-12-19: `nullable.cs` line 4/7

`a.ToString()` on an `int?` printed a heap pointer as the int32. Root cause: the
`constrained.` token is a GENERICINST TypeSpec that decodes to the primitive itself
(`cta0=0xFF000008`, `cnta=1`) while the receiver is the `Nullable<int32>` struct; the
0x15 branch resolved the inherited `Object::ToString` on the struct row and boxed the
struct. Fixed by routing a primitive constrained type whose receiver is a
`Nullable<U>` to `U::ToString` on the unwrapped value (ECMA-335 I.8.2.4: boxing a
nullable yields T). `a.GetValueOrDefault()` and `(object)a` were already correct.
