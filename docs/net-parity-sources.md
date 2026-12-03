# Where each parity claim comes from

A conformance fix is a claim about the reference, and a claim needs a source that outranks this
repository's opinions. There are three that do, in this order:

1. **the reference's own output on the same input** — `hosted/mono` compiled by `csc` and run on
   .NET Framework 4.8 is the oracle for every value. A rule below is only adopted when a program
   here already pins it.
2. **the specification** — ECMA-335 (CLI) and the C# language specification, for rules that the
   corpus does not happen to exercise.
3. **the reference implementation's source** — `dotnet/runtime`, when the spec leaves a choice.

Anything none of them fixes is **implementation-defined**, and this runtime makes NO parity claim
about it: the value is recorded as measured, the fixture is marked *recorded, not asserted*, and the
row stays in `docs/parity-backlog.md` instead of being "fixed" toward one CLR version's accident.

## The rules behind the current backlog

| # | rule | source | consequence here | fixture |
|---|---|---|---|---|
| 1 | A default argument is inserted at the **call site**; it is not part of the signature | C# spec "Optional parameters"; Eric Lippert, *Optional argument corner cases, part three* (2011-05-16): "the compiler simply inserts the arguments at the call site" | the IL is `ldc.i4.s 99; callvirt A::Foo2(int)` — the call names **A's row**, and a `new` method of the same name+arity on the derived type is not the callee | `gtest-optional-13` (`return 5` today: `b.Foo2()` must run `A::Foo2` and answer 99, not `B::Foo2`'s 77) |
| 2 | `new` gives a method a **new slot**; `override` reuses the base slot | ECMA-335 II.23.1.10, *Flags for methods [MethodAttributes]*, `NewSlot` 0x0100 | a same-name, same-arity method on the runtime type is NOT an override, so dispatch may not prefer it over the row the call site named | `gtest-optional-13`, `genoverload.cs` |
| 3 | `ldftn` pushes a pointer to **the method the token names**, non-virtually; `ldvirtftn` is the one that resolves through the object | `OpCodes.Ldftn` / `OpCodes.Ldvirtftn` (FE 06 / FE 07); ECMA-335 Partition III, `ldftn` | `base.M` compiles to `ldftn X::M`, so a delegate built from it must run `X::M` — the override is the wrong answer even though the receiver's runtime type declares it | `test-283` (`return 1` today: `base.Foo` must answer 1, not `Y.Foo`'s 0) |
| 4 | `==` on two delegates is `Delegate.op_Equality`, i.e. **same target and same method** — not reference identity | `Delegate.op_Equality` docs; measured here: two constructions from one target+method compare equal, two different targets do not | `_value == M` after `_value = M` is `true`; a reference compare answers `false` | `test-644` (`return 2` today) |
| 5 | Variance is a property of the **type parameter** (`in`/`out`), and `isinst`/`castclass` apply it to the instantiation check | ECMA-335 II.22.20, the `GenericParam` table's `Flags` column (`Covariant` 0x0001, `Contravariant` 0x0002); "Variance in Generic Interfaces" for which direction each maps | `IIn<in T>`: an `IIn<string>` is **not** an `IIn<object>`; an `IIn<object>` **is** an `IIn<string>`. `IOut<out T>` maps the other way. An instantiation check that compares the open type and ignores the direction answers both questions `true` | `gtest-variance-8` (`return 2` before this rule: `a_string is IIn<object>` must be false) — **fixed, `mg24`**, plus `hosted/progs/variance.cs` for all six quadrants |
| 6 | `box` of a `Nullable<T>` with no value is a **null reference**; with a value it is a box of the underlying `T` | ECMA-335 Partition III, `box`; measured: the CLR prints `null` for it | a boxed null nilable must not be printed as its type name, and `unbox.any` of a nilable reads a box of `T` | `gtest-134` (CLR `null`, this runtime `System.Nullable`1) — **fixed, `mg27`**, together with `unbox.any` (III.4.33) and `constrained.` on a struct |
| 7 | `ValueType.GetHashCode` is **implementation-defined**: .NET Framework hashes the FIRST non-static field only; .NET Core changed the algorithm | `ValueType.cs`, quoted in full at stackoverflow.com/q/3841602; `ValueType.GetHashCode` docs say nothing about the algorithm | anonymous types do not override `GetHashCode`, so their hash is that of the first field — matching ONE CLR version's accident. **No parity claim**: the fixture must not assert a number | `gtest-anontype-11` (CLR `-2099011756`, here `1992580592`) — recorded, not a target |
| 8 | `S[]` implements `IList<T>` and its base interfaces when an implicit reference conversion exists from `S` to `T` — so `typeof(IList<A>).IsAssignableFrom(typeof(B[]))` is **true** for `class B : A` | C# language specification §17.2.3 ("Arrays and the generic collection interfaces"), §17.6 (array covariance) | an `IsAssignableFrom` that compares array rows and interface arguments without the element's reference conversion answers false | `gtest-285` (CLR `True`, this runtime `False`) — **measured, not yet implemented** |
| 9 | Two enum members with the same value have **no canonical name**; the framework answers whichever index its search over the sorted literals lands on | measured twice against the reference, contradicting itself within one declaration | `enum E : sbyte { a = -3, b = d, c = T2.E2.B, d }` answers "a" for -3 and "d" for -2. **Record, do not assert**; this runtime answers the first declared match | `test-437` (CLR `d`, here `b`) — recorded |
| 10 | A double's `ToString` on .NET Framework is G15, not shortest-round-trip | measured, and recorded in `docs/net-parity.md` | `printf("%.15G")` plus the CLR's spelling of the specials | `floatarr.cs`, `hosted/progs` |

