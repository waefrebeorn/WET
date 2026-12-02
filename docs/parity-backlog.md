# The parity backlog, generated from a gate log

`python3 tools/triage.py <gate log>` rewrites this file. Every row was re-measured on this
machine: the CLR's stdout is the expected value, the interpreter's is what it produced, and
`return` is the code `Main` handed back (the runner prints it and exits with it, so a program
that asserts by returning N is not indistinguishable from one that printed nothing).

Gate line: `programs=545 same=339 differ=18 refused=188`.

## Open differences (18)

| program | class | landed at | CLR | interpreter |
|---|---|---|---|---|
| gtest-605.cs | SILENT-RETURN | `return 1;` | `line 1: True` | `(stopped before printing)` |
| gtest-optional-13.cs | SILENT-RETURN | `return 5;` | `line 1: ok` | `(stopped before printing)` |
| gtest-variance-8.cs | SILENT-RETURN | `return 2;` | `line 1: OK` | `(stopped before printing)` |
| test-283.cs | SILENT-RETURN | `return 1;` | `line 1: good` | `(stopped before printing)` |
| test-30.cs | SILENT-RETURN | `return 3;` | `line 5: All tests pass` | `(stopped before printing)` |
| test-644.cs | SILENT-RETURN | `return 2;` | `line 1: OK` | `(stopped before printing)` |
| test-775.cs | SILENT-RETURN | `return 1;` | `line 4: Setting A Event` | `(stopped before printing)` |
| test-826.cs | SILENT-RETURN | `return 2;` | `line 2: a` | `(stopped before printing)` |
| test-anon-124.cs | TIMEOUT | the interpreter never finished; it is spinning, not slow | `line 1: OK` | `line 1: <nothing>` |
| gtest-134.cs | VALUE | the gate said line 1 | `line 1: null` | `line 1: System.Nullable`1` |
| gtest-150.cs | VALUE | the gate said line 2 | `line 2: 400` | `line 2: 200` |
| gtest-261.cs | VALUE | the gate said line 1 | `line 1: (3.)` | `line 1: List`1[System.Int32]` |
| gtest-285.cs | VALUE | the gate said line 1 | `line 1: True` | `line 1: False` |
| gtest-439.cs | VALUE | the gate said line 1 | `line 1: abc` | `line 1: 0` |
| gtest-anontype-11.cs | VALUE | the gate said line 1 | `line 1: hash = -2099011756` | `line 1: hash = 1992580592` |
| test-437.cs | VALUE | the gate said line 1 | `line 1: d` | `line 1: b` |
| test-621.cs | VALUE | the gate said line 1 | `line 1: b1: 120` | `line 1: b1: 0` |
| test-anon-53.cs | VALUE | the gate said line 1 | `line 1: 5` | `line 1: 9` |

## Refusals, clustered by reason (181)

A cluster is one wall, not one program: fix the top row and re-run before reading the next.

| programs | reason |
|---|---|
| 11 | a static field is used through two different generic instantiations |
| 9 | InvalidCastException (castclass to an unrelated type) |
| 8 | dispatch: GetMethods/1 |
| 7 | ldtoken !T |
| 7 | dispatch: GetCustomAttributes/1 |
| 6 | callvirt on a string |
| 6 | newobj delegate |
| 6 | castclass/isinst of an array to 'System.Collections.Generic.IEnumerable`1[System.Int32]' (token  |
| 5 | Console.Write of an object with no type row and no known formatting |
| 5 | castclass/isinst |
| 5 | method row 55 (CreateEvent) has no body |
| 4 | dispatch: get_IsByRef/0 |
| 4 | dispatch: GetCustomAttributes/2 |
| 4 | dispatch: StartNew/1 |
| 4 | method row 342 (RoGetActivationFactory) has no body |
| 3 | ToString on an object whose type row is not in any loaded image's metadata |
| 3 | dispatch: get_HasElementType/0 |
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
| 2 | castclass/isinst of an array to 'System.Linq.Enumerable+Iterator`1[System.String]' (token 0x1B00 |
| 2 | dispatch: get_Attributes/0 |
| 2 | dispatch: get_IsAbstract/0 |
| 2 | dispatch: get_Module/0 |
| 1 | dispatch: GetMember/1 |
| 1 | ldflda through an address that is already the field |
| 1 | CompareInfo.Compare on a null string |
| 1 | generic method instantiation names an argument this interpreter does not model (only concrete va |
| 1 | GetType on an object with no type row |
| 1 | Type.get_BaseType |
| 1 | box Nullable<T> |
| 1 | stack underflow |
| 1 | Type.GetGenericArguments on an open generic definition |
| 1 | IFormattable.ToString without a format and a provider |
| 1 | dispatch: get_IsValueType/0 |
| 1 | ldtoken of a token kind 0x0A |
| 1 | ldtoken of a token kind 0x06 |
| 1 | dispatch: IsDefined/2 |
| 1 | call to member 'Get' names a type token kind 0x1B (a generic instantiation is 0x1B) that this in |
| 1 | method row 23950 (GetHashCode) has no body |
| 1 | castclass/isinst of an array to 'System.Linq.Enumerable+Iterator`1[System.Int32]' (token 0x1B000 |
| 1 | dispatch: CreateOrderedEnumerable/3 |
| 1 | dispatch: get_DefaultValue/0 |
| 1 | call depth exceeded |
| 1 | Convert.ToInt32 of something that is not a string |
| 1 | stind on a value that is not a managed pointer |
| 1 | dispatch: Add/2 |
| 1 | method row 8 (Invoke) has no body |
| 1 | call to member 'AddABunchOfInts' names a type token kind 0x06 (a generic instantiation is 0x1B)  |
| 1 | new array with fewer arguments than dimensions |
| 1 | dispatch: GetProperties/0 |
| 1 | unsupported prefixed opcode FE05 at il offset 15 |
| 1 | ldobj on a value that is not a managed pointer |
| 1 | dispatch: GetFields/0 |
| 1 | method row 15762 (BeginCriticalRegion) has no body |
| 1 | dispatch: get_CallingConvention/0 |
| 1 | dispatch: GetMethodImplementationFlags/0 |
| 1 | newobj on a type outside this assembly |
| 1 | unsupported prefixed opcode FE05 at il offset 28 |
| 1 | System.Math.Acos is declared native (InternalCall/abstract) in image 1 |
| 1 | typed references (mkrefany) are not modelled |
| 1 | method row 4683 (_GetCurrentMethod) has no body |
| 1 | dispatch: GetMethod/2 |
| 1 | castclass/isinst of an array to 'System.Collections.Generic.ICollection`1[System.String]' (token |
| 1 | dispatch: GetFields/1 |
| 1 | NullReferenceException (ToString on null) |
| 1 | method row 13060 (get_IsAttached) has no body |
| 1 | method row 15792 (MemoryBarrier) has no body |
| 1 | generic method instantiation forwards !T but the type in flight has no binding for it (call 'Cre |
| 1 | call |
