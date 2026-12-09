# WET gap modules: whole classes, cut once

The 183 refusals in `mg36` are not 183 problems. Normalised by what the interpreter was asked to do,
they are **eight classes**, and three of them are more than half the corpus. This file is the map from
class to module, with the seam each module owns and the programs that decide whether it works.

Rule for every module below: **one representation, one decision point, one entry table.** A module is
finished when its acceptance list runs and the modules it does not own are untouched.

## Gap classes measured from `mg36` (545 programs, 183 refused)

| # | class | needs | count |
|---|-------|-------|-------|
| 1 | `dispatch: 'X' has no body on the runtime type chain` | member objects: Type.GetMethods/GetMembers/GetProperties/GetFields/GetConstructors, MemberInfo.Name/DeclaringType, GetCustomAttributes | **57** |
| 2 | `method row N (...) has no body: abstract or native (InternalCall)` | a native/InternalCall surface answered by name instead of by IL | **19** |
| 3 | `UNHANDLED: System.InvalidCastException` | cast decisions that the CLR answers instead of throwing, and the exception path when it does throw | **9** |
| 4 | `callvirt on a string: ... Iterator`1::Select/Where` | Iterator<T> abstract dispatch + the array cast answer | **6** |
| 5 | `newobj delegate: the method handle is not a MethodDef or MemberRef token` | MemberRef→MethodDef resolution across images, delegate target binding | **6** |
| 6 | `String::GetEnumerator` | CharEnumerator model (string iterator as an object) | **8** |
| 7 | `Console.Write of an object with no type row` / `ToString on an object whose type row ...` | object formatting for boxed values and unknown rows | **9** |
| 8 | `Array.GetUpperBound`, `Decimal.FCallCompare`, `constrained. !!T` | array rank/bounds, decimal, constrained call | **7** |

## Modules

### `wet_cast.c` — one cast decision (blocks 3, 4, and every "is it null" question)
Today the decision is spread across the array branch, the generic-instance branch, `variance_fits`,
`array_fits_iface`, `obj_fits_name` and three ad-hoc rules. One function, three answers:

```
int wet_cast_decide(vm, wobj *o, uint32_t token, wet_cast_why *why);   /* 1 yes / 0 no / -1 unknown */
```
- every "yes"/"no" carries a reason string that the refusal messages print verbatim;
- unknown is never collapsed into no (three separate bugs came from that);
- a "no" is an ANSWER: `isinst` pushes null, `castclass` raises `InvalidCastException`;
- the array and interface walks live here, not in the branch that happens to call them.

Acceptance: `dict.cs`, `boxnullable.cs`, `genericnull.cs`, `gtest-linq-02/03`, `gtest-lambda-31`.

### `wet_refl.c` — member objects (class 1, 57 programs)
One object shape for `MemberInfo`: `WOBJ_MEMBER` with *(kind, type_row, type_img, method_row, name,
signature token)*. Everything reflection returns is that shape, so `Name`, `DeclaringType`,
`MemberType`, `Equals` and printing all answer once.
- producers: `Type.GetMethods/GetMethod/GetMembers/GetMember/GetProperties/GetFields/GetConstructors/GetEvents/FindMembers`, `MemberInfo.GetCustomAttributes` (returns an empty array when the attribute table says none, refuses otherwise)
- consumers: `Name`, `DeclaringType`, `MemberType`, `ToString`, `MethodInfo.ReturnType`, `PropertyInfo.PropertyType`
- refuses by name for anything whose value would have to be invented (`GetParameters` arity, generic method args)

Acceptance: `test-xml-037`, `gtest-reflection-*`, the eight `GetMethods` programs in the backlog.

### `wet_native.c` — InternalCall surface (class 2, 19 programs)
Table `{ type, name, arity, kind, impl }` for the natives the BCL actually calls:
`Interlocked.*`, `Thread.*`, `Environment.*`, `DateTime.*`, `Console.*`, `Marshal.AllocHGlobal`,
`RuntimeHelpers.*`, `Type.GetTypeFromHandle`. Each is a small function returning a typed value or a
named refusal — never a plausible guess. Anything not in the table keeps the current behaviour.

Acceptance: the nine `InternalCall` programs in the backlog. (`async.cs` no longer needs the builder modelled specially: `AsyncTaskMethodBuilder.Start` runs `MoveNext` synchronously through the ordinary dispatch path, and the program matches the CLR — it left `exclude.txt` when the gate went 93 same / 0 excluded.)

### `wet_deleg.c` — delegates and events (class 5, 6 programs)
`ldftn`/`ldvirtftn` produce a handle for **any** method token form, including a MemberRef whose parent
is a TypeSpec, resolved through the declaring image. `newobj Delegate::.ctor` binds target + handle;
`Combine`/`Remove`/`GetInvocationList` and `+=`/`-=` through `add_`/`remove_` accessors work on that.

Acceptance: `gtest-lambda-*` delegate programs, `test-*` event programs.

### `wet_fmt.c` — formatting (class 7, 9 programs)
`object_to_string` for: boxed primitives (invariant, same as the CLR), `null` → empty, arrays →
`System.Int32[]`, types with an override → call it, types with none → the full name. `Console.Write`
uses it exclusively, so "no type row" becomes "print the type's name", not a refusal.

Acceptance: the four `no type row` programs, the four `ToString on a row not in metadata` programs.

### `wet_arr.c` — array model (class 8, part)
`rank`, per-dimension bounds, `GetUpperBound/GetLowerBound/GetValue/SetValue` with boxing (now correct),
`Array.Copy` with kind checks. Element kind and element token are already resolved at `newarr`; this
module is the only place that reads them.

Acceptance: `Array.GetUpperBound` programs, `test-621` (explicit layout) later.

### `wet_linq.c` — the Iterator path (class 4, 6 programs)
Not a LINQ implementation: the three casts and the one abstract dispatch that `Enumerable.Select/Where`
perform on `Iterator<T>`, answered through `wet_cast_decide` and the interface map.

Acceptance: `gtest-linq-02/03`, `gtest-lambda-31`.

## Order

1. `wet_cast.c` — it unblocks 3, 4 and stops the "unknown is no" class for good.
2. `wet_arr.c`, `wet_fmt.c` — small, and they remove 16 refusals that are pure formatting/bounds.
3. `wet_refl.c` — the 57-program class.
4. `wet_deleg.c`, `wet_native.c` — 25 programs between them.
5. `wet_linq.c` — falls out of 1 and the interface map.

Each module lands with its acceptance list run on a cleared cache (`rm -rf build/cache`), because a
reused cache reports the previous interpreter's answers — that cost two measurements today.

## Measurement hygiene (learned the hard way)

- The gate caches per program. **Clear it after any interpreter change**: `compiled=N reused=0` in the
  gate line is the only proof that a number belongs to the current binary.
- Every refusal message must name what it read: method row, image, pc, token, blob bytes.
  `[where]`, `[ano]`, `[want]`, `[newarr]` exist because a message without them is a guess.
- A comment that says "a null reference" above a store of `ILV_I4 0` is a bug report, not documentation:
  two of those were found today and both printed as `0` where the CLR prints nothing.

## The target: refusals go to zero, and what is left is `differ`

`same` is not the progress signal and never was: a program is a CHAIN of walls, and the corpus counts
only the last one, which is why four consecutive sweeps sat at 358 while dozens of walls fell. The
signal that moves is **refused**, and the target is **refused = 0**:

```
545 programs
  refused  183  ->  0        every one of these is a missing model, not an unanswerable question
  differ     4  ->  4        real behaviour differences, and these are what "left" means
  same     358  ->  541      follows from the above; never chase it directly