## What follows from these for the backlog

- Rows 1–6 are **defects in this interpreter**, each with a named rule and a fixture that already
  fails, so each is a fix rather than an investigation.
- Row 7 is **not** a defect. The number it prints is a different CLR version's algorithm, and the
  honest move is to keep the measured pair and stop calling it a difference: `hosted/progs/exclude.txt`
  is for programs this runtime refuses by design, and this one belongs in the docs as
  "implementation-defined, no parity claim".
- Row 8 is already implemented.

## Finding the landing point of a silent program

`tools/triage.py` re-runs every differing program under both runtimes. A program that prints nothing
because `Main` returned 5 is not the same failure as one that printed nothing because it refused:
`[main returned 5]` on stderr names the exact `return 5;` in the source, and the runner now exits
with that code. Nine of the eighteen open differences are of this shape — before the runner reported
it, all nine were one row in the log, "empty output".

### Statics of an instantiated generic type

- **Claim**: `static` fields of a generic type belong to the INSTANTIATION, and its `.cctor` runs
  once per instantiation; `Foo<int>.n` and `Foo<string>.n` are different variables.
- **Evidence**: measured against the reference, not quoted from a document. Fixture
  `hosted/progs/genstatics.cs` (`static int n`, `static string tag` assigned in the .cctor) run on
  `C:/Windows/Microsoft.NET/Framework64/v4.0.30319` prints `2|init / 1|init / 2|init`; the
  interpreter printed `3|init` three times before the fix and prints the reference's answer after.
  `tools/gate.exe` closes the loop line by line.
- **Not claimed**: no clause number and no quotation from ECMA-335 or from CoreCLR/Mono sources is
  asserted here. The implementation analogues were consulted (CoreCLR carries a dynamic-statics
  table indexed per instantiation; Mono keeps static data per vtable), but their file contents were
  not retrieved cleanly enough to quote, and an unverified citation is worse than a measured one.
- **Consequence in code**: `static_slot_k` treats the instantiation's own block as the run-once
  state, so no separate flag can fall out of step with the cells.