```

An honest refusal survives only where the CLR's own answer is implementation-defined
(`gtest-anontype-11`'s `GetHashCode`, `test-437`'s duplicate enum values) -- those stay recorded, not
asserted, and they are `differ`, not `refused`.

So the module list below is ordered by refusal count, and a module is done when its class's refusals are
zero -- not when some `same` number improves.

## Reflection: what is built, and what the image boundary cost (mg40)

Built and measured: `System.Type::GetMethods` (flags are a MASK -- Public and NonPublic filter
exclusively; no flags means Public|Instance|Static), `MethodBase/MethodInfo::Invoke` (call by handle
through `run_in_image`, arguments unboxed from `object[]`, result boxed), member boxes satisfying
`MethodInfo`/`MethodBase`/`MemberInfo`, parameter boxes `ParameterInfo`, type tokens `Type`. The walk
runs twice over one body -- count, then fill -- so the array length cannot be a guess.

Built, and it was the whole of `test-604`: the walk crosses the image boundary.
`wet_netmeta_type_extends` answers 0 when the base type is outside the image, so
every type extending `System.Object` would lose the inherited members the
framework returns (Finalize, MemberwiseClone). `gm_collect` therefore takes an
image argument: when `type_extends` answers 0 it reads the coded TypeRef token
back with `wet_netmeta_type_extends_token`, names it with
`wet_netmeta_token_name`, resolves that name to an (image, row) pair with
`type_row_of_name`, and recurses under `img_switch` (every metadata read goes
through the CURRENT image buffer, restored on the way out). Measured after the
fix: the framework's four lines and this runtime's four lines agree.

Rule this class keeps teaching: a correct-looking index or flag convention applied to the wrong
table is silent. Every fix in this class was settled by running the framework's own exe and reading
its bytes, not by reasoning about what the BCL "should" return.
