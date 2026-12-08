# ".NET replacement" — what that means, measured

WET's one-line pitch is "WuBu's .NET". That sentence hides two different claims,
and they have very different costs. This page separates them so the parity work
has a target that can be scored.

## The two claims

**A. App framework parity (WPF).** A declarative UI stack: element tree,
measure/arrange layout, routed input, controls, styling. Counterpart:
`PresentationFramework` — `FrameworkElement`, `Panel`, `Control`
(<https://learn.microsoft.com/dotnet/api/system.windows.frameworkelement>).

**B. Runtime parity (CLR/BCL).** ECMA-335, *Common Language Infrastructure*,
Partitions I–VI (<https://ecma-international.org/publications-and-standards/standards/ecma-335/>):

| partition | content | WET today |
|---|---|---|
| I | CTS, Virtual Execution System, CLS | none |
| II | metadata: physical layout, table set, `ilasm` semantics | none |
| III | CIL instruction set | none |
| IV | profiles + libraries (`CLILibrary.xml`) | none — the BCL is Wua's stdlib |
| V | debug interchange format | none |
| VI | annexes, sample ILAsm programs | none |

So: **in sense A WET is a real, small implementation; in sense B it is at zero.**
Saying "complete .NET framework replacement" without that split is not a claim
anyone can check.

## WET measured against WPF

Conditions: `git describe` at the commit that added this file, `wc -l` over the
repo's `*.c`/`*.h`, `make test` on Windows/gcc 16.1.

- **Size**: 1,822 lines of C11 in the 7 framework sources (2,489 with the
  public and internal headers), measured 2026-11-30 with `wc -l` — 10 controls (`label`,
  `button`, `textbox`, `checkbox`, `listbox`, `progress`, `slider`,
  `separator`, `groupbox`, `image`), 4 panels (`stack`, `dock`, `canvas`,
  `grid`), 13 events, one `messagebox`.
- **Tests**: 143 checks, 0 failures — 76 framework, 45 Lua-binding, 22 framebuffer
  pixel/hit-test. Conditions: Windows 11, gcc 16.1.0 (WinLibs POSIX UCRT),
  `mingw32-make test CC=gcc`, 2026-11-30.
- **Present and WPF-shaped**: two-pass measure/arrange, panel-owned layout,
  bubbling handlers, `wet.find(id)` proxy over the live widget, Lua table DSL in
  place of XAML.

WPF's counterpart surface, absent here:

| WPF area | what it gives you | WET |
|---|---|---|
| Dependency properties | inheritance, coercion, change notification, animation targets | plain fields |
| Styles / templates (`ControlTemplate`, `DataTemplate`) | re-skin without touching logic | none |
| Data binding (`Binding`, `INotifyPropertyChanged`, converters) | model→view without glue code | manual `onchange` handlers |
| Resources / `ResourceDictionary` | themeable assets, lookups up the tree | none |
| Animation / storyboards | declarative transitions | none |
| Text stack (`TextBlock`, `FlowDocument`, rich text, IME) | real typography | single-line string draw |
| Input: commands, `ICommand`, focus scopes, input bindings, drag/drop | the rest of the event model | click/focus/key/mouse raw events |
| Accessibility (`AutomationPeer`, UIA) | screen readers | none |
| Control set | ~60 first-party controls + `ItemsControl` virtualization | 10 controls, no virtualization |
| XAML compiler, markup extensions, `x:Name` scopes | tooling | Lua runtime construction only |

## What a gate would have to assert

The repo's own docs named the missing one: a **headless applet host** that loads a
fixture, runs layout, renders, and asserts both the pixels and the hit-test rects.
That gate now exists -- `hosted/vbe_fb.c` plus `hosted/wet_fb_test.c`, 22 checks.
The in-memory framebuffer rasterises what the framework paints, so the tests read
back concrete themed colours at concrete coordinates instead of only asserting the
tree shape and geometry.

Order that follows from the table:

1. ~~**Headless fixture host**~~ — **done** (`test_wet_fb`, 22 checks):
   fixture tree → layout rects → framebuffer bytes in `hosted/vbe_fb.c` →
   assert colour and hit rects. A regression that paints the wrong pixels now
   fails a test instead of passing silently.
2. **Property/notification layer** — the prerequisite for binding, styling and
   animation; without dependency-property semantics each of those is a re-write.
3. **Templates + resources** — the difference between a widget kit and a
   framework; also the only way to prove skins are data.
4. **Binding** (`onchange` is not binding; needs a path language and change
   notification).
5. **Text and input depth** (multiline, selection, IME, commands).
6. Accessibility and virtualization last — they constrain every control's
   internal model, so they are cheaper once the property layer is stable.

Sense B (CLR/BCL) is a separate project, not a WET milestone: metadata tables,
CIL, a VES and a BCL subset. Nothing in the current tree is a step toward it
except the C11 substrate itself, and pretending otherwise would make the
roadmap unfalsifiable.

## Sense B, first slice: an ECMA-335 metadata reader that agrees with the CLR

`wet_netmeta.c` (reader) and `hosted/wet_netmeta_test.c` (gate) parse a managed PE end to
end: DOS header -> PE -> CLI header -> metadata root -> `#~` table stream -> `#Strings` ->
TypeDef (0x02) and MethodDef (0x06) rows. No execution, no allocation of the caller's.

Measured on `C:\Windows\Microsoft.NET\Framework64\v4.0.30319\mscorlib.dll`
(Windows 11, gcc 16.1.0, 2026-11-30), `make test`:

    assembly=mscorlib types=3356 methods=29257 typerefs=0 fields=14718 params=38810
    streams=5 tables=31 strings=436240 bytes blob=286012 bytes corflags=0x00000009
    === wet_netmeta: 18 pass, 0 fail ===

Oracle: the CLR itself. `[Reflection.Assembly]::LoadFrom(...).GetTypes().Count` reports
**3354** types for the same file. The three-way reconciliation is exact and every
difference has a named cause:

| ours | CLR | cause |
|---|---|---|
| 3356 TypeDef rows | 3354 types | `+1` for `<Module>` (reflection omits it) and `+1` for `System.Runtime.Remoting.Proxies.__TransparentProxy`, which reflection does not surface |

Method counts agree once the CLR's own exclusions are accounted for: 29,257 MethodDef rows
against 25,443 `GetMethods(...)` results, the 3,814 difference being `.ctor`/`.cctor`,
which `GetMethods` never returns.

Two deviations found by the comparison, both now written down rather than papered over:

* a NESTED type has an EMPTY namespace in metadata, while reflection reports it with the
  enclosing type's namespace (`SystemTime` here, `Microsoft.Win32.SystemTime` there). So a
  name-by-name diff needs the NestedClass table (0x29) to rebuild nesting; that is the next
  slice, and until then the reader's flat names are correct-as-metadata, not as-reflection.
* the coded-index width rule is `(max rows) << tag bits >= 65536 -> 4 bytes`, NOT
  `max rows >= 65536`. Getting that wrong made CustomAttribute rows 8 bytes instead of 12
  and drifted every later table by 105,584 bytes; the Assembly name came out empty and the
  method ranges overlapped. The failure was invisible in the counts (they were right) and
  only showed up as garbage where a known row should have been.

### Nested names: the flat diff is now exact, and it was the NestedClass table

`wet_netmeta_types()` now fills `enclosing` from NestedClass (0x29), and the gate rebuilds the
CLR's `Outer+Inner` form (enclosing chain joined by `+`, outermost type's namespace in front).

Comparing the FULL name multiset against `[Reflection.Assembly]::LoadFrom(mscorlib).GetTypes()
| % FullName` for the same file:

    rows ours: 3356      clr: 3354      multiset equal: False
    ours-only: <Module>, System.Runtime.Remoting.Proxies.__TransparentProxy
    clr-only : (none)

Nothing the CLR reports is missing, and the two extras are exactly the two rows reflection
does not surface. That is the strongest form the check can take without executing IL: every
namespace, every nesting edge and every generic arity in mscorlib 4.8 matches.

`make test` now: 76 framework + 45 Lua binding + 22 framebuffer + 25 metadata = **168 checks,
0 failures**.

## Sense B, second slice: the CIL decoder, audited over every body in mscorlib

`wet_cil.c` parses method body headers (tiny and fat, II.25.4) and decodes the instruction
stream. Measured on mscorlib 4.8, `make test`:

    types=3356 bodies=23047 (tiny=14730 fat=8317) abstract=3442 unreadable=0
    instructions=532808 branches=44995 switch_cases=1760 bad_targets=0 bad_bodies=0
    === wet_cil: 9 pass, 0 fail ===

The audit is the point, not the count. Two invariants catch a desynchronised decoder, which
is the failure mode that otherwise looks like success: decoding must consume each body
exactly to its `code_size`, and every branch/leave/switch target must land on an instruction
BOUNDARY. A decoder with one wrong operand width still "decodes" — it just invents
instructions, and its boundaries drift out from under the targets.

That happened. The first table was generated from `dotnet/runtime`'s `opcode.def`, which
lists 169 entries; the runtime's real opcode set is 226. Every opcode missing from the table
defaulted to "no operand", so `ldelem.any`, `stelem.any`, `unbox.any`, `refanyval`,
`mkrefany` and `ldtoken` swallowed nothing, the stream shifted, and the audit reported:

    558,892 instructions   bad_targets=1690   bad_bodies=12

The table now comes from the runtime's own `System.Reflection.Emit.OpCodes` enumeration
(226 entries, operand types included), and the same program reports 532,808 — 26,084 of the
earlier "instructions" were artefacts of the desync.

Regenerating that table is a scripted step, not a hand edit: operand widths are exactly the
kind of thing a human transcribes wrongly.

## Sense B, third slice: signatures, cross-checked against the Param table

`wet_sig.c` decodes compressed integers and the recursive Type grammar (II.23.2), so a
method's parameters, return type and locals are known rather than guessed. On mscorlib 4.8:

    signatures=26489 params=34005 generic=399 decode_failures=0 count_mismatches=0
    fat_bodies=8317 local_sigs=7026 locals=20844 max_locals=42 local_failures=0
    === wet_sig: 11 pass, 0 fail ===

The check that makes this evidence rather than a smoke test: ECMA-335 II.22 says a Param row
exists for each parameter, so for every method the signature's ParamCount must equal the
number of Param rows its ParamList range owns. Those numbers come from different places --
one from the #Blob heap, the other from a table range -- so agreement is not a tautology.
178 methods disagreed until the rule for `Sequence == 0` was applied: that row describes the
RETURN value, not a parameter.

The bug this slice existed to find: **TypeDefOrRef inside a signature is a compressed value
with two tag bits (II.23.2.8), not a raw 4-byte metadata token.** Reading it as 4 bytes
desynchronised every signature that mentioned a named type:

    12,523 of 26,489 signatures failed to decode
    4,300 of 8,317 local signatures failed

With the compressed read: zero failures, and 10,000+ local variables now decode. A
signature stream is unforgiving in the same way the opcode stream is -- one wrong width and
everything after it is noise -- which is why the count cross-check is worth more than the
"it parsed" result.

## Sense B, fourth slice: every body abstract-verifies (23,047 / 23,047)

`wet_cil_verify_stack()` walks a body's control-flow graph and proves three things without
running it: the evaluation stack never goes negative on any path, every merge point agrees
on its depth, and every `ret` leaves the stack empty. On mscorlib 4.8:

    bodies=23047 verified=23047 failed=0
    === wet_cil_stack: 5 pass, 0 fail ===

The gate also asserts it can FAIL: a body that returns a value from a void method, and one
that leaves a value on the stack at `ret`, are both refused. A verifier that accepts
everything would pass a suite of real assemblies without proving anything.

Getting to 23,047 took four corrections, each found by the count rather than by reading:

| what was wrong | bodies failing |
|---|---|
| conditional branches treated as terminal (they fall through) | 1,205 |
| `leave.s` (0xDE) missing from the terminal list, so a catch handler was entered by fallthrough with an empty stack | 836 |
| generic calls (`MethodSpec` 0x2B tokens) not resolved to their signature, so the callee's pop count was unknown | 158 |
| `switch` base computed as `next + 4 + n*4` when `ins.size` already covered the whole instruction | 0 after the fix |

The lesson that keeps repeating in this repo: the aggregate count is the instrument. Each of
those four was invisible in a spot check and obvious as "1,205 of 23,047 differ".

Stack effects for `call`, `callvirt`, `calli` and `newobj` come from the callee's SIGNATURE,
which is why this slice needed the previous one; `ret` pops this method's own return value.

## Sense B, fifth slice: exception clauses, and every handler body now verifies

`wet_cil_eh_parse()` reads the fat header's extra section (II.25.4.6): Kind, DataSize, then
small (12-byte) or fat (24-byte) clauses. The verifier seeds every handler entry from the
table — a catch or filter handler starts with the exception object on the stack (depth 1), a
finally or fault starts empty — so handler bodies are verified instead of skipped.

    bodies=23047 verified=23047 failed=0
    eh_bodies=1456 clauses=1920 catch=610 filter=0 finally=1303 fault=7 bad_ranges=0
    === wet_cil_stack: 9 pass, 0 fail ===

Two honest notes about that line:

* **filter=0**. mscorlib 4.8 contains no filter clauses, so the filter path is implemented
  and never exercised by this gate. It is not claimed as tested.
* the clause count is cross-checked against an INDEPENDENT signal: the fat header's own
  "more sections" flag (bit 0x08) must agree, for every body, with whether a clause table
  was found. They agree on all 23,047.

The small/fat clause distinction is where a parser goes wrong quietly: reading 12-byte
clauses with a 24-byte stride yields a plausible first clause and nonsense after it, and
the counts still look like counts. `DataSize` settles it — 52 bytes is four small clauses,
not two fat ones.

The verification boundary is now stated rather than implied: every body in the assembly
verifies from offset 0 along all control flow, including every catch, finally and fault
handler. It does not verify filter clauses (none present) and it does not execute IL.

## Sense B, sixth slice: the interpreter runs real mscorlib methods

`wet_ilvm.c` is a stack machine over the opcode subset arithmetic helpers are written in:
constants, arguments, locals, integer and double arithmetic, comparisons, every branch form,
`switch`, `dup`/`pop`, and recursive `call` into other methods of the same assembly.

    ok   Math.Abs -> 7 (expected 7)
    ok   Math.Abs -> 1234567890123 (expected 1234567890123)
    ok   Math.Min -> 3 (expected 3)
    ok   Math.Max -> 9 (expected 9)
    ok   Math.Min -> -5 (expected -5)
    ok   Math.Sign -> -1 / 0 / 1
    ok   Math.Min -> -5  Math.Max -> 2      (the int64 overloads)
    ran=10 matched=10 skipped=1
    === wet_ilvm: 13 pass, 0 fail ===

Oracle, the same ten calls in the CLR:

    [Math]::Abs(-7); [Math]::Abs([int64]' -1234567890123 '); [Math]::Min(3,9); [Math]::Max(3,9);
    [Math]::Min(-5,2); [Math]::Sign(-42); [Math]::Sign(0); [Math]::Sign(42);
    [Math]::Min([int64]-5,[int64]2); [Math]::Max([int64]-5,[int64]2)
    -> 7  1234567890123  3  9  -5  -1  0  1  -5  2

The one skip is `Math.Abs(double)`: it has no body in this assembly (native), and the
interpreter says so instead of inventing a value. That distinction is asserted: a method it
cannot run must fail with a reason.

Implementation notes that matter for correctness:

* I4 values are kept sign-extended from 32 bits and every int32 operation re-masks. Doing the
  arithmetic in int64 throughout would make `Math.Abs(int.MinValue)` and any `blt` on
  negative numbers disagree with the CLR.
* the argument-to-overload match goes through the SIGNATURE (`int32` vs `int64` vs `float64`),
  because `Math.Abs` exists three times in this type and picking by name alone silently runs
  the wrong one.

## Coverage, not check counts

A growing list of checks is not progress toward ".NET parity" -- it is a list of things this
repo already knows how to do. The measurement that matters is how much of a real assembly the
runtime can actually RUN, so `make dotnet-coverage` reports it and ranks what blocks the rest:

    bodies=25252 runnable_without_object_model=5049 (19.99%) instructions=590346
    blocking opcodes (bodies blocked), top 12:
      ldfld       9033     newobj      7399     throw       4876     ldsfld      2146
      callvirt    9030     ldstr       5620     stfld       4754     newarr      1674

That number is the honest one: **one body in five** runs. And the ranking says where the next
work is, in order, measured rather than guessed -- `ldfld`/`callvirt`/`newobj`/`stfld` are the
object model, roughly 9,000 bodies each, and the interpreter has none of it. Adding more
opcodes before an object model would move the percentage from 20% to maybe 22% and would not
make a single real program run.

The earlier slices are still worth having -- they are what makes this measurement possible at
all -- but "210 checks, 0 failures" was a self-assessment. 19.99% is a fact about the
counterpart.

## Sense B, seventh slice: the object model, and a coverage number that moved

The blocker ranking in the previous section said the object model was the next work: `ldfld`,
`callvirt`, `newobj`, `stfld`, `ldstr`, `newarr` -- roughly 9,000 bodies each. This slice builds
it for reference types:

| piece | how it is done |
|---|---|
| instance fields | one slot per field, laid out base-first over the runtime type's chain |
| static fields | per-type storage, zeroed on first use (CLI statics start zeroed) |
| `newobj` / `callvirt` | object allocation + dispatch by name and signature over the runtime type's chain |
| `ldstr` | #US heap decoded to UTF-16 code units |
| arrays | `newarr`, `ldlen`, the whole `ldelem.*`/`stelem.*` family, element kind from the array's type token |
| boxing | `box`, `unbox.any` (a boxed value is a one-slot object) |
| type tests | `castclass`, `isinst` by walking the inheritance chain |
| markers | `volatile.`, `unaligned.` are no-ops in a single-threaded interpreter; `tail.` runs as a normal call (so tail recursion still costs stack) |

**Field layout is computed, not assumed.** ECMA-335 does not order TypeDef rows, and mscorlib
has 246 forward base references out of 2,928, so a type's inherited slot count comes from walking
its chain to the root with a depth guard -- not from "the base was already laid out".

### The oracle is the CLR running the same IL

`hosted/fixtures/objmodel.cs` is compiled by `make fixture` with the .NET Framework's own
`csc.exe`, and the gate runs its static methods in both runtimes:

    ObjectProbe   -> 7      FieldProbe -> 14     VirtualProbe -> 12   StaticProbe -> 3
    ArrayProbe    -> 30     ChunkProbe -> 172    NodeProbe    -> 12345 GrowProbe   -> 147

The expected values are what the CLR prints:

    [Reflection.Assembly]::LoadFrom('build/objmodel.dll').GetType('Probes')

One probe (`CrossProbe`) builds a `List<int>` -- a type from ANOTHER assembly -- and the gate
asserts the interpreter **refuses** it with a reason rather than returning a wrong number. That is
the honest boundary of this slice: one image, no cross-assembly metadata resolution, no generics.

### Two bugs the fixture found that mscorlib's arithmetic helpers could not

1. **MemberRefParent has a THREE-bit tag, not two** (II.24.2.6: TypeDef, TypeRef, ModuleRef,
   MethodDef). Decoding it with two bits shifted every parent by one table: `System.Object::.ctor`
   resolved to an unrelated attribute type, so every constructor's base call failed.
2. **Arguments and locals shared one array.** The frame kept `arg[i]` and `loc[i]` in the same
   slots, so `ldloc.0` was `this` in any instance method that had locals. `Math.Abs` has one
   argument and no locals, which is exactly why the arithmetic tests never saw it: a grow loop
   loaded a field into "local 0" and read a reference where it expected its own array.

Also fixed: `call`/`callvirt` must pop the receiver. The parameter count alone left `this` on the
stack, so inside a constructor the first ARGUMENT became `this` and the base constructor wrote
through a null pointer.

### What the number says now

    bodies=25252 opcode_clean=16723 (66.22%) call_closed=13032 (51.61%) instructions=590346

Two numbers, because one would flatter the interpreter. `opcode_clean` counts bodies whose every
opcode is implemented; `call_closed` additionally requires every `call`/`callvirt`/`newobj` target
to be a MethodDef with an IL body **in this image**. The 19.99% reported earlier was the first
kind and it was labelled as if it were the second; both are printed now.

The new blocker ranking is the honest work list for the next slice, and the top three are one
thing:

    throw 4876   leave.s 1644   endfinally 1227   ldflda 827   ldtoken 788
    initobj 541  ldelema 321   stind.i4 297      constrained. 201

**Exception handling** is 7,747 of those bodies; managed pointers (`ldflda`, `ldelem`, `ind.*`)
are next; `initobj`/`constrained.` are value-type storage, which needs real struct layout rather
than the one-slot-per-field model this slice uses for references.

## Sense B, eighth slice: exception handling, and 85% of bodies opcode-clean

The previous section's work list was one thing at the top -- `throw` 4,876, `leave.s` 1,644,
`endfinally` 1,227 -- so this slice is the exception machinery (ECMA-335 II.25.4.6 clauses,
III.3.41 `leave`/`endfinally`):

| piece | rule implemented |
|---|---|
| `leave` / `leave.s` | empties the evaluation stack, runs every finally the jump exits, cannot leave a finally handler |
| `throw` | one unwind per frame: walk clauses innermost-first, run each exited finally, transfer to the first catch whose type admits the object |
| `endfinally` | resumes the unwind; everything nested inside the region just left is marked finished, so a finally never runs twice |
| `rethrow` | re-raises the object the current catch handler received |
| faults | run on the throw path only, never on `leave` |
| filters | **refused with a reason**: mscorlib 4.8 contains none, so implementing them would be untested code |

A clause is marked once considered, which is what makes the outward walk terminate. An
exception that leaves a frame is propagated to the caller's frame at the call instruction, so a
`try` in the caller catches a `throw` in a callee.

### The oracle is split, and the split is stated

* **try/finally** is compared against the CLR running the same fixture IL:
  `FinallyProbe` 5, `FinallyLoopProbe` 6, `NestedFinallyProbe` 133.
* **throw/catch** has no CLR oracle and cannot have one: every exception type lives in
  mscorlib, a one-image interpreter cannot construct one, and C# refuses to emit `throw` of
  anything else (`CS0155`). That half lives in `hosted/fixtures/throw.il`, is assembled with
  `ilasm`, and is checked against the ECMA rules instead: `ThrowProbe` 7 (a catch receives the
  object) and `FinallyOnThrow` 103 (a finally runs during the unwind, then the outer catch).
  The CLR refuses to run that assembly, by design.

### The bug the nested probe caught

`NestedFinallyProbe` printed **1332** where the CLR prints **133**. Resuming the handler search
at the try's own start offset meant the search could see clauses *nested inside* the region just
left, so the inner finally ran a second time after the outer one. The fix is to mark every
clause contained in the exited region as finished for that unwind.

### Coverage

    bodies=25252 opcode_clean=21534 (85.28%) call_closed=15494 (61.36%) instructions=590346

From 19.99% at the start of this session's WET work: 66.22% after the object model, 85.28% with
EH. `call_closed` -- the stricter number, which also demands that every call target is an IL body
in this image -- went 51.61% -> 61.36%.

The remaining blocker ranking is now **managed pointers and value-type storage**, not control
flow:

    ldflda 827   ldtoken 788   initobj 541   ldelema 321   stind.i4 297
    stind.ref 202   constrained. 201   ldind.i4 198   ldsflda 152   ldftn 152

That is the next slice: an address (`&field`, `&elem`, `ldtoken` handles) as a first-class value,
and real struct layout instead of one slot per field.

## Sense B, ninth slice: managed pointers, and 93% of bodies opcode-clean

The blocker list after EH was all one feature: `ldflda` 827, `ldelema` 321, `stind.*` ~700,
`ldind.*` ~550, `ldsflda` 152.

A managed pointer (`ILV_ADDR`) is **a pointer to the `wet_ilv` that holds the value**. Object
fields, array elements, static slots and frame locals are all contiguous `wet_ilv` storage, so
one representation covers every addressable location, and `ldind`/`stind` are a typed load and
store against it. A byref to a local stays valid because a callee runs while its caller's frame
is alive.

Implemented: `ldarga`/`ldloca`, `ldind.i1/u1/i2/u2/i4/u4/i8/i/r4/r8/ref`, `stind.*` (all),
`ldflda`, `ldsflda`, `ldelema`, `ldobj`, `stobj`, `cpobj`. Three CLR-compared probes:
`RefParamProbe` 43 (a `ref` parameter written through `ldarga`), `ElemAddrProbe` 20 (`ref t[2]` at
a call site) and `ObjCopyProbe` 75 (`ref p.Y`).

**A one-byte table error worth recording.** `stind.i4` is 0x54 and `ldind.ref` is 0x50; the first
version of this slice listed `ldind` as 0x46..0x52 and `stind` as 0xDF..0xE9, which both shifted
the table. The symptom was `unsupported opcode 0x54` reported from *inside the callee* -- the
caller's `call` looked fine. Refusals now name their opcode and IL offset, which is what made
this a two-minute diagnosis instead of a bisect.

### Coverage

    bodies=25252 opcode_clean=23478 (92.97%) call_closed=16496 (65.33%) instructions=590346

19.99% -> 66.22% (object model) -> 85.28% (EH) -> 92.97% (managed pointers). What is left is no
longer control flow or memory access:

    ldtoken 788   initobj 541   constrained. 201   ldftn 152   localloc 76
    sizeof 69     add/sub/mul.ovf ~87   ldvirtftn 10   readonly. 9

Three different features remain: **runtime handles** (`ldtoken`, `ldftn`, `ldvirtftn` -- delegates
and reflection, which need function pointers as values), **value-type storage** (`initobj`,
`constrained.`, `sizeof`, and struct fields generally), and checked arithmetic (`.ovf`, whose
overflow path needs an `OverflowException` this one-image interpreter cannot construct).

## Sense B, tenth slice: structs as values, 94.96% of bodies opcode-clean

Phase A gave layouts; this is phase B, where structs can actually hold values.

**The representation.** A struct value is a `wobj` of kind `WOBJ_VAL` whose slots *are* its
fields, with nested structs as nested wobjs. There are no byte offsets, so `ILV_ADDR` stays what
it was -- a pointer to a slot -- and one address type covers both a scalar field and a struct.

**Value semantics are copies.** Every load and every store copies (`copy_val`). That is what makes
`Pt b = a; b.X = 9;` leave `a` alone: the probe returns **109** where an aliasing implementation
returns 909. The cost is one allocation per struct read; the alternative is inline structs on the
evaluation stack, which needs the byte model that was rejected above.

**Three resolution cases for the object operand of `ldfld`/`stfld`.** A reference, an address of a
*struct* (materialise the wobj into the cell if this is the first touch -- a zeroed local is a
zeroed struct), or an address of a *scalar field* (`ref int x`: the address designates the field
itself, so read/write through the cell). Collapsing the last two into one case is what broke
`Inc(ref p.Y)` while the struct probes passed.

Also: `newobj` of a value type passes an **address** as `this`, because CIL defines it as
`ldloca` + call; passing a reference made `ldarg.0` copy the struct and the constructor's writes
land in the copy. `initobj` zeroes *through* the pointer (III.4.9). `sizeof` reads the layout.
`box`/`unbox.any` copy in and out, so a boxed struct is isolated from its source.

### The bug that mattered

`stfld` poped the value, then read the object from `f.st[f.sp]` -- which after the pop is the
value again, not the object beneath it. Two-item opcodes must index `sp-1` and `sp-2` *before*
adjusting `sp`. The symptom was a null-reference from inside a constructor. A `WET_TRACE` line
printing the method name, pc, sp and the operand's kind found it in one run.

### Measurements

    bodies=25252 opcode_clean=23980 (94.96%) call_closed=16691 (66.10%) instructions=590346
    CLR agreement: CopyProbe 109, InitObjProbe 7, FieldProbe 56, NestedProbe 901, MethodProbe 33

19.99 -> 66.22 -> 85.28 -> 92.97 -> 94.96. The remaining opcode blockers are `ldtoken` 788,
`constrained.` 201, `ldftn` 152, `localloc` 76, the `.ovf` forms ~87 -- and every one of them is
consumed by a call into *another assembly*, which a one-image interpreter cannot make. The gating
constraint is no longer the opcode set. It is the image boundary: `call_closed` (66.10%) is the
number that says what fraction of bodies could run even with every opcode implemented.

## Sense B, eleventh slice: a second image, and what it actually buys

The previous slice ended with a claim: the opcode set is no longer the binding constraint, the
image boundary is. This slice tests that claim by removing the boundary.

**Mechanism.** `wet_ilvm` holds up to four images. `vm->buf/len/rt` remain the CURRENT image;
a call into another assembly swaps them, runs the callee to completion and swaps back, with each
image keeping its own lazily built type/field cache. A frame captured its own buffer when it
started, so nothing it does can observe another image. Resolution: a `MemberRef` whose parent is
a `TypeRef` is looked up by namespace+name in each other image, then the method by name and
signature; when both are found the call target becomes a `MethodDef` in *that* image.

**The probes are the CLR's numbers.** `Math.Abs(-7) + Math.Abs(5)` = 12 and
`Math.Min(11,4)*100 + Math.Max(11,4)` = 411, both computed by mscorlib's own IL running inside
this interpreter. `Math.Abs` calls `Math.AbsHelper`; the trace showed the inner call resolving
through a MethodDef token and failing until a token's default image became "the current one"
rather than 0 -- a token only means something inside the image it came from.

**Measured, and this is the part worth keeping:**

| assembly | bodies | opcode_clean | call_closed | call_2img |
|---|---|---|---|---|
| `objmodel.dll` (an app) | 42 | 100.00% | 78.57% | **97.62%** |
| `mscorlib.dll` (the BCL) | 25252 | 94.96% | 66.10% | 66.10% |

`call_2img` counts a call as closed when the `MemberRef` names a type and method that exist with
an IL body in the reference image. For an **application assembly** the second image closes almost
everything: 78.57% -> 97.62%. For **mscorlib itself** it changes nothing at all, because
mscorlib's remaining calls are `[MethodImpl(InternalCall)]` methods that have no IL body in any
managed assembly. Two different walls, and only one of them is an image boundary.

**Still refused, with a reason:** `newobj` of a type outside the current image (object storage is
per-image), and `constrained.`/`ldtoken`/`ldftn` as before.

## Sense B, twelfth slice: intrinsics, for the methods that have no IL anywhere

`[MethodImpl(MethodImplOptions.InternalCall)]` means the runtime implements the method in native
code: there is no IL body in any managed assembly, so no amount of image loading will reach it.
The only way to support one is to implement it, and the only honest way to implement it is to
prove it against the CLR on the same IL.

The table starts with `System.String`: `get_Length`, `get_Chars`, `Concat(string,string)`,
`op_Equality`, `op_Inequality`, `Equals(string,string)`, `GetHashCode`, `Substring(int)`,
`Substring(int,int)`. Our strings are `WOBJ_STR` -- a wobj whose slots are UTF-16 code units -- so
each of these is a few lines over that representation, and `Concat`/`Substring` allocate a new
string rather than aliasing, because the CLR's strings are immutable.

An intrinsic is consulted **after** every loaded image has been searched, so real IL always wins.
Two dispatch paths needed it: `call` through a `MemberRef` (`a + b` is `String::Concat`), and
`callvirt` on a *string*, whose runtime type row is 0 -- `a.GetHashCode()` compiles to
`callvirt object::GetHashCode()` and lands in the "no type row" branch, which is exactly right:
the CLR dispatches it to String's override, so the interpreter does too.

### Probes (CLR numbers, computed from the same IL)

    LengthProbe 5   CharProbe 212   ConcatProbe 5101   EqualsProbe 111
    SubstringProbe 399   SubstringOpenProbe 302

`GetHashCode` is the one entry in this table that is **not** the CLR's value: .NET Framework's
string hash is unspecified and version-dependent, so the interpreter uses FNV-1a over the code
units and the probe only asserts that equal strings hash equal on both sides. That is stated in
the table's comment rather than left for a reader to discover.

### Measured

| assembly | bodies | call_closed | call_2img | call_any |
|---|---|---|---|---|
| `objmodel.dll` (app) | 48 | 68.75% | 87.50% | **97.92%** |
| `mscorlib.dll` (BCL) | 25252 | 66.10% | 66.10% | 66.10% |

### The program gate: a whole program, run twice

Probes answer one method at a time. `make program-check` compiles `hosted/fixtures/app.cs` with
csc, runs it under the CLR, runs it under the interpreter, and diffs stdout. Nineteen lines
covering recursion, arrays, a struct property, a generic method with `ref` parameters, `switch`,
virtual dispatch through a base-class reference, an interface call, a class's own `ToString`
override, integer division by zero caught as `DivideByZeroException`, a string indexer caught as
`IndexOutOfRangeException`, and G15 double formatting.

Nothing about the expected output is written down: the CLR produces it. That is why the gate
found two defects that no probe had:

- `((object)12345).ToString()` was fine, but `bx.ToString()` on a class that OVERRIDES ToString
  printed the type name `Boxed` where the CLR printed `box(9)`. The intrinsic preempted the
  runtime type's override; it now walks the type chain first and only falls back to formatting.
- `s[40]` on a six-character string was a refusal, so the `catch (IndexOutOfRangeException)`
  never ran. `String.get_Chars` now raises through `intrin_raise`, which returns 2 and lets the
  call site turn it into an `eh_throw` in the caller's frame.

Two more things the program needed and the probes never did: `String.Concat` with four
arguments (`"a" + b + c + d` compiles to the four-argument overload, not to a chain of two) and
with ONE argument that is a `string[]` (the `params` overload) -- the array's elements are the
sources, not the argument. A non-string argument is refused by name rather than stringified
to "".

### The measured boundary

Ten small programs, each compiled and run twice, are how the edge of this surface was mapped
rather than guessed at:

  agree   checked { int.MaxValue + 1 } caught as OverflowException
  agree   foreach over int[]                      agree   params int[]
  agree   a class with a static initialiser       agree   an unassigned static (reads 0)
  agree   s.Substring / s.IndexOf / s.ToUpper     (implemented; see below)
  refuse  string.Format("{0}-{1}", 7, "x")        "no method with this name and arity"
  refuse  int? (Nullable<int>)                    same
  refuse  int[,] (a 2-D array)                    "newobj delegate: ... ldvirtftn ... not modelled"
  refuse  List<int>, StringBuilder                "newobj on a type outside this assembly"

### Ordinal string operations, and why culture decides what is implemented

`Substring`, `IndexOf(char|string)`, `StartsWith`, `EndsWith`, `Contains`, `CompareTo`, `Trim`
and `Equals(object)` are comparisons of UTF-16 code units, so they are implemented directly and
their answers cannot depend on a culture.

Case mapping is the exception, and it is implemented only for ASCII: `ToUpper` is
culture-dependent -- 'i' maps to 'I' in en-US but to U+0130 in tr-TR -- so a general version
would need a locale this interpreter does not have. A non-ASCII code unit is REFUSED by name
rather than mapped to a guess. `CompareTo` is ordinal, which agrees with the CLR for the
same-script, same-case strings a program actually compares; that difference is written here
rather than left for a reader to discover.

Two defects came out of testing them:

- An intrinsic that returned 0 was treated as "carried on": the callvirt site pushed a garbage
  value and kept executing, which HANGS instead of stopping. The contract is now explicit --
  1 = answered, 2 = raised (catchable), anything else = refused with `vm->error` set.
- `String.Substring(10)` on a six-character string was fatal. The CLR raises
  ArgumentOutOfRangeException and a C# `catch` sees it, so it now raises through `intrin_raise`.
  The program gate prints `sub=-1,4`: the failure was caught, the valid call still answered.

### What running another image's IL exposed

Making mscorlib executable turned six defects from invisible into measurable, and each one is
stated here with what it did:

- **A refusal read as a hang.** `String.Format` reaches `StringBuilder`, whose object this
  interpreter cannot lay out, so the call fails, the exception machinery retries, and nothing
  advances. `WET_TRACE` showed the same `[eh] ... il_007A` line forever; the instruction budget
  never moved because no instruction ran. Two things came out of it: `eh_throw` now refuses to
  re-search for a handler for the same exception at the same instruction in the same frame (it
  can only find the same nothing), and `runmain` carries a watchdog that names a timeout
  instead of leaving a caller to wonder whether the program was slow.
- **`getenv` on the hot path.** A trace check at method entry cost 60% of a call-heavy
  program's runtime (`fib(20)` ×4: 391/394/448 ms before, 619/660/677 ms with the raw
  `getenv`); the flag is read once now, and the same program measures 389/426/446 ms -- level
  with the build that had no trace line at all.
- **A method that exists reported as missing.** `ildump` capped its type table at 256 entries,
  and `method_by_row` capped each type at 256 methods, so a method past either count came back
  as "no method" or "method row not found". Both are sized from the metadata now, and `ildump`
  grew `#type <row>` / `#method <row>` modes, because a dispatch that lands on the wrong type
  is a row number in a trace -- that is how `row=1235` was identified as
  `System.String::get_Length`, a native property with no IL at all.
- **A string was not always treated as a string.** The `callvirt` intrinsic path keyed only on
  `type_row == 0`; a string that arrived through a typed parameter carries its declared row and
  fell through to dispatch, which found the native property and refused. The path now checks the
  object's kind, which is what "this is a string" actually means.

- **"Escaped" was a truthy value, so an escaping exception re-ran its own instruction.** The
  eval loop was `while (pc < code_size && ok)`, and `ok == 3` means *this exception left the
  frame*. Three is truthy, so instead of the frame ending, the loop decoded the SAME pc again --
  after the call had already popped its arguments. The visible symptom was
  `REFUSED: call with too few arguments on the stack` when a callee threw and its caller
  caught: the throw never left the callee. `String.Format`'s immovable loop, the fixture
  harness running out of instruction budget, and the argument-count refusal were one defect
  wearing three costumes; the loop is `ok == 1` now, and a raise across a frame boundary is
  what the CLI says it is. Related: `vm->exc_escaped` latched when a frame escaped, so a
  program whose catch clause *ran* still reported `UNHANDLED` at exit; entering a catch clears
  it.
- **An interface member refused at resolution.** `using (Res r = new Res(9))` compiles
  `callvirt instance void [mscorlib]System.IDisposable::Dispose()`. The interface's `Dispose`
  has no body -- that is what an interface member is -- so `find_in_image` produced "is declared
  native ... there is no IL to run" and resolution refused. The body it needs is the
  *receiver's*, so a **bodyless instance method** now resolves to "dispatch by name on the
  runtime type" instead; a bodyless **static** one (`Math.Sqrt`) keeps the exact refusal,
  because there it is true. Measured: `FlowProbes.UsingProbe` was `ERR`, the CLR says `10`, and
  it says `10` here too. Worth stating plainly: that probe had been *agreeing* in the matrix
  while both sides errored, which is what a "88/88 agree" number can conceal and why the CLR
  side is run rather than trusted.

### A corpus, because one program is a smoke test

`hosted/progs/*.cs` is nine whole programs -- exceptions with `finally`, structs by ref,
delegates and closures, switch/loop shapes, strings, arrays, interfaces, a generic type of its
own, and a `List<int>` -- each compiled by the framework `csc`, run by the CLR and by this
interpreter, with the two stdouts compared line for line (`make programs`, part of
`make test`). The state is **12 programs: 9 same, 3 refused, 0 differ**, and each refusal names
the thing this runtime does not have:

```
  same     arrays.cs        1-D, 2-D and jagged arrays, foreach, Array.Rank/GetLength
  same     collections.cs   List<int>: Add, indexer, Count, foreach -- all mscorlib IL
  same     delegates.cs  exceptions.cs  generics_own.cs  interfaces.cs
  same     strings.cs  structs.cs  switch_loops.cs
  REFUSED  dict.cs   constrained. !0 holds a value type at runtime: a box for a type parameter
                     has no layout this interpreter can name   (Dictionary<int,string> now gets
                     as far as EqualityComparer<TKey>.get_Default, having already answered
                     Type.IsAssignableFrom, IsGenericType, GetGenericTypeDefinition and
                     MakeGenericType from metadata)
  REFUSED  queue.cs  method row 15708 (GetCurrentThreadNative) has no body -- the program gets
                     past `Queue<int>`, `Stack<string>` and into `Array.Sort<string>`'s real work
                     (its first six lines match CLR byte for byte) and stops where the comparer
                     asks for `Thread.CurrentThread`, i.e. culture. That is the next subsystem,
                     not a single intrinsic: this runtime has no thread object and no culture.
                     (Before that it stopped at `GetFastDomainInternal`, mscorlib's compat-switch
                     probe; `BinaryCompatibility.get_TargetsAtLeast_Desktop_V4_5` now answers what
                     a desktop 4.8 CLR answers -- true -- so the sort takes the V4_5 path the CLR
                     takes instead of silently falling into the 4.0 legacy sorter.)
                     in .NET Framework `Queue<T>`/`Stack<T>` live there, not in mscorlib, so the
                     loader now opens every assembly the program's AssemblyRef table NAMES (and
                     skips a reference to mscorlib itself, which is already image 1 -- loading it
                     twice made every name lookup ambiguous).
  REFUSED  sb.cs     method row 2656 (__Memmove) has no body: it is abstract or native
                     (InternalCall)   (StringBuilder::ToString copies chars through
                     Buffer.Memmove, a raw BYTE-range copy, and this runtime's storage is one
                     wet_ilv slot per element)
```

The two refusals are the next slice, and they are different problems: one is *layout* (a `!T`
that holds a value has no box whose layout this interpreter can name, though it does now know
which type it is), the other is *memory* (there is no byte-addressable storage to memmove
through). Neither is a parser gap: type identity and the argument list are carried now, and
`IsAssignableFrom` walks the real interface graph.

Measured, so the next attempt starts from evidence rather than a guess: the refusing site is
`GenericEqualityComparer<T>::GetHashCode` (row 14985) `il_0012`, the canonical
`constrained. !0 callvirt Object::GetHashCode` with `!0 = int32`. The stack slot there is a raw
`ILV_I4` -- a value, not a managed pointer -- so the prefix's contract ("`this` is the pointer")
is not what the offset actually has. Boxing the value with the bound primitive's element kind
gets past that site (traced) but a later call then pops the box as a reference and the run dies
with an unhandled `NullReferenceException`, so the box was reverted rather than shipped. The
open question is a design one: whether dispatch should accept a by-value `this` for a boxed
primitive, or whether every `constrained. !T` call must go through the box's own method.

`collections.cs` was the last refusal and it took four separate obstacles to clear; each one is
recorded here because each was a *wrong answer waiting to happen*, not just a missing feature:

- **`Array.Copy` has a six-parameter form.** `List<T>` grows through mscorlib's own
  `Copy(..., bool reliable)`, an InternalCall -- five declared parameters plus `reliable`, which
  only chooses which exception a mismatched copy throws. The intrinsic is registered at 3, 5 and
  6 arguments and takes its length argument by POSITION, not by `nargs - 1`.
- **`String.Concat` with a boxed argument dispatches ToString.** `"n=" + xs.Count` compiles to
  `String.Concat(object, object)`; the argument is a box, and its text comes from the same
  `ToString` intrinsic every other conversion uses, so `"" + 1` and `(1).ToString()` cannot drift.
- **A struct's type row is numbered per image.** `copy_val` copied `type_row` and dropped `img`,
  so a struct returned from mscorlib carried mscorlib's row number read as a row of the
  program's own image. `constrained. List`1/Enumerator<int>` then asked type row 3045 of the
  wrong assembly. The image travels with the row now.
- **A nested type's metadata name is just its own name.** `Enumerator` is four types in
  mscorlib; resolving a generic instantiation by name and taking the first match ran the wrong
  `MoveNext` -- the loop body never executed and the sum was 0. An ambiguous name is resolved
  from the *receiver's* type row and image, never by picking a candidate.

The `fail()` that carries these refusals was itself broken in a way worth naming: it stored the
caller's pointer, and `char why[320]` is a stack local in the resolver. By the time the message
was printed that frame held a decompressed assembly image, so the run reported
`REFUSED: Pf<0x1f>\x8b` -- and, worse, a probe that had actually returned the right value was
scored as an error. The first message is now COPIED into `vm->errbuf`; a refusal that cannot
outlive its own frame is not a refusal.

Two of those moved in one slice, and each moved for a reason worth keeping:

- **A multi-dimensional array is a TypeSpec, not a type.** `new int[2,3]` calls
  `int32[0...,0...]::.ctor(int32,int32)`, and the array form PREFIXES the element type
  (`ARRAY := 0x14 Type rank ...`); reading the element first turned `int[,]` into "element
  ARRAY, then I4" and the refusal that came out was about *delegates*. The array's shape lives
  on the object (`rank`, `dims`), `Rank`/`GetLength`/`Length` answer from it, and `m[1,2] = 7`
  compiles to `::Address` + `stind.i4` -- which works because an array element already IS a
  `wet_ilv` slot and `ILV_ADDR` points at one. No new value kind, no raw bytes.
- **A generic instantiation of a type in this image is still that type.** `Box<int>::.ctor`
  names a TypeSpec (`GENERICINST := 0x15 Type argc arg*`, and `Type` is a FULL type encoding:
  `0x12 CLASS` + a coded token, not the token alone), but the members are ordinary MethodDefs
  on the open `Box`1`. Fields of type `!0` are one slot each, which is already this
  interpreter's field model. What that bought: `constrained. !0` on a *reference* field is a
  no-op -- decided from what the field cell actually holds, because the type instantiation is
  not tracked -- while the same prefix over a *value* refuses by name rather than boxing into a
  layout it cannot name. A static field reached through a generic instantiation refuses too:
  the CLI gives each instantiation its own cell and this model has one per FieldDef.

A framework generic (`List<int>`) turned out to be the same problem as one declared here plus
two: its IL is mscorlib's, its enumerator is a *nested generic value type*, and both of those
are facts about the image, not about the program.

`interfaces.cs` -- a vtable-shaped call through `IShape[]` on two implementation classes --
produced identical output on its first run, which is what the "bodyless instance member
dispatches by name" fix above bought.

And it found two defects that no single-method probe had:

- **An empty string had length one.** `String wobj`'s last member is a flexible array, so `obj_new`
  needed at least one slot to allocate -- and it wrote that allocation size back into `n`, which
  is what `Length` and `ldlen` answer. So `"".Length` was 1, `new int[0].Length` was 1, `"" + "0"`
  printed as a NUL followed by `0`, and a string built by `t += i.ToString()` in a loop carried a
  NUL in front and one character too many. Allocation size and length are different questions
  and are two variables now.
- **The `Split`/`Replace`/`Join` surface did not exist**, so a program that did any of them
  stopped at a refusal that named the method but not the gap. `Replace` and `Join` are ordinal by
  definition in the BCL, so they are exact; `Split(char[])` keeps empty entries as the CLR's
  default does; `Join(sep, params object[])` still refuses, because each element would need its
  own `ToString`.

Nothing in the corpus is refused now. The frontier moved past "can it run a program" to
breadth: the corpus is nine programs, and the next useful step is more programs rather than a
bigger one -- `Dictionary<int,string>`, `StringBuilder`, LINQ over an array, and `System.Math`
(the last three reach native entry points this runtime does not have).

### Creating another image's objects, now that the slot numbering comes from that image

The refusal ("this interpreter can CALL into mscorlib's IL but cannot yet lay out its objects")
was right about the symptom and wrong about the cause. `newobj` of a framework type allocated the
object with **this** image's type row and **this** image's slot count, then ran the framework
constructor -- whose `stfld` indexes *its own* field numbering. Two different questions had been
answered with one number, which is why `StringBuilder`'s constructor "ran" and then looped.

`rt_for(vm, img)` builds and caches each image's field/type table in the same slot
`run_in_image` uses, so an object allocated for image k and image k's own IL agree on slots.
Measured, as a gate:

- `new System.Exception("plain")` then `e.Message` -- `Exception.get_Message` is mscorlib IL
  reading mscorlib field slots -- returns `plain`. `WideProbes.ExternalObjectProbe` agrees.
- `e.GetType().Name`, `.FullName`, `.ToString()` -- `GetType` is `InternalCall`, and `Name` /
  `FullName` are declared on `System.Reflection.MemberInfo`, not on `Type`, so a table keyed only
  on `System.Type` missed every one of them. `GetType` returns a type token (the represented
  type's row and image); every other member of `System.Type` is refused by name rather than
  answered with something that is not a Type. `WideProbes.TypeNameProbe` agrees (91/91).

#### The BCL's own words: an embedded .resources reader

`new ArgumentOutOfRangeException("x")` refused at `System.Environment.GetResourceFromDefault`
(row 3683, `InternalCall`). Every default BCL exception message lives in mscorlib's embedded
`.resources` stream, so answering it means reading that stream: the CLI header's Resources
directory (entry 2), then the `RuntimeResourceSet` layout `ResourceReader._ReadResources`
documents -- magic `0xBEEFCACE`, header version, the resource-set header, an 8-byte-aligned name
hash table, name positions, and a data section whose values start with a 7-bit type code
(`1` = String).

Two things about the real file are worth writing down because both were wrong on the first
attempt and the gate caught them:

- **The directory points at a length prefix, not at the payload.** The bytes at the directory
  offset are `[int32 length][0xBEEFCACE ...]`, so reading the magic there found the length. An
  embedded resource is a length-prefixed blob.
- **The names and values in this mscorlib are UTF-16LE, not UTF-8.** A UTF-8-only compare found
  no key at all in a stream that parsed perfectly. Both encodings are handled now (UTF-16 is
  recognised by an even length and a zero in every high byte).

Measured, as gates in `wet_netmeta` (41 checks now, was 36): `Arg_ParamName_Name` ->
`Parameter name: {0}`, `InvalidOperation_EmptyStack` -> `Stack empty.`, an absent key reports
*absent* (not empty text), and an unreadable stream reports *unreadable* (not a missing key).
`String.FastAllocateString` -- the BCL's own string allocation -- is an intrinsic for the same
reason a String object can only be made by the runtime.

What is still missing is named, not glossed: an explicit-message exception works end to end
(`new Exception("plain").Message` is `plain`), but `ArgumentException`'s message is assembled by
mscorlib's own `StringBuilder`, which reaches `Buffer.__Memmove` -- raw `byte*` copies into a
managed object. Modelling a pointer into managed storage is the next slice, and until it exists
this refuses with that method's name rather than a wrong string.

### Calling into another image executes that image's IL. Creating its objects does not.

`runmain` loads mscorlib as image 1, so a `call` to a framework method with a real body runs
*mscorlib's own instructions*: `Math.Abs(-7)`, `Math.Max(3,9)` and `Math.Min(-2,5)` print
`7, 9, -2`, same as the CLR. Nothing about `Math` is intrinsic -- the IL is executed.

Two things are NOT true yet, both measured:

- `Math.Sqrt` refused. It exists, its signature matched, and it has no body: it is
  `InternalCall`. `find_in_image` used to skip such a match *silently*, so the failure surfaced
  as `dispatch: no method with this name and arity on the runtime type chain`, which points at
  the wrong thing. The refusal now reads `System.Math.Sqrt is declared native
  (InternalCall/abstract) in image 1: there is no IL to run`.
- `new StringBuilder()` refused. The constructor DOES resolve in image 1, and the allocation in
  that image's type table is enough for the ctor to run -- and then StringBuilder's own IL loops
  forever on `get_Length`, because the field layout this interpreter derives for a framework
  class is not the layout that class's IL expects. A hang is worse than a refusal, so a
  cross-image `newobj` refuses and says exactly that. `List<int>`, `Nullable<int>` and `int[,]`
  stop earlier still, at the TypeSpec handle.

The last two are the real frontier: an OBJECT whose type lives in another assembly needs that
assembly's image loaded and its IL run (`wet_ilvm_add_image` exists, and the coverage tool runs
mscorlib bodies), which is a much larger step than another intrinsic. The two static-field
failures were converted from refusals into agreement in the same session -- see below.

### Type initialisers, and a zero that was not a zero

`static int v = 42; ... return v;` returned NOTHING: the frame popped an empty stack, because a
field slot starts zeroed and a zeroed slot's kind is ILV_VOID, so `call V()` looked like a call
to a void method. Zeroing was not the bug; zeroing without a TYPE was. `rt->fkind` now records
each field's declared kind from its own signature, and an unassigned field reads as its type's
zero (int 0, reference null).

And `.cctor` was never run at all: `static int seeded = 41; ... static Counter2() { seeded = 41
+ 1; }` printed 0. A silent wrong value, the one thing this repo's rules forbid outright.
`ensure_type_init` runs the type's `.cctor` before its first static field access or instance
creation, with a `cinit_busy` recursion guard for a .cctor that touches its own statics. The
program gate now prints `seeded=42`, `unset=0`, `seeded again=42` -- the initialiser ran once,
and the unassigned field is a typed zero.

### Known gaps are stated, not deleted

`hosted/fixtures/known-gaps.txt` lists probes that disagree with the CLR for a reason that is
written down. They still run, and the gate still prints them, as `KNOWN`; they do not turn the
gate red. Two failure modes are worse than a stated gap: deleting the probe hides the gap, and
a permanently red gate teaches everyone to ignore red. The runner also prints `STALE` for an
entry that no longer disagrees, so the list cannot rot: an entry has to be earned each run.

It is empty: every probe agrees with the CLR. Two entries were earned and then retired, and the
runner's `STALE` report is what forced each retirement -- a listed gap that stops disagreeing
has to be deleted, so the file cannot accumulate stale excuses.

### Double formatting is G15, and it was measured, not assumed

`Double.ToString()` in .NET Framework is the G15 format, not shortest-round-trip. A console
program against the CLR itself produced the ground truth:

    2.5                  -> "2.5"                    0.1        -> "0.1"
    1.0/3                -> "0.333333333333333"      1e20       -> "1E+20"
    1e-5                 -> "1E-05"                  12345.6789 -> "12345.6789"
    double.Epsilon       -> "4.94065645841247E-324"  double.Max -> "1.79769313486232E+308"
    -0.0                 -> "0"      (NOT "-0")      999999999999999.0 -> "999999999999999"
    1234567890123456.0   -> "1.23456789012346E+15"

`%.15G` is the same algorithm; the differences were its spelling of the specials and its
"-0", and both are handled. Twelve probes pin the shape down (fraction, repeating decimal,
both exponent thresholds, epsilon, MaxValue, -0.0, NaN, an integral value, 1e15, and
999999999999999 where the exponent form does NOT switch on).

Infinity is deliberately absent from the probes: the CLR prints it through the current
culture (`∞` on this box), so a probe asserting its length would measure the host's locale
rather than the runtime.

### Boxed and direct primitive ToString

`((object)12345).ToString()` and `v.ToString()` on a primitive are two different calls that
both end in mscorlib code this repo cannot execute: `Int32::ToString` reaches
`Number.FormatInt32`, which is an InternalCall in .NET Framework, so there is no IL to run and
no TypeDef row in the fixture's image to name.

`fmt_prim` therefore formats the value itself, and only where the answer is unambiguous:
`Boolean` (True/False), `Char` (one UTF-16 code unit), and the eight integer families in
invariant decimal, each through its own width so `(byte)200` prints 200 while `(sbyte)-56`
prints -56. `pri` on the box records WHICH primitive it holds, because `(object)(byte)200` and
`(object)(sbyte)200` are the same 32-bit slot and different answers. Single and Double refuse.

The direct call needed one more thing: `v.ToString()` on a value type compiles to
`ldloca.s 0; call instance string System.Int32::ToString()`, so the receiver is a managed
pointer and not the value -- `i_prim_tostring` dereferences it, which is the same rule the
`constrained.` path follows.

Probes: BoxedInt, BoxedNeg, BoxedMin (int.MinValue), BoxedUInt (4000000000), BoxedLong (5e9),
BoxedBool, BoxedChar, BoxedByte (byte vs sbyte identity), IntToString (direct call),
PrimToString (long/byte/uint/char/bool in one expression).

`call_any` also accepts a call whose target is in the intrinsic table. For the app assembly it
closes 47 of 48 bodies -- the last one is `CrossProbe`, which instantiates `List<int>` and so needs
a generic TypeSpec parent, i.e. generics rather than intrinsics. For mscorlib it moves nothing:
its blocked bodies call internal methods this table does not cover, which is why the table has to
grow method by method, each behind a probe.

## Sorting without a culture: what the ordinal path needed (this slice)

`List<int>.Sort()` and `Array.Sort(int[])` both refused with
`method row 15708 (GetCurrentThreadNative) has no body`. The chain was
`ArraySortHelper<T>::Sort` (15163) -> `Comparer<T>.Default` (14885) -> `CreateComparer` (14887) ->
`ObjectComparer`1::Compare` (14900) -> `System.Collections.Comparer::.cctor` (14391) ->
`CultureInfo::get_CurrentCulture` (11876) -> `Thread::get_CurrentThread` (15707) -> 15708. A culture
lookup to order two integers, because mscorlib builds that comparer by reflection
(`MakeGenericType` + `Activator.CreateInstance`) and this runtime returns `ObjectComparer` when the
reflective construction does not model.

Four changes, each with a measured answer rather than an assumption:

1. **`StringComparer.Ordinal` is answerable exactly.** Touching the property runs
   `StringComparer::.cctor` (1412), which builds its culture-aware members from
   `CultureInfo.InvariantCulture` (11887) and so reached `nativeInitCultureData` (13017) before a
   single pair was compared. The ordinal comparer needs none of it: `OrdinalComparer.Compare` IS
   `string.CompareOrdinal`, a UTF-16 code-unit comparison ECMA and the BCL both define. The getter
   now returns a runtime-owned comparer object (`WOBJ_CMP`) whose `Compare(x, y)` is that function;
   every other method on it refuses by name.
2. **`String.CompareOrdinal` returns the DIFFERENCE, not the sign.** First version reused
   `CompareTo`'s -1/0/1 and printed 1 where a desktop CLR prints 33 (`"b"` vs `"A"`). The two APIs
   differ, and a program that prints the value can tell: now `ordinal_diff` returns
   `ux - uy` at the first unequal code unit, else the length difference. `StringComparer.Ordinal.Compare`
   uses the same function (25 for `"zeta"` vs `"alpha"`).
3. **`Comparer<T>.Default` for `int32`/`int64`/native int.** `int.CompareTo` is the numeric order and
   needs no culture, so the getter answers with a comparer whose `Compare` is that order (sign, as
   `CompareTo` returns). A `string` element refuses with the culture message and names the fix
   (`StringComparer.Ordinal`); any other element type refuses naming reflection as the missing piece.
4. **Intrinsics on a generic TypeDef were unreachable.** `Comparer<T>.Default` is `get_Default` on
   TypeDef 1210 reached through a TypeSpec, and that resolve path went straight to IL -- the
   intrinsic table was only consulted for MethodDef targets. It is consulted there now, which is what
   makes (3) fire at all, and it is the path any future generic static intrinsic needs.

Also: `find_loose_in_image` now breaks an arity tie on the call site's first parameter TYPE, but only
when both names are real names -- a signature renders per-image rows (`class#1233<!0>` vs
`class#6<!0>`), and comparing those would turn a resolvable call into a refusal, so a name carrying
`#` is treated as unknown and nothing is filtered on it.

Measured after the slice: probes **93 agree / 0 differ / 0 known / 0 missing**; corpus
**13 programs -> 9 same, 0 differ, 4 refused** (`dict.cs`, `ordinal.cs`, `queue.cs`, `sb.cs`).
`queue.cs`'s reason moved from the raw InternalCall row to
`Comparer<string>.Default compares with String.CompareTo, which asks Thread.CurrentThread.CurrentCulture`
-- the obstacle a reader can act on.

Open, with the exact number: the generic comparer call site pushes one slot for a two-argument
`Compare`, so `ordinal.cs` stops at
`callvirt 'Compare' needs 2 argument(s) plus a receiver but the stack holds 1 slot(s)`
(`ArraySortHelper<T>.IntroSort` -> `InsertionSort`, rows 15170/15174). That is a value-type element
loaded as a managed pointer and consumed by the prefix that follows, not a missing intrinsic: the
next slice reads that instruction pair.

### Addendum: the stack-shape refusal was a missing `pc = next`

`callvirt 'Compare' needs 2 argument(s) plus a receiver but the stack holds 1 slot(s)` was not a
stack bug in `ldelem`: `WET_OP_TRACE=15174` prints one line per instruction for a single method
body, and it showed `il_0033 callvirt ... sp=3` immediately followed by `il_0033 callvirt ... sp=1` --
the same instruction executed twice. The new comparer branches ended with `continue`, and inside that
switch `continue` skips the `pc = next` that the loop's tail performs; the switch's `break` is what
advances the pc. Both branches use `break` now. The trace facility is permanent
(`WET_OP_TRACE=<MethodDef row>`, needs `WET_TRACE`), because a stack-shape refusal names the
instruction that reports it, never the one that caused it.

Two more exact answers came out of the same program: `Array.Sort(int[])` asks
`Array.GetLowerBound`/`GetUpperBound` (row 770 body) before deciding the range is the whole array, so
those are intrinsics over the array object (rank 1 only, refusing any other rank), and
`StringComparer.Ordinal.Equals(x, y)` is the same ordinal comparison read for equality -- true when
every code unit matches and the lengths agree.

`hosted/progs/ordinal.cs` now matches the desktop CLR line for line: `1,3,5,7,9` / `3/7/19/42` /
`-1` / `0` / `33` / `25` / `True`. The one sort that still refuses moved to `hosted/progs/sortcmp.cs`
and names its real obstacle: `List<T>` declares `Sort(IComparer<T>)` and `Sort(Comparison<T>)`, both
with one parameter, and a call that names `List<T>` through a generic instantiation carries a
per-image signature token (`class#6<!0>` vs `class#1233<!0>`) that this resolver cannot compare
across images -- the arity tie needs the parameter type resolved, not its row number.

Measured: probes **93 agree / 0 differ / 0 known / 0 missing**; corpus
**14 programs -> 10 same, 0 differ, 4 refused** (`dict.cs`, `queue.cs`, `sb.cs`, `sortcmp.cs`).

### Addendum: the comparer's identity, and a box that is its value

Three of those four refusals were the runtime refusing something the CLR hands out as a
*singleton* or a *value*, where the refusal named a subsystem that was never on the path.

1. **`Comparer<T>.Default` refused at the getter** for anything but int32/int64/native int, and
   mscorlib asks for it **by reference**: `Array.Sort<T>(T[], int, int, IComparer<T>)` is
   `if (comparer == null || comparer == Comparer<T>.Default) { if (Array.TrySZSort(...)) return; }`
   and only then sorts with the comparer it was handed. So `List<string>.Sort(StringComparer.Ordinal)`
   -- an exact, culture-free comparer -- died inside the identity test, on a getter whose whole
   contract is "the same object every time". The getter now always answers, with ONE cached object
   per type argument; only `Compare` refuses, naming the type and the culture the CLR's
   GenericComparer would have needed. `Array.Sort(int[])` still gets a real comparer (identity is
   answered, order is exact for primitives).
2. **`List<T>`'s two one-argument `Sort` overloads** (`IComparer<T>` vs `Comparison<T>`) are named
   at the call site through a per-image row -- `class#1233<!0>` vs `class#82<!0>` -- so no string
   comparison can tell them apart. `gen_param_type_name` resolves the row through the image's own
   TypeRef, then TypeDef, table, and dispatch honours the row the resolver chose (`c->row`) instead
   of re-deriving by name and arity. `sortcmp.cs` matches the CLR line for line.
3. **`constrained. !0` refused whenever the value on the stack was a value type.** The instantiation
   IS in flight -- `targ_push` at the call that entered the generic type's method -- and
   `typeof(TKey)` already read it that way. Resolving the argument there says exactly which
   primitive is inside, so the prefix boxes with a layout it knows; a TypeDef row still goes to the
   value type's own method, and a reference argument is still a no-op. The receiver of a constrained
   call is `sp - nparams - 1`, not `sp - 1`: `x.Equals(y)` was reading the ARGUMENT as the receiver
   and reporting a missing managed pointer.

Then a boxed primitive had to answer as its value. `object o = 5; o.GetHashCode()` is
`callvirt object::GetHashCode`, which the CLR resolves virtually to `Int32::GetHashCode ->
return m_value`. A box carries no TypeDef row, so it fell into callvirt's **String** branch and
printed String's FNV hash over the box's own slots -- a wrong number, not a refusal, and no program
in the corpus asked that question, so the gate could not see it. A box now answers `GetHashCode` and
`Equals` from its primitive (Int64/UInt64 low^high; Single/Double the bit pattern, zero folded for
the hash and not for equality, which is the BCL's own asymmetry), and `box !!T` carries the
primitive the binding names, so `3.Equals(3)` is True.

Measured after the slice: probes **93 agree / 0 differ / 0 known / 0 missing**; corpus
**14 programs -> 12 same, 0 differ, 2 refused** (`dict.cs` and `sortcmp.cs` now match).
`queue.cs` stops at the one obstacle that is real: `List<string>.Sort()` with no comparer compares
with `String.CompareTo`, i.e. the ambient culture, which this runtime does not have -- ordering
those names ordinally would agree on this input and lie on the general one. `sb.cs` needs
`System.Buffer.__Memmove` (row 2656), a byte-addressed memmove over pinned array elements: a
pointer model this interpreter does not have, which makes it an architectural slice rather than the
next intrinsic.

### addendum: the float's immediate is bits, the interface has no body, and a box around a reference is not a box

Four wrong answers, each invisible to the corpus until a program asked the question.

**`ldc.r4` was reading its immediate as a number.** `wet_cil.c` decodes `WET_CIL_R4` with the same
four-byte read as `WET_CIL_I4` and hands back an integer -- which is correct, it is the float's BIT
PATTERN -- but the interpreter then widened it: `push_r8(&f, (double)(float)in.imm)`. So `1.5f`
became `1069547520.0`, printed as `1069547520`, and hashed as something else again. Reinterpreting
the four bytes as a float is the whole fix. Every float in every earlier probe was a value the
compiler had already folded, which is why 93 probes agreed: only a *literal* reaches `ldc.r4`.

**`Char.GetHashCode` is `v | (v << 16)`**, not the code unit: `'A'` hashes to 4259905. The boxed
primitive branch answered the code unit (65) -- again a wrong value, not a refusal.

**`where T : IComparable<T>` is `constrained. !!T callvirt IComparable<T>::CompareTo`,** and
`IComparable<T>::CompareTo` is declared with no body. `resolve_call` refused the whole call with
"is declared native (InternalCall/abstract): there is no IL to run" before the constrained prefix
could turn `!!T` into `Int32`. Two changes: a bodyless INSTANCE member is not a dead end (the body
is on the receiver's type, so the call site dispatches by name), and the boxed primitive answers
`CompareTo` from `prim_cmp` -- the numeric order, unsigned kinds compared unsigned, NaN below
everything and equal to itself. The argument arrives as the VALUE (`CompareTo(T other)`), not a box.

**A box around a REFERENCE is identity.** `box !!T` with `T = string` built a real `WOBJ_BOX` around
the string, so `E<string>("alpha","alpha")` compared a boxed string against a string and answered
False -- and `EqualityComparer<string>.Default.Equals` disagreed with `String.Equals` on identical
literals, which turned `Dictionary<string,int>` lookups into `KeyNotFoundException`. `box` now tests
the binding: a `VAR`/`MVAR` naming a reference type pushes the reference unchanged.

A primitive's OWN method through `call` needed one more rule. `1.5f.GetHashCode()` is
`ldc.r4 1.5; call instance int32 Single::GetHashCode()`: the value is on the stack, no object to
dispatch on, and mscorlib's body starts with `ldind.r4` on `this` -- which wants a managed pointer
this stack does not have. The value carries the type (`call.prim`, from the declaring type's name),
so `GetHashCode`/`ToString`/`Equals`/`CompareTo` answer from `prim_hash`/`fmt_prim`/`prim_equal`/
`prim_cmp` directly. Passing a byref instead was tried first and made `Char.GetHashCode` answer
31982056: the callee's argument binding unwraps the pointer, so the callee read a different cell.

New gate coverage, because every one of these was a value the corpus never asked for:
`BoxRefIdentityProbe`, `FloatValueProbe`, `FloatHashProbe`, `CharHashShiftProbe`, `ComparableProbe`
in `objmodel.cs`, and `hosted/progs/boxing.cs` (boxed primitives, constrained generics over
int/long/double/char/bool, `List<int>.Sort()`, `Dictionary<string,int>`).

Measured after the slice: probes **98 agree / 0 differ / 0 known / 0 missing**; corpus
**15 programs -> 13 same, 0 differ, 2 refused** (`boxing.cs` added and same). The two refusals are
unchanged and both real: `queue.cs` needs an ambient culture, `sb.cs` needs
`System.Buffer.__Memmove`.

`tools/probe_run.exe` also stopped at 128 methods per type -- `WideProbes` has 51, so a probe added
at the end reported "no such method in the fixture" for a method that was there. That is the same lie
`ildump` carried (its 256-entry cap), and the reason a cap has to be larger than any type in the
fixture rather than larger than the last one that happened to work.

### addendum: the gate is C now, and running it found a bug in the interpreter a single run could not

The gates were python scripts driving two binaries. They are `tools/gate.c` now: `make programs`
and `make probe-matrix` run it, and python is only kept as a cross-check of the same verdicts
(both were run side by side before this was committed -- identical numbers, not "should be").

What C bought, in order of size: the corpus runs in ONE interpreter process split into six chunks
that run at the same time, and csc is cached by mtime. Fifteen programs went from **10.6 s** to
**3.6 s** (cold compile), and to **~1.6 s** when nothing changed; the probe gate is **1.6 s** for
98 probes.

Three defects came out of doing it, all of which any host that runs two assemblies in one process
would have hit:

**The intern pool outlived its heap.** `g_intern` is process-wide and holds `wobj*` -- pointers into
the runtime that just got freed. The second program in a batch interned a literal, was handed a
dangling object, and reported `ToString on an object whose type row is not in any loaded image's
metadata`. It answers correctly on its own, so no single-program gate could see it.
`wet_ilvm_free` clears the pool (and the comparer singletons' default table) now.

**The metadata parse cache had no way to release a slot.** Eight entries, and a batch of fifteen
programs plus their assembly references ran out -- a program that reads perfectly was reported as
`no Program.Main()`. `wet_netmeta_cache_forget()` drops an image's entry when its buffer is freed,
and a dead slot is MARKED rather than removed: `net_load` hands out pointers into that array, and
swapping the last entry into the hole moved an image a live pointer was watching.

**A `.NET` image's first 64 bytes are its DOS header,** identical for every exe csc emits, so the
cache's address+length+head-64 validation would have hit a stale entry the moment an address was
reused. Forgetting the entry when the buffer is freed closes that too.

Measured after the change: probes **98 agree / 0 differ / 0 known / 0 missing**; corpus
**15 programs -> 13 same, 0 differ, 2 refused** -- the same two refusals, for the same reasons.

### addendum: a pointer is a cell address, and mscorlib does arithmetic in bytes

`sb.cs` refused at `System.Buffer.__Memmove` (row 2656, rva 0x0) for two sessions. Following the
call in shows a chain worth recording: `StringBuilder.ToString` -> `wstrcpy` (1270) -> `Memcpy`
(2653) -> `Memmove` (2654) -> `__Memmove`. Three things were wrong before the copy could even be
described, and each is now fixed:

**`conv.u` truncated a pointer to 32 bits.** A managed pointer here is the address of the cell that
holds the value, and `push_i4` cut it in half on the way through `conv.u`. A managed pointer now
survives `conv.i/conv.u/conv.i8/conv.u8/conv.i2`, as the CLI says it should.

**`conv.u` of an ARRAY reference answered with the object, not its first element.** `fixed (char* p
= buf)` compiles to exactly that conversion, and the pointer it yields is `&buf[0]`; answering with
the object's address put every later offset outside the array's cells, so `Buffer.Memmove` could
not find the destination at all. It yields `&v[0]` now.

**Pointer arithmetic is in BYTES; this runtime's pointer is a CELL index.** So `add`/`sub` on a
managed pointer now converts the byte delta through the element size recorded at `newarr`
(`wobj.esz`) -- and refuses a delta that is not a whole number of elements. Before this, `+ 12`
was added as twelve cells.

With those three, the copy itself can be exact: `Buffer.Memmove`/`__Memmove` are intrinsics that
resolve both addresses to (array, element index) in ANY of the VM's heaps -- the destination of
`StringBuilder.ToString` is a string built by the PROGRAM's image and addressed by mscorlib's IL,
so searching only the current heap found the source and missed the destination -- then `memmove`
the cells.

`sb.cs` still refuses, one level down and for a reason that is now precise: mscorlib does not
point AT a string's characters. It converts the string reference and adds
`RuntimeHelpers.OffsetToStringData`, which is **12** in this mscorlib (`#method 23952` is
`ldc.i4.s 12 / ret`), the byte distance from the object to its first char. That is an
object-LAYOUT offset; this runtime's objects are `wet_ilv` cells with no such header, and
answering with the data pointer instead puts every offset six characters out -- a StringBuilder
that copies the wrong half of its buffer still prints something plausible. So the conversion is
refused by name. Modelling it needs either a byte-addressed object layout or a header-offset
table per image; that is the next real piece of work, not a tweak.

Measured: probes **98 agree / 0 differ**, unit tests **50 pass / 0 fail**, corpus **15 -> 13 same,
0 differ, 2 refused** (`queue.cs` culture, `sb.cs` object-layout offsets).

## Addendum: nullable, enums, and the metadata tables that hold a name and a value

Four programs were added to the corpus (`nullable.cs`, `enums.cs`, `iterators.cs`,
`formatting.cs`) and the first two now run to the byte. Between them they named seven defects, five
of them silent.

**A field that was never written is a ZERO OF ITS DECLARED KIND, not nothing.** `int? b = null;`
zeroes the local; the first `ldarg.0 / ldfld hasValue` materialises the struct through its address,
and the cell it reads has no kind yet. Answering `ILV_VOID` pushed no value at all, so the caller's
stack lost one slot and the NEXT three-argument `Concat` was refused as "too few arguments" -- two
IL offsets after the real mistake, which is why the refusal pointed at `String.Concat`. The `ldfld`
path now fills the gap from the field's declared kind, as its `direct` path already did.

**`constrained. !0` inside a GENERIC TYPE has an instantiation, and it comes from the constrained
token.** `Nullable<int>::ToString` opens with `constrained. !0 callvirt Object::ToString()`; the
`!0` is the type's own parameter, and the call that entered it was resolved through a TypeSpec
(`Nullable<int32>`) whose arguments were never pushed. `constrained.` now parses the TypeSpec's
GENERICINST and pushes its arguments as the instantiation in flight, so `!0` has a layout to name.

**`box Nullable<T>` is not a box of the struct.** The CLI's rule: a nullable WITH a value boxes the
value, and a nullable with NO value boxes a null reference. `object o = a;` on `int? a = 5` is a
boxed int32 -- `o is int` is true and `o.GetHashCode()` is Int32's. Answering with the struct
instead made `ToString` report a type row mscorlib could not find. The TypeSpec check also had to
learn that a compressed TypeDefOrRef is a **2-bit tag in the LOW bits** and a 30-bit row above them
(tag 0 = TypeDef, 1 = TypeRef, 2 = TypeSpec → tables 0x02, 0x01, 0x1B); reading the tag from the top
byte looked up TypeDef row 0x25 and matched nothing.

**`isinst`/`castclass` against a framework primitive is exact for a boxed primitive.** `o is int`
compiles to `isinst int32`, a TypeRef outside this assembly, which used to refuse. A box already
knows which primitive it holds (`pri`), so the answer is a comparison, not a guess. A null answers
null either way; a box that is NOT a primitive still refuses.

**An enum's names live in two tables nothing else in the runtime reads.** The FieldDef rows give the
names and the `Constant` table (0x0B) gives the values; `Color.Green.ToString()` is neither
computable nor a guess once both are read. Two traps: the Constant row is **6 bytes here for a
reason** -- `Type` occupies two columns in `table_rowsizes()` (a padding byte after the element
type), so `Parent` is at `o+2` and `Value` at `o+2+pw`, and reading `Parent` at `o+1` gives 0x0800
for Field row 2 and matches nothing; and `[Flags]` is a CustomAttribute whose ctor is a **MemberRef**
with tag 3 in a 3-bit coded index, resolved by name in the image that declared it.

**Enum semantics are the underlying value's.** `ToString` implements D, X, G and F: G is the exact
literal name, or the `[Flags]` decomposition with `", "` between names -- and an EXACT literal wins
before any decomposition, which is why `All = Read|Write|Exec` prints `All` and not
`Read, Write, Exec`. `Equals`, `GetHashCode` and `CompareTo` answer with the value, because
`Object::Equals` forwards to a native `InternalEquals` and `Enum::CompareTo` to
`InternalCompareTo`, neither of which has IL to run.

**A type token means a row in the image that WROTE it.** `Array.Sort(colors)` reaches
`Comparer<Color>.Default` from inside mscorlib, and the program's `Color` (row 2 there) was being
resolved as mscorlib row 2, an anonymous type -- so the comparer refused, naming a type the program
never mentioned. Generic method bindings (`gbind`) now carry the image of each token, and a
forwarded `!!T` keeps it.

**`Color[]` is an array of int32 cells.** `newarr Color` allocated a REFERENCE array, because an
enum's TypeDef name is not a primitive name; its storage is its `value__` field, so the element kind
now comes from that field's signature. And `{ Blue, Red, Green }` does not store `Red`: csc knows a
fresh array is zeroed and skips the default. An unwritten slot therefore reads as a ZERO OF THE
ELEMENT TYPE -- as a null reference it made `Comparer<Color>` receive `null` for `Red`.

Measured: probe corpus unchanged at **98 agree / 0 differ**, unit tests **wet_netmeta 41 pass / 0
fail**, **wet_ilvm 50 pass / 0 fail**, and the program corpus **19 programs: 15 same, 0 differ, 4
refused** (`formatting.cs` specifiers, `iterators.cs` thread InternalCall, `queue.cs` culture,
`sb.cs` object-layout offsets) -- up from 13 same and 6 refused. `enums.cs` and `nullable.cs` now
agree line for line.

## Addendum: the mangled interface name and the one thread a single-threaded runtime has

`iterators.cs` asked for two things.

**`Environment.CurrentManagedThreadId` is a native call**, reached through
`Thread.CurrentThread` -> `GetCurrentThreadNative` (InternalCall, no IL). A managed thread id is a
counter the runtime hands out on first use: measured here the main thread is 1 and the next thread
created is 3. This runtime runs one thread, so 1 is not a placeholder for "some id" -- it is the id
that thread has, and the only thing a single-threaded program does with it is the equality test an
iterator's state machine performs on `_initialThreadId`, which is always true here.

**An explicit interface implementation has a MANGLED name and no MethodImpl row.** Roslyn's
iterator type declares `System.Collections.Generic.IEnumerable<System.Int32>.GetEnumerator` and
`System.Collections.Generic.IEnumerator<System.Int32>.get_Current`, private and dotted; a lookup by
plain name and arity finds nothing, and the MethodImpl table -- the CLR's own mapping -- is empty in
that image. So dispatch, after the exact-name pass, accepts a method whose name ENDS in
`.` + the asked name with the same signature. The signature is what discriminates: the return type
`IEnumerable<int>` vs `IEnumerable` separates the two `GetEnumerator`s, and the same relaxation the
primary pass already uses (`!0` in the declaration against `int32` at the call site) separates
`IEnumerator<int>.get_Current` from `IEnumerator.get_Current`.

Measured: probes **98 agree / 0 differ**, unit tests unchanged (wet_ilvm 50, wet_netmeta 41), corpus
**19 programs: 16 same, 0 differ, 3 refused** (`formatting.cs` specifiers, `queue.cs` culture,
`sb.cs` object-layout offsets).

## Addendum: the numeric formats, and the three that are the culture's

`formatting.cs` asked for `{0:D4}`, `{0:X}`, `{0:F2}`, `{0:E1}`, `{0:G3}`, `(42).ToString("X2")`,
`int.Parse`, `double.Parse`, `PadLeft`, `LastIndexOf` and `string.Join`.

**The rounding rule is .NET's, not printf's.** `(2.125).ToString("F2")` is `"2.13"` -- round half
away from zero -- where printf's `%.2f` gives `"2.12"` because it rounds half to even. So F, E and G
are not `snprintf`: the exact 30-significant-digit decimal expansion of the double is produced, then
rounded by that rule, then laid out per the letter (F: every digit down to 10^-p; E: one digit
before the point and an exponent of at least THREE digits -- `1.2E+003`; G: scientific when the
exponent is below -4 or reaches the precision, else fixed, and trailing zeros removed, with an
exponent of at least two digits -- `1.23E+03`). D and X are exact integer formats; X reads the
value's own width, so `(-42).ToString("X")` is `FFFFFFD6`.

**N, P and C are refused, and this is a deliberate refusal.** They insert the culture's group
separator, multiply by 100, or print the currency symbol. Answering invariant formatting would be
right for an invariant process and WRONG for the en-US one the gate compares against -- `{0:C2}` is
`$12.50` there and `¤12.50` invariant. `format_culture.cs` exists so the refusal is a counted,
documented case instead of a blocker in the middle of a program that otherwise runs.

**`Int32.Parse` asks `NumberFormatInfo.CurrentInfo`, which asks
`Thread.CurrentThread.CurrentCulture`.** Both integer and double parsing are therefore intrinsics
here: `NumberStyles.Integer` (leading/trailing white, a leading sign, digits) and
`NumberStyles.Float` for a double (a decimal point, an exponent), with overflow and malformed input
raising the same exceptions mscorlib does. The one piece refused is the GROUP SEPARATOR: it is `,`
in en-US and `.` in de-DE, so a string containing one cannot be parsed without a culture.

**A receiver that is a value type arrives as a managed pointer.** `(42).ToString("X2")` compiles to
`ldloca.s` + `callvirt`, so the intrinsic sees `ILV_ADDR`, not an int cell; the format reads
through it, exactly as the instance method would.

Measured: unit tests unchanged (wet_ilvm 50, wet_netmeta 41, wet 76 checks), probes 98/98, corpus
**20 programs: 17 same, 0 differ, 3 refused** (`format_culture.cs` N/P/C, `queue.cs` culture
comparer, `sb.cs` object layout) -- from 19/16/3.

## Addendum: exceptions, structs, dictionaries and the layout that crosses images

Four programs were added -- `exceptions.cs`, `structs.cs`, `generics.cs`, `linq.cs` -- and they
named five more defects, one of them a CRASH.

**A derived type's base can live in another image, and its fields are laid out first.** `class
MyError : Exception` declares one field in the program image; the CLR still lays out _Exception's
`_message`, `_innerException` and `_stackTrace` before it. Counting only this image's bases gave the
object ONE slot, so mscorlib's own `Exception.Init` -- writing the base fields it owns -- ran off
the end. `base_slots` now walks the base chain across images: a TypeDef base is a row, a TypeRef
base is a name, and the row and image it resolves to decide where to read the field count. The
`rt` a call allocates with belongs to the OWNER's image, so the metadata read must be that image's,
not the caller's.

**A crash is a defect too.** `is_a` walked `rt->ext[cur]` with no bound. A catch clause in the
program image asking whether mscorlib's `ArgumentException` (row 1454 there) is a local type read
`ext[1454]` of a 12-entry table and followed whatever was there -- a jump into the image header, 18
of 20 runs. The exception object's type row only means something in ITS image, so the catch
matching now checks the image as well as the row, and `is_a` stops at `ntypes`. A crash reporter
(`WET_CRASH_TRACE=1`, rip + stack as offsets from the module base, resolved with `addr2line`) is
what turned "sometimes segfaults" into a line of `wet_ilvm.c`.

**A delegate can target a method group in another image, or an intrinsic.** `names.Sort(
string.CompareOrdinal)` is `ldftn` of a MemberRef into mscorlib, and the intrinsic table replaces
that method's IL, so there is no row to carry. A delegate now holds either a (row, image) pair or,
marked in `ek`, an intrinsic table index -- `list.ForEach(Console.WriteLine)` works the same way.

**`KeyValuePair<string,int>` written inside a signature has no token of its own.** It is a
GENERICINST in a blob, so `List<KeyValuePair<K,V>>::Sort` pushed an EMPTY type argument and the
generic call inside refused for want of a binding. Instantiation records are kept in a small table
and named by `0xF0|index`, which is what the targ stack carries. Two encoding traps came with it:
a GENERICINST's class is a FULL type (`0x11 VALUETYPE` or `0x12 CLASS`, THEN the compressed token --
reading the token straight after `0x15` took 0x11 for it and 0x11 again as an argument count of 17),
and a compressed TypeDefOrRef is a 2-bit tag in the LOW bits.

**`Comparer<T>.Default` for a program type is that type's `CompareTo`.** mscorlib builds a
GenericComparer through reflection; its contract is `IComparable<T>.CompareTo` on the first value,
which is IL this interpreter can run. The comparer dispatches to the type's own method -- and the
`this` it passes is a managed pointer to a cell HOLDING the reference (the shape `newobj` uses),
while a by-value struct parameter is the reference itself. Passing the address of the field slots
made `CompareTo` read the address as the number and print `2006539408c`.

**`String.Join(string, int[])` formats each element with the type's own default formatting**, which
`fmt_prim` already answers exactly; a join over an arbitrary object's `ToString` still refuses,
because that would need a virtual dispatch.

Measured: probes **98 agree / 0 differ**, unit tests unchanged (wet_ilvm 50, wet_netmeta 41, wet 76
checks), corpus **22 programs: 19 same, 0 differ, 3 refused** -- `format_culture.cs` (N/P/C),
`queue.cs` (culture collation) and `sb.cs` (object layout). `exceptions.cs`, `structs.cs`,
`generics.cs` and `linq.cs` all agree line for line.

## Interfaces, the sort helper, and the box that remembered the wrong image

**`InterfaceImpl.Class` is a plain TypeDef index, not a coded one (II.22.23).** Reading it as
TypeDefOrRef shifted every row right by its own 2-bit tag, so the types that *appeared* to declare
interfaces were the ones whose row number happened to be four times another's, and
`List`1` -- the one that matters -- reported none. `(ICollection<T>)list` inside mscorlib's own copy
constructor then had nothing to stand on. After the fix `List`1` declares its eight interfaces,
including the four generic ones written as TypeSpecs.

**`IsAssignableFrom` had to learn three things at once.** An interface a type lists is written
`ICollection`1<!0>`: the argument is the DECLARING type's parameter, so it is recorded as a variable
and substituted with the instantiation's own argument before the comparison means anything (without
it `List<int>` was not an `ICollection<int>`, and mscorlib's copy constructor took the slow path
through `IEnumerable`). A TypeSpec that is a bare `0x11/0x12` handle -- the non-generic `IList` -- is
a type too. And the class inside a GENERICINST is a FULL type: `0x15 0x12 <token>`, exactly the trap
from the previous addendum, this time inside an InterfaceImpl row, where reading the form byte as the
token (0x12 -> tag 2) refused every `IEquatable`1<!0>` in Int32's interface list.

**The BCL builds its sort helper through reflection, and does not need to here.**
`ArraySortHelper<T>.CreateArraySortHelper` closes `GenericArraySortHelper<>` with
`RuntimeTypeHandle::Instantiate` -- a native call this interpreter does not model, and one it does
not need: an instance of a generic row IS that row here, and the type arguments travel with the call.
The helper is built directly, and mscorlib's own IntrospectiveSort -- real IL -- does the sorting.
`RuntimeTypeHandle::CreateInstanceForAnotherGenericParameter` answers the same way, which is what
makes `EqualityComparer<int>.Default` and `Comparer<T>.Default` stop asking for the CLR's
reflection-built comparers.

**`constrained. !0` over a value type in ANOTHER image is a call, not a refusal.** `Array.Sort(
Color[])` sorts through `GenericArraySortHelper<Color>`, whose swap does
`constrained. !0 callvirt IComparable<T>::CompareTo` with `!0` bound to the program's own enum. The
type's methods live in the program image, so they are looked up and run there; when the type
inherits the method (every enum's CompareTo is System.Enum's) the value is boxed, and the box carries
the image its row belongs to -- without that, `Enum.CompareTo` compared a Color box against an
mscorlib row and refused a sort the CLR answers.

**A constrained call boxes the receiver, not the argument.** `EqualityComparer<int>.Default.Equals(5,5)`
answered False because the second 5 arrived as the scalar the signature promises and the boxed-Equals
branch only accepted a box. That one False broke every `Dictionary<int,...>` lookup -- a key it had
just stored could not be found -- and it was reported as a wrong value, not a refusal, which is the
worse kind of disagreement. The same shape fixed `box !0` on a primitive binding: the box is skipped
exactly when the binding says the value is already a reference.

Measured after this slice: probes **98 agree / 0 differ**, unit tests unchanged (wet_ilvm 50,
wet_netmeta 41, wet 76 checks, all suites 0 failed), corpus **27 programs: 24 same, 0 differ,
3 refused** -- `format_culture.cs` (N/P/C), `queue.cs` (`Comparer<string>.Default` reaches
`Thread.CurrentThread.CurrentCulture`), `sb.cs` (`OffsetToStringData`). New fixtures `dict.cs` and
`hash.cs` agree line for line, and so does `linq2.cs`, which is what opened this slice.

## StringBuilder, and the intrinsic that a virtual call has to respect

**`Array.Reverse` was an InternalCall away from working, and so was every other "fast path" in the
BCL.** `TrySZSort` and `TrySZReverse` share one contract: return true only if the runtime did the
work. Answering false is not a stub -- it is the honest answer for a runtime that does not, and it
sends the caller down the managed loop that this interpreter runs.

**An array cast is answered by the element kind an array records.** `Array.Reverse(Array)` asks
`array as object[]` to pick its fast path. A `string[]` IS an `object[]` by covariance and an
`int[]` is not, and the only thing an array here stores is its element kind -- so that is what
answers, for `object[]`, `string[]` and the primitive arrays. Anything else still refuses rather
than guessing.

**`StringBuilder` moves characters with pointers over a layout this runtime does not share.** Its
`Append(string)` and `ToString` copy through `fixed (char* p = s)` and `String.wstrcpy`; a string
here is a wobj whose slots are its chars, so `conv.u` of a string is a lie waiting to corrupt
memory. The type is therefore modelled by its STATE (slot 0 a char array, slot 1 the length) and
every method that touches that state is an intrinsic. Methods that do not -- `Append(int)`,
`Append(bool)`, `AppendLine` -- run the BCL's own IL and come back through `Append(string)`.

**A virtual call must respect the intrinsic table.** `sb.ToString()` is `callvirt object::ToString`,
whose dispatch lands on StringBuilder's own override -- straight past the intrinsic that exists
precisely because that override cannot run here. A call whose receiver names a type with an
intrinsic for the requested name and arity now runs the intrinsic. This is not a shortcut around
the CLR's rules: the intrinsic IS this runtime's implementation of that method, and the CLR would
reach the same body.

Measured after this slice: probes **98 agree / 0 differ**, unit tests unchanged (all nine suites 0
failed), corpus **27 programs: 26 same, 0 differ, 1 refused** -- `format_culture.cs`, where the CLR
answer is a culture object this runtime does not have. `sb.cs`, `queue.cs`, `dict.cs`, `hash.cs`
and `linq2.cs` all agree line for line.

## N, P and C: the culture is the host's, not a guess

**Every refusal left in the corpus is now closed: 27 programs, 27 identical, 0 differ, 0 refused.**

The three standard numeric formats were refused because they are not functions of the value --
they insert the culture's group separator, multiply by 100, print the currency symbol, and place
the sign by index. The refusal was right while there was no culture; hardcoding an invariant one
would have been the approximation, "¤12.50" against the CLR's "$12.50".

What made them answerable is that the culture is not the CLR's private data. `GetLocaleInfoEx`
reports LOCALE_SDECIMAL, LOCALE_STHOUSAND, LOCALE_SNEGATIVESIGN, LOCALE_SGROUPING, LOCALE_SPERCENT,
LOCALE_SCURRENCY, LOCALE_ICURRDIGITS, LOCALE_ICURRENCY, LOCALE_INEGCURR, LOCALE_INEGNUMBER, and --
though the SDK headers omit them -- LOCALE_IPOSITIVEPERCENT (0x75) and LOCALE_INEGATIVEPERCENT
(0x74), which are exactly the indices the CLR reads for PercentPositivePattern and
PercentNegativePattern. Both sides read the same calls, so the answer is the same answer, not a
similar one. `wet_culture` carries those values, filled lazily by the host; a build with no locale
(no `_WIN32`) leaves `got` false and N/P/C still refuse by name.

The templates are written the way NumberFormatInfo documents them -- `"($n)"`, `"n %"`, `"-n $"` --
so the pattern index selects a string instead of a branch, and P scales *before* it rounds, which
is why 0.257 prints -25.70% and not -25.69%.

**The fixture found a rounding bug older than itself.** `round_sig` handled "nothing significant
survives" by leaving the decimal exponent untouched, on the theory that the caller would fix the
place. No caller did: `F3` of 0.0005 printed "1.000", one unit where a thousandth belongs. Rounding
up past the leading digit lands at 10^(e10 - sig + 1); that is now computed in the one place that
knows it. The corpus had never asked for a value that rounds away to nothing at a precision finer
than its own exponent.

Measured: corpus **27 same / 0 differ / 0 refused**, probes **98 agree / 0 differ**, all nine unit
suites 0 failed.

## An array IS the collection interfaces, and a List's contents are its fields

Growing the corpus past 27 was the only way to find the next refusal, and it found two kinds.

**A single-dimension array implements the collection interfaces of its element type** (ECMA I.8.7.1,
what the CLR calls SZArrayHelper). `List<T>.InsertRange` asks `collection as ICollection<T>` and
then uses `Count`, the indexer and `CopyTo`; answering the cast and then failing the first call
would have been a half-answer, so the array answers all four: Count is its length, the indexer is a
slot, CopyTo copies slots, IsReadOnly is true. The cast target's type argument is the array's own
element type -- when the argument is a generic parameter with no binding in flight, a reference
array answers yes and anything else refuses, because a reference array can only have come from the
same instantiation.

**The generic-instance form byte belongs to `decode_type_arg`, not to its callers.** Skipping the
`0x11|0x12` by hand before calling it made the parser read `0x93` as a field type, which the switch
does not know, so the class of `ICollection<!0>` decoded to nothing while the same blob printed a
perfect name through `type_name_of_token`. One decoder, one place to read the form byte.

**`String.Join(string, IEnumerable<string>)` gets a List, not an array.** The contents are fields:
`_items` and `_size`, at slot numbers counted over the INSTANCE fields only -- `_defaultCapacity`
and `_emptyArray` are static and take no slot, which is why reading field-list order put `_items`
at 1 and found a null. A type that is not a List<T> still refuses by name.

Two gaps were named rather than hidden at that point: `decimal` (`.NET Framework` implements + - * /
as internal calls, so `op_Addition` has no body to run -- closed in the next addendum) and
culture-sensitive string comparison (`String.Compare` reaches CompareInfo through
`Thread.CurrentThread`, which this runtime has no model of -- still open).

Measured: corpus **29 programs: 28 same, 0 differ, 1 refused** (`decimal.cs`), probes **98/98**, all
nine unit suites 0 failed.

## Decimal: arithmetic that was never IL, and the call a signature cannot name

`decimal.cs` refused at `op_Addition`. The refusal was honest and the diagnosis behind it was wrong:
`ildump "#method" 3448` shows `op_Addition` with a real body at `rva=0x2898D`, so the method existed
and had IL. What it does is `ldarg.0 / ldarg.1 / ldc.i4.0 / call 0x06000D22` -- and row 3362 is
`FCallAddSub`, which has `rva=0x0`. Fourteen of the type's methods are like that, and they are the
whole of its arithmetic:

- `FCallAddSub(ref decimal, ref decimal, int sign)` -- sign `0` adds, `0x80` (`DECIMAL_NEG`) subtracts
- `FCallMultiply`, `FCallDivide`, `FCallRound`, `FCallTruncate`, `FCallFloor`, `FCallToInt32`
- `FCallCompare`, and the `*Overflowed` variants, which are not reached by this corpus and still refuse

So the type is modelled by its STATE, the same decision as `StringBuilder`: a 96-bit coefficient, a
scale `0..28` and a sign in bit 31, with the coefficient kept exactly in `unsigned __int128`. What
is worth writing down is where the exactness can be lost, because those are the places a wrong answer
would hide:

**A result that will not fit is scaled down by powers of ten, one digit at a time, rounding half to
even.** Dropping digits in a single step and comparing the remainder to half is only correct if the
dropped tail is compared exactly; dropping one digit per iteration and remembering whether any
non-zero digit followed the first is the same decision with no wide intermediate. `1.0m / 3.0m`
answering `0.3333333333333333333333333333` is 28 digits and a remainder that never reached half;
`2.0m / 3.0m` answering `...67` is the same loop rounding up.

**`newobj` had to learn to run an intrinsic constructor.** The five-argument
`Decimal(int lo, int mid, int hi, bool isNegative, byte scale)` has no IL, and `Decimal`'s own cctor
builds `MaxValue` and `MinValue` with it -- so without this, the type's static constructor could not
even run. The newobj path now allocates the object exactly as it always did and hands the receiver
plus the arguments to the intrinsic, which is what "this runtime implements the type" means.

**A call site's signature cannot name a type in another image.** `op_Addition` refused with "has no
body on the runtime type chain" while the trace showed the candidate at `row=3448 rva=166285` being
found and then rejected: the site's parameter type is `valuetype ref#4` and the definition's is
`valuetype System.Decimal`, because a `ref#N` is a row of *that image's* TypeRef table. Comparing
that text is comparing two different numberings. The rule that closes it is narrow on purpose: when
the whole type chain declares exactly ONE method of this name and arity, that method is the call --
there is nothing else it could mean. Two same-arity overloads still refuse, which is where an
overload choice belongs (`Round` is why the public wrappers below exist as intrinsics rather than as
a looser comparison).

**The public methods are answered by name, and copy the receiver first.** `Round(d, 2)` and `Round(d)`
are both named `Round`, and their IL forwards to `FCallRound`; registering the name is the same
decision one step earlier. The copy matters: `decimal.Round(x, 2)` passes `x` by value, and mutating
the object the argument refers to would change the caller's variable -- an answer that looks right
and quietly is not.

`ToString` honours `G` (the digits as they stand), `F<k>` (exactly k decimals, half to even),
`N<k>` (with the culture's group separator) and `C<k>` (the currency symbol from `wet_culture`),
and `Parse` is digits, an optional sign, the culture's separator and an optional exponent, with a
scale above 28 answered as an `OverflowException` rather than a guess.

Measured: corpus **29 programs: 29 same, 0 differ, 0 refused**; probes **98/98**; all nine unit
suites 0 failed. `decimal.cs` is 17 lines covering `+ - * /`, `Round` to 2 and 3 places, `F3`,
`Parse`, `MaxValue`, `MinValue`, `== 0m`, `>`, `(int)` of a value with a fraction, `Negate`,
`Truncate`, the 28-digit quotient, `GetBits(a)[3]` and `Remainder` -- identical to the desktop CLR
byte for byte.

## Conversions, NumberStyles, and the two formats that answered the wrong digits

`decimal2.cs` went after the edges: `decimal <-> double/float/int/long`, `TryParse`, `NumberStyles`,
`0.1m + 0.2m == 0.3m`, a checked overflow, `Divide` by zero, `ToString("R")`, `%`, `Compare`,
`N2` and `C`. Three refusals came out of it, and each was a different kind of mistake.

**`op_Explicit` with thirteen overloads is not ambiguous, it is unreadable by text.** The site says
`p0='valuetype ref#4' ret='int32'`; mscorlib's own method says `p0='valuetype type#212'
ret='valuetype type#212'`. Same type, different table, different row -- so comparing the strings
compares the numberings. The fix is to turn a row into a NAME before comparing, in the image the
row belongs to (`sig_type_name`), and to do the caller's half of that at the only moment it is
possible: inside `resolve_call`, while the caller's image is still current. With that, dispatch
matches signatures across images and the "exactly one of this name and arity" rule is no longer
carrying the weight -- it stays as the last resort for a call whose own signature is unusable.

**`decimal.Parse("1.5e3")` is a `FormatException`, and `Parse("1.5e3", NumberStyles.Float)` is
1500.** The default is `NumberStyles.Number`, which has no `AllowExponent` -- so an exponent is not
a legal digit sequence unless the caller says so. A parse that accepts a superset of the grammar is
wrong in the same direction as one that accepts a subset: it answers a value the program should
have been told it does not have. `Parse(string, NumberStyles)` and `Parse(string, IFormatProvider)`
are both arity 2, and `TryParse(string, out decimal)` is arity 2 as well; the ARGUMENT'S KIND is
what separates them, which is why the intrinsic reads `a[1].kind` rather than trusting the count.

**A positive exponent shifts the point; it does not also scale the coefficient.** `"1.5e3"` is
digits 15 at scale 1; an exponent of 3 makes the scale -2, and normalisation appends the zeros
exactly once. Multiplying in the exponent loop AND again in normalisation answered `1500000` where
the CLR answers `1500` -- a bug that only exists because both steps "look" right on their own.

Two formatting answers were wrong for the same underlying reason -- the value we held was not the
value the CLR held:

- `(float)0.1m` printed `0.100000001490116`. `Single.ToString()` is **G7**, not G15 of the widened
  double; the extra digits are the widening. `Double.ToString()` stays G15.
- `decimal.ToDouble(0.1m).ToString("R")` refused. `R` is the shortest spelling that reads back as
  the same value: 15 digits, then 16, then 17, taking the first that round-trips through `strtod`.

`CultureInfo.InvariantCulture` was the last refusal: a real `CultureInfo` is built by
`nativeInitCultureData`, an InternalCall, so this runtime can hold exactly one -- the invariant one,
marked by an empty name and recognised by its type. `Parse` reads its separators (`.` and `,`) and
any other culture still refuses by name: answering the host's culture for a caller who asked for
`tr-TR` would be a wrong answer dressed as a right one.

Measured: corpus **30 programs: 30 same, 0 differ, 0 refused**; probes **98/98**; all nine unit
suites 0 failed.

## Checked arithmetic is a property of the opcode

`checked.cs` asked for the trap family and found one gap, in the place the IL names it: `0xB7`.
Opcode `0xB7` is `conv.ovf.i4` -- the `0x82..0x8B` block is the `.un` half of the same family, and
the signed half is `0xB3..0xBC`. Neither was implemented, so `checked((int)long.MaxValue)` refused
at the opcode rather than answering anything. `add.ovf`, `mul.ovf` and `neg.ovf` already trapped
correctly through `__builtin_*_overflow`, which is why the fixture's first four lines agreed before
the fifth refused.

Two details are worth more than the opcode table:

**`.un` changes how an INTEGER source is read, not a floating one.** `conv.ovf.i4.un` on `uint32`
`0xFFFFFFFF` is 4294967295 as an input and overflows `int32`; on the double `-5.5` it is the value
-5.5 and truncates to -5, exactly like the signed form. Treating the `.un` suffix as "the source is
unsigned" for every source kind would throw on a legal cast that the compiler emits routinely
(`checked((int)someDouble)`), which is the kind of wrong answer that hides.

**The range check has to be done on the value, not on the truncation.** `1e30` truncated to an
integer would wrap to something small and legal-looking; the check happens against the double
first (bounds, NaN), and only then against the target's range in sign-aware form -- `u` for the
positive side, `negmax` for how far below zero is legal, zero meaning that target has no negatives
at all.

Measured: corpus **31 programs: 31 same, 0 differ, 0 refused**; probes **98/98**; all nine unit
suites 0 failed.

## DateTime and TimeSpan: the formatting is the host's, the arithmetic is IL

`datetime.cs` is deliberately clockless -- every value is constructed -- so a difference can only
be the interpreter's. Four refusals came out of it, and only one of them was about DateTime.

**`IsLeapSecondsSupportedSystem` asks the operating system a question, not the CLR.** It is an
InternalCall that reads the machine's leap-second configuration. This runtime counts the same
100ns ticks the CLR counts and has no leap-second table, so it answers false; leap seconds only
ever changed the parsing of a literal `:60` and the FILETIME conversions, and the gate confirms
that nothing in the corpus can see the difference.

**`DateTime.ToString` could not run as IL, and should not try.** `DateTimeFormat` reads the
ambient culture through `Thread.CurrentThread` and then a calendar through InternalCalls. Formatting
is a host service in the same sense Console is, so the format string is interpreted here: the
custom pattern (`yyyy`, `MM`, `dd`, `HH`, `h`, `mm`, `ss`, `f`/`F`, `tt`, quoted literals) and the
standard spellings that have one honest answer (`s`, `o`, `u`, `d`, `t`, `T`). The civil calendar
is computed from the tick count -- Hinnant's days-to-civil with day 0 at 0001-01-01, 306 days
after the 400-year cycle starts -- rather than borrowed from a `Calendar` object that this runtime
does not have. A standard format whose pattern is the culture's opinion (`D`, `G`, `M`, `Y`) refuses
by name instead of answering one culture's layout for another's.

**A floating-point `.un` branch is where "unordered" is the answer.** `bge.un`, `bgt.un`, `ble.un`
and `blt.un` were mapped onto the signed cases, so any of them in front of a double refused; the
fix is `!(x < y)` and friends, which are true when either side is NaN. The same mapping on the
INTEGER side was worse than a refusal -- it answered the wrong branch for negative values, since
`bge.un` compares unsigned. Both halves now do what the opcode says.

**A boxed value type's ToString is the type's own IL, and `ParseNumbers` is where the BCL's own
integer formatting lives.** `Console.Write(object)` has an intrinsic for a type only when this
runtime implements that type; TimeSpan's ToString is ordinary IL and now runs, given `this` as a
managed pointer to the box's slot the way `unbox.any` would hand it over. That led to
`TimeSpanFormat.IntToString` calling `ParseNumbers.IntToString(n, 10, digits, '0', 0)` -- an
InternalCall, radix and zero padding in its arguments -- which is answered as a primitive:
radix 2..36, width, pad character, and flags bit 0 for right padding.

`TimeSpan.Parse` answers the `"c"` grammar -- `[-][d.]hh:mm:ss[.fffffff]` -- because that is the
one timespan pattern that is not a culture's opinion, and it is what a literal in a program means.
The culture-dependent forms are refused by the grammar rather than guessed.

One bug is worth recording because it was a wrong answer, not a refusal: `type_row_any` resolves a
TypeRef to a definition row in whichever image owns it, so `box System.DayOfWeek` can print its
NAME -- but stamping a row on every boxed type made `a.Equals(5)` on a `Nullable<int>` answer False,
because a boxed Int32 with a row stops being "a boxed primitive" and becomes "an object whose
ToString must be dispatched", and Int32::Equals' IL then compares rows instead of values. The row
is stamped for a value type that is not a CLI primitive, and primitives keep the path they had.

Measured: corpus **32 programs: 32 same, 0 differ, 0 refused**; probes **98/98**; all nine unit
suites 0 failed.

## Addresses: two kinds of pointer, and the bytes between cells

`unsafe.cs` is the first corpus program that takes an address, and it separates the two pointer
representations the CLI actually needs:

- **A managed pointer into a slot.** `&x`, `fixed (int* p = arr)`, `ldelema`: the pointer is the
  ADDRESS OF A `wet_ilv` CELL, and the value lives in that cell. Pointer arithmetic on it is
  scaled by the element size (the array records it; a cell stride is what one element is here),
  and `ldind.i4` reads the cell.
- **Raw byte memory.** `stackalloc`: the pointer is a real address into a flat buffer, and
  `stackalloc byte[8]` must be able to address byte 7. `ILV_RAW` is that kind; `ldind`/`stind` read
  and write exactly the width the opcode names, `add`/`sub` move in bytes, and comparisons compare
  addresses as unsigned.

The buffers are owned by the frame: `run()` marks the arena on entry and releases back to the mark
on every exit path, so a `stackalloc` in a loop cannot grow without bound.

The third case is the one that made the fixture interesting: `(byte*)&value` is a byte view of a
SCALAR, which is neither of the above. Its eight bytes are the payload of one cell, so a byte
offset is carried in the pointer's otherwise-unused `d` field and loads/stores address
`&cell->i + offset`. Moving outside those eight bytes refuses by name -- the runtime does not lay
out two locals contiguously, and pretending otherwise would read a neighbour's value and print a
number.

`conv.i8`/`conv.u8` on a pointer keep it a pointer (that is what `conv.i`/`conv.u` are for), so
`(long)(p + 1) - (long)p` is a pointer difference; the offset travels with the address rather than
being dropped, which is what made the byte arithmetic answer `-62891243368` before.

One gate change was needed to ask the question at all: `csc` now runs with `/unsafe`. `unsafe` is a
compiler switch, not a runtime capability, and refusing to build the program would have said
nothing about the interpreter.

Measured: corpus **33 programs: 33 same, 0 differ, 0 refused**; probes **98/98**; all nine unit
suites 0 failed.

## Reflection: the questions are about metadata, and the natives were missing

`reflection.cs` asks `System.Type` what a type is. `Type.IsValueType`, `IsPrimitive`, `IsArray`,
`IsSealed`, `IsClass` and `BaseType` are ordinary IL properties; what refused was the InternalCall
each of them ends in (`IsValueTypeImpl`, `IsPrimitiveImpl`, `IsArrayImpl`). Each answer is a fact
about the TypeDef row the handle carries -- value-type flag, `flags & 0x0100` for sealed,
`flags & 0x0020` for an interface, the extends token for the base -- so each is answered from the
metadata this runtime already parses.

Three things were needed to make the rest of it work, and each is a rule rather than a patch:

**A type handle is a System.Type whatever its row names.** The marker carries the token's row so
that `Name` can answer, but a call like `GetEnumNames` is a member of `Type` and has to be looked
up there -- looking it up on the marker's own row asks mscorlib's own type what a *program's* enum
declares.

**An intrinsic declared on a base type covers its derived instances.** `Enum.GetNames` reaches
`RuntimeType.GetEnumNames`, and `RuntimeType` declares no `GetEnumNames` because `System.Type`
does. The name chain is walked from the extends tokens, so an intrinsic is found at the level that
actually declares it.

**`GetType` on a boxed primitive and on a string.** A boxed primitive deliberately carries no type
row (a row makes `Int32.Equals`' IL compare types instead of values), but `GetType` still has to
answer, and the box records which primitive it holds -- so the row is stamped at the moment the
question is asked, not at the moment of boxing. A string is the same shape of question with a
different answer.

`ldtoken` of an `int32[]` TypeSpec had been refused outright as "not a generic instantiation". An
SZARRAY handle is modelled by naming its ELEMENT and marking the marker with pri 2: the array's
name is the element's plus "[]", and `IsArray` is a question about the marker rather than about the
row.

Measured: corpus **34 programs: 34 same, 0 differ, 0 refused**; probes **98/98**; all nine unit
suites 0 failed.

## A boxed struct is addressed one level down

`boxgen.cs` came out of the async work and answered a question that had nothing to do with async:
when a call hands this runtime a BOX where the CLI hands it an unboxed managed pointer, which
object does a field access belong to?

A box of a struct here holds exactly one slot: the struct itself, as a `wet_ilv` pointing at a
`WOBJ_VAL`. So an interface call on a boxed struct -- `IShape s = new Sq(4); s.Describe()` -- passes
the box as `this`, and `Describe`'s `ldfld Side` found the box's one slot and read the first eight
bytes of a nested value: `square -1334893392`. The rule that fixes it is one line and it is the
CLI's own: a field access on a one-slot box of a value is the same question asked one level down.
`ldfld`, `ldflda` and `stfld` all unbox it first, which is exactly `unbox` without the copy.

The same mechanism was what `async.cs` needed first: `AsyncTaskMethodBuilder<T>.Start` calls
`constrained. T callvirt MoveNext` on a `ref` to the state machine, and the state machine's fields
were being read through a box. With that fixed the state machine runs and the program now stops
somewhere else entirely -- `Start` throws `InvalidOperationException` where the CLR completes the
state machine synchronously. Three natives that stand in the way of that were answered honestly and
are worth keeping regardless: `RuntimeHelpers.ProbeForSufficientStack` (this interpreter bounds
depth with CALLMAX on every call, so the probe answers true and the real guard is the one already
in place), `Thread.CurrentThread` (one thread, created with its real slot count and every slot
zero -- no execution context, no culture, no principal, which is the honest state of it), and
`SecurityContext.GetImpersonationFlowMode` (nothing to capture; the other value sends
`ExecutionContext.Capture` down `SecurityContext.Capture`, which refuses, and this one runs).

`async.cs` is therefore **excluded with a reason**, not counted as a pass: the gate runs it on the
CLR and prints why it is not compared. The corpus number says `excluded=1` so that the sentence
"35 of 36" cannot be mistaken for "36".

Measured: corpus **36 programs: 35 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## An encoding is its codepage, and a string's characters are its slots

`encoding.cs` reached `conv.u` of a string reference on its first step: mscorlib converts the
string, adds `RuntimeHelpers.OffsetToStringData`, and only then reads characters. Refusing that was
honest but it closed every byte/string conversion at once. The pointer is now a real one into a
frame-owned raw buffer with twelve bytes of header, so the offset lands where mscorlib expects and
`wstrcpy` copies the right characters. Reading a string this way is all mscorlib ever does with it;
a write through the pointer would not reach the string, which the CLI leaves undefined anyway.

With that unblocked the encoder chain ran -- and cycled: `UTF8Encoding.GetByteCount(char*,int)` and
`Encoding.GetByteCount(char[],int,int)` dispatched to each other until the call depth ran out. The
chain is mscorlib's compromise between a byte pointer and a char array, and this runtime has
neither. **An encoding here is its STATE**: a marker whose `pri` is the codepage, plus this
runtime's own UTF-8, ASCII and UTF-16LE codec. `Encoding.UTF8`/`ASCII`/`Unicode` answer the marker;
`GetBytes`/`GetString`/`GetByteCount`/`GetCharCount` answer the codec. Any other encoding refuses
by name instead of running `EncoderNLS`, `EncoderFallback` and padding with a wrongly sized buffer.
Decoding never throws: an invalid sequence becomes U+FFFD, which is what the default replacement
fallback does.

`new string(char[])` needed one contract change: a string has no field layout to fill, so a ctor
intrinsic may now answer with a DIFFERENT object than the blank one `newobj` made. A newobj
intrinsic leaves `out` alone unless it has a better object, and the path pushes that instead.

The last bug in the slice was not about encodings at all. `new char[]{'w','u','b','u'}` compiles to
`RuntimeHelpers.InitializeArray` with a FieldRVA blob, and the copy used the SLOT's width -- four
bytes per element -- so every other character came from the next one and the string was `wb??`.
The element width is the ARRAY's (`esz`), and one- and two-byte elements are zero-extended rather
than memcpy'd.

Still refused, and named: `BitConverter.GetBytes`/`ToInt32` (they write through `fixed`, which in
this representation would clobber a slot rather than four bytes, so they want intrinsics of their
own), `BitConverter.IsLittleEndian` (a framework static field, and `ldsfld` only reads this image's
fields), and `Convert.ToBase64String`/`Convert.ToInt32(string,int)` (both land in the 19-overload
`ToInt32`/`ToString` families where a choice by name and arity is not a choice).

Measured: corpus **37 programs: 36 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A framework static belongs to its own image, and a width is the declaration's

`BitConverter.IsLittleEndian` was refused with "field 'IsLittleEndian' is not a FieldDef of a type
in this image". That sentence was true and the refusal was still the wrong answer: a program's IL
names a framework static through a MemberRef whose parent is a TypeRef, and the FieldDef -- the row
that means anything -- lives in MSCRORLIB. A field row is only meaningful inside its image, so the
lookup now returns the ROW AND THE IMAGE, and `ldsfld` switches for exactly as long as the read
takes. The storage is that image's own static cell, so this is not a copy of mscorlib's state, it IS
mscorlib's state as this runtime holds it.

The other half is that the value is not there yet: `static readonly bool IsLittleEndian = true;` is
assigned by the type's `.cctor`, and a `.cctor` that never ran reads as the type's zero -- the
silent wrong value this repo forbids. `ldsfld` runs the declaring type's `.cctor` first, exactly
where the CLR is allowed to.

`BitConverter.GetBytes` then refused for a different reason: its IL writes through
`fixed (byte* p = arr)`, and a byte pointer into this representation would write over a slot's kind
field rather than four bytes. So the conversions are answered directly -- and the WIDTH is never
guessed. `GetBytes(1)` and `GetBytes(1L)` are the same number here until the signature says which
one was written, and the signature at the call site is available: `vm->cparam[0]` is the declared
parameter type, spelled `int32` at a call site and `System.Int32` in a definition, so both spellings
are read. Little-endian, because that is the host's order and the only order this runtime runs on,
and a read reassembles the same way. `ToInt32`/`ToInt64`/`ToUInt16`/`ToInt16`/`ToSingle`/`ToDouble`
each get their own width rather than a shared "read something" that would answer the wrong integer
for a two-byte field.

`Convert.ToBase64String`/`FromBase64String` are in a family of nineteen `ToString`/`ToInt32`
overloads, where a choice by name and arity is not a choice; the single-argument overloads are
unambiguous, so those are answered, with the standard alphabet and no line breaks (the 1-argument
form takes `Base64FormattingOptions.None`). The other overloads still refuse by name.

Measured: corpus **38 programs: 37 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## An overload is chosen by its types, and a radix is not a format provider

`Convert.ToInt32("ff", 16)` refused as "the method could not be resolved". Two separate causes,
and neither was arity.

The first is spelling. A signature blob writes a primitive as `int32` -- that is the only text it
carries -- while a metadata row names the same type `System.Int32`. Comparing the two as text says
they differ, so an overload that was right there was skipped. `tn_same` now expands the short
spellings to their framework names before comparing, keeping any `&` or `[]` suffix, so
`int32&` and `System.Int32&` still compare with each other and not with their values. This is a
correction to the comparison, not a relaxation of it: every parameter is still compared.

The second is that a signature alone cannot decide between `ToInt32(string, int)` and
`ToInt32(string, NumberStyles)` -- same name, same arity, and in this representation the argument
values do not say which was asked for. The CALL SITE does: `vm->cparam[1]` is the declared type of
the second argument. An integral type means a radix and is answered (2, 8, 10, 16, with `+`/`-`, `0x`
and surrounding whitespace); anything else is REFUSED BY THE TYPE IT ASKED FOR, never answered as if
it had asked for a radix. The same rule covers `Convert.ToString(value, toBase)`.

One rule in there is the BCL's and not an accident: outside base 10 the value is read as UNSIGNED.
`Convert.ToString(-1, 16)` is `ffffffff` for an `Int32` and `ffffffffffffffff` for an `Int64`, and
the declared type of the first argument says which width the complement is taken in. Base 10 keeps
the sign.

Measured: corpus **38 programs: 37 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A capped list is a silent edit of the type

The `ToInt32("ff", 16)` work left a question: with the intrinsic removed and IL preferred, the call
STILL could not be resolved, although the overload exists. The answer was one number. Every lookup
in the interpreter passed `wet_netmeta_method ms[256]` and asked for at most 256 methods, and
`System.Convert` declares **317**. The last sixty-one methods of the type were not "not found" --
they were never candidates, and the refusal that came out the other end said "the method could not
be resolved", which is a lie about the metadata rather than a limit of the runtime. `String`,
`Type` and `Convert` are all in that class; the truncation was invisible because almost every type
has fewer than 256 methods.

`methods_of` now sizes the buffer from the type's own method span, with 256 on the stack and the
heap only for a larger type (a heap allocation per call measured 2x slower on a call-heavy program,
which is why the common case stays on the stack). All nine lookup sites use it, and each frees what
it took.

The first attempt at that free was a double free in `find_in_image` -- the site already freed its
own heap array from an earlier edit -- and the batch gate found it immediately: `encoding.exe`, the
third program in a chunk, took the whole batch down with it and every section after it "had no
interpreter output". A crash in a shared process reads exactly like a program that printed nothing,
which is why the gate reports a run that stops as failures for everything downstream.

Measured: corpus **38 programs: 37 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed. With `WET_PREFER_IL=1`, `Convert.ToInt32(string,int)` now resolves and
runs mscorlib's own body, which stops at `ParseNumbers.StringToInt` -- an InternalCall with no IL,
named correctly, and the next native to answer.

## A signature means nothing outside its own image, so both sides get spelled out

`int.Parse(s, NumberStyles.HexNumber)` refused with "the method could not be resolved". The
overload was there; the WIDTH of the search was not the problem this time. A call site names its
parameter types by TOKEN -- `valuetype ref#12`, a TypeRef in the CALLER's image -- and the candidate
names the same type by its TypeDef row in ITS OWN image (`valuetype type#986`). Row numbers mean
nothing across images, so comparing the two as text says they differ, every time, for every
framework type. `sig_expand_sig` existed for exactly this and was never called on the call site.
Both sides are now expanded to full names before any comparison, and `System.Globalization.
NumberStyles` compares with itself again.

That opened mscorlib's own `Number.ParseInt32`, which asked two questions of the host:

`AppDomain.nGetAppXFlags` -- whether this process carries a Windows Store package identity, asked
while resolving the default culture. This runtime IS a desktop process with no package identity and
no WinRT activation, which is the zero flag set; the CLR answers the same on an ordinary desktop run
of the same program, and the differential gate is what keeps that claim honest.

`NumberStyles` itself, which is a flags enum and not one style: leading/trailing white, leading/
trailing sign, parentheses, decimal point, thousands, exponent, currency, hex. This runtime has
exactly one culture -- the invariant one -- so a style either says something the invariant culture
can answer (white, sign, parentheses, hex) or it names a CHARACTER that belongs to a culture
(thousands separator, decimal point, exponent marker, currency symbol). The second group is REFUSED
BY NAME. Answering `int.Parse("1,234", NumberStyles.Number)` as 1234 would be right for the
invariant culture and wrong for the program that asked for a world where it is not -- and it is the
same refusal the culture work already makes elsewhere.

One rule the BCL keeps and this now keeps too: `HexNumber` reads the digits as UNSIGNED, so
`int.Parse("ffffffff", NumberStyles.HexNumber)` is **-1**, not an overflow, and
`long.Parse("ffffffffffffffff", ...)` is -1L.

The last refusal in the slice was not about parsing at all: `catch (FormatException e) {
e.GetType().Name }` failed with "GetType on an object with no type row". An exception this runtime
raised was the one object it could not name -- `intrin_raise` left `type_row = 0` and carried only
the name. The row and its image are stamped when the exception is CONSTRUCTED, because an object's
type is a fact about the object and not something to discover later.

Measured: corpus **39 programs: 38 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A style flag decides what a character IS, and the rules are measured

The four culture-shaped `NumberStyles` flags turned out not to need a culture after all -- they
needed a MEASUREMENT, because what the BCL actually does with them is not what the names suggest:

- **Group separators are not position-checked.** `"12,34"` is 1234, `"1234,"` is 1234 and
  `"1,234,567"` is 1234567. Only a separator BEFORE the first digit is a format error (`",123"`).
  There is no "groups of three" rule in the integer parser, and inventing one would have been a
  wrong answer for every input the CLR accepts.
- **A fractional digit must be zero or the value is an OVERFLOW, not a format error.** `"12.00"` is
  12, while `"12.5"` and `".5"` are `OverflowException`. A leading point is allowed (`".5"` parses
  as 0.5 and only then fails to be whole), which is the difference between an overflow and a
  format error and was the last diff in the slice.
- **An exponent scales**, and overflows like any other value: `"1e+2"` is 100, `"12e2"` is 1200,
  `"1e10"` overflows an Int32, `"1e-3"` too (a negative exponent cannot stay whole). `"1e"` is a
  format error.
- A flag that is NOT set makes its character a format error, which is why `"1,234.00"` is a format
  error under `NumberStyles.Float` (no `AllowThousands`) and 1234 under `NumberStyles.Number`.

`AllowCurrencySymbol` is the one that genuinely needs the ambient culture, and that was measured
too: `int.Parse("¤1,234", NumberStyles.Currency)` throws `FormatException` on this machine, because
the machine's culture wants `"$"` while the invariant symbol is only what `InvariantInfo` reports.
This runtime has one culture and no ambient symbol to look for, so a currency-shaped parse is
answered for the parts that need no symbol -- white, sign and parentheses, which is what
`"(1,234)"` under `NumberStyles.Currency` asks for -- and a symbol in the text is a format error
here. That is a NAMED divergence from a CLR whose culture is not invariant, not a silent guess.

Measured: corpus **39 programs: 38 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

One divergence the work exposed and did not fix yet: `"" + NumberStyles.Number` prints
`System.Globalization.NumberStyles` here where the CLR prints `Number` -- a boxed enum whose box
carries no type row, so its ToString has no member list to search.

## An enum's names live in the image that declares it, and its attributes may be MethodDefs

`"" + NumberStyles.Number` printed `System.Globalization.NumberStyles` while a program-declared
`[Flags] enum` printed `A, B`. Two separate facts, both about metadata ownership:

The literal NAMES are FieldDefs of the enum's own type, which for `NumberStyles` or `DayOfWeek` is a
row in MSCRORLIB. The lookup ran against the caller's image, where that row means a different type,
found nothing, and fell through to a ToString that could only print the type's name. `box_enum_row`
and `enum_tostring_in` now read the literals in the image the OBJECT records (`o->img`) and switch
for exactly as long as the read takes.

The `[Flags]` ATTRIBUTE was missed for a different reason: `has_attr` only looked at
`CustomAttribute` rows whose constructor is a MemberRef, and an attribute applied INSIDE the
assembly that declares it references the constructor as a MethodDef. So every mscorlib flags enum
looked like a plain enum, `(NumberStyles.AllowLeadingWhite | NumberStyles.AllowTrailingWhite)`
decomposed to nothing, and the answer was the number `3`. MethodDef constructors now resolve their
owner type and compare that name, which is what makes a framework flags enum decompose.

Both bugs printed a plausible string, which is why neither was visible until a value was compared
against the CLR rather than eyeballed.

Measured: corpus **39 programs: 38 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A double is eight bytes wherever it is read, and "R" is two candidates, not a search

Four bugs, none of which announced itself -- every one printed a plausible string:

- **A `double[]` built from a constant table read as zeros.** `new double[]{0.1, 0.25, 1.0/3.0}`
  comes from an RVA blob through `RuntimeHelpers.InitializeArray`, and the copy wrote the eight
  bytes into the INTEGER half of each slot while the reader looked at the double half.
- **`double.IsNaN(n)` was false for a NaN.** mscorlib's own IL is
  `ldarga.s 0; conv.u; ldind.i8; ldc.i8 0x7FFFFFFFFFFFFFFF; and; ldc.i8 0x7FF0000000000000;
  cgt.un` -- a byte view of the double, and the byte view was reading the cell's `.i` field. With
  the payload read from the double, NaN, infinity and `BitConverter.DoubleToInt64Bits` all agree.
- **`(-0.0).ToString("R")` printed `-0`.** The CLR prints `0`, for both widths, even though the
  value keeps its sign bit for arithmetic (`1.0 / -0.0 < 0` is true on both sides).
- **`"R"` is TWO candidates, not a search.** The type's G format is tried, and only if that
  spelling does not read back as the same value does the full form get used -- 17 digits for a
  double, 9 for a Single, never 16 or 8. `(1.0/3).ToString("R")` is `0.33333333333333331` even
  though `0.3333333333333333` round-trips here; `3.14159265f` is `3.14159274` while `1.5f` is
  `1.5`. Searching for the shortest round-tripping spelling -- the documented .NET Core rule --
  produced a plausible 16-digit answer that the desktop CLR never writes.

Two more measured facts about the parse, both refused-by-design before and answered now: only
`NaN` is a symbolic token (`double.Parse("Infinity")` throws `FormatException` on .NET Framework),
and a literal that overflows the type is an `OverflowException`, not an infinity -- which is why
`float.Parse("1e39")` throws while `double.Parse("1e39")` is a perfectly good number.

**The console is not a file of UTF-8.** The CLR encodes what it writes through the CONSOLE'S
CODEPAGE, so `é ö ß € ∞ →` leaves this machine as `82 94 E1 3F EC 1A` under code page 437, with a
best-fit mapping where the page has a glyph and `?` where it has none. Writing UTF-8 made every
non-ASCII fixture differ for a reason that had nothing to do with the value. `put_unit` now runs
`WideCharToMultiByte` against `GetConsoleOutputCP()`, and a fixture that prints `∞` (which is also
how the CLR spells PositiveInfinity: one character U+221E, not the word) compares byte for byte.

Measured: corpus **40 programs: 39 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A formatted number is a digit string, not a value: fifteen digits, then rounding

Every divergence in this slice came from one question -- **which digits are being rounded?** -- and
the answer is not the binary value:

- **F, E, N and P are built from the 15-digit spelling** (`DoubleToNumber(value, 15)`; seven digits
  for a Single), and only then rounded, half away from zero. `(1.005).ToString("F2")` is `1.01`
  because the fifteen-digit spelling IS `1.005`, even though the double is `1.00499999999999989`
  and rounding it at the third digit gives `1.00`. `2.675` -> `2.68`, `0.125` -> `0.13` and
  `(1.0/3).ToString("F20")` -> `0.33333333333333300000` (fifteen digits, then zeros) are the same
  fact seen four ways.
- **G is built at the FULL width and rounded once.** `(1.0/7).ToString("G16")` is
  `0.1428571428571429` -- the 17-digit `0.14285714285714285` rounded at the sixteenth place -- and
  not the `...428` a sixteen-digit conversion produces. `G0` is not a precision of zero either: it
  asks for the default, which printed `1E+03` when it was read as one digit.
- **`E` writes a three-digit signed exponent, and the letter takes the specifier's case**: `E3` is
  `1.000E-007` and `e3` is `1.000e-007`; `E0` has no decimal point at all.
- **`P` scales the DIGITS, not the value.** .NET adds two to the decimal scale and formats as F,
  which is why `double.MaxValue.ToString("P2")` prints all three hundred and twelve digits with
  separators and a percent sign. Multiplying the double by 100 first overflowed to infinity and
  left the buffer holding garbage -- and the second half of that bug was a 512-byte buffer that
  could not hold the answer.
- **`X` is a bit pattern at the value's own width and never signed**: `(-1L).ToString("X")` is
  `FFFFFFFFFFFFFFFF`, `(-1).ToString("X")` is `FFFFFFFF`.
- **Decimal rounds half away from zero** on the same principle (`0.125m` -> `0.13`, `1.005m` ->
  `1.01`, where banker's rounding gave `0.12` and `1.00`), and its precision is EVERY digit of the
  specifier: `"F10"` was being read as `"F1"`, so `(1m/3m).ToString("F10")` printed `0.3` instead
  of `0.3333333333`. Decimal's `P` had no implementation at all.

Two smaller ones fell out of the same work: `dbl_digits` fed printf a NEGATIVE ZERO (which is not
less than zero, so the sign walked straight into the digit string and `(-0.0).ToString("F2")`
printed `-..0`), and the grouped-number buffers were 256 bytes.

Measured: corpus **41 programs: 40 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A field is three decisions, and a picture is not a precision

`string.Format` refused every alignment field by name, so nothing past the first `{0,10}` in any
program could run. A field is three separate decisions and each one is now made in the same place:

- **The width pads AFTER the value is formatted**, with spaces, positive to the right and negative
  to the left, counting the CHARACTERS of the result (`"{0,10}|"` with 42 is eight spaces then
  "42"). A width narrower than the value pads nothing.
- **The specifier belongs to the VALUE, not to the field.** The same `F2` means one thing to a
  double, another to a decimal and another to a DateTime, so `{n:spec}` dispatches on the value's
  own type and lands in exactly the formatter that value's `ToString(spec)` uses. Before this, a
  DateTime inside a format string went to the numeric formatter.
- **A provider picks the culture.** `x.ToString("F2", CultureInfo.InvariantCulture)` used to run
  mscorlib's own IL and stop at a field read on a `CultureInfo` this runtime models as one marker
  object; the two-argument overloads now answer it. InvariantCulture is the ONE culture can be
  answered exactly (empty name in slot 0), so its separators are used and any other provider keeps
  the host's -- a named divergence, not a silent guess.

**A custom picture is not a standard specifier.** `"0.00"`, `"#,##0.0"`, `"00.0"` and `"0"` are
pictures: `0` is a place a digit must appear, `#` a place it may, `.` marks the fraction, a `,`
between integer places turns grouping on, and everything else is literal. They round the same
fifteen-digit spelling the standard specifiers do (`{0:0.00}` of 1.005 is `1.01`), which is why
they belong next to `F` rather than in a separate rounding of their own. The one thing a picture
must not do is be recognised by SCANNING for a placeholder: looking anywhere in the specifier for a
`0` read the `0` in `"F0"` as a picture, and `(0.5).ToString("F0")` came out as `F1`.

`StringBuilder.AppendFormat` is `String.Format` followed by `Append`, implemented that way so the
two cannot drift.

Measured: corpus **42 programs: 41 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## The value's type picks the formatter, and two of TimeSpan's names lie

`IFormattable.ToString(format, provider)` called **directly** -- `((IFormattable)x).ToString("F2",
provider)` -- is the interface's own method, so no per-type intrinsic covers it and the call fell
into mscorlib's dispatch. It is the same three decisions as a format field, and it now goes through
the same function: the value picks the formatter, the provider picks the culture.

Which formatter runs is decided by the value's **type name**, not by the shape of the cell it
happens to live in. Two bugs came from guessing: a boxed `Boolean` is an I4 cell, so `true` went
through the integer formatter; and a boxed `Int32` may carry no primitive marker at all, so a boxed
`42` fell out of the numeric path entirely. And **no specifier is not the general format** -- it is
the value's own `ToString()`, which must go through the type, not through the formatter.

TimeSpan's constant formats were measured, and two of them are not what the names suggest:

- `"c"` (and the default, and `"t"`/`"T"`) is `[-][d.]hh:mm:ss[.fffffff]`: the fraction is written
  only when it is non-zero, but it is ALWAYS seven digits when it is (`00:00:00.5000000`), and the
  days join with a dot.
- `"g"` leaves the hours **unpadded** and joins the days with a **colon**: `1:2:03:04`.
- `"G"` joins the days with a colon AND always writes the fraction: `1:02:03:04.0000000`.
- Custom patterns (`"hh"`, `"dd"`, `"mm\:ss"`) read the components, not the total.

Two smaller ones, both about receivers and nulls:

- A struct method can arrive with its receiver as an **address to the value's cell** rather than a
  reference to an object; reading it as an object made a perfectly good TimeSpan "not a TimeSpan".
- A **boxed struct is addressed one level down**, so the box's slot is not the payload: reading it
  directly printed a plausible-looking garbage TimeSpan for `string.Format("{0,14}", ts)`.
- A **null argument contributes nothing** to a format string. The CLR does not call `ToString` on
  it, so `"{0}|"` with null is `|`; and a null reaches the runtime as a zero cell with no object
  behind it (a boxed zero always has one), which is what distinguishes it from an argument of 0.

Measured: corpus **43 programs: 42 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A standard date format is the culture's pattern, and "R" does not convert

The standard one-letter DateTime formats were a table of remembered strings, and two of the four
letters that existed were wrong: `"d"` was hardcoded `MM/dd/yyyy`, which prints `12/01/2026` where
the host's own pattern `M/d/yyyy` prints `12/1/2026`. They are now **read from the culture** -- the
same `GetLocaleInfoEx` the number separators come from (`LOCALE_SSHORTDATE`, `LOCALE_SLONGDATE`,
`LOCALE_STIMEFORMAT`, `LOCALE_SSHORTTIME`, `LOCALE_SMONTHDAY`, `LOCALE_SYEARMONTH`), with the month
and day names from `LOCALE_SMONTHNAME1..12` and `LOCALE_SDAYNAME1..7`. Windows spells its date
patterns in the letters .NET uses, so there is no translation layer to get wrong -- only a read
instead of a guess.

The five culture-INVARIANT ones are constants by specification, and two of them are traps:

- **`"R"` and `"u"` do not convert.** A local 13:45 prints `13:45:30 GMT` and `13:45:30Z`; writing
  `18:45` because the value "should be UTC by now" is wrong, and it was what this runtime did for
  one build.
- **`"U"` is the one that converts**: the full-date-and-time pattern applied to the LOCAL value
  converted to UTC (`13:45` local, five hours behind, is `6:45:30 PM`).
- `"o"`/`"O"` end in `K`, which is `Z` for a Utc value, the offset for a Local one, and **nothing at
  all** for an Unspecified one -- which is why `DateTime.Now.ToString("o")` and a round-trip of an
  unspecified value look different.

`z`/`zz`/`zzz` and `K` come from the machine's own view of its zone for that instant, not a
remembered number: the same program prints `-05:00` in January and `-04:00` in July, and the
differential gate checks both.

`ToUniversalTime`/`ToLocalTime` are answered as host services for the same reason `ToString` is:
mscorlib's cached `TimeZoneInfo` begins with `ReliableEnter`, an InternalCall, so the conversion
could not run at all. And a provider is the same decision here as in `String.Format`:
`ToString("d", CultureInfo.InvariantCulture)` is `12/01/2026` while the host's is `12/1/2026`, and
`InvariantCulture`'s date side (English names, `MM/dd/yyyy`, `HH:mm`) is part of what makes it the
one culture this runtime can answer exactly.

Measured: corpus **44 programs: 43 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## Parsing is the inverse of the pattern, and the shape list is measured

`DateTime.Parse` could not run at all -- mscorlib's parser opens with `nativeInitCultureData` -- so
it is answered as a host service: a **pattern matcher**, with `Parse` trying the shapes the CLR's
own flexible parser accepts. The shapes are measured, and three of them are not what a person would
guess:

- **A bare year is a FormatException.** `"2026"` is not a date.
- **A year and a month is one**: `"2026-12"` is the first of December.
- **A time by itself is TODAY** at that time: `"1:45 PM"`.

The kind rule is the trap. **A `Z` or an offset does NOT make the result Utc**: `Parse` adjusts the
value to local time and leaves `Kind=Local`, which is why `"2026-12-01T13:45:30Z"` becomes
`08:45:30` on this machine -- the exact opposite of what `"R"` and `"u"` do when formatting. And
RFC1123's zone is the literal word `GMT` inside the pattern, so the *suffix* is what tells the
parser those digits are UTC.

Two things about `TryParse` that a null would have broken:

- A failed `TryParse` leaves the **DEFAULT DateTime** in the out argument -- `0001-01-01`, a real
  value. Writing a null reference there made the follow-up `ToString()` refuse with "not a
  DateTime" instead of printing the date.
- A pattern that names **neither a date nor a time** (`"dd"`, `"MMM"`) is not a date, and the CLR
  refuses it; inventing year 1 from nothing would be a wrong answer, not a lenient one.

One more measured fact about format strings themselves: **`"ddd','' 'dd"` is not a valid pattern**
even though `"ddd, dd"` is. A quoted separator is not the same as an unquoted one -- unquoted `,`
`-` ` ` `:` `/` are already literals, and quoting them can produce an empty-quoted run that the CLR
rejects. The parse shapes therefore write their separators unquoted, which is also what the CLR's
own RFC1123 pattern does.

Measured: corpus **45 programs: 44 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A decimal counts significant digits, and its currency is a pattern

`Decimal.ToString` had six letters and handled four. Measuring the rest turned up four rules that
each produce a *plausible* wrong answer when guessed:

- **`"G"` counts SIGNIFICANT digits, not fraction digits.** `(1234.5678m).ToString("G5")` is
  `1234.6`, not the whole number; and when the exponent no longer fits (`G2`), the result switches
  to scientific: `1.2E+03`.
- **`"G0"` is the default, not a precision of zero** -- `(1.500m).ToString("G")` is `1.500`,
  keeping the value's own scale, exactly as no specifier at all.
- **`"E"` writes a three-digit exponent and `"G"` a two-digit one.** `"E2"` is `1.23E+003`; `"G2"`
  is `1.2E+03`. The letter also follows the specifier's case (`"e4"` → `1.2346e+003`).
- **`"D"` and `"X"` are integral formats.** They do not exist for `decimal`: the CLR answers a
  `FormatException`, and printing the digits anyway (which this interpreter did) was a silent
  wrong answer rather than leniency.

The currency symbol was being glued on the front, which is right for the positive pattern and wrong
for the negative one: `CurrencyNegativePattern` 0 is `($n)`, so a negative amount must be
**parenthesised with the symbol inside**. `(-1234.5678m).ToString("C1")` is `($1,234.6)`, not
`1,234.6$`. All sixteen patterns are now spelled out, and the symbol's position comes from the
culture (`CurrencyPositivePattern`/`CurrencyNegativePattern`).

Two parse facts fell out of the same probe:

- **`AllowCurrencySymbol` makes the symbol a separator to skip, not a parse error**: `"$1,234.56"`
  under `NumberStyles.Currency` is `1234.56`, and parentheses still mean negative.
- **`HexNumber` is an `ArgumentException` for `decimal`**, not a hex parse -- the style exists for
  integral types only.

And one bug the probe forced out that was never about formatting: `wetdec_raise` built its
exception object **without a type row**, so a `Decimal.Parse` failure surfaced as "GetType on an
object with no type row" instead of the `FormatException` it was, and `catch (FormatException)`
could not have matched it. It now resolves the type row exactly as `intrin_raise` does.

Measured: corpus **46 programs: 45 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A float literal is .NET's grammar, and the specials are culture data

`Double.Parse` ran on `strtod` with a hand-checked character filter. Measured against the CLR, that
grammar is wrong in four places, and the styles overload did not exist at all:

- **The word `Infinity` does not parse.** `double.Parse("Infinity")` and `double.Parse("inf")` are
  `FormatException`s in .NET Framework; only the culture's NaNSymbol is a symbolic token.
- **`NaN` is matched CASE-SENSITIVELY** -- `"nan"` and `"NAN"` both fail. The earlier code used
  `strcasecmp` and accepted all three.
- **Overflow is an exception, underflow is a zero**: `"1.7976931348623159E+308"` is an
  `OverflowException` (not an infinity), while `"1e-330"` is simply `0`.
- **`NumberStyles.HexNumber` is an `ArgumentException` for a float**, exactly as it is for decimal:
  the style is integral.

Each style flag gates one token, and the failures are as informative as the successes: `" 5 "` is a
`FormatException` under `NumberStyles.None` but parses by default; `"5e2"` needs `AllowExponent`;
`"1,234"` needs `AllowThousands` (so it fails under `Integer`); `"$5"` needs `AllowCurrencySymbol`;
`"- $5"`, `"5$"` and `"($5.00)"` all parse under `Currency`, because the symbol is a separator whose
position the culture's currency patterns allow. All argument roles are decided by **kind**: an I4 is
a `NumberStyles`, anything else is a provider.

The infinity symbol turned out to be **culture data, and the two cultures disagree**. en-US writes
`U+221E`; `InvariantCulture` writes the word `Infinity`:

- `double.PositiveInfinity.ToString("F2", CultureInfo.InvariantCulture)` is `Infinity`;
- `double.PositiveInfinity.ToString("F2")` on this host is the single character.

Hardcoding the character made every invariant provider wrong, and the numeric formatter had its own
copy of that hardcoding (along with a two-element array it wrote a third element into on every NaN).
Both now read `PositiveInfinitySymbol`/`NegativeInfinitySymbol`/`NaNSymbol` from the culture table,
which is filled from `LOCALE_SPOSINFINITY`, `LOCALE_SNEGINFINITY` and `LOCALE_SNAN`.

That made `CultureInfo....NumberFormat.X` reachable for the first time, and it is not a formatting
call -- it is two property reads into mscorlib, whose getter lazy-initialises through
`nativeInitCultureData`. `CultureInfo.CurrentCulture` had the same shape. Both are host services
now, and the `NumberFormatInfo` properties (separators, signs, symbols, digit counts, the three
patterns) answer from the same table the formatters use; the object carries the culture's **name** in
slot 0, empty for invariant, which is the same discriminator the providers already used.

One console bug fell out of the byte comparison: **stdout was in text mode**, so every `\n` the C
runtime saw became CR LF -- right for a line ending, wrong for a newline *inside* a string, which the
CLR writes as a bare LF. Stdout is binary now and `WriteLine` spells its own CR LF, so both kinds of
newline are exact.

Measured: corpus **47 programs: 46 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## DateTimeOffset is a clock and an offset, and the two never travel together

`DateTimeOffset` had no representation at all, so anything touching one refused. It is now a
two-field value -- the clock time and the offset in minutes, which is exactly what mscorlib stores
(measured by reflection: `m_dateTime`, then `m_offsetMinutes`) -- and the four rules that matter are
all measured, not assumed:

- **The default `ToString` is the culture's general pattern PLUS the offset**
  (`12/1/2026 1:45:30 PM -05:00`), while `"G"` alone carries no offset. They are not the same call.
- **`"O"` never writes `Z`**: a UTC value is `+00:00`.
- **Comparison is on the INSTANT**, not the fields: two values with different offsets are equal
  exactly when they name the same moment, which is also why `ToOffset` is the one operation that
  moves the clock *with* the offset.
- **Arithmetic moves the CLOCK and leaves the offset alone.** `AddHours(2)` across a DST boundary
  keeps `-05:00`; the same `DateTime` would silently re-zone. That difference is the reason the type
  exists.

Parsing reuses the DateTime shape list, plus a suffix: **no suffix means the LOCAL offset**, `Z`
means `+00:00`, and an explicit offset is kept exactly as written -- `Parse` never converts, because
the offset is the answer rather than an intermediate. A failed `TryParse` leaves
`0001-01-01T00:00:00+00:00`, which is `MinValue` rather than a null.

Two interpreter bugs fell out of the first probe, neither of them about dates:

- **A struct constructor arrives WITH its receiver.** `a[0]` is the managed pointer to the struct
  being built and the arguments start at `a[1]`, so the count is one more than the signature's. The
  first version read `a[0]` as the DateTime and produced an `ArgumentException` from garbage.
- **`"" + offset` printed `System.TimeSpan`** while `((object)offset).ToString()` printed the value.
  A `TimeSpan` built by an intrinsic carries **mscorlib's** type row, and the ToString override was
  looked up in the *calling* image's metadata, where that row names some other type -- so no
  override was found and the fallback printed the full name. The three host-formatted value types
  (`TimeSpan`, `DateTime`, `DateTimeOffset`) are now unwrapped -- struct or box -- and named
  directly, and the override lookup uses the object's own image.

Measured: corpus **48 programs: 47 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A Guid is eleven fields, and a value type that lives in another image is not "inherited"

`Guid` printed the type NAME and `Guid.Empty.ToString()` was an unhandled `NullReferenceException`.
Six separate facts had to be measured before either was right, and five of them are about the
interpreter rather than about Guids:

- **A struct value has one slot per METADATA FIELD.** Guid declares `_a`, `_b`, `_c` and eight loose
  bytes, so eleven -- not the four I first packed it into. `initobj` sizes a value by field count,
  so an eleven-field type became an eleven-slot value and the four-slot reader found nothing:
  `Guid.Empty` arrived **empty**, not zero. The slot layout is now the metadata's, one slot per
  field, in declaration order.
- **An unwritten static of a value type is its DEFAULT VALUE, not null.** Guid's own `.cctor` is
  literally `ret` (`ildump`: row 3832, `il_0000 ret`): the zero Guid *is* `Empty`, so the compiler
  has nothing to emit. Reading the cell gave `VOID`, the default-kind fallback turned that into a
  null reference, and `ToString()` on it was an NRE.
- **`initobj` may name a TYPEREF.** `default(Guid)` is `ldloca; initobj [mscorlib]System.Guid`, and
  the old code only accepted a `0x02` TypeDef token, so the local stayed an `I4` zero.
- **`constrained.` may name a TYPEREF too**, and the "a hit in another image means an inherited
  method" rule is about a value type declared in *this* image. When the constrained type lives in
  the other image, the hit is its own override and it must be called directly.
- **A host-service type must not run mscorlib's IL.** `Guid.ToString()`'s body builds a 36-character
  array through internal helpers this runtime does not model, and the answer was 35 NUL characters.
  The intrinsic now wins over the IL body for the types whose formatting this runtime owns.
- **`TryParseExact`'s out parameter is the LAST argument.** `TryParse`'s is `a[1]`; the format
  argument pushes it to `a[2]`, and writing `a[1]` left the real cell untouched.

The Guid-specific rules, all measured against the CLR:

- **The grouping is not the byte order.** `_a` prints as a 32-bit number in host order and the last
  eight bytes in stored order, while `ToByteArray` reverses the three leading fields to
  little-endian; `_b` and `_c` are two separate 16-bit fields and packing them into one int lost the
  split (`bytes=[91,15,159,14]` against the CLR's `[91,15,203,14]`).
- **`X` is `{0x%08x,0x%04x,0x%04x,{0x%02x,...}}`**, and any other specifier is a `FormatException`.
- **Parse takes D, N, B, P and X**; a hex run that is not 32 digits is a `FormatException`, and a
  failed `TryParse` leaves the **empty** Guid.
- **Ordering compares field by field as unsigned**; the hash is the XOR of the four pieces.

Measured: corpus **49 programs: 48 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## An extension method is a generic method on a non-generic class, and its signature is already substituted

`dict.OrderBy(k => k.Key)` refused with "'OrderBy' with 2 argument(s) has no body on the runtime
type chain; type 'Dictionary`2' declares 0 method(s) of that name and arity". Four separate things
were wrong, and the first one is the interesting one:

- **The call site's signature is substituted; the declaration's is not.** The compiler emits
  `call Enumerable::OrderBy<KeyValuePair<string,int32>,string>(dict, lambda)`, so the MemberRef
  signature reads `IEnumerable<KeyValuePair<string,int32>>` while the open declaration reads
  `IEnumerable<!0>`. An exact text match can never succeed for a generic extension method -- which
  is every LINQ call. The fallback is **name + arity with a UNIQUE candidate**, and the MethodSpec's
  own arguments bind `!0`/`!1` when the body runs.
- **Ref-ness is not enough to disambiguate an overload.** `Enumerable.Where` has two two-parameter
  overloads, `Func<TSource,bool>` and `Func<TSource,int,bool>`; comparing only value-vs-ref left
  both as candidates, so "not unique" spread to "not found". The discriminator is the parameter's
  **shape**: the name up to its first `<` -- which carries the arity in its backtick -- and the
  count of top-level generic arguments. `Func`2` and `Func`3` differ there.
- **An unresolved name is a wildcard, not a mismatch.** One side of a call can print
  `class#84<!0>` where the other prints `class#4<!0>`: the same `Predicate`1`, named by a TypeDef
  row on one side and a TypeRef on the other. Comparing those as text rejected the only candidate
  and turned a working `list.Find(x => ...)` into an error.
- **A MethodSpec's arguments are not parsed until its MemberRef resolves.** The recursive
  `resolve_call` for the inner token runs *before* `parse_geninst`, so a flag has to be set around
  that call or the fallback cannot tell it is inside a generic instantiation -- and firing it
  unconditionally breaks delegate construction instead: `new Action(m)` resolves to the bodyless
  `Action..ctor` and then refuses with "row 572 has no body", when the correct answer is to dispatch
  on the receiver's name.

Known boundary, named rather than worked around: **LINQ's iterator types.** `Where` now resolves
and runs, and the chain reaches `castclass Iterator`1<TSource>`, where the cast target is a generic
TypeSpec this interpreter cannot yet compare against a runtime type's base chain. Casting to a
generic base is the next wall; `Enumerable.OrderBy` additionally needs `OrderedEnumerable`2`'s
enumerator.

Measured: corpus **50 programs: 49 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## Dispatch has to climb a generic base, and `isinst` has to answer no

Three walls stood between `list.Where(x => ...).Select(...)` and an answer, and each is a rule about
the CLR rather than about LINQ.

- **A base class can be named by a TypeSpec.** `WhereSelectListIterator`2` declares `.ctor`, `Clone`,
  `MoveNext`, `Select`, `Where` -- and *no* `GetEnumerator`, because it inherits it from
  `Iterator`1<!1>` in mscorlib. `rt->ext[row]` only follows a TypeDef row in the same image, so the
  chain stopped dead and the type "declared 0 methods of that name and arity". The walk now climbs
  through a `TypeSpec` base into the other image (`open_type_of_token` + `img_switch`), starting at
  the receiver's **first base** because `dispatch_once` has already searched the type itself.
- **A body found up the chain is not a declaration.** `constrained.` asks whether a value type
  *declares* the method: an inherited `CompareTo` means "box and dispatch virtually", which is what
  reaches this runtime's enum comparison. Letting the chain walk answer that question made every
  enum comparison run `Enum.CompareTo`'s body, which calls `InternalCompareTo` -- an InternalCall
  with no IL. A flag now forbids the walk while a declaration is being probed.
- **An intrinsic outranks a discovered body.** When the chain does find `System.Enum.CompareTo`,
  the name+arity is one the intrinsic table owns, and the intrinsic's answer is better than the
  body's; the walk defers to it.
- **`isinst` answers NO; it does not refuse.** `if (source is Iterator<TSource> iterator)` asks a
  `List` whether it is an iterator. The name resolves, the base chain and InterfaceImpl rows answer
  no, and the CLR pushes null and moves on. Refusing there ("cannot resolve") was treating a
  complete answer as a gap. A cast to `TSource[]` gets the same treatment for the case that needs no
  element: something that is not an array is not an array of anything.
- **`Thread.ManagedThreadId` is the same host service as `Environment.CurrentManagedThreadId`**:
  one thread, id 1 -- which is what LINQ's iterator reuse test compares against.

State of the wall, measured: `Where` resolves, runs, and its `WhereSelectListIterator`2` iterates --
`MoveNext` dispatches `get_Current` correctly -- and the chain then faults with a null reference
inside the iterator's own IL. That is the next step, and it is named rather than papered over.

Measured: corpus **50 programs: 49 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

## A generic base owns slots, and its fields are the ones that go wrong silently

`class Derived : Base<string>` printed `f=[3|<pointer>|3|2]`: `x.a` (a `string`) read the slot of
`x.c` and `x.b` read a delegate pointer. No refusal, no exception -- a **wrong value**, which is the
failure this runtime exists to never produce. The cause is one line that treated a `TypeSpec` base
as no base at all:

    } else brow = 0;    /* a TypeSpec base (a generic instantiation) */

`extends` for a generic base is a TypeSpec (`Base<string>`), not a TypeDef row, so `base_slots`
answered 0 and every derived object was allocated **without slots for its base's fields**; the
derived type's own fields then started at slot 0 and aliased them. Resolving the spec with
`open_type_of_token` -- the same helper that makes `(IEnumerator<T>)` casts and generic-base walks
work -- gives the real base row, in whichever image it lives, and its `ninst` plus its own base's
slots are the prefix.

The rule, stated once: **an object's layout is the base chain's slots followed by the type's own, in
declaration order, and a generic base is part of that chain.** Two fields in a generic base and two
in the derived type are four slots; there is no layout in which the derived type's fields start at
zero.

Lookup also had to learn the same lesson twice: `Sum` and `Where` are generic methods whose call
sites are **substituted** while their declarations are **open**, and the parameter comparison now
walks the generic arguments one level down, comparing the leading kind token (`class`, `valuetype`,
a primitive keyword) and then the arguments pairwise. Without the kind token,
`IEnumerable<decimal>`'s argument prints as the unresolved `valuetype ref#38` and looked like "an
unknown name, so accept it" -- which made `Sum` ambiguous between the Int32 and Decimal overloads.

Measured: corpus **51 programs: 50 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; all
nine unit suites 0 failed.

Named boundary, unchanged and now precisely located: the LINQ chain `Where(...).Select(...)` builds
its iterator and **runs** it -- `MoveNext`, `get_Current`, `Dispose` all dispatch correctly -- and
then spins. A hang is not an answer, so `survey` is not a corpus fixture; the loop is the next
thing to measure.

## A boxed struct is named by a TypeSpec, and an interface call is not a name match

Two facts, each measured by watching LINQ fail in a different way, and each one an instance of the
same mistake: *a name that matches is not a type that matches*.

**A box needs a type, and the type may be a spec.** `IEnumerable<T>.GetEnumerator` is served by an
explicit implementation whose whole body is

    ldarg.0; newobj Enumerator; box List`1+Enumerator<!0>; ret

The `box` operand is a **TypeSpec**, because `Enumerator<!0>` is a generic instantiation. The box was
created with `type_row = 0` -- and row 0 is a *string* in this runtime (`wobj`'s "0 for a string") --
so `foreach` over an `IEnumerable<T>` received something the dispatcher called a string, `MoveNext`
found no body, `Sum` spun forever, and `OrderBy` refused before that. `box` now resolves a `0x1B`
operand with `open_type_of_token`, the same helper `base_slots`, `initobj` and casts already use.
Only a TypeSpec whose blob starts `GENERICINST` followed by `VALUETYPE`/`CLASS` has a row: a bare
`!0` answers nothing, which is correct -- a boxed generic *parameter* is typed by its binding.

**`List<T>` has two `GetEnumerator`s with the same name and arity and IL.** The public one returns
the enumerator STRUCT (`valuetype Enumerator`); the explicit interface implementation returns the
BOXED `IEnumerator<T>` (`class ...`). Dispatch by name found the struct one first, and `ret` handed
a *value* to a caller that had asked for an interface -- so every `MoveNext` mutated a copy in a
local and answered true forever. The return kind is the discriminator, and it is the only one that
exists: reject a candidate that returns `valuetype X` when the call site declares a **resolved**
reference (`class ...`, `string`, `object`). An unresolved `class#42<...>` or a `!T` says nothing
about the kind and must not reject anything -- applying this rule to *unresolved* names refused 40
of 51 programs, which is how the rule got its guard.

Both fixes together make the LINQ surface run rather than refuse:

    sel=[4-9-16]           Where(...).Select(...).ToList()
    sum=10 max=4 avg=2.5   Sum, Max, Average
    any=True all=True      Any(pred), All(pred)
    count=2                Count(pred)
    e=7,8, k=...           foreach over IEnumerable<T>

Measured: corpus **52 programs: 51 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; nine
unit suites 0 failed. New fixtures `hosted/progs/linq.cs` and `hosted/progs/boxenum.cs`.

Next boundary, precisely located: `OrderByDescending(x => x).First()` refuses at

    REFUSED: constrained. !0 holds a value type at runtime and no instantiation is in flight to name
             its layout (ntarg=4 vtok=0x00000000 cellkind=1 name=CompareTo)

i.e. `Comparer<int>.Compare` calling `constrained. !0; callvirt CompareTo` inside a generic type whose
own instantiation (`Comparer<int>`) is not in flight -- only the method's `ntarg` is. The missing
piece is the *type's* instantiation, not the method's.

## `constrained.` with nothing in flight reads the cell

`Comparer<int>.Compare` is a method of a generic TYPE (`Comparer<T>`), so when it runs
`constrained. !0; callvirt CompareTo`, the type parameter's binding is not in the frame's generic
arguments -- only the *method's* `ntarg` is. The interpreter refused:

    REFUSED: constrained. !0 holds a value type at runtime and no instantiation is in flight to name
             its layout (ntarg=4 vtok=0x00000000 cellkind=1 name=CompareTo)

A refused `OrderBy` is a wrong answer where the CLR has one. The missing witness is not the
metadata, it is the value: the receiver cell holds an **int32** (`cellkind=1` = `ILV_I4`), and a
primitive's layout is exact, so boxing by the cell's own kind is precisely the call the CLR makes.
`ILV_I4`/`ILV_I8`/`ILV_R8` name `int32`/`int64`/`double`; anything else still refuses, because a
struct's field layout is genuinely not recoverable from a cell that cannot say which struct it is.

Measured with `hosted/progs/ordering.cs`: `OrderBy`, `OrderByDescending`, `First` and string-key
ordering all match the CLR byte for byte.

Two boundaries this probe found, both named rather than approximated:

- `String.Join(string, IEnumerable<T>)` refuses ("neither an array nor a `List<T>`"). The overload
  that takes any sequence must enumerate `IEnumerator<T>` -- which the boxed-enumerator work above
  now makes possible, so it is a small addition, not a new mechanism.
- `ThenBy` refuses in `CreateOrderedEnumerable` (arity 3): `OrderedEnumerable<TElement, TKey>` is a
  generic type whose method is inherited from `OrderedEnumerable<TElement>`; the chain walk finds the
  declaration but no body with the substituted signature.

Measured: corpus **53 programs: 52 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; nine
unit suites 0 failed.

## Three host services and four wrong values: the everyday surface

`hosted/progs/everyday.cs` is one program that touches List, Array, Dictionary, HashSet, Queue, Stack,
LINQ, strings, StringBuilder, Math, nullables, conversions and composite formatting. Nineteen lines,
all identical to the CLR now -- and the four lines that were not identical were **wrong values, not
refusals**, which is the failure class this runtime exists to forbid.

**A culture is the object most string APIs actually run.** `string.Compare(a, b)` does not compare:
it asks the current culture for its `CompareInfo` and calls `Compare` on that. `char.ToUpper(c)` asks
the culture for its `TextInfo`. This runtime's CultureInfo is a host object with one slot -- a name --
so mscorlib's getters refused at field slot 1 and slot 2. The culture now hands out both objects as
host services (`CultureInfo.get_CompareInfo`, `CultureInfo.get_TextInfo`) and the comparisons and case
mappings answer from the code already here, refusing anything above ASCII rather than guessing at
culture-dependent case.

**`Append(42)` is not `Append((char)42)`.** A StringBuilder argument that is not a reference was
treated as a code unit, so `sb.Append(42)` put `'*'` in the builder -- value 42 is `'*'`. The declared
parameter type distinguishes them, and reading it exposed a second fault: `prim_of_name` only knew
reflection names (`System.Int32`), while a signature spells `int32`, so *every* `Append(int)` fell
through to the character path. Both names are known now.

**`TrimEnd()` with no arguments passes an EMPTY `params` array, and an empty set means WHITESPACE** --
not "a set that matches nothing". Treating it as the latter returned the string unchanged, so
`sb.ToString().TrimEnd()` kept its line break. The same routine now serves `Trim`/`TrimStart`/`TrimEnd`
with a `char[]` argument as well.

**`"x".Equals("X", StringComparison.OrdinalIgnoreCase)` answered False.** mscorlib's body switches on
the comparison type and hands the ignore-case case to an internal routine with no IL here, so the
call silently fell through to a case-SENSITIVE comparison. The comparison type is an enum -- an int --
and it arrives as the third stack value of an instance call; the same entry now serves the instance
and static shapes and folds ASCII case. Above ASCII it refuses instead of answering False.

Two smaller ones, both measured: `255.ToString("x4")` printed `00FF` because folding the specifier's
case to compare it also folded the DIGITS' case -- `x` is `X` with lowercase digits and nothing else
changes; and `bool.Parse("true")` threw a FormatException because mscorlib's body compares against
`TrueString` through a trimming helper with no IL here. The grammar is exactly: trim, then
TrueString or FalseString, case-insensitively.

`System.Math` is internal calls all the way down, and is now modelled as host services: `Abs`, `Min`,
`Max`, `Sqrt`, `Pow`, `Floor`, `Ceiling`, `Truncate`, `Sign` and `Round`. **`Round` is half-to-EVEN**
-- `Math.Round(2.5)` is 2 and `Math.Round(3.5)` is 4 -- which `rint()` does and `printf("%.0f")` does
not.

Measured: corpus **54 programs: 53 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; nine
unit suites 0 failed.

## An object remembers the instantiation it was built from

`new W<int>(...)` is a **TypeSpec**, and the arguments of that TypeSpec are what `!0` means inside
`W<T>`'s own methods. The call site that constructs the object knows them; the call sites that later
call it do **not**, because their receiver is an **interface**:

```csharp
IW w = new W<int>(new int[] { 4, 9, 2 });
Console.WriteLine(w.Who());      // W<T>::Who does typeof(T).Name
```

Measured before the change:

```
REFUSED: ldtoken of a type parameter with no binding in flight: this runtime resolves a generic
         type's methods by name but does not carry that type's ARGUMENTS into the call, so !T has no
         type to name
```

and after it, `who=Int32/3`, `big=1`, `big2=1` -- identical to the CLR, for both `W<int>` and
`W<string>` (`Comparer<T>.Default` inside `Biggest` needs the same witness). `hosted/progs/
genericinstance.cs` is the fixture.

The rule is the same one `constrained.` follows: **the witness is the receiver, not the call site**.
A TypeSpec-built object records its arguments once, in a small deduplicated table, and any call that
enters one of its methods pushes them as the frame's instantiation when the call site itself is
silent. Without this, every generic type whose methods say `typeof(T)`, `Comparer<T>.Default` or
`EqualityComparer<T>.Default` was reachable only through a call site that spelled the type out.

**Still refused, and the next slice:** the same missing binding one level out. `Enumerable.ToDictionary`
reaches a generic type's static `Create`, whose TypeSpec arguments are the *caller's* `!0`/`!1`, and
the caller is itself a generic type entered without its arguments:

```
REFUSED: generic method instantiation forwards !T but the type in flight has no binding for it
         (call 'Resize' token 0x2B0002F6 arg 0 of 1, ntarg=3 ngbind=1)
```

The blob that fails is `15 12 85 54 02 13 00 13 01` -- `GENERICINST class Lookup`2 {!0, !1}` -- so
the argument list is two variables and the row in flight holds zeros for both. That is a **static**
method on a generic type, where there is no receiver to ask: the instantiation has to come from the
frame that called it, which means a generic-method frame must carry its declaring type's arguments,
not only its own.

Measured: corpus **55 programs: 54 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**; nine
unit suites 0 failed.

## A program's entry point is a token, and a type's name is its nesting

The first external corpus, run for the first time, said `no Program.Main()` **forty-nine times out of
170** — which was not forty-nine facts about other people's programs, it was one fact about this
one: the runner looked for a method *named* `Program.Main`, and a C# program does not have to be
called that. ECMA-335 says where the entry point is: the CLI header's `EntryPointToken`
(II.24.2.3, offset 0x14 of the Cor20 header), a MethodDef token. `wet_netmeta_entry_point` now reads
it, and the row's owner comes from the TypeDef whose `MethodList` range covers it.

Two mistakes sat inside that, and both were one comparison:

* **`methods_last` is INCLUSIVE.** It is the next type's `MethodList` minus one. Written as
  `mrow >= methods_last` it skipped every type whose entry point was its *last* method, which is
  most classes; written as `erow >= methods_last` in the runner it skipped the same ones again. A
  program whose `Main` is followed by a compiler-generated constructor was unreachable.
* **`Main(string[] args)` is an entry point too.** Starting it with no arguments underflows the
  frame. The CLR hands it an *empty* array, never null — a program asks `args.Length` and the two
  answers differ — so `wet_ilvm.entry_args` builds exactly that array, once, before the frame.

Then the corpus started answering, and the answers named the next defect. `o.GetType()` printed a
row number where the CLR prints `System.Int32`; a nested class printed `MyClass` where the CLR
prints `App+MyClass`; `typeof(List<int>).ToString()` printed `True`.

The rule these share: **a type object's ToString is its full name, and a full name is a chain.**
The metadata does not store a nested type's full name — `NestedClass` (0x29) is the only place that
says which type encloses which — so `wet_netmeta_type_full_name` walks that chain and joins with
`+`, exactly as the CLR does. `Name` stays the bare name; `FullName` and `ToString` are the chain.
An *instantiation* appends its arguments in brackets (`List`1[System.Int32]`) and is a different
string from the assembly-qualified `FullName`, which is still refused rather than approximated.

The same class of gap, in `isinst`, was silent rather than loud:

```
object o = 1;  Foo<int>() { return o is T; }     CLR True, here False
```

`!T` in a TypeSpec blob is `ELEMENT_TYPE_VAR` + index. `type_name_of_token` knew `PTR` and `BYREF`
wrappers and nothing else, so the token had **no name at all**, the boxed-int comparison never ran,
and the test answered False. Resolving the index through the binding in flight (`vm->targ`, or
`vm->gbind` for a type's own arguments) gives `System.Int32`, and a boxed primitive compares its own
`pri` — one step, no metadata required. A string had the same shape for a different reason: it has
no type row, so the row-driven chain never ran and `o as string` answered null.

**Two host facts, stated rather than mimicked.** `lock (o)` compiles to
`Monitor.ReliableEnter(o, ref lockTaken)`; this runtime executes one thread, so the monitor cannot
contend and Enter/Exit/Pulse are the identity — but `lockTaken` is set, because the compiler's
`finally` tests it. And `new object()` allocates: `Object::.ctor` is the one external method
`resolve_call` already marked as a body-less no-op, and refusing it made every
`static readonly object gate = new object();` unloadable.

Measured on the external corpus (Mono `mcs/tests`, 170 programs, unmodified):

    before the entry-point fix: 170 programs, 39 same, 70 differ, 58 refused, 3 lost
    after:                      170 programs, 54 same, 29 differ, 87 refused, 0 lost

The 3 "lost" are the reason the gate changed too: one hanging program stopped its whole batch of six
and every program after it in that chunk reported no output. A program without a section is now
re-run alone, so a hang costs one program instead of a hole in the measurement.

`hosted/progs` stays at **56 programs: 55 same, 0 differ, 0 refused, 1 excluded**; probes **98/98**;
nine unit suites 0 failed.

## A corpus is only as big as the number you did not cap

The Mono corpus grew from 170 programs to **545** — all 2742 `*.cs` in `mcs/tests` were fetched, and
the CLR itself decided which ones count (compiles, runs twice identically, non-empty, ≤60 lines, no
machine-dependent text). Two traps sat between "downloaded" and "measured", and neither one failed
loudly:

* **`curl` is a native binary here.** `-o /c/Users/.../x.cs` is not a path it can write, so the
  first fetch wrote nothing and still exited **0** — the script then printed `now: 991`, the same
  number it started with. Fixed by running inside the destination with bare file names.
* **The gate capped its directory listing at 512.** 545 files in, `programs=512` measured, and the
  summary said nothing. A silent cap is worse than a slow run: it reports a number that looks like
  an answer.

    before this slice: 545 programs, 220 identical, 41 differ, 284 refused
    after:             545 programs, 257 identical, 44 differ, 244 refused, 0 lost

## `ldvirtftn`: the value is the token, the DISPATCH is the promise

`new G(b.F)` on a *virtual* method compiles to `ldvirtftn` (FE 07). This runtime refused the opcode
outright. Pushing the token, as `ldftn` does, is the easy half — and it is where a reader gets it
wrong:

```
class B { public virtual string F() { return "B"; } }
class D : B { public override string F() { return "D"; } }

B b = new D();  G g = new G(b.F);  Console.WriteLine(g());
CLR: D          naive token push: B        <- a silent wrong value
```

A delegate carries (target, MethodDef row). The row names the *slot*, not the implementation, so
`delegate_virtual_row` walks the target's runtime type upward for a method with the same name, the
same **signature blob**, and `MethodAttributes.NewSlot` **clear** — an override reuses the slot, and
a `new` method with the same signature is a different slot. Only virtual methods are looked up at
all: `ldftn` already named the exact method, and looking it up again would be a different question.

The same probe found the second half of the pair: `new G(...)` refused with *".ctor has no body"*
when `G` was **declared in the program** (`delegate string G();`) while working for `Func<int,int>`.
The delegate construction path was gated on `!c.owner` — "the ctor is external" — which is true of a
framework delegate and false of a program's own. The question is not where the constructor lives but
**what the type is**: `type_is_delegate` walks the base chain to `System.MulticastDelegate`, and a
delegate's `.ctor(object, native int)` is supplied by the runtime with no IL to run.

## `Environment.WinRTSupported` is a platform fact, not a computation

`InternalCall`, and the answer decides which path mscorlib's own IL takes through `Console`'s
initialization. On Windows the CLR says true; this host is Windows; saying false would be describing
a different machine. Stated once, in one function, with the reason.

Measured: `hosted/progs` **59 programs — 58 same, 0 differ, 0 refused, 1 excluded** (`async.cs`,
excluded by name); probes **98/98**; nine unit suites **0 failed**.

## What the generic-static slice needs, and why it is not done in halves

`Foo<int>.x` and `Foo<string>.x` are different variables (II.9.5), and this model has one cell per
FieldDef, so a second instantiation **refuses**. The tempting fix is keyed storage, and it was built:
a block per `(declaring type, instantiation key)`, where the key is the same number whichever road
the access took — a MemberRef whose parent is a TypeSpec hashes the TypeSpec *body*, and a FieldDef
token inside the type's own shared code hashes the binding in flight re-encoded into the same
canonical bytes, both as FNV(body ++ field name).

It made `Foo<string>.s` read **empty** where the CLR reads `init`, and `Bar<int>.Inc()` twice print
**0** where the CLR prints 2:

    CLR:  1|2    a|init   2|1   7|9
    keyed storage only:  1|2    a|      0|0   7|9

Because the second instantiation's **.cctor never runs** — `cinited` is one flag per TypeDef. Half a
slice here does not get closer to the answer; it turns a refusal into a silent wrong value, which is
the one failure this project forbids. So the storage half stays in the tree, unused until the .cctor
half exists beside it, and a second instantiation still refuses — with the reason naming both halves
now instead of guessing at one.

## `unbox.any` is two instructions wearing one opcode

`(T)o` for an unconstrained `T` compiles to `unbox.any` (0xA5). It refused anything that was not a
box, which refused every `(T)o` where `T` turned out to be a class — the majority. II.9.4 says what
it is: on a **value type** it is `unbox` + `ldobj`, and on a **reference type** it is `castclass`.

The differential is one program, seven lines, one opcode:

    F<string>("text")   -> text        castclass, already that class
    F<object>("text")   -> text        castclass to the box's own type
    F<int>(5)           -> 5           unbox of a boxed int
    F<int>("text")      -> ICE         InvalidCast, raised catchably
    F<string>(null)     -> null        null to a class
    F<int>(7 boxed)     -> 7
    F<long>(7 boxed)    -> ICE         a box of int is not a box of long

All seven now match the CLR byte for byte (`hosted/progs/unboxany.cs`). The eighth case — a box of
`int` read as `int?` — still refuses, and the refusal is the point: **boxing a `Nullable<T>` is a
special case of its own** (boxing yields a box of `T`, or null when there is no value), and this
runtime has no nullable branch in `box` yet. It refuses with a name instead of printing a box whose
type row is `Nullable` and whose ToString does not exist.

## A MethodDef's signature names tokens, so it must be resolved before it is compared

`f (X o)` and `f (Y o)` are two virtual methods: one name, one arity, two parameter types that are
TypeDefs **of the program's own image**. The parser leaves those as `class type#2` / `class type#3`
on purpose (turning a row into a name needs the emitting image's tables), while the call site --
resolved from a MemberRef in the same image -- spells `class MonoVirtuals.Y`.

Dispatch compared the two strings raw. No candidate could ever match: `same=0` for every row of C, B
and A. It then fell through to name+arity and took the first body it met, so `c.f(y)` on a `C`
printed **"In A for Y"** where the CLR prints "In C for Y" -- a silent wrong value, twice.

Resolving the def side with `sig_type_name` before comparing fixes every overload whose parameters
are local types. Measured on `test-780` (override + overload + indexer, four calls through two
static types): byte-identical to the CLR afterwards. `hosted/progs/overloads.cs` is the fixture:
`C(Y) A(Y) / C(X) A(X) / 200 200 / 100 100 / A(Y) A(X) 200 100`.

Corpus after both fixes (545 programs): same **257 → 259**, differ 46 → 46, refused 244 → 240.
Three differs disappeared (`test-780` real, `gtest-590`/`gtest-599` were timeouts that now finish)
and three appeared, all honestly: two programs now run far enough to loop forever (`gtest-636` gets
as far as printing "YY" and never returns), and one now reaches Console's own initialiser and refuses
`GetStdHandle` instead of dying earlier.

## A section ends where the next one starts

The gate split a batch by finding `\n=== ` after the program's marker. A program that prints nothing
is followed *immediately* by the next marker, so `=== a\n=== b` has its next `\n=== ` at b's
*successor*: the extractor handed back the following program's output as this one's. Eight programs
"differed" by printing another program's section, or by printing the runner's own path. A section is
empty when the bytes right after its marker begin with `=== `.

## A boxed nullable is a box of its inner value, and `is` has to know it

II.9.5 says boxing a `Nullable<T>` with a value yields a box of **T**, and one without a value yields
null. The box path said so and laid the box out correctly; two things did not agree with it:

- the box's `pri` was only set when the nullable's argument happened to be a *generic parameter*
  token, so `object o = (int?)7` produced a box with `GetType().Name == "Int32"` and `o is int` true,
  but `o is int?` false;
- `is` against `Nullable<T>` compared `prim_of_name("System.Nullable`1")` — a generic type has no
  primitive — instead of asking the TypeSpec for its argument.

Measured before/after on one program (`is int`, `is int?`, `GetType().Name`, value, null case,
`double?`): `True True Int32 7 True-False True` — byte-identical to the CLR afterwards. The null
nullable stays False, which is the correct answer and not a special case.

## A string prints its characters whether or not a type row was recorded

Fourteen programs refused `Console.Write of an object with no type row`. The type row exists to find
an *override* of ToString; for a string, `String.ToString` is the string itself, so the row is never
needed. A `params object[]` slot hands a string across without one. Printing it is not an
approximation — reprising the row would only re-derive what is already in hand.

An ARRAY is the opposite case: `Console.WriteLine(new int[3])` must print `System.Int32[]`, and the
element kind is not enough (ILV_I4 is `int`, `bool`, `char` and every 4-byte enum alike). The array
now carries the element's TOKEN, and `new T[n]` inside a generic type tries to substitute the
in-flight binding for it. Where that substitution does not resolve, the refusal stands: an array of
an unknown element type has no name to print.

## `Console.WriteLine(format, …)` is composite formatting, not console state

Fifty-seven programs refused `GetStdHandle`. None of them asked for a console handle: they called
`Console.WriteLine("OBJECT: {0} {1}", o, o.GetType())`, which in this runtime had no intrinsic at
arity 2, so mscorlib's own body ran — and that body initialises `Console` by opening the Win32
standard stream. The console was already emulated; the *formatting* was the missing piece.

`String.Format` was already an intrinsic. `WriteLine`/`Write` now take 2, 3 and 4 arguments, format
through it, and write the result. Measured on `gtest-021`: the refusal is gone and six of its seven
lines are byte-identical to the CLR. The seventh is a real difference now visible for the first
time — `X.Print(t[0])` on a `Foo<X>` whose element was never assigned prints an `X` instance where
the CLR prints NULL — so the next slice is the element type of `new T[n]` when `T` is bound to a
class, not the console.

Refusing earlier was hiding that: the program died before the line was reached.

## Where the 545 stand, and what the jumps were

| step | same | differ | refused |
|---|---|---|---|
| gate section + overload dispatch | 259 | 46 | 240 |
| boxed nullable / `is int?` / string without a row | 265 | 45 | 235 |
| `WriteLine(format, …)` composite formatting | **306** | 47 | **192** |

The last step is the largest single move so far (-43 refusals) because it was the largest block, and
it moved whole programs: 57 of them were dying in `Console..cctor` before the first line they were
written to print.

Two differs appeared with it and are the honest kind — they are lines that could not be reached
before. `gtest-021` prints an `X` where the CLR prints NULL (the element of `new T[n]`, T a class).
`gtest-173` prints `List`1` where the CLR prints ``List`1[D]``: a generic instantiation's name needs
its arguments spelled, which `type_name_of_token` still does not do for a TypeSpec. Three programs
now loop instead of refusing (`gtest-636`, `gtest-anontype-02`, `gtest-anontype-07`) — they get
further than they did, and what they reach does not terminate.

## `box !T` for a class is the identity, and that is a fact about the BINDING

`t[0] == null` on a `T[]` answered False for every class instantiation, and printing the element
printed the type's own ToString where the CLR prints nothing. One cause: the box path substituted a
binding only when it was a primitive (`0xFF`), so `box !T` with T bound to a program-declared class
wrapped the null in a REAL object. A box is needed exactly when the bound type is a value type, and
the metadata says which — `rt->isval` for a TypeDef/TypeRef binding, the element type for a
primitive one.

The same slice had a second half: `initobj !T` written as a TypeSpec whose blob is `13 00` (VAR 0)
also went unsubstituted, so `default(T)` left an ILV_I4 zero in the destination. Zero-ness is not
null-ness: `"" + o` printed "0". `String.Concat` now reads the DECLARED parameter type — `Concat
(string, object)` with a zero and no object is empty, `Concat (string, int)` with a zero is "0" —
which is the only thing that tells the two apart, since `ldnull` pushes a zero too.

`hosted/progs/genericnull.cs` holds it: class null True/True, after-put False/"X()", string null
True/True, int 0. Byte-identical to the CLR.

## What must NOT be normalised

Making every zero stored into a reference array into a null reference "fixed" the first of those and
broke `Queue<int>`: `newarr !T` cannot name its element kind (the token is a TypeSpec), so such an
array is marked ILV_REF and stores whatever it is given. That is correct — `Queue<int>`'s backing
array holds ILV_I4 values, and `Dequeue()` of the element 0 printed nothing once zeros were
nullified. An array marked ILV_REF because the ELEMENT KIND IS UNKNOWN is not an array of
references; the fix belongs in the box and in `initobj`, not in the store.

| `box !T` for a class / null in `Concat` | 309 | 44 | 192 |

Fixing the binding question moved four programs into agreement (`gtest-021`, `gtest-257`,
`gtest-636`, `gtest-anontype-05`) and pushed one into a loop (`gtest-590`), which is the same
trade as before: a program that can now reach its own code reaches code that does not terminate.

## A name carries its arguments, and a token is not a row

`typeof(G<int>).ToString()` answered "G`1". Three separate mistakes, each found by measurement:

- `enc_type_name` passed the whole 32-bit TOKEN to `type_full_in`, whose third parameter is a ROW:
  it asked for row 0x02000004, out of range in every image. Every generic ARGUMENT written as a
  TypeDef therefore failed to name itself while the open type resolved fine — the one case that
  "worked" was the one that skipped this function.
- `type_name_of_token` for a generic instantiation stopped at the OPEN name. `Type.ToString()` must
  answer "System.Collections.Generic.List`1[System.Int32]"; two instantiations with one name is a
  wrong value, not a missing feature.
- `ldtoken` of a type parameter accepted only ELEMENT_TYPE_VAR (0x13, `!T`). `typeof(T)` inside a
  generic METHOD is ELEMENT_TYPE_MVAR (0x1E, `!!T`), which was refused as "not a generic
  instantiation" — and the frame it read was the wrong one for each: 0x13 wants the type's
  arguments, 0x1E the method's.

`GetType()` on an object of an instantiation now answers the CLOSED type, using the arguments the
object recorded when it was constructed (`objgen_of`, bounded to the four this runtime stores).

Still open, measured, and NOT asserted anywhere: `typeof(List<string>).Name` (a generic
instantiation whose open type is a TypeRef into another image) refuses; a NESTED instantiation
`typeof(G<G<string>>)` refuses because the inner argument is itself a TypeSpec and the token built
for it does not resolve back to a row; `typeof(int[])` prints an integer instead of "System.Int32[]";
and an object constructed by mscorlib's own code does not record its instantiation, so two
`List<T>` instances of different arguments still compare equal where the CLR says False.

`hosted/progs/typenames2.cs` holds what is true now: MVAR `typeof`, `G`1[System.Int32]` for both
ToString and Name, and GetType equality on one instantiation.

## Which instantiation does `!T` mean?

Accepting ELEMENT_TYPE_MVAR made `typeof(A)` compile-able, and then gtest-203 printed
"System.Single System.String System.Int32 System.String" where the CLR prints
"System.Int32 System.String System.Single System.String": `typeof(X)` inside `C<X,Y>::bar`,
reached through a nested `Q<float,string>`, named the NESTED type's arguments, because the
type-binding stack's top is the innermost instantiation and nothing records which one a method
belongs to. A wrong name is the forbidden failure, so with more than one generic type instantiation
in flight this refuses and says exactly that. One instantiation in flight stays exact (`typeof(T)`
in a generic method, `typeof(t)` in `G<D>`: `System.Int32/Int32`, `D/D`, `G`1[System.Int32]`).

Measured after the slice: **same=310, differ=42, refused=193** of 545 (was 309/44/192).

## `!T` belongs to the type, `!!T` to the method — and the type frame now says which type it is

The refusal added for gtest-203 is gone; the answer is exact. Two facts were missing and both are
now recorded rather than guessed:

- Each `targ` frame carries its OWNER (the TypeDef row it instantiates). When a call site writes
  its type argument as `!X` — a method of `C<X,Y>` called with C's own parameters, from inside a
  nested `Q<A,B>` — the parameter must be resolved against the frame that instantiates C, not
  against the frame on top, which is Q's. Resolving against the top printed float (Q's A) where
  the CLR prints int (C's X).
- `!T` reads the TYPE frame and `!!T` the METHOD frame. Reading the type frame for both made
  `typeof(A)` in `bar<A,B>` answer Int32 (C's argument) instead of Single (the method's own).

Measured: gtest-203 is byte-identical (`Int32 String Single String`). `hosted/progs/generictypes.cs`
holds the nested case plus `typeof(T)` in a generic method.

Still open and recorded: a CLOSED nested instantiation `C<int,string>.Q<string,byte>` names four
arguments (the enclosing type's included) and arrives with a VAR encoding `ldtoken` does not
resolve there, so `typeof` on it refuses.

## A watchdog firing is not a result

Four programs in one batch run were reported "still running after 30000 ms" and three of them were
byte-identical to the CLR when run alone. The totals moved with the machine's load, not with the
interpreter. The gate now re-runs such a program alone and uses that answer; it fired seven times
in one 545-program run and changed the totals by four programs. Measured after the fix:
**same=312, differ=39, refused=194** of 545.

## A box of a nullable is typed by its INNER value

`byte? foo = 0; var res = foo - e;` (e an enum) promotes to `E?`, boxes, and the CLR prints the
member name "V". This runtime printed nothing and refused: "Console.Write of an object with no type
row". The box the nullable path builds was created with row 0 — the PRIMITIVE was recorded (`o is
int` worked) but not the TYPE, so `GetType()` and any dispatch through the box had nothing to name.
A box of a nullable is a box of the inner value, and now carries the inner type's row and image.

That refusal is gone: gtest-590 is byte-identical. `hosted/progs/boxnullable.cs` holds the lifted
enum arithmetic, `object o = (int?)5` (prints 5, `o is int` True, GetType "Int32"), the null case,
and a struct's own ToString through a nullable.

Measured open gap, NOT asserted: the text of a null reference inside `String.Concat` depends on the
call site's DECLARED parameter type, and that is not recorded for every Concat call — `"" + <null>`
printed "0" in one such call while two others in the same fixture answered correctly. Printing a
null as "0" is a wrong value, so the line is out of the fixture until the parameter types are
recorded reliably.



| after the nullable box's type | 313 | 39 | 193 |

## The params form names ONE parameter, so the element type comes from it

`" [" + <null object> + "]"` printed "0" while `"[" + <null object> + "]"` printed "" — the same
null, two answers. The difference is which overload the compiler chose: `Concat(object[])`, the
params form, arrives as ONE argument that is an array, and the concat loop indexed `cparam` by
ELEMENT (`cparam[1]`, `cparam[2]`…), reading past the end of a one-parameter signature. Every
element lost its declared type, fell to "the value's kind decides", and a zero became the integer 0.

The element type is the parameter's own type without its brackets (`object[]` → `object`), and that
is now what every part of a params-form concat uses. `hosted/progs/concatnull.cs` holds both forms
plus `"" + 0` (still "0"), `"" + 0.0` ("0"), nullable null and nullable 7, and
`string.Concat(null, null) == ""`.

| after typing params-form concat | 314 | 38 | 193 |

`gtest-509` was the program that moved: it printed its nulls as "0" through `Concat(object[])`.

## Reflection rows: a MethodInfo is a MethodDef row, a ParameterInfo a Param row

`GetMethod("set_Prop").GetParameters()[0].Name` refused at `GetMethodImpl`, a runtime-internal
method with no IL body, and there was no representation for a method at all. Both are metadata
rows, so nothing has to be stored: a method token is a WOBJ_BOX with ek 0xFD (a TYPE token is 0xFF)
carrying the MethodDef row in `type_row`, a parameter token ek 0xFC carrying the Param row.

- `GetMethodImpl` (6 arguments) searches the type's MethodDefs by NAME, honouring the binding
  flags, with an exact match first and then the suffix after the last '.' — which is how an
  explicit interface implementation's metadata name (`Ns.I.Clear`) is asked for as `I.Clear`.
  Not found answers a null reference, as the CLR does.
- The DECLARING type is what the intrinsic table matches: mscorlib declares GetMethodImpl on
  System.Type and the getters on MemberInfo/MethodBase, so every declaration is listed.
- `wet_netmeta_param_at` reads a Param row's name and flags; `GetParameters` skips sequence 0 (the
  return parameter), `get_Position` is sequence - 1.

## A combined enum literal wins over its parts

`MethodAttributes.Public | MethodAttributes.HideBySig` printed "FamANDAssem, Family, HideBySig":
the decomposition walked single BITS only, so a name that covers several bits (Public = 6) was
never considered. Every literal is now a candidate, taken from the largest value down and emitted
in ascending order — which matches the framework for `AB = 6`, `All = 7`, `A, C` and the zero
member. Measured open: mscorlib's own MethodAttributes prints "PrivateScope, Public" for Public
while this runtime prints "Public"; the zero-valued member is included by the framework for that
enum and for none of the four user-defined ones measured here, so it stays recorded rather than
guessed at.

`hosted/progs/reflectionmethod.cs` holds GetMethod by name, parameters and their names and
positions, binding flags for a static non-public method, a missing method as null, and two
parameters joined in order.

## The zero-valued literal a flags enum answers is decided by the framework's own sort

Measured on the desktop CLR, and none of it is guessable from the declaration:

- `MethodAttributes` declares TWO zero-valued literals (`PrivateScope = 0`, `ReuseSlot = 0`). The
  framework's flags walk breaks only at the LOWEST one, so the second is taken by every value:
  `MethodAttributes.Public` answers "PrivateScope, Public", and `(MethodAttributes)0x86` answers
  "PrivateScope, Public, HideBySig".
- `(MethodAttributes)0` answers "ReuseSlot", not "PrivateScope" -- the answer is whichever zero the
  sort puts first, and its comparison is not stable. This runtime sorts by value with `>=`, which
  reproduces the pair in reverse declaration order.
- A user enum with ONE zero name shows none of this: `(H)6` is "AB" for `{ Zero, A, B, C, AB = 6,
  Big }`. The same enum's `AB` still wins over `A|B` because the walk takes the largest literal
  that fits, so no exact-match shortcut is needed -- and none is taken, which is what makes
  "PrivateScope, Public" reachable at all.
- `ToString("X")` is the value in the UNDERLYING type's width: `(G)6` answers "00000006", and a
  negative int32 enum answers eight hex digits, not sixteen.

`hosted/progs/enumflags.cs` holds all of it, plus D and F on the same value. `test-769` -- two
`MethodAttributes` lines from the Mono corpus -- is now byte-identical, which is the evidence that
the two-zero rule is the framework's and not an artifact of one enum.

## A marker is not glued to the output in front of it

Nine programs "differed" by printing `C:\...\build\runmain.snap.exe` -- the runner's own path -- in
place of their output. The interpreter was innocent: the batch runner writes `=== <path>` before
each program so the gate can split the one process's output into sections, and it wrote that marker
straight onto the previous program's last line. A program ending in `Console.Write` (no newline)
therefore produced `ok=== <next path>`, the gate's `"\n=== "` split never matched, and the section
it read as this program's was the NEXT program's header. The marker now starts with a newline of its
own; the sections come apart and the nine lines become program output again. Measured: five of the
nine are byte-identical after that fix alone, and the rest had real defects behind the same display
truncation.

## An object of an instantiation answers the CLOSED name

`Console.WriteLine(new Foo<int>())` printed "Foo`1": Object.ToString's answer is the type's
ToString, and this runtime built it from the TypeDef row alone, dropping the arguments the object
recorded when it was constructed. `GetType().ToString()` already built the closed token, so the two
paths disagreed about one type -- `obj_full_name` now names both. A nested type keeps its declaring
type: `new Foo<int>.ConcatNode()` is "Foo`1+ConcatNode[System.Int32]", which also means the naming
has to come from `wet_netmeta_type_full_name` (namespace + `+` chain) and not from the
metadata's own `token_name`, which answers only the leaf, "ConcatNode".

`hosted/progs/gennames.cs` holds the four object shapes, `"" + object`, and `GetType()`.

## An OPEN generic's ToString lists its parameters, and Name does not

`typeof(Foo<>)` printed "Foo`1" where the CLR prints "Foo`1[T]", and
`typeof(Foo<>.Bar<>)` printed "Bar`1" where the CLR prints "Foo`1+Bar`1[T,U]". Two facts:

- The bracket list is the type's GenericParam rows, in `Number` order, and the NAMES are the
  parameters' own -- `typeof(List<>)` is "System.Collections.Generic.List`1[T]". It is not part of
  `Name`: that stays "Foo`1", so the list is added by `Type.ToString()` only.
- A nested open type needs no walk of the enclosing chain: csc already writes the enclosing type's
  parameters at the FRONT of the nested type's own list (`Foo`1+Bar`1` declares T and U, which is
  why the CLR prints two names for a type whose name says arity one). Walking NestedClass as well
  printed "T,T,U".

The GenericParam `Owner` column is a `TypeOrMethodDef` coded index with ONE tag bit over two
tables, so the row is `own >> 1`. `wet_netmeta_type_generic_params` read it as a 2-bit tag
(`own >> 2`) and reported the wrong owner for every parameter -- `Foo`1` answered 2, `Foo`1+Bar`1`
answered 0. That count is what `Type.IsGenericType` and the new parameter list are built from, so
it was wrong in two places at once.

`hosted/progs/gennames.cs` holds open and closed ToString, `Name` on both, and a nested open type.

## A body that returns nothing does not answer a call that returns a value

`f.Bar()` and `f.Bar<int>()` on `Foo : IFoo` -- one void, one `IList<T>`, both with no parameters --
printed "Bar" twice. The call carries `Bar<int>`'s own MethodDef (the trace says so: MethodSpec row 1
-> method token 0x06000004, row 4), and dispatch then walked the type's methods in row order, found
the NON-generic `Bar` first, and accepted it.

The comparison that let it through is `ret_ok`, which answers "same" whenever either spelling
contains a '#' -- a placeholder for a row that could not be resolved across images. A site's return
type spelled `class#2<!!0>` therefore agreed with a declaration spelled `void`. Void is not
unknown: a method that returns nothing can never be the body of a call that uses its result, so that
pair now answers no and the walk continues to the row the call named.

`hosted/progs/genoverload.cs` holds the interface pair, the returned value, and three same-arity
overloads distinguished only by return type and generic arity.

Measured open, and NOT asserted: the call site's own signature spelling is `class#2<!!0>` -- the
signature parser writes a generic instantiation as `class#<row>` with no table tag
(`wet_sig.c`, ET_GENERICINST), so `sig_type_name` cannot expand it and every return-type comparison
involving one falls back to the '#' escape. Naming it would make these decisions exact instead of
nearly-right; it is one spelling change in the parser plus its consumer, and the 545-program corpus
is the check that it does not move anything it should not.

## An array's element WIDTH is not its element KIND

`new short[4,2] {{0,1},{2,3},{4,5},{6,7}}` read back `0,1,2,3` as `0,2,4,6`. The initializer is a
FieldRVA blob copied element by element, and a rank-2 array built by `newobj` had no element size at
all: `InitializeArray` fell back to four bytes per element (the kind is `ILV_I4`), so every short
took the low half of `0,1` and the next read started one element late.

`wobj.esz` already existed and `newarr` already filled it from `elem_size(token)`. The rank-2 path
(`typespec_array_kind` -> `obj_new_mdarr`) never set it, and it could not have used the kind: every
primitive from one to four bytes wide answers `ILV_I4` here. The width now comes from the element
CODE in the TypeSpec (`0x02/0x04/0x05` -> 1, `0x03/0x06/0x07` -> 2, `0x08/0x09/0x0C` -> 4,
`0x0A/0x0B/0x0D` -> 8, a reference -> 8), carried on the call as `arr_esz`.

`hosted/progs/mdarray.cs` holds rank 2 and rank 3, `Get`/`Set`, `Length`/`Rank`/`GetLength`, blobs
of one, two, four and eight bytes, and an initializer whose elements are computed at run time (csc
emits `newobj` + `Set(i,j)` for those, not a blob).

## Four bytes of FLOAT are not four bytes of integer

`float[] f = { 1.23F, 4.5F, 6.24F }` read `f[0]` as 0. The R8 path in `InitializeArray` decoded its
eight bytes into the cell's double half; the four-byte path `memcpy`'d into the INTEGER half and then
labelled the cell `ILV_R8`, so the double that was read back was zero. An `R4` element now decodes as
a float and widens to the cell's double, which is the same value the CLR has after
`f[0]` is loaded.

`hosted/progs/floatarr.cs` holds a blob-initialised `float[]`, comparisons against R4 literals,
arithmetic, a narrowing conversion, and a rank-2 float array written and read back.

## A static's default value belongs to the FIELD's type, not to its owner

`Console.WriteLine(S.hit)` printed `S`. `static_rva_value` answers a field with no FieldRVA blob
with a default instance of its DECLARING type -- which is right for `Guid.Empty` (`static Guid
Empty`, sixteen zero bytes, a `.cctor` that is literally `ret`) and wrong for every static whose own
type is a primitive: `struct S { public static int hit; }` put a value-type object in an int's cell,
and the cell's `ILV_REF` printed as the name of the type. The check is now on the field's OWN
signature (`ELEMENT_TYPE_VALUETYPE`), not on the declaring type's `isval`.

`hosted/progs/usingnull.cs` reads the static before and after a `using` over a nullable, and holds
the explicit-implementation case below.

## An interface call reaches the interface's implementation

`using (s)` on `struct S : IDisposable` threw `ApplicationException` where the CLR incremented a
counter. S has TWO `Dispose` methods: the explicit `void IDisposable.Dispose()` and a public
`void Dispose() { throw ... }`. `callvirt IDisposable::Dispose` names the interface's member; the
resolver marks the call "an interface member, dispatch by name" and the name is `Dispose`, so the
walk took the public one -- a different function.

The CLR's mapping is the MethodImpl table, and the metadata name of an explicit implementation is
`<interface full name>.<method>`. That dotted name is the only method name in a TypeDef with a '.'
in it, so a UNIQUE suffix match of the called name and arity is the implementation; two candidates
are still left to the ordinary search, because choosing between them would be a guess. `call` is
marked with `call_t.iface` where the resolution found the member abstract, and `dispatch_method`
asks for the explicit body first.

The same call reached the wrong body through `constrained.` on a value type: `constrained. S` with
no interface name in scope (the resolver had dropped the owner), so the qualified-name route could
not build `System.IDisposable.Dispose`. The suffix search answers that case too.

`hosted/progs/usingnull.cs` pins the nullable case (nothing is disposed), the plain-struct case (the
explicit body runs) and the counting. Measured on the same run: `gtest-513` (nullable `using`, class
`using`, `constrained. !!T` in a generic method) prints `ok`.

## Where the 545 stand after this slice

Measured in one run (`WET_CORPUS=hosted/mono WET_GATE_VERBOSE=1 build/gate.exe programs`), before
and after the four fixes above:

    before: 545 programs, 333 same, 24 differ, 188 refused, 0 clr-fail
    after:  545 programs, 339 same, 18 differ, 188 refused, 0 clr-fail

`hosted/progs` (WET's own suite): 74 programs, 73 same, 0 differ, 0 refused, 1 excluded (`async.cs`).

The eighteen that still differ, measured and NOT asserted fixed:

- silent, exit 0, nothing on stdout or stderr, where the CLR prints `ok`/`OK`/`good`:
  `gtest-optional-13`, `gtest-variance-8`, `test-283`, `test-644`. Each stops at a different
  instruction -- optional-argument binding through a delegate, a variance `castclass`, a delegate
  `Invoke` on a value, `object.Equals` -- and a program that says nothing is the worst failure this
  runtime has, so these four are next.
- `test-anon-124` runs past the 30 s watchdog.
- value differences: `gtest-134` (a `Nullable` printed as its type name where the CLR prints
  `null`), `gtest-150`, `gtest-261`, `gtest-285`, `gtest-439`, `gtest-605`, `test-30`, `test-437`,
  `test-621`, `test-775`, `test-826`, `test-anon-53`, `gtest-anontype-11` (an anonymous type's
  `GetHashCode`).

## A switch table can be longer than 255 bytes

`switch (b)` over a `byte` with cases 0..255 is one instruction 1029 bytes long: the opcode, the
four-byte count, then 256 four-byte deltas. `wet_cil_ins.size` was a `uint8_t`, so the decoded size
wrapped to 5, and two things followed from it: the next instruction was read from the middle of the
jump table, and the table was then looked for 1024 bytes too early (`next - nswitch*4`). The early
address underflowed, the four-byte read landed outside the image, and the run ended with NO OUTPUT
AT ALL and a zero exit code -- `test-49` printed nothing where the CLR prints "Batch 2", and the gate
saw the next program's section marker arrive in its place.

The size is `uint32_t` now, which is what an instruction's length is. A switch-table read is also
bounds-checked and refuses with the offset, the table entry's index and the count, so the failure
mode is a refusal instead of a wild read.

`hosted/progs/bigswitch.cs` holds a 256-case switch over a byte, a small one, and a loop that checks
all 256 answers.

Measured: `test-49` prints `Batch 2 / value: 1 / ...` byte-identically to the CLR.

## A call that named a slot keeps it: only an override may stand in

`b.Foo2()` in `gtest-optional-13` compiles to `ldc.i4.s 99; callvirt A::Foo2(int)` -- C# inserts
the base method's optional argument at the CALL SITE, and the signature it calls is the base's.
`B.Foo2` is `public new int Foo2(int)`, so it is a different slot and none of the call's business.
Dispatch matched it by name and arity and answered 77 where the reference answers 99; the program
returned 5 and printed nothing.

The rule, now explicit in `dispatch_once`: when the call site named a **MethodDef of this image**,
a candidate may stand in for that row only if it is a real OVERRIDE -- virtual (0x0040) and reusing
the base slot (0x0100 clear). Two things had to be measured rather than assumed:

- `public new int Foo2(int)` is **not virtual at all** (flags 0x0086, `Public|HideBySig`), so a test
  for `NewSlot` alone never fires. The absence of virtual is what makes it a non-override.
- the rule has to be restricted to MethodDef call sites in the same image. A MemberRef (an interface
  member, a framework generic) resolves to a row in another image, and an explicit implementation of
  it is *always* a fresh slot -- applying the rule there broke `Dictionary` and LINQ enumeration,
  which print `keys=` followed by garbage.

## Variance is a property of the type parameter

`IIn<in T>` maps its arguments the OTHER way from its declaration, `IOut<out T>` with it, and
`IInv<T>` not at all. So, measured against the reference and pinned in `hosted/progs/variance.cs`:

- `a_string is IIn<object>` -- **false**; `a_object is IIn<string>` -- **true**
- `a_string is IOut<object>` -- **true**; `a_object is IOut<string>` -- **false**
- `a_string is IInv<object>` -- **false**

The direction is in `GenericParam.Flags` (II.22.20: 1 Covariant, 2 Contravariant, 0 invariant), read
by the new `wet_netmeta_type_param_flags`. Comparing the open type's NAME answers true to all six
questions and the program takes the wrong branch in half of them.

Two facts make the argument comparison possible at all. The implementing type lists its interface
generically (`class Cell<T> : IIn<T>` is `IIn<!0>`), so the argument has to be substituted from the
**object's** recorded instantiation (`wobj.gin`/`objgen_of`), not from the method in flight. And a
signature's primitive spelling (`object`) and the element code an instantiation records
(`0xFF00001C`) are the same type, so both sides are normalised to a full name before comparing.

`castclass` on a definite NO now raises `InvalidCastException` catchably (`raise_bcl`), because that
is what the reference does; an **answerless** case still refuses, since a guess would be the wrong
value. `unbox.any` already worked this way, and the two now agree.

## Where the 545 stand after this slice

`mg24`: **545 programs, 345 same, 15 differ, 185 refused, 0 clr-fail** -- from 339/18/188 before
this slice. The four programs this slice named all moved: `gtest-optional-13` (99 at the call site),
`gtest-variance-8` (the direction of `in`/`out`), `test-283` (`ldftn` names a slot), `test-644`
(delegate equality is target-and-method). Two more arrived from programs whose `try`/`catch` around
a `castclass` now sees the exception it expects instead of a refusal.

Then, over the two slices below (`mg26`, `mg27`):

    mg24: 545 programs, 345 same, 15 differ, 185 refused, 0 clr-fail
    mg26: 545 programs, 350 same, 11 differ, 184 refused, 0 clr-fail
    mg27: 545 programs, 352 same,  9 differ, 184 refused, 0 clr-fail
    mg30: 545 programs, 356 same,  6 differ, 183 refused, 0 clr-fail
    mg32: 545 programs, 358 same,  4 differ, 183 refused, 0 clr-fail
    mg34: 545 programs, 358 same,  4 differ, 183 refused, 0 clr-fail  (per-instantiation statics in;
                                                                      test-xml-037 refuses, not \u0002)

Every one of the eighteen that differed at `mg24` and no longer does is named in this file with the
rule that fixed it, except `gtest-605`, `gtest-134`, `gtest-439`, `test-30`, `test-136`, `test-826`
(the two slices between `mg24` and `mg27`). The nine left, measured and NOT asserted fixed:

- `gtest-anontype-11` (`GetHashCode` of an anonymous type) and `test-437` (two enum members with one
  value) are **implementation-defined** -- documented above, asserted nowhere.
- `gtest-150`, `gtest-261` (an overridden `ToString` reached through a generic instantiation),
  `gtest-285` (`IsAssignableFrom` and array covariance), `test-372` (a reflection-driven runner),
  `test-621` (an explicit struct layout, where two fields share an offset), `test-anon-53`,
  `test-anon-124` (anonymous types) are open defects, each with its landing point in
  `docs/parity-backlog.md`.

`hosted/progs` is 75 programs, 74 same, 0 differ, 1 excluded (`async.cs`, refused by design).

## An interface is implemented by the nearest type that LISTS it

`class AA : A, I` re-lists an interface its base already implements and declares `public int Foo()`;
a plain `class B : A` keeps the base's EXPLICIT `int I.Foo()`. So from ONE interface,
`((I)new AA()).Foo()` is AA's body and `((I)new B()).Foo()` is A's (test-826 asserts both: "aa", then
"a"). The dispatch now walks from the runtime type upward and takes, at each level that lists the
interface, the EXPLICIT body first and the public method second.

Explicit-first is not a detail: `public void Stop()` whose body calls `((IAutomobile)this).Stop()`
maps the interface call onto itself when the public method is preferred, and the run dies of depth
(test-136). Two interfaces with the SAME signature (`IA.Draw`, `IB.Draw`) are told apart by the
interface the call NAMES -- `<interface full name>.<method>` -- and a suffix shape match is only the
fallback for a loose call that carries no owner (test-30).

## `Nullable<T>` is a CLI special case in three places

Measured against the reference with `gtest-134` (which prints `null, 17, 7, null, haha`):

- `unbox.any Nullable<T>` (III.4.33) accepts a box of `T` -- the result has `HasValue` true -- and a
  null, which is `HasValue` false. It is not a cast, and treating it as one made `(bool?)boxedTrue` a
  bare bool, so the lifted `&` in `gtest-605` read the missing `hasValue` slot as garbage.
- `box` on a value that IS a `System.Nullable\`1` struct follows the nullable rule -- no value is a
  null reference, a value boxes as the value -- even when the IL's token is a TYPE PARAMETER whose
  binding the frame does not record. The value's own row and image are on the object.
- `constrained.` on a struct carried as a reference takes the called method from the OBJECT's row and
  image. `x.ToString()` on a `T` bound to `int?` used to dispatch through `Object.ToString` and print
  `System.Nullable\`1` -- a wrong value, not a refusal.

A boxed `nullable` with no value prints as an empty line, and so does any null a REFERENCE parameter
receives (`Console.WriteLine(nullString)` used to print `0`, because the zero that stands for a null
local was read as an integer: `gtest-439`).

## Duplicate enum values are implementation-defined

`enum E : sbyte { a = -3, b = d, c = T2.E2.B, d }` gives -3 two names and -2 two names, and the
framework answers "a" for the first and "d" for the second (test-437). No rule in the CLI chooses
between them; the answer is whichever index the framework's search over the sorted literals lands on.
This runtime answers the FIRST declared match, which is the case the corpus exercises, and the other
is recorded here as implementation-defined -- asserted nowhere, fixture `test-437` marked as such.

### `gtest-150`: an explicit implementation is named by its instantiation, not its row

`Op : IOp<ushort>, IOp<uint>` with both implementations explicit printed `200` twice here; the CLR
prints `200, 400`. The two bodies are metadata-distinct by name -- `Op::Test1.IOp<System.UInt16>.Func`
and `Op::Test1.IOp<System.UInt32>.Func` (`ildump #method 4`, `#method 5`) -- but every lookup the
interpreter made used the interface's TypeDef ROW, whose name (`Test1.IOp`1`) carries no argument.
A shape match then answered the first implementation for both calls.

Three facts had to be read off the trace rather than guessed:

- **The arity in the name is the interface's own.** Asking for four type arguments took the method's
  second parameter (`OP`) as one and built `IOp<System.UInt16, Test1+Op>`, which names nothing. The
  backtick states one: `IOp`1`.
- **The metadata name spells the nested-type separator as `.`** where the type's full name uses `+`:
  `Test1.IOp<System.UInt16>.Func`, not `Test1+IOp<...>`.
- **The argument is not in the call.** At the call site the interface argument is the generic
  method's own `!0`, so `tparam_name` -- the binding `ldtoken !T` and `constrained.` already read --
  is the only place the concrete type exists in flight.

With those three, `explicit_iface_impl` finds `IOp<ushort>.Func` for the first call and
`IOp<uint>.Func` for the second, and the output is the CLR's `200, 400`. The earlier claim in this
file that the interface MAP's key was the blocker was wrong: the map was never consulted, because
the constrained path goes through `explicit_iface_impl` first -- the trace showed it.

### The next wall, named: a generic TYPE's arguments never reach its methods

Two of the largest refusal clusters in `docs/parity-backlog.md` are one rule, and the rule is
ECMA-335's: an instantiation of a generic type is a type, so its static fields are per-instantiation
and `typeof(T)` inside its methods denotes the instantiated argument. This runtime resolves a
generic type's methods by NAME (`Dictionary`2::Add`) and carries no arguments into the call --
`gen_push` is only ever called with `c.mv`/`c.nmv`, the MethodSpec's `!!T` binding, from seven call
sites. Consequences, measured in the backlog:

- 11 programs: "a static field is used through two different generic instantiations" -- one storage
  slot where the CLR has two types.
- 7 programs: "ldtoken of a type parameter with no binding in flight" -- `typeof(T)` inside
  `List`1<int>`'s own body has nothing to name.

### The half of that rule this model already had, and why adding the other half regressed

Measured, then reverted -- this is the useful part. Per-instantiation static STORAGE already exists
(`statics_of_key`, keyed on a hash of the declaration row and the bound arguments); what was missing
is per-instantiation `.cctor` state, one flag per TypeDef (`cinited`). Adding the second half as a
flag inside the static block, with one key function (`type_key_of`) feeding both `statics_of_key`
and `ensure_type_init`, compiled and ran -- and took the suite from 75 same to **69 same, 6 refused**,
with `gtest-collectioninit-01` (which used to refuse) now dying of a NullReferenceException.

The cause is visible in the signature of the old key function: it hashed `vm->gbind`, the MethodSpec
binding, while a type's instantiation lives in `vm->targ`. Two derivations that look equivalent
produce two different blocks for one instantiation, so a static written by the `.cctor` under one
key is read under the other and arrives empty. Keyed storage with a mismatched key is worse than a
refusal: the refusal is loud and this is a null.

So the real slice is not "add keyed cinit" but "one key derivation, adopted by every static access
path" -- `ldsfld`, `stsfld`, `ldsflda`, and the field tokens those share, with an instrumented
count of key sites before and after. Half of that is a regression, and it is recorded here rather
than left in the tree: `git checkout -- wet_ilvm.c`, suite back to 75 same, `gtest-150` still 200/400.

### Why a second key function regressed: there are THREE derivations of the same key in one function

`field_row_any` / `field_row_of_token` compute the instantiation key in three different ways, and
they cannot agree with each other:

- **From a TypeSpec token**: the raw TypeSpec body bytes plus the field name
  (`h ^= tb[k]` over `tn` bytes, then `nm`) -- a hash of the encoding, not of the instantiation.
- **From the binding in flight** (`inst_key_of`): a synthetic body `0x15 0x12 <coded TypeDef> <count>
  <args>` built from `vm->gbind` -- the MethodSpec binding -- plus the field name.
- **A new one keyed on `vm->targ`** -- what the type actually needs -- which matches neither.

So the fix is not another derivation but ONE canonical body: `0x15 0x12 <compressed coded TypeDef>
<count> <argument bytes>`, hashed with no field name, produced by all three paths -- the TypeSpec
path by parsing `tb` into (row, args) and rebuilding it, the binding path from `targ` (falling back
to `gbind`), and `ensure_type_init` from the same function. Until the three agree, keyed `.cctor`
state is a null where the refusal was a message.

### Three attempts at keyed `.cctor` state, each measured, none green

`hosted/progs/genstatics.cs` is now the fixture: `Foo<T>` with `static int n`, `static string tag`
assigned in the .cctor, and `Foo<int>.Bump(); Foo<int>.Bump(); Foo<string>.Bump();`. The CLR prints
`2|init / 1|init / 2|init`; this model shares one cell and prints `3|init` three times. Every
attempt below was compiled and run against the suite, and each was reverted:

1. **Keyed flag inside the static block, key from one new function.** 75 same → **69 same, 6
   refused**; `gtest-collectioninit-01` died of a NullReferenceException. Cause: three key
   derivations that cannot agree (raw TypeSpec bytes + field name, synthetic `gbind` body + field
   name, and nothing at all for a FieldDef token).
2. **One canonical key from ARGUMENT NAMES**, adopted by all three paths, plus removing
   `static_slot_k`'s "first claimant gets the block, everyone else folds onto block 0". The fixture
   then matched -- but 6 refusals remained on the suite, and the number moved with unrelated edits
   because `spec_split` fills only `argc` of the four name slots and the rest was uninitialised
   stack. `memset` fixed the nondeterminism and exposed the real split: **68 same, 7 refused**.
3. **Passing the resolved key into `ensure_type_init`** instead of re-deriving it there: **70 same,
   5 refused**, fixture still `2|` (tag empty).

What the last number says is precise: the .cctor's own `tag = "init"` writes through an open token
(`Foo`1<!0>::tag`) and resolves its key from a `targ` frame that is NOT in flight while the .cctor
body runs, so it writes block 0 while the reader reads the keyed block. The remaining requirement is
therefore not another derivation but **running the .cctor with its instantiation pushed** --
`ensure_type_init` needs the argument tokens, not just the key, and must push a `targ` frame around
`run_in_image` exactly as the call path does. Kept out of the tree because a half-keyed state turns
a loud refusal into a null; the fixture is committed failing, which is the honest record.

### A fourth attempt, and what it rules out

Re-applied the whole slice with the `.cctor` run wrapped in its own `targ` frame (the previous
section's stated requirement) and the canonical name key. Result: **69 same, 6 refused** -- the same
number as attempt 1, with the fixture still printing `2|` for the `tag` the `.cctor` assigns.

That reproduces attempt 1 exactly, which rules out "the `.cctor` had no instantiation in flight" as
the cause. The split blocks are being created for statics that must be SHARED, not the other way
round: a `targ` frame outlives the call that pushed it while the callee's body runs, so any static
access reached from inside a generic frame -- including one on a type that is not the bound type --
gets a key and therefore its own block. Six programs read a static through a block the writer never
touched, which is a null or a zero where the CLR has a value.

The next attempt must not start with the key. It must start by instrumenting which six, and by
gating `type_key_of` on "this frame's owner IS the declaring type AND the declaring type is generic
AND the access came through a token whose parent names that type" -- the last clause is the one no
attempt has had.

### A refusal traded for a wrong value: `test-xml-037`

`mg33` (per-instantiation statics): 545 programs, **358 same, 5 differ, 182 refused** -- one more
difference and one fewer refusal than `mg32`. The fifth difference is new and it is a debt, not a
win:

    test-xml-037.cs  CLR "System.Reflection.RuntimeEventInfo"   interpreter "\u0002"

Measured cause, not guessed: with `wet_ilvm.c` from before the statics commit the program REFUSED
("a static field is used through two different generic instantiations"); with it, the program runs
further and `AppDomain.FindMembers` dispatches into mscorlib's own reflection IL (151 rows,
258 methods), whose result cannot be modelled here -- `mi.GetType()` yields something whose
`ToString` emits a single control byte. The statics change is not wrong: it removed a refusal that
was standing in front of an unmodelled path. The wrong value is the unmodelled path's, and by this
repo's rule a refusal is required until it can answer.

The fix belongs at the reflection boundary, not in the statics code: either model `FindMembers`
(and the `MemberInfo` types it returns) or refuse by name at dispatch so the program stops with a
reason instead of printing a byte. Recorded here because shipping the statics change while this is
open means one program's output is wrong -- which is exactly the trade this repository forbids.

### `String::GetEnumerator` is not reachable from the name the table matches

`mg35` (every reflection/`ldtoken` fix of this pass in one binary): **545 programs, 358 same, 4
differ, 183 refused** -- unchanged from `mg34`. That is the measurement worth writing down: the fixes
advanced individual programs past several walls (`ldtoken !T` -> `GetEnumUnderlyingType` ->
`GetTypeCodeImpl` -> the DLR binder) without converting a single refusal into a `same`, because each
program is a CHAIN of walls and the corpus counts only the last one.

Attempted next: `foreach (char c in s)` refuses with "no intrinsic covers String::GetEnumerator/0".
Two mistakes were made and both are recorded rather than shipped:

- **nargs does not count the receiver.** An intrinsic row with `1` for an instance method taking no
  arguments never matches; `GetType` is `0`, and so is `GetEnumerator`.
- **The receiver at that call site is not a string.** With the intrinsic correctly reached, the
  argument traced as `kind=2` (an ARRAY of 2 cells, `ek=4`) whose element 0 is a `kind=4` box --
  not a `WOBJ_STR`, and not a box that `unbox_val` unwraps. So the call the table matched is not
  the call the source wrote, and a CharEnumerator built from that argument would have been a wrong
  value wearing a correct name.

Reverted whole; `dtest-011` refuses again and the tree is at `508ba8d`. The next attempt starts by
tracing which call site the `String::GetEnumerator` row actually matches, not by building the
enumerator.

### The array-to-generic-interface cast refuses before `array_fits_iface` is consulted

`gtest-linq-02`/`03`/`lambda-31` (6 programs) refuse the same way:

```
castclass/isinst of an array to 'System.Collections.Generic.IEnumerable`1[System.Int32]'
(token 0x1B0000D1): an array here records only its element kind (ek=0x01) ... [blob0=0x15
etok=0x01000008 eimg=0 et4=0x00000000]
```

`array_fits_iface` already accepts those five generic interfaces and already holds the arg->slot
ladder; two attempts to widen it changed nothing, and the reason is in the message: `et4=0x00000000`
means the TypeSpec branch that sets `et4` never ran, so the generic-instantiation branch is being
skipped before it can ask -- most likely `cl4` (the interface token) is empty and the whole
`if (cl4 && type_name_of_token (...))` block is dead. The next attempt traces `cl4` there instead of
editing the comparison. Both edits reverted; nothing unverified shipped.

### The class target behind the array cast, and why the class rule did not fire

The rule after `7099eae`: a **class** target settles an array cast without comparing element kinds,
because an array is an instance of interfaces plus `System.Array`/`System.Object` and nothing else.
`type_kind_across_images()` read `TypeAttributes.Interface` (0x20) from whichever image defines the
row and answered `-1` on disagreement; the call site turned a definite class into a definite no.

It did not fire on `gtest-linq-02`, whose target is `System.Linq.Enumerable+Iterator`1` -- a nested
private class in **System.Core**. The blob is `15 12 80A9 01 1E 00`, so the class is the coded
value 169: **tag 1 (TypeRef), row 42** -- a reference that must be resolved through `AssemblyRef`
before any flags exist. The earlier `IEnumerable`1` case resolved the same way to mscorlib row
`0x4D3`; the System.Core row did not resolve in this build, so the rule never saw a class and the
refusal stood.

Reverted rather than shipped: an edit whose effect cannot be shown is not a fix. The next step is
precise -- trace what `type_kind_across_images` returns for the System.Core token, and whether the
ambiguity guard fires, before putting any rule on top of it.

### A TypeSpec row number means nothing outside the image whose IL carried it

Measured this pass, and it closes the question the last section left open. Both casts reach the
array branch (`[arr] tok=0x1B0000D1 tbl=0x1B r=209 rank=0`, `[arr] tok=0x1B0001DD tbl=0x1B
r=477 rank=0`), but for the second the blob lookup fails: reading row 477 of the CALLER's TypeSpec
table finds nothing, so the generic branch is skipped and the refusal prints the previous
iteration's `sb4` -- which is why `blob0=0x15` appeared as evidence for a token it never read.

Searching every image for that row does not fix it: a bare row number is per-image, the caller and
System.Core both have a TypeSpec at their own row 209 with different bytes, and the ambiguity guard
(correctly) refuses -- which is strictly worse than the single-image read, and it regressed the
`IEnumerable`1` case that had been working. Reverted.

What the fix needs is the image of the EXECUTING method -- the frame's own image -- not a search.
That value is not threaded into this cast path yet, and inventing it from `vm->cur` is what produced
both the skipped branch and the stale-blob evidence in the first place.

### Which block the `Iterator`1` refusal comes out of, measured

`[gen] cl4=0x020004D3 named=1 'System.Collections.Generic.IEnumerable`1' og=7 sl=7 arg0=00` and
`[gen] cl4=0x02000370 named=0 '' og=7 sl=7 arg0=00`.

Two facts, both decisive for the next attempt:

- The refusal is reached because **the class token cannot be named in any image** (`cl4=0x02000370`
  = TypeDef row 880, `named=0`), not because `array_fits_iface` said no. With no name there is no
  interface question to ask, so the branch is skipped and the fallthrough refusal is what prints.
- `og == sl4` at that point means the class decode **consumed the whole 7-byte blob**, so `og++`
  (the argument count) and the argument decode run past the end and answer 0. That is why `ar4` has
  read 0 in every previous attempt: the class token is not at the position the code assumes for this
  TypeSpec, or the blob being read is not this token's.

Both are measurable in isolation (print the blob bytes beside `cl4` and the row's TypeDef name in
each image), and neither is a rule that can be written blind -- four blind rules have already been
reverted on this path.

### Correction, with the IL: it is the `castclass` at il_0025, not the `isinst` at il_001D

The frame-provenance trace says `method_row=2861 method_img=2 pc=43`, and `System.Linq.Enumerable.Select`
row 2861 reads:

```
il_001C  ldarg.0
il_001D  isinst        0x1B0001DD    -> Iterator`1<MVAR 0>
il_0022  brfalse.s     -> il_0031
il_0024  ldarg.0
il_0025  castclass     0x1B0001DD    <- this SUCCEEDED on a string
il_002A  ldarg.1
il_002B  callvirt      0x2B0001A6    <- pc 43 = 0x2B, the refusal site
```

pc 43 is `0x2B`, so the instruction that went wrong is the **`castclass` one earlier**: a string passed
`castclass Iterator`1<TSource>`. The `isinst` at il_001D answers from the same comparison, so both said
yes; the earlier claim that only the `isinst` was at fault was wrong and is corrected here.

The rule: **a string is an instance of `System.String` and of its interfaces and of nothing else**, so a
TypeSpec naming a CLASS that is not `System.String` must answer null. The machinery exists
(`typespec_blob_any`, `name_across_images`, `type_kind_across_images`); it has to run for a string
receiver in the `castclass`/`isinst` branch, where only a boxed primitive and an array get a definite
answer today.

### The array-cast answer, measured and reverted: it converts LINQ and breaks the suite

`if (!aok && ano4)` in the array branch computed a definite NO and then fell through to the refusal, so
the answer was thrown away. Turning it into the answer (`isinst` pushes null, `castclass` raises
`InvalidCastException`) measured:

```
gtest-linq-03   REFUSED Iterator`1::Where/1        ->  OK
gtest-linq-02   REFUSED Iterator`1::Select/1       ->  runs (0|1|19|...)
gtest-lambda-31 REFUSED Iterator`1::Select/1       ->  REFUSED call: method not resolved
suite           78 same / 0 differ                 ->  77 same / 1 differ
                                   dict.cs: CLR "keys=3,5,9"  interpreter "keys=\t,\u0003,\u0005"
```

The corpus gained three programs in the LINQ cluster and the suite lost one, so the patch was reverted
(rule: never ship a regressing change). What it proves is worth more than the patch: **the answer was
already being computed and thrown away**, and one program (`gtest-linq-03`) closes completely the moment
it is used.

`dict.cs` prints the dictionary's keys as control characters -- `3` as `\u0003`, `5` as `\u0005`, `9` as
`\t` -- which is an `int` being printed as a `char`, i.e. some cast in the dictionary path now answers
NO where the value needs YES. That is the one question left before this lands: which cast in
`dict.cs` reaches the array branch with `ano4` set. It is not `Iterator`1` and it is not the LINQ
source, so the class rule is too wide -- it needs to be restricted to a class the receiver type
chain can be shown to miss, not to any class target.

### The cast that paid for the regression, named: `T[]` with an unbound element is answered NO

One trace line identified it:

```
[ano] token=0x1B000218 method=28440 img=1 pc=88 kind=2 row=0 arrimg=1 emb=1 ana=0
```

- `method=28440` in mscorlib is `KeyCollection::System.Collections.ICollection.CopyTo` (flags 0x1E1).
- `token=0x1B000218` is TypeSpec row 536: `1D 13 00` = **SZARRAY of VAR 0**, i.e. `TKey[]`.
- `kind=2` — the receiver **is** an array, and `row=0` — its element type is not known.

So `dict.cs` asks `keys is TKey[]` from inside `KeyCollection.CopyTo`, the receiver *is* a `TKey[]`, and the
branch answered `ano4` (definite NO). The class rule did not do that: the blob is `1D`, not `15`. The
**element comparison** did, because its element is a type VARIABLE and the code treats "cannot compare the
element" as "no".

That is the same defect as `array_fits_iface` collapsing unknown into no, in the one place still doing it.
It also means the two changes belong together and neither is correct alone:

1. a computed NO must be **used** (`isinst` -> null, `castclass` -> `InvalidCastException`), or the answer is
   thrown away -- measured: closes `gtest-linq-03`, runs `gtest-linq-02`;
2. a NO must not be **computed** when the element type is a VAR/MVAR -- measured: `TKey[] is TKey[]` must not
   be answered no, and `dict.cs` pays for it in control characters.

Both are reverted and the tree is clean; they land together or not at all.

### Correction: `ek=4` is `ILV_REF`, not `ILV_I4` -- the array was built with the wrong element kind

`wet_ilv_kind` is `{ ILV_VOID=0, ILV_I4=1, ILV_I8=2, ILV_R8=3, ILV_REF=4, ILV_ADDR, ILV_RAW }`, so the two
numbers in

```
[want] et4=0xFF000008 want4=1 ek=4 etok=452985062 method=28440 pc=88
```

read the other way round from what was written above: the **target** expects `ILV_I4` (want4=1, correct for
`Int32`), and the **receiver array holds `ILV_REF`** (ek=4). An `int[]` with REF slots.

That is the defect, and it is not in the cast at all: a `TKey[]` allocated while `TKey` was still a type
VARIABLE got REF slots instead of the bound element's kind, so `keys is TKey[]` compares REF against I4 and
answers no -- and printing a slot that holds an int as a reference is why `dict.cs` emitted control
characters. The previous section's claim ("ek=4 is ILV_I4, the receiver IS an int[]") was wrong and is
corrected here.

So the fix belongs at **array allocation**: resolve a VAR/MVAR element through the frame's binding before the
slot kind is fixed, exactly as `decode_type_arg` already does for `typeof(TKey)`. Then `TKey[]` is built with
I4, `keys is TKey[]` answers yes, and the two halves of the cast work (use the computed NO, and stop
computing NO from an unsubstituted element) land without the suite paying.

### Boxing on store into a reference array: measured, and why it is not the whole rule

`dict.cs` prints `keys=3,5,9` only because a value stored into a reference-slotted array has to be
boxed, the way the reference's `Array.SetValue` boxes it. Implemented at `stelem` for `ILV_I4/I8/R8`
values into an `ILV_REF` array:

```
dict.cs        keys=\u0003,\u0005,\t   ->   keys=3,5,9     (correct)
suite          78 same / 0 differ        ->   76 same / 2 differ
                boxnullable.cs  line 4: CLR "True []"     interpreter "True [0]"
                genericnull.cs  line 1: CLR "True True"   interpreter "False False"
```

Boxing only where the element is genuinely a reference type (`System.Object`, `System.String`,
`System.Array`, or the `OBJECT`/`STRING` primitive markers) narrowed it and changed neither answer,
so the two failures are not about which arrays box: they are about what an **unwritten** `ILV_REF` slot
means. `boxnullable.cs` expects an empty element where this model has a zero-valued I4, so the slot's
`ILV_VOID` (never written) and a stored zero are being conflated in exactly the place boxing makes
visible. Reverted.

The rule that would land: a reference-slotted array's slots start as **null**, a value written into one
becomes a **box**, and a slot that was never written must never render as a zero. Those three are one
change, and `boxnullable.cs` / `genericnull.cs` are its acceptance tests in the negative direction.

## Five differ/refusal closures, each measured alone (mg45 and after)

The rule this stretch held: one cause per change, the gate run per PROGRAM before the corpus was
touched, and the suite (79 programs) re-measured on a cleared cache before every commit. A change
that closed a refusal by answering wrongly was recorded as a differ, not as progress.

### `gtest-202` — a `T[,]` field, four walls, byte-identical

The program stores a struct through a generic-parameter 2-D array and calls its `ToString`. Four
distinct defects sat on that path, each found by a trace that printed a value:

```
1  newobj delegate: token table 0x2B            MethodSpec (`new Func<int>(Foo<int>.Bar)`) was
                                                accepted only as MethodDef 0x06 / MemberRef 0x0A
2  generic TypeDef N has no '.ctor' with this   a generic type's own signatures mention !0, so an
   signature                                    instantiated call site can never match them
                                                literally -> name + parameter COUNT, unique only
3  unresolved: '.ctor' parent table 0x1B        an array TypeSpec (`14 13 00 02 ...`, form 0x14,
   row 2                                        element VAR 0, rank 2) is not a GENERICINST
4  etok=0x02000003 for the bytes `13 00`        decode_type_arg does not know ELEMENT_TYPE_VAR and
                                                answered "CLASS, row 3"; read the element from the
                                                blob instead
```

```
before: REFUSED  gtest-202.cs
after : SAME     gtest-202.cs   (differ -> same, judged by the gate's own CLR run)
```

Wall 3 was attempted twice and failed twice for one mundane reason: the branch was placed INSIDE the
`tb[0] == 0x15` guard, where a `0x14` blob can never arrive. Widening that guard to every array
TypeSpec then broke `mdarray.cs` (`InitializeArray: only primitive element kinds are modelled`,
suite 77/1), so the guard is narrow on purpose: only an array whose ELEMENT is a generic parameter
(`0x13` VAR / `0x1E` MVAR) is taken there. Every other array keeps `typespec_array_kind`.

### An array's identity is its kind

Arrays have no TypeDef row, so an unresolved call on one stopped at *"the receiver names no type"* —
true of the object, useless about the call. When the receiver is `WOBJ_ARR` and the call did not
resolve, the member is now looked up in the `<array>` intrinsic table by name and **declared** arity
(`np - 1`: the receiver is not a declared argument) and run through the resolved-intrinsic path.

### `test-621` — ExplicitLayout is bytes at offsets

`[FieldOffset(0)] int a` and `[FieldOffset(0)] byte b1` were two unrelated slots, so writing `a` left
`b1` at zero. A TypeDef with `TypeAttributes.ExplicitLayout` (0x10) now stores its fields as bytes at
the offsets `wet_netmeta_field_layout_offset` reports (the function existed with no caller), and
`ldfld`/`stfld` go through that image.

Width comes from the field's declared type (`field_width_of`), never from `field_kind_of`: every
small integer is `ILV_I4` there and a 4-byte store for `b1` would erase `a`. The signature blob index
is kept per field (`rt->fsig`) for exactly this question.

```
suite   78 same / 1 refused -> 78 same / 0 refused   (79 programs, cleared cache)
test-621  b1: 0, b2: 0, b3: 0, b4: 0  ->  b1: 120, b2: 86, b3: 52, b4: 18   = CLR
```

The old note in this repository said the framework prints `17` for `b4`. It prints `18`
(`0x12345678 >> 24`). The note was wrong; the framework's own run is the authority.

### `gtest-124`, `gtest-462` — `default(T)` written, then overwritten

```
[initobj] token=0x1B000002 got=0 trow=0 cellkind=1 ntarg=1     (TypeSpec row 2 = `13 00`, VAR 0)
```

The TypeSpec-of-VAR branch found the binding, saw the primitive marker `0xFF|0x08`, wrote the zero of
the bound type — and left `got2` false, so the tail of `initobj` executed its fallback
`*cell = ILV_REF null` and clobbered it. Two writes, the second wrong, and the wrong one won. The
branch now sets the kind from the marker (`I8` for int64, `R8` for float/double, `I4` otherwise) and
marks the destination answered.

```
before: gtest-124 "" | gtest-462 ""  (framework "0")
after : gtest-124 SAME | gtest-462 SAME
```

### Sweeps carry their commit now

`tools/sweep.sh` writes the swept commit and a UTC timestamp into the sweep output. Two sweeps in a
row priced a binary one commit stale because the number was read without its provenance beside it.

### Attribute arguments: what `0x1C` actually holds (open, measured)

An `object`-typed attribute argument in `test-158` decodes to neither of the two shapes ECMA-335
II.23.3 allows. The blob, byte for byte (row 5, 102 bytes):

```
01 00 55 5C 53 79 73 74 65 6D 2E 54 79 70 65 43 6F 64 65 2C 20 6D 73 63 6F 72 6C 69 62 2C ...
     ^^ length byte says 85
```

The text after it is 93 bytes, not 85:

```
\System.TypeCode, mscorlib, Version=4.0.0.0, Culture=neutral, PublicKeyToken=b77a5c561934e089
```

followed by six `00` bytes where a two-byte named-argument count of 0 would leave four unexplained.
So 0x55 is NOT this SerString's length, and reading it as one puts the cursor eight bytes early --
which is exactly the wrong-value failure the refusal rule exists for: the named-argument count then
reads `31 39` (`"19"`) out of the middle of the type name and reports 14641 named arguments.

Both shapes were attempted and reverted: (a) value alone, (b) element tag + value. Neither lands the
cursor. The next step is against a reference decoder -- `System.Reflection.Metadata`'s
`BlobReader.ReadSerializedString` / the CA blob grammar in CoreCLR's `CustomAttribute` decoding --
rather than another inference from the bytes. The measured facts above are the input to that check.

### Array cast compatibility: the reference answers, measured (oracle committed)

The largest coherent refusal cluster is `castclass/isinst of an array to 'System.…'` (9 programs
across two message shapes). Rather than infer the rules, they were ASKED of the reference desktop
CLR that the corpus is compared against -- `tools/probe-array-casts.cs`, compiled and run with
`C:/Windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe`. The answers:

```
bool[] is byte[]                   = false      sbyte[] is byte[]           = true
short[] is ushort[]                = true       int[] is uint[]             = true
long[] is ulong[]                  = true       IntPtr[] is UIntPtr[]       = true
IntPtr[] is long[]                 = true       int[] is short[]            = false
char[] is ushort[]                 = false      float[] is double[]         = false
DayOfWeek[] is int[]               = true       DayOfWeek[] is IList<int>   = true
DayOfWeek[] is IList<DayOfWeek>    = true
int[] is IList<uint>               = true       uint[] is IList<int>        = true
int[] is IList<int>                = true       bool[] is IList<bool>       = true
bool[] is IList<byte>              = false      int[] is IList<ValueType>   = false
int[] is IList / ICollection / IEnumerable / Array / ICloneable /
        IStructuralEquatable / IEnumerable<int> / IReadOnlyList<int>        = true (all)
int[] is ICollection<object>       = false      string[] is IList<object>   = true
string[] is object[]               = true       object[] is string[]        = false
int[,] is Array                    = true       int[,] is IList             = true
int[,] is IEnumerable<int>         = false      int[,] is IList<int>        = false
```

What these say, in rules:

1. **Primitive elements compare by NORMALIZED integral type, not by identity.** Signedness is
   erased within a width: `sbyte[]`≡`byte[]`, `short[]`≡`ushort[]`, `int[]`≡`uint[]`,
   `long[]`≡`ulong[]`, and native int normalizes to 64 bits (`IntPtr[]`≡`long[]`). Widths never
   mix (`int[]`≁`short[]`), and `bool`, `char`, `float`, `double` each stand alone -- `char[]` is
   NOT `ushort[]`, which is the one that looks like it should be true. In CoreCLR this is
   `GetNormalizedIntegralArrayElementType` compared for equality, and ECMA-335 I.8.7.1 calls it
   *array-element-compatible*: "agnostic with respect to enumerations and integral signed-ness".
2. **An enum's element type is its underlying type, and also still itself**: `DayOfWeek[]` is both
   `int[]` and `IList<DayOfWeek>`.
3. **Every array is `System.Array` and its interfaces**, at ANY rank: `IList`, `ICollection`,
   `IEnumerable`, `ICloneable`, `IStructuralEquatable` (and `IStructuralComparable`) come from
   `System.Array`'s own TypeDef, so `int[,]` satisfies them.
4. **The generic collection interfaces apply ONLY to zero-based rank-1** (`SZARRAY`) and are
   reached through element compatibility: `int[]` is `IList<uint>` but `int[,]` is not
   `IList<int>`. CoreCLR adds exactly five -- `IList<T>`, `ICollection<T>`, `IEnumerable<T>`,
   `IReadOnlyList<T>`, `IReadOnlyCollection<T>` -- in `ArrayIsSZArrayOfGenericIList`
   (`src/coreclr/vm/array.cpp`), with the methods mapped to `SZArrayHelper`.
5. **Reference elements are covariant one way**: `string[]` is `object[]` and `IList<object>`;
   `object[]` is not `string[]`; a VALUE-type element is not covariant into `object`
   (`int[]` is not `ICollection<object>`, is not `IList<ValueType>`).
6. **Rank must match exactly** for array-to-array (`int[,]` vs `int[]` never converts).

These six rules are the specification the interpreter's array cast must satisfy; the probe stays in
`tools/` so any future disagreement is a re-run, not an argument.

### Array casts: what the signature bytes actually say (measured, change reverted)

Working the array-cast cluster turned up three facts and one dead end. All four are worth more than
the patch would have been.

**1. The GENERICINST blob layout, from a decoder rather than a guess.**
`System.Reflection.Metadata.Ecma335.SignatureDecoder.DecodeGenericInstantiation` reads
`ELEMENT_TYPE_GENERICINST 0x15`, then `class|valuetype`, then `TypeDefOrRefOrSpecEncoded`, then
`DecodeTypeSequence` -- an argument COUNT followed by that many full `Type`s, primitives included.
So `15 12 80 A9 01 08` and `15 12 80 A9 01 1E 00` are both well-formed, and a decoder that only
looks for a type TOKEN after the count is wrong for half of them.

**2. `15 12 80 A9 01 1E 00` is `IEnumerable`1<!!0>` -- a METHOD variable.**
gtest-linq-05's refusal was `T[] as IEnumerable<int>` inside `Enumerable.Select`. `0x1E` is MVAR,
which indexes the METHOD's generic arguments (`gbind`), not the type's (`targ`) -- the same split
the `newarr` path already makes. The failure message claimed the kind "is not the one this target
names" while the real cause was reading the wrong binding frame.

**3. Token spelling is not type identity.** dtest-005's array records its element as
`0x01000011` (TypeRef row 0x11) while the binding for the same type says `0x02000007` (TypeDef row
7). Two spellings, one type. Worse, resolving row 7 in the RUNNING image named
`Microsoft.Win32.IAssemblyEnum` -- a different type that happens to live at that row -- because a
row number means nothing outside the table it was written in. Identity has to be resolved (TypeRef
through its ResolutionScope to a TypeDef), never compared as a token.

**4. THE DEAD END.** Fixing only the MVAR frame moved gtest-linq-05 from `REFUSED` to
`DIFFER`: CLR `"OK"`, interpreter `"[main returned 10]"`. That is a refusal converted into a wrong
value -- the conversion this repo's rules forbid -- so the whole change was reverted rather than
shipped, and the tree stands at `aba747a` with the attribute cluster (`48db0f4`..`0150743`)
intact. The next attempt must answer element identity, not just find the binding: `int[] as
IEnumerable<int>` is TRUE, `object[] as ICollection<CSharpArgumentInfo>` is FALSE, and a "fits"
answer that cannot distinguish those two is precisely what produced the 10.

### Array casts, second attempt: the reference algorithm, and where it still breaks

The research this time went to the implementation, not the docs, and found the whole rule in one
function:

```c++
// methodtable.cpp
BOOL MethodTable::ArraySupportsBizarreInterface(MethodTable * pInterfaceMT, ...) {
    if (this->IsMultiDimArray() || !IsImplicitInterfaceOfSZArray(pInterfaceMT)) return FALSE;
    return TypeDesc::CanCastParam(this->GetArrayElementTypeHandle(), pInterfaceMT->GetInstantiation()[0], pVisited);
}
BOOL MethodTable::ArrayIsInstanceOf(MethodTable* pTargetMT, ...) {
    // rank must match exactly, then the same element comparison
}
```

and `TypeDesc::CanCastParam` (typedesc.cpp) is: references by `CanCastTo`, whose identity test in
`MethodTable::CanCastTo` is **`GetTypeDefRid() == rid && GetModule() == module`** -- row and image,
never the spelling of a token and never a name; primitives by
`GetNormalizedIntegralArrayElementType` equality (signedness erased, Boolean/Char/Single/Double
apart); enums through their underlying type. `IsImplicitInterfaceOfSZArray` is the five generic
interfaces of `ArrayIsSZArrayOfGenericIList`, unchanged from the earlier finding.

An `elem_compatible` implementing exactly that was written (identity by resolved `(row, image)`,
normalized primitives, enum-underlying, reference covariance through `type_implements`) and wired
into the generic-interface branch. It produced, in order:

1. gtest-linq-05 `REFUSED` -> `DIFFER` (`[main returned 10]`): a refusal converted to a wrong
   value. Not shippable.
2. With the module narrowed to **answer YES only** (never a new NO -- the old kind comparison keeps
   the final say), the suite stayed 78/0/0 but the corpus programs fell back to their original
   refusals: the answers that mattered were the ones the narrowing suppressed.
3. A version that let the module deny casts turned `strings2.cs` (suite, previously same) into a
   refusal further along -- a new NO is a behaviour change this runtime has not paid for.

So all three shapes were measured and all three reverted; the tree is at `665cfb1` with the suite at
79/78/0/0/1. What is now known precisely, and was not before:

- the cast question is ONE call, `CanCastParam(element, interfaceArg)`;
- element identity is `(TypeDefRid, Module)` -- resolving a TypeRef to its TypeDef first;
- the array must carry its element token AND image, and today `etok` is 0 for arrays that were not
  made by `newarr` (dtest-007/test-async-16 refuse exactly there, `etok=0x00000000`);
- the SZARRAY branch's target element `0x01000008` resolved in image 0 to `System.String` while the
  binding lived in image 1 -- the same image trap twice in one hour.

The next slice is therefore not another cast rule: it is **stamping `etok`/`eimg` on every array
the runtime creates**, so the identity question has an answer to work with, then re-running this
module unchanged.

### The array enumerator: the reference's own answers (oracle committed)

The wall behind the cast cluster is `IEnumerable<T>.GetEnumerator` on an array, which CoreCLR
routes to `SZArrayHelper` (`GetActualImplementationForArrayGenericIListOrIReadOnlyListMethod`,
array.cpp). Rather than infer its behaviour, it was asked of the reference CLR --
`tools/probe-array-enumerator.cs`, compiled and run against
`C:/Windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe`:

```
type = System.SZArrayHelper+SZGenericArrayEnumerator`1[[System.Int32, mscorlib, ...]]
Current before MoveNext      = throws InvalidOperationException
MoveNext #1                  = True          Current after #1 = 10
MoveNext #2                  = True          Current after #2 = 20
MoveNext #3                  = True          Current after #3 = 30
Current after end            = throws InvalidOperationException
MoveNext after end           = False
Reset                        = ok
Current after Reset          = throws InvalidOperationException
MoveNext after Reset         = True
nongeneric type = System.Array+SZArrayEnumerator   (same Current rules)
empty array MoveNext         = False
```

So the contract this runtime has to reproduce, exactly:

1. the enumerator starts at index -1 and **`Current` throws `InvalidOperationException`** there --
   it is not null, not default(T);
2. `MoveNext` advances and answers false at `index == length`; the element at the LAST index is
   still current (the throw comes only once past it);
3. `Reset` is supported on this framework version and returns to before-start, where `Current`
   throws again (Core throws `NotSupportedException` here instead -- the reference being matched is
   `.NET Framework 4.0`, so Reset works);
4. an empty array answers false on the first `MoveNext` and never yields;
5. the non-generic `IEnumerable.GetEnumerator` produces a *different* type
   (`System.Array+SZArrayEnumerator`) with the same `Current` rules, so the name is observable
   through `GetType()` and must not be shared with the generic one.

Every one of those five points is a place where an implementation can look right and print a
different program, so the probe stays in `tools/` beside `probe-array-casts.cs`.

### The cast module, fourth attempt: still wrong, and now precisely wrong

With arrays carrying `etok` and a working array enumerator, the `CanCastParam` module was
re-installed unchanged and measured again. The suite held (80/79/0/0/1 -- `strings2` no longer
breaks, because the enumerator it needs now exists), so the earlier "new NO" symptom was the missing
enumerator, not a wrong verdict. But the corpus disagreed:

```
gtest-linq-05   DIFFER   CLR "OK" / interpreter "[main returned 10]"
dtest-005/035/046/050   UNHANDLED System.ArgumentNullException
dtest-007, test-async-16/17/20   still refuse at etok=0 (arrays built outside the stamped helpers)
```

Two facts fall out of that, and they are different from the earlier guesses:

1. `strings2` was never evidence about the module -- its regression came from the missing enumerator,
   which is now built and asserted (`hosted/progs/enumar.cs`). The suite is therefore not a
   discriminator for this module; only the corpus programs are.
2. An `ArgumentNullException` in four programs means the module answered a cast in a way that let
   `RuntimeBinder`-style code proceed with a null it should not have had. That is exactly the
   "refusal converted into a wrong value" failure, in its second form: not a wrong scalar, but a
   wrong YES that changes control flow.

So the module is out again and the tree stands at `cf6a607`, suite 80/79/0/0/1, corpus 381/5/159.
The next attempt must be per-program, not per-rule: for one dtest, print `(element, argument)` and
the module's verdict beside the reference's observable behaviour (`null` vs an exception vs a
value), then find the single verdict that differs. A rule implemented from the reference algorithm
and then measured only in aggregate is what produced four reverts.

### The `etok=0` array is not Enum[] -- it is `Enumerable.Where`'s `TSource[]` fast path

The refusal `castclass/isinst of an array to '' (token 0x1B0001DE)` was chased to its owner. The
image map first: `[images] 2 assembly reference(s): 'mscorlib' 'System.Core'`, so img 0 is the test
exe, img 1 mscorlib, img 2 System.Core -- and row 2858 of the reference desktop
`C:/Windows/Microsoft.NET/Framework64/v4.0.30319/System.Core.dll` is:

```
System.Linq.Enumerable::Where  row=2858
  il_001C  ldarg.0
  il_001D  isinst   token=0x1B0001DD     ; IEnumerable<TSource>
  il_0022  brfalse.s -> il_0031
  il_0024  ldarg.0
  il_0025  castclass token=0x1B0001DD
  il_002A  ldarg.1
  il_002B  callvirt  token=0x0A0005D3
  il_0031  ldarg.0
  il_0032  isinst   token=0x1B0001DE     ; TSource[]  <-- the type that refused
```

So `0x1B0001DE` is `TSource[]` -- a SZARRAY over an **MVAR**, not `System.Enum[]` as the empty name
suggested. Two consequences:

1. the target's element type is not in any metadata row: it is bound per call, in the frame's
   generic binding (`gbind`), and a name-based handle builder cannot see it;
2. `Where` asks this before it ever looks at the element contents, so answering it does not require
   the source array's `etok` -- it requires the *target's* element, which is a bound MVAR.

That reorders step 1 of the plan: the missing piece for `test-async-16/17/20` and `dtest-007` is not
"stamp more array sites", it is **resolving a SZARRAY-over-MVAR target through the frame's generic
binding** before the cast is attempted. An MVAR that is not bound must still refuse by name -- a
`TSource[]` answered with the wrong element is exactly the wrong-value failure this project forbids.

### `x is T[]` over a bound type variable, and the MethodSpec that names a generic overload

Two rules landed together, each measured before it was written.

**Identity, not kind.** `Enumerable.Where` asks `source is TSource[]` (System.Core row 2858,
`isinst 0x1B0001DE`, TypeSpec `1D 1E 00`). The element is a type VARIABLE, so `want4` -- the slot
kind table (REF/I4/I8/R8) -- answers -1 and the whole comparison was skipped, which is why the cast
refused instead of being decided. A reference element names no slot kind; the question the CLR asks
is identity: is the array's recorded element the same `(TypeDefRid, module)` as the one the target
names? `MethodInfo[]` is `TSource[]` when `TSource` binds to `System.Reflection.MethodInfo`, through
mscorlib's TypeDef row, whatever TypeRef spelled it. Measured: `[ident] bo=0x02000608/1
target=0x02000608/1` -> same -> the array fast path. The TypeRef must be resolved in ITS OWN image
(`ei4`), not the running one -- requiring `vm->cur` refused every element that lives in another
assembly.

**A MethodSpec's arity picks the overload.** `call 0x2B000003` is `StartNew<int>(Func<int>)`, and
the MethodSpec's own instantiation count is the only thing that separates
`TaskFactory.StartNew(Action)` from `StartNew<TResult>(Func<TResult>)` -- both arity 1, both
body-bearing. `resolve_call` parsed the instantiation but the count was never read: `resolving_mspec`
was set and never consulted, so the generic-method fallback demanded a UNIQUE name+arity candidate,
found two, and left the call with no body ("2 methods of that name and arity"). ECMA-335 II.22.29:
a MethodSpec's Method column names a generic method definition, so a candidate of another generic
arity cannot be the target. `vm->mspec_arity` now carries that count and `find_loose_in_image`
filters on it. (The instantiation blob starts with Roslyn's 0x0A GENERICINST convention byte --
reading it as a count gave arity 10 and rejected every candidate.)

**InternalCalls reached from mscorlib's own IL.** The intrinsic table was consulted only on the
cross-image MemberRef road, so `Debugger.get_IsAttached` resolved while
`SecurityContext.IsDefaultThreadSecurityInfo` refused -- a MethodDef in the SAME image never passed
the table. `run_body` now asks the table by declaring type + name + arity before refusing a bodyless
method. Added with the reference's own answers: `Debugger.get_IsAttached` = false (nothing can attach
here), `SecurityContext.IsDefaultThreadSecurityInfo` = true (no impersonation exists),
`Interlocked.ExchangeAdd` = pre-add value (one thread, so read-add-write is the atomic op),
`Thread.MemoryBarrier` = void (no other instruction stream to order against),
`Thread.GetFastDomainInternal` = the implicit domain as a marker object.

**The async wall, named.** `MethodInfo.Invoke` of an async method returned NULL where the reference
returns the builder's `Task`; that null reached `Task.WaitAll(new[]{t})` and mscorlib threw
`ArgumentException` from its own validation -- a wrong value with a plausible face, which is what
turned test-async-16/17/20 from refused into DIFFER. They are REFUSED again, by name:
`MethodInfo.Invoke of an async method` (`tools/probe-invoke-async.cs` measures the reference's
answer). The refusal keys on `AsyncStateMachineAttribute`, and finding it required the right
HasCustomAttribute tag: MethodDef is tag 0, not the table id 6 -- passing 6 found no attribute and
the async method looked synchronous.

Corpus: 381/5/159 -> **384/5/156**, differ unchanged, gained gtest-lambda-15, gtest-linq-21,
test-anon-133. Suite 80/79/0/0/1.

### `async`/`await`: the state machine, its builders, and the run queue

The reference's own answers, measured by `hosted/progs/async1.cs` (now a suite program):

```
completed=False     <- right after Add(3,4) returns, because the continuation has NOT run
result=7
nested=70           <- two awaits inside one state machine
plain=False
```

That first line is the whole design constraint. `Task.Yield()` suspends unconditionally in the
reference, so a runtime that "just runs everything inline" prints `True` and is wrong. This
interpreter keeps one instruction stream, so the single-threaded case of the CLR's rules applies:
a continuation that cannot run yet waits in a **run queue**, and is run when the program blocks on
the task (`Result`/`Wait`) -- which is exactly what the reference's blocking call does.

What had to be exact, and what each piece cost:

**The table is not consulted on the TypeSpec road.** `AsyncTaskMethodBuilder\`1<int>.get_Task`
reaches the resolver through a TypeSpec parent, and that branch went straight to `find_in_image`,
so mscorlib's own `get_Task` IL ran and constructed a real mscorlib `Task` object -- which then
answered nothing, because everything that would have maintained it is a thread-pool InternalCall.
The generic branch now asks the table first, keyed by the DEFINITION name it already has.

**Only self-contained entries may be taken there.** Taking any `replace_il` entry on that road
refused `Comparer<string>.Default.Compare` (`Comparer\`1.get_Default` reads the generic
instantiation stack, which the TypeSpec road does not push). `intrin_self_contained` restricts the
road to the async family: they answer from the object they are handed.

**A builder is found by IDENTITY, not by value.** The compiler keeps the builder as a local struct
and passes `ldloca`, so the argument is a managed pointer INTO the builder object. Writing the task
reference into that raw cell overwrote the object's header; matching the struct's value let a COPY
of the builder complete a task nobody was waiting for. Builders are registered at `Create` and
looked up by identity; the task lives in the builder's own `v[0]`.

**A state machine must be resumed by ADDRESS.** Passing it as a REF deep-copies it on frame entry
(`copy_val` copies what the reference points at) -- so `SetResult` completed the copy's task while
the task `Main` held stayed running forever, and `Result` refused. Worse, the continuation was
being identified by looking up `MoveNext` from the struct's type row, which a materialised struct
does not always carry; the continuation is the method running RIGHT NOW, so its row is the frame's
(`vm->mrow`/`vm->mimg`), recorded when the await suspends.

**`Start` itself had to be replaced.** mscorlib's `Start` establishes an ExecutionContext copy
scope, which walks `Thread`, `SecurityContext` and `WindowsIdentity` -- a dozen InternalCalls that
mean nothing here -- before it calls `MoveNext`.

**A name bug worth recording:** a nested type has no namespace, and `"%s.%s"` glued a dot onto the
empty namespace, so `YieldAwaitable`'s awaiter arrived at the table as `.YieldAwaiter` -- a name no
entry can spell, and a silent refusal of every `await Task.Yield()`. A wrong name is a forbidden
failure; the separator is now conditional.

The async trio (`test-async-16/17/20`) are unchanged in status and now refuse at the honest place:
the state machine runs, then the test builds a DYNAMIC call site (Microsoft.CSharp RuntimeBinder),
which this runtime does not implement, and the test's own `try/catch` would print `FAILED` -- a
wrong value -- so the invocation refuses by name. The `dynamic` slice is what those three need.

Corpus: 384/5/156 -> **387/5/153** (differ unchanged). Suite: 81 programs, **80 same, 0 differ,
0 refused**, one excluded.

### TypeRefs that name a type in an assembly nobody loaded

`DefaultParameterValueAttribute` lives in System.dll. Microsoft.CSharp reads it off a parameter and
the program never referenced System.dll, so this runtime refused:

```
REFUSED: System.Runtime.InteropServices.DefaultParameterValueAttribute is not defined in any
         loaded image
```

The CLR does not refuse that call: a TypeRef's ResolutionScope names the assembly, and the loader
opens it. So the VM grew the same ability, and it is deliberately a *retry*, not a guess:

- `wet_netmeta_typeref_asm` reads the ResolutionScope (tags Module / ModuleRef / AssemblyRef /
  TypeRef) and answers the assembly name; `wet_netmeta_assembly_name` answers an image's own name,
  which is what stops a second copy of mscorlib being loaded.
- `wet_ilvm_set_asm_loader` lets the host supply the bytes for one more assembly; the VM owns and
  frees them. The host resolves the name in mscorlib's directory, where the CLR finds it too.
- `type_row_of_typeref` retries the name lookup once after such a load, so the answer is still a
  real TypeDef and never an inference from a name.

Measured: `[asm] loaded 'System' from its TypeRef scope as img=4 (3561272 bytes)` and the refusal
becomes `String.IndexOf/2`, i.e. the next real gap rather than a wall.

### `String.Format(IFormatProvider, string, ...)` raised ArgumentNullException

The intrinsic read `a[0]` as the format and raised when it was not a string:

```
if (n < 1 || !is_str(&a[0])) return intrin_raise(vm, rt, "System.ArgumentNullException");
```

`Format(CultureInfo.InvariantCulture, fmt, args)` puts the PROVIDER there, so every such call threw
-- and that is what killed Microsoft.CSharp's own `GetNameFromPtrs`, whose format was the string
literal in the instruction three bytes later. The provider is now dropped by ARGUMENT TYPE (not by
position, so a legal `Format(null, fmt, ...)` still works), a null format still raises the
ArgumentNullException the reference raises, and a non-string, non-null format refuses by name.

### `String.IndexOf`: the overloads, and why the declared parameter types are not optional

Only `IndexOf/1` was covered; `IndexOf(value, startIndex)` refused. Adding the arities alone would
have been WRONG: `IndexOf(s, 4)` and `IndexOf(s, StringComparison.Ordinal)` are the same int on the
stack. The intrinsic now reads the call site's declared parameter types (`vm->cparam`), which carry
`int32` / `StringComparison`, and it refuses culture-sensitive comparisons by name because an
ordinal answer to `IndexOf(s, CurrentCulture)` is a wrong value.

Measured by `hosted/progs/strfind.cs` against the CLR: all eleven answers, including
`IndexOf('.', 4) = 7`, `IndexOf(".", 1, 3) = 3`, `IndexOf(".", 20)` raising
ArgumentOutOfRangeException, `IndexOf("", 5) = 5` and `"ABC".IndexOf("b", OrdinalIgnoreCase) = 1`.

The first version of this change ignored `startIndex` (the parameter names arrive as `int32`, not
`System.Int32`) and sent Microsoft.CSharp's namespace builder into an endless loop -- a wrong value
that looked like a hang. The probe is the reason that was caught in minutes instead of being
shipped.

### `RuntimeHelpers.GetHashCode`

InternalCall, and the CLR's number comes from the object's sync block (not portable between runs).
What a program may rely on is stability for the object's lifetime and distinctness between objects,
so the object's address, shifted past its alignment bits, is the honest answer.

### The `dynamic` binder: measured cost, and why it is not the next step

With the cast rule below fixed, an `is ICollection<CSharpArgumentInfo>` the binder makes at its
first instruction stopped refusing and Microsoft.CSharp's own IL began to run: `Key.Equals`,
`ObjectEqualityComparer\`1.Equals`, `NameTable.ComputeHashCode`, `SymFactory.InitPreLoad`. Measured
on `dtest-005`: 4 minutes of wall clock and 18,322 interpreted calls produced **193 dictionary
inserts** of the symbol table `InitPreLoad` builds for the whole of mscorlib. The same run with a
10-minute watchdog ended in an exhausted instruction budget, not an answer.

Conclusion, measured rather than assumed: running the real C# binder under this interpreter is not
a matter of a few missing intrinsics -- it costs hours per program. `dynamic` support has to be a
replacement of the binder surface by name (the same road this runtime already takes for the BCL),
not a way of running Microsoft.CSharp's IL. That is a slice of its own; it is recorded here so the
next step starts from the measurement instead of repeating it.

### Array casts over a generic interface: element identity, across images

`CSharpArgumentInfo[] is ICollection<CSharpArgumentInfo>` refused with

```
an array here records only its element kind (ek=0x04), and that kind is not the one this target names
```

`array_fits_iface` could only compare element KINDS, and a reference element has none. The CLR asks
`CanCastParam(element, instantiation[0])` -- identity. It is now answered by resolving both tokens
(`type_identity9`) in whatever image each belongs to; measured `[iface] ICollection\`1
elem=0x00000007/3 arg=0x00000007/3 -> yes`.

The rule is gated on the element being a REFERENCE: `int[] is IEnumerable<int>` arrives with a kind
pseudo-token (`0xFF000008`), and comparing that as an identity answered "no" and made a valid cast
throw InvalidCastException in `enumar.cs` -- caught by the suite, which is what the suite is for.

Measured with those two fixes in place: **387 same / 16 differ / 142 refused** -- eleven programs
moved out of refused, because the binder started, ran for the watchdog's 30 seconds, and printed
whatever it had.

The first instinct was to refuse those again by name (it is one line: mark the Microsoft.CSharp
image in `wet_ilvm_add_image` and refuse in `run_in_image`). That was the wrong metric. **A refusal
is a hole in the corpus; a differing answer is a work item.** The rule this project now follows is
"move everything to differ, then work differ to same", so the guard exists but is opt-in
(`WET_REFUSE_BINDER=1`) and the sweep counts these programs as differ.

The same applies to the async trio: `test-async-16/17/20` used to refuse at `MethodInfo.Invoke`
because the binder would turn the refusal into a `FAILED` line. They now run, the state machine
executes, the binder path is entered, and they are differ -- three named programs to work, instead
of three refusals that hid where the work is.

## A format picture is what the letters ARE, not what the first letter is

`42.ToString("abc")` had never been asked. Measured against the reference (both sides run, the
output printed, never inferred from the name):

```
[{0: D3}]    -> "< D3>"     a SPACE after ':' starts a picture; the '3' is a literal
[{0:abc}]    -> "<abc>"      letters that are not a specifier are literals
[{0:abc0}]   -> "<abc42>"    a '0' inside a picture IS a digit placeholder
[{0:Db}]     -> "<Db>"      'b' is not a digit, so this is a picture, not the 'D' specifier
[{0:Q2}]     -> FormatException
[{0:Q}]      -> FormatException
[{0:z9}]     -> FormatException
```

Those three sentences decide every case above:

1. **A standard specifier is ONE letter followed only by digits.** Anything else is a picture.
   The old test asked only "is the first character a letter", which sent `abc` into the numeric
   path and refused with "a numeric format specifier this interpreter does not implement" --
   a hole where the reference answers.
2. **A standard-shaped specifier that names no standard format RAISES FormatException.** `Q2` and
   `z9` are letters plus digits, so they are standard-shaped; the reference throws rather than
   printing them, and a C# `catch` clause has to see that.
3. **A picture with no digit placeholder contributes nothing of the number but its sign.**
   `0.ToString("(###)")` is `()` -- `#` means "a digit or NOTHING", so a zero writes no digit at
   all -- and `(-42).ToString("abc")` is `-abc`.

Suite after: `formatws`/`formatspec` (20 and 7 items) same, 86 same / 0 differ / 0 refused.

## String order is the OS's order, because it is the reference's order

`typeof(Tester).GetMethods(...).OrderBy(m => m.Name)` came out in a different order from the
reference -- `GetIndexTest` before `GetIndexError_Null` -- while `String.Compare` on the two names
answered correctly. Two separate facts, measured separately:

```
Comparer<string>.Default.Compare("a","A")  reference -1   ours 1     (ordinal puts 'a' after 'A')
"GetIndexError_Null".CompareTo("GetIndexTest") -> the reference sorts by the same collation
```

`String.Compare` and `String.CompareTo` are **culture-sensitive** in the reference;
`CompareOrdinal` is the one that is not. And `orderby` does not call `String.Compare` -- it reaches
`GenericComparer<T>.Compare`, whose IL is `constrained. !0; callvirt IComparable<T>.CompareTo`,
i.e. `String.CompareTo`. That is why fixing `Compare` moved nothing until `CompareTo` was changed.

The order itself is not re-derivable from the code points, so this runtime does not try: it asks
the same source .NET Framework asks, `CompareStringEx` with the user default locale, resolved at
run time (`CompareStringExW` is not an exported name -- the export is undecorated `CompareStringEx`;
`GetProcAddress` on the decorated one fails with 127). Ordinal stays as the fallback for an
unpaired surrogate, which the OS refuses to collate.

Measured after: `sortord.cs` (Comparer/CompareTo/Compare/OrderBy/Array.Sort over case, prefix and
length cases) same, and `dtest-007`'s test list is now in the reference's order.

## `String.Join` asks the ELEMENT's type, not the shape of its cell

```
Join(",", new object[]{true, false, 1})   reference "True,False,1"   ours "\u0001,"
```

A boxed `true` was read by its payload (one code unit, value 1) instead of by its type, so the
join printed a control character. `format_any` dispatches on the type NAME a box carries, which is
exactly what `Join(string, object[])` needs -- but only for an element that IS an object: a raw
numeric cell (`int[]` joined, no box at all) has no type to ask and is formatted by `fmt_prim`.
Asking `format_any` for those refused `NullReferenceException (ToString on null)` in seven suite
programs; the suite caught it in one run.

## Open: `!T` read from the wrong generic frame -- an OBJECT does not record its instantiation

Measured, then traced to the instruction that gets it wrong. The symptom:

```
src.OrderBy(x => x).Select(x => x).ToArray()              "a,b,c"     correct
src.OrderBy(x => x).Select(x => (int)x[0]).ToArray()      "99,97,98"  WRONG (source order)
Sel(ord, x => (int)x[0])   // static IEnumerable<R> Sel<A,R>(...)          WRONG
Sel(ord, x => x)           // same method, result string                  correct
Sel(ordN, x => x * 2)      // source OrderedEnumerable<int,int>            correct
new It<int>(ord, f)        // generic CLASS iterator                      correct
```

The pattern, once written out, says exactly one thing: the answer is wrong when the caller's `!1`
differs from the callee's `!1`. `OrderedEnumerable<string,string>`'s sorter inside
`Sel<string,int>` is wrong; `Sel<int,int>` over `OrderedEnumerable<int,int>` agrees by luck, and
`Sel<string,string>` agrees by luck.

`WET_TRACE` at the failing instruction, `newarr` of `keys` in `EnumerableSorter`2::ComputeKeys`:

```
[newarr-var] mrow=3113 own=348 own_img=2 nfr=6
   fr=0 owner=335 n=2 t0=0x0E t1=0x08      <- Sel<string,int>   !1 = int
   fr=1 owner=349 n=1 t0=0x08
   fr=2 owner=0   n=2
   fr=3 owner=0   n=1
   fr=4 owner=347 n=1 t0=0x0E              <- EnumerableSorter<string>
   fr=5 owner=347 n=1 t0=0x0E
[newarr] tok=0x1B0000B7 eff=0xFF000008 ek=1 esz=4 len=3    <- keys allocated as INT[]
```

The array that must hold string KEYS is allocated as an int[] with element size 4, because a plain
top-down scan of the binding frames stops at `Sel<string,int>`'s `!1` -- and no frame in the stack
has `owner = 348`, the type the running method is declared in.

That last fact is the real obstacle, and it is not a lookup bug: an object here does not RECORD
which instantiation it is (`get_FullName` on a generic instantiation refuses with exactly that
sentence -- "this runtime stores the open type"). `sorter` is an `EnumerableSorter`2<string,string>`
whose `ComputeKeys` body was reached by a `callvirt` whose token names the BASE
`EnumerableSorter`1<string>`, so the only binding pushed is the base's one argument. The fix is
therefore upstream of the frame scan: an object created from a generic instantiation has to carry
its type arguments, and dispatching an instance method on it has to push them with
`owner = the body's declaring type`.

Two things are already in place and verified harmless (suite 86 same / 0 differ / 0 refused):
`rt->mtype` (MethodDef -> declaring TypeDef, one array fill at load) and a two-pass frame scan that
prefers a frame whose `owner` IS the running method's declaring type and falls back to the old
answer. The first pass matches nothing today for the reason above; it is the rule the CLI asks for,
and it starts matching the moment objects carry their instantiation.

Reproducer: `tools/probe-generic-method-select.cs` (not in the suite -- a known differ in the suite
hides new ones).

### Progress on that fix (verified green, not yet sufficient)

Three pieces are in and the suite is unchanged (`86 same / 0 differ / 0 refused`):

- `targ_push_owned` now RESOLVES an argument that is written as the caller's own parameter
  (`new EnumerableSorter`2<!0,!1>(...)` forwards its instantiation), up to four hops, and leaves
  an argument that does not resolve exactly as written.
- an object built from a TypeSpec records WHICH class its arguments belong to
  (`objgen_record_class`), not just the arguments.
- a call whose body lives in a different type than the call site named binds the body against the
  receiver's own instantiation (`objgen_klass_of(receiver) == the body's declaring type`).

The next stopper, measured with the same trace: the sorter's `newobj` arrives with
`owner=348 nta=2 ta0=0xFF00000E ta1=0x00000000` -- `!1` was already DROPPED at TypeSpec-decode
time, one layer below this fix. `EnumerableSorter`2<string,string>`'s second argument never reaches
the frame because decoding the TypeSpec of a type instantiated inside a generic type resolves `!1`
against a binding stack that has no 2-argument frame at that moment.

## A captured `float` is a float, not a widened double

```
Make(3.1415F)()                  reference "3.1415"   ours "3.1414999961853"
ViaField(3.1415F)                 both "3.1415"
object o = 3.1415F; WriteLine(o)  both "3.1415"
```

`Make<S>(S s)` returns a closure over `s`, and printing the captured value answered the
WIDENING instead of the value. The reason is a chain, each link measured with `WET_TRACE`:

- the closure `<>c__DisplayClass0_0<!!0>` is built with the right argument
  (`[newobj-gen] owner=4 nta=1 ta0=0xFF00000C` -- 0x0C is Single), and the object records it;
- the lambda body is reached through `Action.Invoke()`, a call that names no instantiation, and
  the delegate path pushed only the METHOD's generics -- so the frame stack was empty
  (`[box] tok=0x1B000003 tx=0x00000000 nta=0 ngb=0`);
- `box !!0` therefore resolved to nothing, fell back to the VALUE's widened kind (R8), and Single
  formats as R8: `%.15G` prints 3.1414999961853.

The fix is `push_receiver_bindings`: a body reached through an object runs under the object's own
recorded instantiation, when that record's class IS the body's declaring type. The delegate path
now pushes it, and 3.1415 stays 3.1415 (`floatclosure.cs`, `floatfmt.cs` in the suite;
`test-anon-115` in the corpus went from differ to same).

## `String.GetHashCode` is the framework's number, not a hash of our own

It used to be FNV-1a, with a comment saying so. A hash that is not the number is a WRONG VALUE the
moment a program prints it, and printing it is ordinary -- an anonymous type's `GetHashCode`
combines its fields', so `gtest-anontype-11` printed `1992580592` where the reference printed
`-2099011756`.

The reference's own algorithm, read from referencesource (`mscorlib/system/string.cs`), has two
branches and they do not agree; the x64 branch is the one this reference runs:

```
int hash1 = 5381, hash2 = hash1;                     // NOT (5381<<16)+5381 -- that is the 32-bit seed
while ((c = s[0]) != 0) { hash1 = ((hash1<<5)+hash1) ^ c;
                          ... hash2 = ((hash2<<5)+hash2) ^ s[1]; s += 2; }   // no >>27 either
return hash1 + (hash2 * 1566083941);
```

Checked against the reference on eleven strings (empty; 1, 2, 3 and 4 characters; `joe bob`;
`main street`; `hello world`; `GetIndexError_Null`; a 43-character sentence; a 3-character string
of non-ASCII BMP characters): all eleven agree exactly, including the empty string, where the
32-bit branch answers 757602046 and the reference answers 371857150. `gtest-anontype-11` is same.

## `ValueType.GetHashCode` answers a function of the VALUE now -- its number is still not the reference's

Measured before:

```
struct S { }   s1.GetHashCode()   reference 346948956, same every call and every run
                                  ours      228767253, then 228767276, then 228767282
struct P { int a; string b; }     p and q EQUAL: reference same hash, ours different hashes
```

That is a broken contract, not a broken number: `GetHashCode` must be stable for a value and equal
for equal values, and both were false because a value-type receiver was answered with its BOX's
identity hash (an address).

What the fix does (`wet_val_hash`): the hash starts from a seed derived from the type's full name
and mixes every slot -- `String` slots through `String.GetHashCode` (the reference's own number),
nested value types recursively, other references through their identity, scalars through their
bits. Taken only for a receiver whose type IS a value type and declares no `GetHashCode` body of its
own, so a program's override keeps its path.

Measured after: `s1 == s2 == again` for an empty struct, `p == q` for equal values, `p != r` for
different ones, and a nested struct agrees with itself (`valhash.cs` in the suite, which asserts the
CONTRACT as booleans and therefore compares equal on both runtimes).

**The number itself remains different, and cannot be matched**: the reference mixes in the type's
method-table hash, which belongs to its VM (empty struct 346948956, `{ int a; }` 1770249370 for
a = 0).

Still open, measured: `base.GetHashCode()` from inside a struct's ITERATOR answers a new number on
every call (`zzit` measured 1256573936 then 1256573912, then different numbers again in a second
run), so `gtest-iter-14` still differs and still moves. That call does not reach `wet_val_hash` at
all: the struct arrives as the box the `constrained.` prefix builds from a copied local, and for a
struct with no fields the local's single slot is uninitialised. Zeroing that slot at the boxing
site was tried and REVERTED, because the same test zeroed a real slot of `{ int a; string b }` --
a = 7 and a = 8 then hashed equal and `valhash.cs` answered `p_ne_r=False` where the reference
answers True. This runtime's `base_slots + ninst` is not the slot count of a program struct, so
the box's slot count cannot be derived that way; the next step is to find what actually answers
that call rather than to guess its arity.

## `catch (T e)` -- a catch clause over a generic parameter

`test-anon-124` (`static Func<T> Catch_2<T>(T t) where T : Exception`, with `catch (T e)`) refused:

```
REFUSED: catch clause names a token this interpreter cannot match (token=0x1B000004 tbl=0x1B)
```

The clause names a TYPESPEC whose blob is two bytes, `13 00` -- `!0`. There is no TypeDef to walk
and no name to compare; the binding in flight is the only thing that says which type the handler
catches. The vaue is resolved through the frames (top-down, first frame that has that index) and
then matched exactly like the two forms the interpreter already handled: a TypeDef in the same image
by `is_a`, a TypeRef by full name, and `object` catching everything. If the parameter has no binding
the refusal stays, because a catch-all would catch what the reference lets through.

Measured: `test-anon-124` same (it was a 30-second timeout two sweeps ago).

## A delegate only runs when `Invoke` was named

`gtest-exmethod-19` returned 10, where the reference prints `jaj:` and returns 0. Narrowed with a
probe:

```
CLR          Func<string> f = c.M;  f.Target  ->  C (the instance)
interpreter                              ->  "M!"  (the RESULT of calling f)
CLR          D d = s.Test_1;        d.Target  ->  "jaj"
interpreter                              ->  "jaj:"
```

Both delegate branches in the call path fire on `o->kind == WOBJ_DELEGATE` alone, so ANY member
called on a delegate ran the delegate: `Target`, `Method`, `GetHashCode()`, `Equals(x)`. The invoke
now requires `c.name` to be `Invoke`; everything else reaches the method that was named. Measured
after: instance `Target` is the very object (`ReferenceEquals` True), a static delegate's `Target`
is null, and it stays the target after the delegate runs -- and `gtest-exmethod-19` is same.

## Resolution was refilling whole metadata tables -- 100x on the binder programmes

`dtest-005` spun for its full 30-second watchdog with no output. Measuring instead of guessing:

```
gdb, thread 1, three samples:
  type_row_fill <- wet_netmeta_types(max=3360) <- method_on_row_in_image <- explicit_iface_impl <- dispatch_method
  type_row_fill <- wet_netmeta_types(max=3360) <- find_in_image <- resolve_call_raw <- resolve_call
  heap_str <- type_row_fill <- wet_netmeta_types <- wet_netmeta_token_name <- dispatch_method
```

Every one of those walked the ENTIRE TypeDef table of mscorlib -- 3,364 rows, each with string
reads and coded-index decoding -- to answer a question about ONE row, and threw the array away.
`find_in_image` did it for every external call (`System.Object::Equals`), `method_on_row_in_image`
for every explicit-interface lookup, and `wet_netmeta_token_name` for every token it rendered.

Fixes: `method_on_row_in_image` asks for its row (`wet_netmeta_type_row`); `wet_netmeta_token_name`
fills one row (`type_row_fill`); and `find_in_image` and the other name searches use
`wet_netmeta_types_cached`, which fills the table once per buffer and hands out the same array.

Measured on dtest-005 in 30 seconds of wall clock, same machine:

```
before   dispatches  21,273   instructions   506,709   (dispatch alone: 14.2 s)
after    dispatches 103,478   instructions 2,161,785   (dispatch alone:  0.67 s)
```

That is a 21x increase in work done and a 21x cut in dispatch cost, and it is why this item is
recorded here as a parity item at all: the timeouts were not "the binder is slow", they were this
interpreter rebuilding a table per call. Suite: `programs=92 same=91 differ=0 refused=0`.

Still open at the end of this slice: `method_by_row` (called on every method ENTRY as well as every
resolution) still refills that table and shows up in the samples. Caching its answer by
(buffer, row) was tried and MEASURED WRONG -- the same row resolved to a different method on a
later call, so the cache was reverted rather than tuned -- which means the row-to-method mapping is
not a pure function of the buffer here, and that is the next thing to understand.

## A call site is not a token

Resolution is not cached per (runtime, token). It was, and the suite measured the lie in one run:

```
ordering.cs   CLR "names=[apple-fig-pear]", interpreter "names=[-1294663312--1294654688--1278750368]"
dict.cs       UNHANDLED: System.Collections.Generic.KeyNotFoundException
genericinstance.cs  REFUSED: CompareTo on a boxed primitive was given a value that is not the same primitive
programs=93 same=89 differ=1 refused=2
```

Against `same=92 differ=0 refused=0` for the uncached interpreter. A call site inside a generic
method resolves through the instantiation in flight, so the token alone does not name the method --
which is exactly what CoreCLR says a MethodDesc is: "a unique handle for a <module, metadata token,
instantiation> triplet". This interpreter has no stable identity for the third part yet, so every
call is resolved every time. A dispatch cache keyed by (runtime, token, receiver type) was dropped
for the same reason, and it bought only 0.16 s of 2.9 s besides.

The caches that DID survive are the ones whose key is the whole answer:

- the TypeDef table per buffer (`wet_netmeta_types_cached`), because it is a pure function of bytes;
- the NestedClass -> enclosing row map per image (`nested_of`), same reason;
- the MethodDef row -> method answer, keyed by (runtime, current image, row) through `rt->mtype`.

And every one of them is invalidated by `wet_cache_gen`, which `wet_ilvm_add_image` bumps: the batch
runner loads program after program in ONE process, so a pointer-keyed cache that survived an image
add answered one program out of another program's metadata -- 82 of 93 suite programs REFUSED on the
first try. That is the failure mode to remember: a pointer is not an identity.

## Which name an enum value with several names prints

The CLI publishes no rule, so the rule had to be measured. The reference's own source
(`mscorlib/system/type.cs`, `RuntimeType.GetEnumData`/`GetEnumName`) does this:

1. read the literal fields in metadata order;
2. insertion-sort them by value with `Comparer.Default` -- a STABLE sort, the shift condition is a
   strict `>`;
3. `Array.BinarySearch(ulong[], value)` over that array, and answer `names[index]`.

That is now what this interpreter does, element-type by element-type (the SORT is in the
underlying type's order, the SEARCH is over `ulong`, exactly as written above).

Measured against the desktop CLR with five duplicate layouts (`enum P : sbyte`):

```
P1 a=-3 b=-2 c=-3 d=-2 e=-1 f=2 g=12 h=4    CLR: -3 -> "a", -2 -> "d"
P2 a=b=c=d=1                                 CLR:  1 -> "b"
P3 a=1 b=2 c=1 d=2                           CLR:  1 -> "a",  2 -> "b"
P4 a=5 b=4 c=5 d=4 e=3                       CLR:  5 -> "c",  4 -> "d"
P5 v0=0 v1=0 v2=1 v3=1                       CLR:  0 -> "v1", 1 -> "v2"
```

The algorithm above reproduces P1 `-2 -> d` (which was printing `b`) and the flags paths; on the
P1 `-3` case it answers "c" where the CLR answers "a" -- both are the second/first element of the
run at indices 0..1, so the shipped 4.8 mscorlib's order is not exactly the referencesource order.
`test-437` still differs on its third line for that reason, with the values recorded here rather
than a guess: `E.a` prints "c" here and "a" there.

## Reflection: the members a type has, not the ones a native method would have

`RuntimeType.GetMember`, `GetMembers`, `get_MemberType` and `get_Attributes` are InternalCall in the
reference -- there is no IL body to run, so the interpreter refused them ("has no body on the runtime
type chain"), and that single message accounted for 33 of the 139 REFFUSED corpus programs (the
largest single class). They are now intrinsics over the metadata the runtime already holds:

- `get_MemberType` answers TypeInfo (32) for a top-level type and NestedType (128) for a nested one.
  MEASURED against the desktop CLR, and deliberately not the union a reader might expect.
- `get_Attributes` answers the TypeDef flags word, as `MethodBase.Attributes` answers the MethodDef's.
- `GetMember(name[, flags])` / `GetMembers([flags])` build `MemberInfo[]` with methods first and then
  fields -- measured order from `GetMembers(Public|Instance|Static|DeclaredOnly)` on
  `class N1 { class Nested{} public int f; public void M(){} }`, which prints `M, .ctor, f`.

The refusals did not all become answers: they moved. `dtest-001` now runs far enough into
Microsoft.CSharp's binder to raise `IndexOutOfRangeException` inside it, `gtest-167` reaches
`castclass/isinst of an array to ''` (a TypeSpec this runtime still cannot name). They are differences
to work on rather than holes, which is the direction the corpus is supposed to move in.

## One process, many programs: the cache is not keyed by an address

`--batch` runs program after program in a single process. The TypeDef table cache is keyed by
`(buffer, length)`, and the next program's buffer can land at the same address with the same length
-- these fixture assemblies are a few kilobytes each. The stale table then answered questions about
the previous program, and the gate reported

```
DIFFER   enumunderlying.cs  line 1: CLR "6", interpreter "no Program.Main() in ...\build\cache\hosted-progs\enumunderlying.exe"
```

for a file that ran perfectly on its own, every time, in a full-suite run and never alone. The
generation is now bumped at the TOP of `run_one`, because the entry point is looked up before the VM
(which was what bumped it) exists. Suite: `programs=93 same=92 differ=0 refused=0`.

## get_MemberType / get_Attributes are inherited from MemberInfo

`Type.MemberType` does not resolve to `RuntimeType::get_MemberType` at the call site: the MemberRef
names `MemberInfo::get_MemberType`, which is ABSTRACT, so there is no body to run and the dispatch
walk reported `type '<Module>' has 0 methods`. The record's own kind is the answer, and it is
registered against the abstract declarations too:

- type token: TypeInfo (32) top-level, NestedType (128) nested -- measured, not the union;
- method record: Method (8), or Constructor (1) for `.ctor`/`.cctor`;
- field record: Field (4); property record: Property (16).

`get_Attributes` on a method record defers to the MethodDef flags reader, so the same intrinsic
answers for `MethodInfo` and for `Type`.

## "run failed" is not a reason

`dynamic d = 1; d + 2;` used to end in three words and nothing else: `REFUSED: run failed`. Every
layer that could return 0 without naming an obstacle was silent, so the message named the outermost
body and no cause. Each of those returns now says what stopped it, and the chain is what turned the
binder from a 30 s timeout into a list of work items:

```
run failed: the body of row 165 stopped at il_008D without a reason (ok=0, depth=5)   [before]
newobj: the type's static constructor could not run and nothing said why
the static constructor of type row 35 threw an exception (System.ArgumentNullException)
callvirt on a System.AppDomain receiver (token 0x0A00015D, kind 4):
    no intrinsic covers System.AppDomain::get_IsHomogenous/0
dispatch: 'CreateDelegate' with 1 argument(s) has no body ...                       [now]
```

Two real gaps came out of it and are fixed:

- `Type.GetMethod(name, bindingAttr, binder, types, modifiers)` -- the overload the C# binder itself
  calls -- had no intrinsic, so the call fell into mscorlib's managed wrapper and the binder's own
  type initializer died in `ArgumentNullException` before dispatching anything. Selection is still
  by NAME; that is stated in the table, not hidden.
- `AppDomain.IsHomogenous` / `IsFullyTrusted` are InternalCall properties the binder reads first.
  MEASURED on the desktop CLR for a plain .NET Framework 4 executable: both True -- one domain,
  fully trusted local assemblies -- which is this runtime's situation as well.

The next obstacle is `MethodInfo.CreateDelegate(Type)`, which is where this work stops for now.

`MethodInfo.CreateDelegate(Type)` now builds this runtime's delegate -- (target, method row, image),
the same object `ldftn` builds -- for a STATIC method, and refuses by name for an instance method,
because a method handle here records (row, image) and not the receiver it was taken from. The binder
asks for it on `get_IsDynamicallyInvokable`, so the next obstacle is the receiver a method handle
does not carry.

## ValueType.GetHashCode is an identity, not a function of the value

`gtest-iter-14` and `test-455` both print `346948956` on the CLR and a different number here. The
reference source says the answer is "the first non-static field's hashcode, or the type's hashcode
when there are no fields", so the hunt started there and ended in a measurement:

```
program A (structs A..H, each overriding GetHashCode to call base):
  A(1 int) = 346948956   B(2 int) = 1770249370   C(1 long) = -1101417512   D(1 double) = 321882902
  E(0 fld) = 346948956   F(3 int) = 1770249370   G(1 str) = -1101417512    H(1 st)    = 321882902
program B (the same shapes, renamed and declared in another order):
  ZzzzLongName(1 int) = 346948956   A(1 int) = 1770249370
```

The value does not follow the fields or the name; it follows the STRUCT'S DECLARATION SLOT, cycling
with period four (`E` repeats `A`, `F` repeats `B`, ...). It is the runtime's per-type identity, and
reproducing it would mean reproducing the desktop CLR's allocation order, not the program's meaning.
This runtime hashes the VALUE instead (seed from the type name, then the first non-null field, as
before), which is what a hash is for and what any other runtime does with the same freedom.

Those two programs are therefore a documented divergence rather than a defect, and they are the only
ones in the corpus whose answer is an identity instead of a value.

## An open instance delegate, and the twelve questions the binder asks a Type

`MethodInfo.CreateDelegate(Type)` on an INSTANCE method with a null first argument is an **open
instance delegate**: the delegate's signature carries the hidden `this` as its first parameter and
`Target` stays null (learn.microsoft.com, System.Delegate.CreateDelegate). WET marks it `ek 3` and
`Invoke` binds argument 0 as the receiver instead of prepending a target. The C# binder asks for
exactly this delegate -- `typeof(MemberInfo).GetMethod("get_IsDynamicallyInvokable",
NonPublic|Public|Instance).CreateDelegate(...)` -- so refusing it stopped `dynamic` at its first
instruction.

With the delegate running, the binder walks Type's shape questions one after another. Each answer
here comes from the TypeDef row or the runtime's value-type table, never from a name's appearance:

```
IsByRef / IsPointer   FALSE: a handle is a TypeDef row or an array marker; this runtime never
                      builds the byref or pointer TypeSpec handle the CLR answers True for
IsValueType           r2->isval[row]
IsInterface           0x0020    IsAbstract 0x0080    IsSealed 0x0100
IsPublic / IsNotPublic  visibility bits 0..2 of the flags word
IsPrimitive           isval, namespace System, name in the fourteen CorElementType names
Namespace             the TypeDef's namespace field; "" when it has none (the reference returns
                      "" for the global namespace, not null)
DeclaringType         NestedClass (0x29) enclosing row, or null for a top-level type
ReflectedType         the receiver
IsGenericParameter    FALSE: no TypeSpec this runtime builds is a `!0`/`!!0`
Array.Clone           a new array, same element kind/width/rank/dims, cells copied (shallow)
```

Nine refusals of the form `dispatch: 'get_X' with 0 argument(s) has no body ... type 'System.Object'
declares 0 method(s)` became answers in one pass. The next obstacle is `castclass` of an array of
references to another reference array (token 0x1B00007A): the array records its element kind, not the
element type, so the covariance question cannot be answered yet.

## What an object IS, as opposed to what it names

`castclass` is the instruction that turns a modelling choice into a wrong answer. Two of them were
wrong, and both were found by following the binder into mscorlib's own resource machinery:

- **A type handle is a `RuntimeType`.** MEASURED: `typeof(string).GetType().FullName` is
  `System.RuntimeType` on the desktop CLR. Ours answered the type the handle NAMES, so
  `resourceSource is RuntimeType` in `ResourceManager`'s constructor (referencesource,
  `resourcemanager.cs:426`) was false, and the constructor threw `ArgumentException` -- which the C#
  binder caught, turned into an error record, and then asked for a resource string to describe. The
  resource string needed a loader, the loader a `ResourceManager`, and that constructor threw again:
  `SetError -> SR.GetString -> SR.GetLoader -> ResourceManager..ctor -> ArgumentException` until the
  call-depth guard stopped it.
- **An assembly reference is a `RuntimeAssembly`.** MEASURED: `typeof(Z).Assembly.GetType().FullName`
  is `System.Reflection.RuntimeAssembly`. `SetAppXConfiguration` does
  `(RuntimeAssembly)_locationInfo.Assembly` and threw `InvalidCastException` while the object was
  modelled as the base `Assembly` row. RuntimeAssembly derives from Assembly, so every member still
  resolves; the subclass is the accurate row.
- **`castclass` on null succeeds.** ECMA-335 III.4.3. The null case was left as "does not fit", so
  `(RuntimeAssembly)Assembly.GetCallingAssembly()` -- null for a program with no caller -- raised a
  real `InvalidCastException`. Also fixed: `Array.Clone` must carry the ELEMENT IDENTITY, because the
  binder clones its argument array and then casts the clone to `CSharpArgumentInfo[]`.

`IsDynamicallyInvokable` is the other measured constant: **True for every MethodInfo** -- a method
declared in the test program itself, `int.ToString`, `string.Trim` -- and the property does not exist
on `Type` at all. mscorlib's own getter body answers false, which is why an open instance delegate
over it made the binder take the "not invokable" path and raise an error for `1 + 2`.

Where this stops: `Assembly.GetManifestResourceStream` -- an image's resource directory is not
mapped, so the refusal names the resource instead of recursing.

## The binder reached its own error path, and the reason is the next work item

With the identity rules fixed, `dynamic d = 1; d + 2;` runs deeper than ever and no longer refuses
anything: a traced run reports ZERO `[fail]` lines and still ends in
`call depth exceeded ... 11550 ResourceManager..ctor -> 11577 SetAppXConfiguration -> 17270
Assembly::op_Equality`. SetAppXConfiguration compares two assemblies, Assembly::op_Equality falls
through to `Object.Equals`, Assembly.Equals asks `this == (o as Assembly)` again -- the loop is
mscorlib's own, and it is only reachable because the BINDER decided it had an error to describe.

No refusal means no missing intrinsic: the binder is calling `SetError` because it could not bind
`1 + 2`. `Type.GetMethod(name, bindingAttr, binder, types, modifiers)` -- the intrinsic added earlier
in this chain -- selects by NAME and ignores `types` entirely, and that is written in the table's
comment rather than hidden. The C# binder asks for `op_Addition` by name and relies on the returned
MethodInfo being the one whose parameters are `(int, int)`. Returning the first name match is a wrong
answer, and the binder's error record is the correct response to it.

Next concrete step, therefore: parameter-type matching in the GetMethod family, so the MethodInfo the
binder receives is the one it asked for. Diagnostics added along the way and kept: `[fail]` prints
every refusal under WET_TRACE (a framework-caught refusal is otherwise invisible), `[raise]` prints
every constructed exception, and the depth guard names the last fourteen bodies entered.

## GetMethod now answers the overload that was asked for

`GetMethod(name, bindingAttr, binder, types, modifiers)` and its shorter forms carry a `Type[]`, and
the intrinsic ignored it: it returned the first method whose NAME matched. MEASURED difference:

```
typeof(string).GetMethod("Substring", new Type[]{typeof(int), typeof(int)})
  CLR      System.String Substring(Int32, Int32)
  before   the first Substring found -- refusing to bind was the binder's correct response
```

The array is read from whichever argument slot holds it (2 for `GetMethod(name, types)`, 3 or 4 for the
overloads with a Binder), each handle is turned into its full name, and a candidate must match the
parameter count AND every parameter name. `wet_sig_parse_method` prints a primitive parameter by its
IL name (`int32`), while a `Type` handle gives the framework name (`System.Int32`); `sig_name_norm` is
the table between them -- an identity, not a guess.

Two follow-on fixes, both measured:

- `MemberInfo.get_DeclaringType` / `MethodInfo.get_DeclaringType` (and the MethodBase spelling) had to
  be registered, not just `System.Type`: `m1.DeclaringType` is a callvirt whose STATIC type is
  MemberInfo, so the Type entry is never consulted and the call fell into dispatch, which read the
  method row as a TypeDef row and answered `ArraySortHelper`1` for `Substring`.
- A member handle's row is a MethodDef row. `owner_type_of_method` walks the TypeDef list to find the
  type whose method block contains it -- the same lookup `CreateDelegate` needs, now shared.

`GetMethod` answers exactly what the CLR answers for the probe above. The binder still ends in
mscorlib's own `Assembly.op_Equality` loop, so the bind error has another source; that is the next
thread to pull.

## 24 was a stack size wearing a recursion limit's name

`CALLMAX` was 24, and every deep-but-finite chain died at "call depth exceeded" -- the binder's
resource-string path alone is 30+ calls deep. Each interpreter frame is ~3 KB (64 evaluation slots,
32 locals, 32 arguments, 16 handlers, 8 finally records) and Windows gives a process a 1 MB stack, so
24 was simply what fit. The guard was not measuring recursion at all. The link line now asks for
16 MB (`-Wl,--stack,16777216`) and `CALLMAX` is 512: measured effect on the corpus, two programs
(`gtest-053`, `gtest-115`) went refused->same with no program moving the other way. The depth message
also names the last fourteen bodies entered, which is how the binder's chain became readable.

## An array fits an array type by ELEMENT IDENTITY, not by row number

`(T[])o.Clone()` casts against a TypeSpec -- SZARRAY !0 -- which names no row, and the interpreter
compared the array's recorded element token with the token the binding decoded to. Those are different
spellings of the same type by construction: a binding decodes to a primitive element code
(`0xFF00000D` for double) while an array built by `newarr [mscorlib]System.Double` records the
program's TypeRef (`0x01000006`). The comparison said "not equal", and a real
`InvalidCastException` came out of a cast that fits. `elem_same` answers the actual question -- same
name, or same primitive identity when one side is a binding -- and `gtest-421` (a generic array clone)
is same.

Next: `MethodInfo.GetGenericArguments` and `GetGenericParameterConstraints`. Ten corpus programs stop
at `dispatch: 'GetGenericArguments' ... type 'B`2' declares 0 method(s)`, because the intrinsic is
registered for `System.Type` only, and the call site is `MethodInfo`. Answering it needs Type objects
for generic PARAMETERS -- a (owner, index) pair this runtime has no representation for yet -- plus the
GenericParamConstraint table, so the work is a representation decision rather than a lookup.

## A generic parameter is a row in a table, and that is all a Type object needs

`m.GetGenericArguments()` on the MethodInfo of `Foo<U>` answers the parameter U -- which has no
TypeDef row at all, so the handle cannot be a row. Measured identity: the GenericParam ROW (and its
image), carried in the same two fields an array uses for its element token, for the same reason.
`etok`/`eimg` are "a row in a table that belongs to an image", not "an array's element".

Two metadata readers were added for it: `wet_netmeta_generic_params(buf, len, kind, owner_row, ...)`
with kind 0 = TypeDef and 1 = MethodDef (the owner is a TypeOrMethodDef coded index -- ONE tag bit,
so the row is `own >> 1`), sorted by Number because row order is one compiler's accident; and
`wet_netmeta_generic_constraints`, whose owner is a plain GenericParam row index and whose value is a
TypeDefOrRef coded index (two tag bits). `GetGenericParameterConstraints` then resolves each
constraint through the same `iface_target` an interface list uses.

Registered on `MethodInfo`/`MethodBase` as well as `Type`: the call site's STATIC type picks the
intrinsic, and ten corpus programs were stopping at `dispatch: 'GetGenericArguments' ... type 'B`2'
declares 0 method(s)` because the MethodInfo record's MethodDef row was being read as a TypeDef row.
Corpus after: 398 same, 7 differ, 140 refused -- `dtest-055` and `gtest-564` are same.

## The intrinsic table's third column is `nargs`, and a wrong entry fails SILENTLY

`MethodBase.GetMethodFromHandle` was registered as `(0, 1, ...)`: nargs 0, hasthis 1. The reference
source says `GetMethodFromHandle(RuntimeMethodHandle)` -- ONE declared parameter, static -- so the
entry could never match, and every attempt fell through to mscorlib's own IL, which calls
`RuntimeMethodHandle.IsNullHandle` and `RuntimeType.GetMethodBase`. Nothing refused; the wrong
registration simply made the intrinsic invisible. The table columns are
`type, method, nargs, hasthis, fn, replace_il`, `nargs` is the DECLARED parameter count, and
`replace_il = 1` is required for any method that HAS IL, because an intrinsic otherwise only claims a
body it can see is missing.

## What the expression-tree builder actually asks, measured one refusal at a time

`Expression<Func<int>>` is built by emitting calls into `System.Linq.Expressions`, and the chain of
bodies it needs is long. Each step below was the FIRST refusal after the previous one was answered,
so the list is the measured order, not a guess at the shape:

1. `ldtoken` of a **MemberRef** (0x0A) -- the handle is the MethodDef row marked 0xFD, resolved
   through the same `resolve_call` a call uses.
2. `is ConstructorInfo` on that handle -- a `.ctor`/`.cctor` row is a ConstructorInfo and NOT a
   MethodInfo; the member-object rule had one name list for every method handle.
3. `Type.IsGenericTypeDefinition` -- `token_type_info` already counts the TypeDef's GenericParam rows
   and `pri` says whether an instantiation is attached, so the answer is those two.
4. `RuntimeTypeHandle.ContainsGenericVariables(handle)` -- the RuntimeType method delegates to the
   HANDLE's static, so the intrinsic belongs on `System.RuntimeTypeHandle`, and the argument is a
   handle one level down inside a one-slot struct.
5. `GetHashCode` on a `RuntimeTypeHandle` value -- still refused; this is where the chain stands.

Corpus: 399 same, 9 differ, 137 refused (was 398/7/140). Two programs moved REFUSED->DIFFER
(`gtest-039`, `gtest-261`) and one REFUSED->same (`gtest-065`); no program moved backwards. A
REFUSED->DIFFER move counts as progress here by the standing policy -- a value the CLR and this
runtime both compute, disagreeing on a number, is nearer the goal than a refusal.

## A `constrained.` token's image is the CALLER's, and getting it wrong was invisible in the counts

`constrained. H callvirt object::GetHashCode` on a program's own struct searched the CALLEE's image
for the caller's row: `cximg0` fell back to `c.img` (mscorlib) whenever the constrained token was a
plain 0x02 TypeDef, so row 3 meant `EmptyArray`1` instead of the program's `H`. The lookup missed,
dispatch walked to `Object::GetHashCode`, and the struct's OWN override -- the whole reason the
prefix exists -- was never called. The value that came out was a number, not a refusal:
`h.GetHashCode()` and `typeof(int).GetHashCode()` disagreed where the CLR makes them identical,
because a `RuntimeTypeHandle` is one reference field and its hash is the referent's.

Rule applied: a 0x02 token is a TypeDef of the image whose IL is RUNNING -- one image's rows are
never spelled in another image's IL -- so `crow_img_early = vm->cur` for that form.

Measured effect on the corpus: **none** (399 same / 9 differ / 137 refused, every program unchanged).
That is the point worth recording: a wrong-image dispatch produced plausible numbers on every test
that exercises it, and only a probe (`struct H { public object m; override GetHashCode() => m.GetHashCode(); }`
compared with `typeof(int).GetHashCode()`) made it visible.

## Member handles answer the object protocol by IDENTITY

`o.GetHashCode()` on a method/field/parameter handle popped into the object-wide intrinsic, which
asks "does the receiver's type declare its own GetHashCode" and then dispatches on `type_row` -- but
for a handle that row is a **MethodDef or FieldDef row**, and those numbers mean different types in
different tables (mscorlib row 14288 is a constructor, not a type). `RuntimeMethodHandle.GetHashCode`
forwards to exactly this call, so every dictionary keyed by a method handle landed here. Handles
(ek 0xFB/0xFC/0xFD/0xFE) now answer with the identity hash the rest of the runtime uses -- the same
`(pointer >> 4)` scheme `RuntimeHelpers.GetHashCode` uses -- before any dispatch is attempted.

## Small natives the expression-tree builder needs, in the order it needed them

`IsGenericTypeDefinition`, `ContainsGenericVariables` (on the Type AND on the `RuntimeTypeHandle`
static it delegates to), `MethodInfo.IsStatic` (MethodAttributes 0x0010), `IsGenericMethod`,
`ContainsGenericParameters` on a method, and `ValueType.GetHashCode` for `base.GetHashCode()` inside a
struct -- which is a DIRECT call to a native with no IL, so it had no answer at all until it was
registered. `ldobj` on a value that is already a WOBJ_VAL (a struct passed as a reference, which is
how `ldarg.0` inside a struct method arrives) is a copy, not a refusal.

The chain now stops at `ParameterInfo.get_ParameterType` on a parameter handle -- next step.

## Parameter rows carry no type; the MethodDef's signature does

`ParameterInfo.ParameterType` had no answer because a Param row (II.22.33: Flags, Sequence, Name) is
just a name and a position -- the TYPE lives in the owning method's signature. Param rows also carry
no owner: `MethodDef.ParamList` names the FIRST row of the method's block, so the row is traced back
to the method that covers it and its own `Sequence` picks the signature entry. The answer is a Type
handle built from the resolved name, and the IL spelling keeps its element prefix
(`class System.Object`, `valuetype System.Int32`) which is the signature's grammar, not part of the
name.

## Natives the resource manager reaches, and one that had to keep refusing

`ManifestBasedResourceGroveler.GetNeutralResourcesLanguageAttribute(Assembly, out CultureInfo, out
UltimateResourceFallbackLocation)` is the InternalCall behind the same-named Assembly property. For
an assembly that declares no `NeutralResourcesLanguageAttribute` the reference answer is exact and
cheap: null language, null culture, `UltimateResourceFallbackLocation.MainAssembly` (0). It scans
the manifest's CustomAttribute rows (parent tag 14, row 1) for the constructor's declaring type
NAME, deliberately without building any attribute instance -- an unrelated attribute may carry an
argument shape the CA decoder cannot read (a `string[]` is element type 0x11), and that must not
turn into a refusal. If the attribute IS declared, the answer needs a `CultureInfo` and the
attribute's fallback argument, so it still refuses, with that reason written down.

Also added on the way: `RuntimeType.IsEquivalentTo` (SSCLI's `IsTypeEquivalent` compares COM
identities, and this runtime has none, so equivalence here is identity of row, image and
instantiation), and `MethodInfo.IsStatic` straight from MethodAttributes 0x0010.

Corpus after all of it: **545 / 399 same / 9 differ / 137 refused**, unchanged program for program --
these were wrong-value and missing-native fixes the corpus does not reach yet.

## Every string over 64 characters was being silently truncated

`mk_str_u8` -- the one function that turns a UTF-8 C string into a managed `string` -- decoded into a
64-unit STACK BUFFER:

```c
int64_t u[64];
int n = u8_units(s, u, 64);
*out = mk_str(vm, rt, u, n);
```

Nothing anywhere checked `n` against the real length, so a longer string came back as its first 64
characters with no error. `typeof(Uri).Assembly.FullName` printed

    System, Version=4.0.0.0, Culture=neutral, PublicKeyToken=b77a5c5

-- exactly 64 characters, the PublicKeyToken cut in half. Every format result, every reflection name,
every exception message longer than 64 characters was wrong the same way, and the corpus never said
so because a wrong string still *looks* like a string. The replacement counts the code units first
and builds the object to fit; the same four calls now print byte-identical text to the desktop
runtime:

    mscorlib, Version=4.0.0.0, Culture=neutral, PublicKeyToken=b77a5c561934e089
    System,   Version=4.0.0.0, Culture=neutral, PublicKeyToken=b77a5c561934e089
    zzn,      Version=0.0.0.0, Culture=neutral, PublicKeyToken=null

## Assembly.FullName needs SHA-1, so SHA-1 is here

The display name is built from the manifest's Assembly row (II.22.2) -- name, the four version
numbers, the culture string -- plus `PublicKeyToken`, which is the LAST EIGHT BYTES of
`SHA1(PublicKey)` reversed, in lowercase hex. Printing `null` for a strong-named assembly would be a
wrong value, so FIPS 180-1 is implemented in `wet_netmeta.c` (about sixty lines) rather than guessed
at. It is checked against a value nobody here computed: mscorlib's `b77a5c561934e089`.

One more image error fell out of this. An Assembly object's own type row is `RuntimeAssembly`'s, in
mscorlib; the assembly it REPRESENTS is `pri`. Reading the manifest through `img` asked mscorlib
about mscorlib's attributes for every assembly in the process -- the same shape of mistake as the
`constrained.` token above, in a different field.

Also landed: `ValueType.GetHashCode` (a `base.GetHashCode()` inside a struct is a DIRECT call to a
native), `ParameterInfo.ParameterType`, `ParameterInfo`-row tracing through `MethodDef.ParamList`,
and the manifest scan for `NeutralResourcesLanguageAttribute`, which now refuses by NAME and
language when the attribute is declared -- because answering TRUE makes mscorlib construct
`new CultureInfo("en-US")`, and named cultures are the next real feature, not something to fake.
`GetCultureInfo` returns null for any culture this runtime does not model, and mscorlib's own
`ArgumentException` then says so.

Corpus after this batch: **545 / 399 same / 9 differ / 137 refused**, unchanged program for program.

## Named cultures come from the OS, by name

Every separator, currency symbol and name order this runtime formatted with was read from
`GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, ...)` -- the HOST's culture, unconditionally. So
`new CultureInfo("de-DE")` formatted with American decimals, and `CultureInfo.GetCultureInfo("en-US")`
was not modelled at all: mscorlib's own body ran and asked `nativeInitCultureData`, which does not
exist here.

`GetLocaleInfoEx` takes a locale NAME, so the data for any culture the machine knows is one argument
away from the data for the host's: a file-scope cursor (`g_locname`) selects which locale
`loc_str`/`loc_int`/`loc_groups` read, and `wet_culture_from_name()` verifies the name with
`GetLocaleInfoEx(name, LOCALE_SNAME)` before reading it. A name the OS does not know answers 0 -- no
culture is invented, and `GetCultureInfo` says so by name ("the OS has no culture data for 'xx-XX'").

A `CultureInfo` object here is a host object: slot 0 is the culture NAME (empty = invariant, the
convention the invariant object already used), slot 1 when present is 1 + an index into a small table
of cultures read from the OS. `culture_of_recv` prefers slot 1, so a German `CultureInfo` now
formats with German separators even on this en-US machine.

## Two mistakes the intrinsic table made, both the same shape

**`CultureInfo` has two public `GetCultureInfo` overloads** -- `(string)` and `(int culture)` (an
LCID). The intrinsic table keys on (type, name, nparams), and both have nparams=1, so the name
overload's registration silently caught the LCID call too, and the first thing it saw was an
`ILV_I4` where it expected a string. The branch is now on the argument's KIND: an integer is resolved
to a locale name by the OS (`GetLocaleInfoA(lcid, LOCALE_SNAME)`, LCID 0x7F = invariant), and the
rest of the path is shared, because an LCID and a name are two ways to ask for the same table.

**An intrinsic registered for a method that HAS IL is not used** unless its `replace_il` flag is set:
`resolve_call` only takes the intrinsic when `!m.rva || g_intrin[i].replace_il`. Registering
`CultureInfo.GetCultureInfo` with `replace_il = 0` meant the intrinsic was found, traced
(`-> intrinsic 99 (replace=0)`) and then ignored while mscorlib's body ran and threw. The trace was
the only thing that said so; the gate saw a plain refusal.

## A string and a char[] are the same units to an encoder

`Encoding.GetBytes` has a five-argument segment overload for each source type --
`(char[], int, int, byte[], int)` and `(string, int, int, byte[], int)`. The culture-name parser
reached the STRING one, and the first implementation refused with "the char[] argument is not an
array" while looking at a `WOBJ_STR`. Both are a run of UTF-16 code units in and bytes out; the unit
loop is the same, so the source is accepted as either. `GetString(byte[], int, int)` and
`String.ToCharArray()` landed with it (the `ToCharArray` result carries element marker 0x03 so
`as char[]` and `.Length` work on it).

A range past either array is a refusal, not a clamp: the reference throws
`ArgumentOutOfRangeException`, and clamping would be the silent wrong answer.

## The ETW natives say no, and the OS writes the error text

`EventSource` registration ends at `ManifestEtw.EventRegister` -- an InternalCall. Nothing here can
attach an ETW session, so a provider genuinely cannot be registered: the intrinsic answers
`ERROR_NOT_SUPPORTED` (50) and clears the registration handle, which is the truthful state rather
than a fake success followed by events written nowhere. `EventUnregister` answers 0, because
unregistering what was never registered is a no-op.

`Win32Native::FormatMessage` is the one native here that CAN be answered exactly, because the OS
holds the answer: the intrinsic calls kernel32's `FormatMessageW` with the caller's own flags,
message id and language id, writes the returned code units into the `StringBuilder` (the backing
array grows if the message is longer than the builder) and answers the character count. When the OS
has no text for that id the answer is 0 and mscorlib reports "Unknown error", exactly as the desktop
runtime does.

Gate after this batch: suite 92/92 same, corpus **545 / 399 same / 9 differ / 137 refused** --
unchanged program for program. `gtest-etree-05` advanced from the neutral-language native through
`GetCultureInfo` -> `ToCharArray` -> `Encoding.GetBytes` -> `EventRegister` -> `FormatMessage` and now
stops at `Buffer.__Memmove: 52 elements at 1/1 do not fit (dest 133, src 52)` -- a bounds check in
this interpreter, not a missing feature.

## `&s.m_firstChar` was one element into the string

`ldflda` computed a field's address as `&obj->v[slot]`, and a String's `m_firstChar` is slot 1 in the
declared field list (`m_stringLength` is slot 0). But a string in this runtime IS its code units:
`v[0]` is the first character, `n` is the length, and there are no other slots. So `&s.m_firstChar`
landed on the SECOND character, and `String.FillStringChecked` -- the copy inside `String.Concat`
that does `wstrcpy(&dest.m_firstChar + destPos, &src.m_firstChar, src.Length)` -- then copied
`src.Length` units starting one unit late, i.e. one past the end of every string it concatenated:

    Buffer.__Memmove: 52 elements at 1/1 do not fit (dest 133, src 52)

`m_firstChar` now means `v[0]`, decided by the FIELD's own name looked up in the image that DECLARES
it (a token row is a different field in a different image -- the first version matched another
field by accident and handed out an address into the wrong object). `ldflda m_stringLength` refuses,
because a string's length is the object's count and no cell can carry its address.

This is the same class of mistake as the `constrained.` token: a row number is only meaningful
inside its own image, and a "field" of a modelled built-in may not have a slot at all.

## A 32-entry table that was never emptied, and the corpus that ran a chunk per process

`parse_geninst` records every constructed generic type it meets (a tokenless type needs a name the
rest of the runtime can compare) in a file-scope array: `g_grec[GRECMAX]`, `#define GRECMAX 32`,
appended to and never deduplicated or cleared. One program never fills it. The gate runs the corpus
in six chunks and runs each CHUNK IN ONE PROCESS, so the thirty-third distinct constructed type in
a chunk answered

    generic method instantiation names an argument this interpreter does not model

for a program that runs perfectly on its own -- `gtest-lambda-25`, whose `3` was three same-to-refused
regressions away from the string fix above. A record is pure data `(klass, kimg, args)`, so the table
now DEDUPLICATES on insert (a repeated instantiation reuses its record) and is cleared when a new
image arrives, exactly like the other pointer-keyed caches in `wet_ilvm_add_image`. Corpus:
**402 same** (was 399), 9 differ, 134 refused.

## The last few natives `CultureData` needs, each from the OS

- `CultureData::nativeInitCultureData(CultureData)` -- the managed constructor hands its freshly
  built object to the native so the OS can fill it. In the reference the invariant instance uses
  this call for exactly one bit (`bWin32Installed`: "for versions <= Vista we set this to false, for
  Windows 7 the flag is true"); everything else is written by the managed code around the call. The
  intrinsic writes that one field, found by NAME in the receiver's own TypeDef -- and the field
  search had to look past 64 entries: CultureData declares 233.
- `CultureInfo::InternalGetDefaultLocaleName(StringHandleOnStack)` -- the argument is the JIT's
  string-handle wrapper. `JitHelpers.GetStringHandleOnStack` builds a struct around a `ref string`
  so the GC can rewrite the reference during a stack walk; nothing relocates here, so the handle IS
  the address and the native writes the caller's local directly. The handle is not always argument
  0: `GetDefaultLocaleName` leaves its own argument on the stack first.
- `CultureInfo::InternalGetSystemDefaultUILanguage()` -- one kernel32 call
  (`GetSystemDefaultUILanguage`), answering the LCID the OS reports.
- `Assembly.GetExecutingAssembly()`, `System.Diagnostics.Debugger::Log` (a no-op precisely because
  `IsAttached` is false), `ManifestEtw.EventRegister` (see above), `FormatMessage`.

`gtest-etree-05` now stops at `RuntimeAssembly::GetResource` -- the embedded-resource directory,
which this runtime does not map. That is a subsystem, not a native.

## An image carries several .resources streams, and the table says where

`wet_netmeta_resource_string` parsed "the" resources blob -- the one the CLI header's Resources
directory points at. mscorlib gets away with it (its `mscorlib.resources` sits at offset 0), but
System.Core carries **three**: `System.Core.resources`, `System.Linq.resources`,
`System.Linq.Expressions.resources`, at offsets 0x0, 0xA718 and 0xD4D8. A key that lives in the
third answered "the stream could not be read". The ManifestResource table (II.22.24) names each
stream and gives its offset, and `tools/resdump` prints it against the directory, so the mapping is
measured rather than assumed:

    row 6 'mscorlib.resources' offset=0x0 flags=0x1 impl=embedded len@off=353031 first=[CE CA EF BE]

An embedded resource is `[int32 length][payload]` at `directory_offset + row.Offset`; a row whose
Implementation is a File/AssemblyRef/ExportedType coded index is NOT in this image at all (mscorlib's
`normidna.nlp` and four siblings are like that), and the lookup skips it by name.

## `MainAssembly`'s slot came from the wrong image's field table

`ResourceManager.GetString` is answered from this image's `.resources` through the same parser
(`ResourceManager.MainAssembly` is a FIELD in the reference source: `protected Assembly MainAssembly;`).
Reading it by name needs three things that were all wrong at once:

- the field tables belong to the image being READ, not the caller's. `field_slot` consulted the
  caller's table, so row 4667 -- `MainAssembly` in mscorlib -- resolved to slot 2 of that table's
  own type, which is `_resourceSets`; the object read from slot 2 has `pri == 0`, so the lookup
  searched the PROGRAM image for a resource and blamed its (absent) stream.
- `field_slot` is `base_slots(declaring type) + fslot`, so it needs `rt` to be the runtime of the
  image whose row numbers are being read: after `img_switch`, `rt = rt_for(vm, vm->cur)`.
- an Assembly object's `pri` is the image it REPRESENTS while `img` is where its type row lives.

A culture argument is answered from the main assembly only when that culture is the host's own or
neutral; any other culture needs a satellite assembly (`<culture>/<name>.resources.dll`), which this
runtime never loads, so it is refused BY NAME rather than quietly answering the neutral string.

## Two more holes found on the way through

- `type_row_by_fullname` split only at '.', so a type in the GLOBAL namespace could never be found:
  `get_ParameterType` answered "not a type any loaded image declares" while holding the exact name
  `Foo` of the program's own class. An empty namespace is tried first now.
- `ldtoken method` (ECMA-335 III.4.19) pushes a RuntimeMethodHandle, and what it must be is decided
  by its consumer: `MethodBase.GetMethodFromHandle`, implemented here as the identity on
  (row, image). The handle is therefore the same object shape `MethodInfo` uses. Expression trees
  are built from nothing else.
- `net_parse(buf, len, img, NULL)` segfaulted: it wrote the reason string through an optional
  pointer. The interpreter always parses with a real buffer, so the FIRST parse of an image -- which
  is what a tool does -- was the one that crashed.

## Constructors are methods named `.ctor`, and the unhandled exception now says which one

`Type.GetConstructor` reached `RuntimeType.get_Cache` and refused on `ldflda m_cache`: mscorlib answers
constructors through `RuntimeTypeCache`/`MemberInfoCache`, a mscorlib-internal cache that exists to
avoid walking metadata. This runtime walks metadata anyway, and it already answers `GetMethod` by
name and parameter types, so `GetConstructorImpl` is that lookup with the name `.ctor`.

The arity was MEASURED, not read from the documentation: `System.Type::GetConstructorImpl` takes
**5** parameters and is declared on `Type` (not `RuntimeType`), so a 6-parameter registration matched
nothing and mscorlib's own body ran -- which is exactly where `get_Cache` came from. A registration
key is `(declaring type, name, nparams)`, and all three parts have to come from the trace.

`ldflda`'s refusal now names everything that decides it:

    ldflda outside the object's field slots: field 1615 'm_cache' (slot 2) on an object of type 2
    '<>f__AnonymousType0`1' (kind 4) that carries 0 slot(s); cur=1 o.img=0 field_decl=System.RuntimeType

which is how the receiver was identified as a TYPE object (its `type_row` names the type it
represents, its `img` is where that row lives) being addressed as a `RuntimeType` instance.

`runmain` prints the exception's message and the frames it escaped through under `WET_TRACE`; the
type name alone cannot say which of `ArgumentException`'s raises this was.

## Kernel events, and the wait that cannot be answered

`WaitHandle` keeps an OS handle and asks the OS to wait on it (`InternalWaitOne` -> `WaitOneNative` ->
`WaitForSingleObjectEx`; WAIT_OBJECT_0 is 0, WAIT_TIMEOUT is 0x102). The other end of that seam was
measured before it was coded: this mscorlib's `Win32Native.CreateEvent` returns a
**SafeWaitHandle** -- its signature says `class type#33`, and row 33 is
`Microsoft.Win32.SafeHandles.SafeWaitHandle` -- not an IntPtr, so answering an integer was a wrong
value of the right sign. `CreateEvent` now builds a real SafeWaitHandle object (slots from
`base_slots + ninst`, `handle` found by NAME in `SafeHandle`, which is where it is declared:
SafeWaitHandle's own field range is empty), and `IsInvalid`/`IsClosed`/`DangerousGetHandle` read it.

A manual/auto-reset event with a signalled bit is all the OS object needs here, because the IL
itself signals them (`mre.Set()` runs before `mre.WaitOne()` when continuations run inline), and an
auto-reset event consumes its signal on a successful wait.

What is NOT modelled is a wait that depends on another thread. `WaitForSingleObject` on an event
that is not signalled with a non-zero timeout REFUSES and says why: returning WAIT_TIMEOUT after a
fabricated 3000 ms would be a plausible wrong value, since the desktop would be released when the
deferred work runs. A zero timeout is exact (no wait, not signalled) and answers WAIT_TIMEOUT.

Five `test-async-*` programs now stop exactly there. That is the true frontier: they `Thread.Start`/
`ThreadPool` their continuations, and this interpreter runs one thread.

`Type.GetConstructors()` is the same walk in the plural -- the method list filtered to `.ctor`, with
the array typed as `ConstructorInfo[]`. Two programs that had been reaching
`RuntimeType.get_Cache` from `GetConstructors` run clean; corpus **404 same** (was 402), 9 differ,
132 refused.

## A method handle's `type_row` is a MethodDef row, not a type row

`callvirt get_IsFamily` on a `MethodInfo` dispatched on `ro->type_row`, which for a method handle is
the **MethodDef** row; that number was then read as a TypeDef row and answered `<Module>` — hence
"has no body on the runtime type chain; type '<Module>' declares 0 method(s)". A type token already
had its mapping (ek 0xFF -> `System.RuntimeType`); a method handle needs the same one level up:
ek 0xFD -> `System.Reflection.RuntimeMethodInfo`, and `RuntimeConstructorInfo` when the row's name is
`.ctor`/`.cctor`, because `MethodBase`'s own members (IsFamily, Attributes) live there.

`recv_runtime_type` now holds that mapping for every dispatch site (the `call` path and the
`callvirt` path each had their own copy of the ek 0xFF case), and it covers a PARAMETER handle
(ek 0xFC) too: its `type_row` is a Param row, which as a TypeDef row is `<Module>` -- the reason
`p.Attributes` refused. `ParameterInfo.Attributes` is then answered from the Param row's Flags
column, which IS `ParameterAttributes` (In 1, Out 2, Optional 0x10, HasDefault 0x1000), the same
way `get_Name`/`get_Position` already answer from that row.

One measurement worth keeping: when the helper moved to the `call` site it was initialised with
`drimg = dimg` instead of `drimg = ro->img`, and four suite programs (`collections2`, `dict`,
`everyday`, `generics`) turned SAME->REFUSED with `'get_Current' ... type '?'` -- a mscorlib row
number paired with the program's image. The suite caught it because the suite is small and every
program in it is a gate; that is what the suite is for.

Corpus **406 same** (was 404), 9 differ, 130 refused; suite back to 92/92.

## Properties: three tables, not a cache

`GetProperties`/`GetProperty` refused at `RuntimeType.get_Cache`, and the reason was structural: this
runtime had no reader for the three tables that MAKE a property (II.22.34). A property is not a
method and not a field -- the metadata says so with

* **PropertyMap 0x15** -- `Parent` (TypeDef), `PropertyList` (first Property row of a contiguous
  run; the run ends at the next map row's `PropertyList` or the last Property row),
* **Property 0x17** -- `Flags` (PropertyAttributes), `Name` (string heap), `Type` (a **PropertySig**
  blob),
* **MethodSemantics 0x18** -- `Semantics` (Setter 0x0001, Getter 0x0002, Other 0x0004), `Method`,
  `Association` (a HasSemantics coded index whose ODD tag is Property).

`PropertySig` is the one signature in II.23.2 that puts the TYPE before the index parameters
(`[callconv][ParamCount][Type][params...]`), so the property's type is read by skipping the
call-convention byte, consuming the compressed count, and then running the ordinary Type grammar --
which is why `int32` and `string` come out of `get_PropertyType` exactly as the C# declares them.
`wet_netmeta_props_of_type` walks the run and one pass of MethodSemantics assigns get_/set_ to it;
`wet_netmeta_prop_at` does the same for a single row, which is all a PropertyInfo handle stores.

The handle is ek 0xFC's sibling, **0xFE** (PropertyInfo was already the MemberTypes mapping for
`0xFE`), and `recv_runtime_type` maps it to `RuntimePropertyInfo`. Two measurement traps:

* `MemberInfo::get_Name`'s intrinsic is what dispatch finds FIRST for a property handle (MemberInfo
  is the declaration every member object inherits), and it answered "not a type token from GetType"
  -- it now forwards ek 0xFE to the Property table, the same way it already forwarded ek 0xFC to
  Param.
* a property handle needs the field slots `RuntimePropertyInfo` declares, and that type lives in
  **mscorlib**, not in the image that owns the Property row: looking it up in the type's own image
  (the program's) read a program type's field count instead, so the handle was built with one slot
  and `ldfld slot 8` refused. The lookup now takes the image the name lookup says OWNS the row.

Measured end-to-end with a purpose-built program: `GetProperties()` on a two-property class answers
`count=2`, `Foo int32 read=True write=True`, `Bar string read=True write=False`, and
`GetProperty("Bar").GetSetMethod()` answers null while `GetGetMethod()` does not.

Corpus stays **406 same** / 9 differ / 130 refused: the programs that were blocked on `get_Cache`
now stop one level deeper (`test-397` reaches an NRE inside RuntimePropertyInfo's own IL, which
addresses fields this model leaves null; `gtest-etree-27` reaches `ArgumentException` from the
expression-tree binder). That is progress of the measured kind -- the wall moved -- and the next
step is to populate those fields (m_reflectedType, m_name, the metadata token) at handle creation
instead of letting mscorlib's IL read zeros.

### A handle whose fields are null is a wrong answer, not a refusal

`RuntimePropertyInfo`'s own members do not go through the intrinsics: `GetRuntimeModule`,
`DeclaringType`, `Equals` and `ToString` read the object's FIELDS. A handle built with slots but no
values therefore produced a `NullReferenceException` in mscorlib's IL (test-397) -- a wrong answer
rather than the refusal the rules prefer. The fields are now filled at creation, by NAME, from the
Property row that already answered the intrinsics: `m_token` (0x17000000 | row), `m_name`,
`m_flags`, `m_declaringType` (a type token for the OWNER TypeDef), `m_getterMethod`,
`m_setterMethod` (method handles). The reference layout that decided the names:
`private int m_token; private string m_name; private PropertyAttributes m_flags;
private RuntimeTypeCache m_reflectedTypeCache; private RuntimeMethodInfo m_getterMethod/setterMethod;
private MethodInfo[] m_otherMethod; private RuntimeType m_declaringType; ...`

`m_reflectedTypeCache`/`m_parameters`/`m_signature` stay null: the first is mscorlib's own memo, and
the other two are answered by the intrinsics. `test-397` now stops at
`method row 4571 (GetModule) has no body: it is abstract or native (InternalCall)` -- a named gap
(module objects), not a null dereference.

## WriteFile is the real call, and a pinned pointer is not an array

Console reaches stdout through `WriteFile`, and the measured signature (mscorlib row 82) is
`int WriteFile(SafeFileHandle, byte[], int, int&, IntPtr)` -- five parameters, int32 return.
`GetStdHandle` already returns the **real** OS handle, so the honest implementation is the real
call: the bytes go to the file and the API's own FALSE comes back when the handle is not writable.
Nothing about it is simulated, which is why it can be implemented without inventing anything.

What it then met is the interesting part, and it is MEASURED rather than assumed:

    WriteFile: the buffer is not an array ... (arg kind=5 ek=0x00 i=... obj=no cellkind=1)

kind 5 is `ILV_ADDR` and cellkind 1 is `ILV_I4`: mscorlib's `__ConsoleStream` writes through
`fixed (byte* p = bytes)`, and the address this runtime produces designates an **element**, not the
array object. Recovering the owner by stepping back `offsetof(wobj, v)` and checking the candidate
is in the runtime's heap did NOT find it, so the address is not `&arr->v[0]` of a heap array --
that is the next thing to look at (`ldelema`/pin), not something to paper over with a guess.

Three programs (`test-358`, `test-partial-31`, `test-xml-027`) stop at that named refusal. Corpus
406/9/130, suite 92/92.

### The pinned pointer already was what WriteFile needed

The previous section stopped because a pinned `byte*` could not be traced back to its array. The
answer was in this file: `addr_of` makes a managed pointer **the address of the `wet_ilv` cell that
holds the value**, so a pointer to `bytes[0]` is already a `wet_ilv*` laid out exactly like
`arr->v`. Attempts to recover the OWNING object (step back `offsetof(wobj, v)`, scan every image's
heap, accept an interior element) all found nothing -- measured: the arg arrives as `ILV_ADDR` with
`cellkind=1`, and that cell's value was `65`, the letter `A` the program had written. The pointer was
valid the whole time; only the search for an owner was wrong.

So `WriteFile` reads its `nNumberOfBytesToWrite` elements **through the pointer**:

    base = cell_of(&a[1]);                     /* the pinned address IS a wet_ilv*, by addr_of */
    if (array) base = &arr->v[pin_off];
    tmp[i] = (unsigned char)(base[i].i & 0xFF);

with the real OS handle from `GetStdHandle`, so Console output is the program's own bytes.

`GetConsoleOutputCP` (row 158) is answered by the OS for the same reason: the console writer asks it
before choosing an encoding, and inventing a code page would change the bytes it writes.

## A tool that answered the wrong question

`ildump '#field' <row>` fell through to the METHOD walk and printed "no field with row 13682" for a
field that exists. That wrong measurement became a wrong hypothesis: the field was believed to come
from the wrong image, and a defensive image check was written for a case that does not occur. The
field branch now asks each type whose `fields_first..fields_last` range CONTAINS the row:

    Field row=13682 owner='bucket' name='key'
    Field row=4667  owner='System.Resources.ResourceManager' name='MainAssembly'

The second line independently confirms the slot arithmetic that had answered `MainAssembly` -> slot 2
from the field table, which was the open question when ResourceManager.GetString refused.

So the console path's failure is now precisely named: `Hashtable.get_Item` at il_0078 loads
`bucket::key` from a NULL reference. `bucket` is a STRUCT, so the CLR cannot see a null there -- a
struct array element always has storage. Making the load substitute a zeroed struct moved the
program straight to `castclass of a non-reference value`, which is a WRONG VALUE wearing a
different coat, so that patch was reverted: the defect is where the element was PRODUCED, not where
it is read, and the next step is that array element path (a `bucket[]` load answering a null
reference instead of the stored struct).

### `bucket` is a struct, and what the console path actually answered

referencesource (`mscorlib/system/collections/hashtable.cs`) settles it:

    private struct bucket { public Object key; public Object val; public int hash_coll; }
    private bucket[] buckets;

Fields are contiguous: 13682 `key` (slot 0), 13683 `val`, 13684 `hash_coll`, owner type row 2999
(`flags=0x10010B` = NestedPrivate|SequentialLayout|Sealed|BeforeFieldInit -- a struct). So a null
`bucket` cannot exist in the CLR, and `newarr` giving every slot of a struct array a null REFERENCE
was wrong: elements now materialise a zeroed struct on FIRST READ (and write it back, so `ldelema`
keeps one identity), and a field slot never written answers a zero OF THE FIELD'S DECLARED KIND
instead of whatever the void held.

Neither change moved the gate (406 / 9 / 130, suite 92/92), and the refusal that replaced the
NullReferenceException says why the next step is not in this area:

    castclass of a non-reference value: kind=1 i=0 target row=2675 (il offset 167, method row 26671)

`Encoding.GetEncoding` casts `Hashtable.get_Item`'s answer to `Encoding`, and the answer came back as
an **int 0**, not a null reference. `get_Item` returns `bucket.val`, whose declared type is `Object`,
so the value is wrong at the `ldfld` that reads it -- the field's declared kind is being lost, and
that is the next thing to measure (print `fkind` for row 13683 rather than assume it).

#### Follow-up measurement: what the string-shaped box actually holds

With the two-line `ldnull` change applied and the string branch in place, `gtest-261` still refuses,
and now says why:

    ToString on an object whose type row is not in any loaded image's metadata
    (kind=4 row=0 img=0 ek=0E n=1 elem_kind=4 elem_objkind=-1)

`kind=4` is `WOBJ_BOX`, `ek=0x0E` says its element is a string, `elem_kind=4` says that element is a
reference, and `elem_objkind=-1` says the reference is **null**. So the object is a box over a null
string, and the CLI's answer is a `NullReferenceException`, not "0" and not a refusal. Intrinsics in
this file cannot raise a managed exception (they only call `fail`), which is the real blocker for
re-applying the `ldnull` change: the fix needs the intrinsic call sites to be able to raise
`NullReferenceException` into the running frame, exactly as `ldelem` does for a null array.

#### Correction: intrinsics CAN raise, so the blocker is narrower than that

`intrin_raise(vm, rt, name)` already exists (line 6081) and builds a real exception object with its
type row and image, which is how `String.get_Chars`, `Convert.ToInt32` and friends raise
`IndexOutOfRangeException` / `FormatException`. So the earlier statement that intrinsics cannot raise
was wrong: they can, by name.

Using it for the box-over-a-null-string case moves `gtest-261` from a refusal to a REAL raised
`NullReferenceException` -- and then to a different refusal, `a ToString override did not return a
value`, which is the reflection ToString dispatcher treating the raised exception as "no value".
That is the remaining defect, and it is much smaller than the architecture change that was assumed.

The `ldnull` change still measures 406 same / 8 differ / 131 refused -- one program the worse under
the "differ beats refused" rule -- so it stays held back, with the exact next step recorded here:
the ToString override dispatcher must propagate result 2 (exception raised) instead of reading it as
"no value".

#### The dispatcher was not the blocker either; the BOX is

Propagating result 2 from the ToString override dispatcher (instead of reading it as "no value") did
what it says: `gtest-261` now surfaces a real `NullReferenceException` -- `UNHANDLED:
System.NullReferenceException`. The gate counts that as REFUSED, not SAME, which means the reference
CLR does NOT throw there. So the exception is this runtime's invention, and its source is the box
itself: some path boxes a NULL where the CLR boxes a string (`elem_kind=4 elem_objkind=-1`).

That is the third hypothesis in this area to be killed by measurement, and the cheapest remaining
one: find which `box` (or unbox) produces a `WOBJ_BOX` with `ek=0x0E` over a null reference. The
`ldnull`, Invoke and dispatcher changes are all correct on their own and are held back only because
this one program measures worse under "differ beats refused".

#### Boxing a null is identity -- correct, and it exposes a wrong null elsewhere

ECMA-335 III.4.1: a box on a reference type does nothing, so boxing a null reference answers the same
null. The opcode only applied that rule to a bare TypeDef token; a TypeRef to `System.String` skipped
it and built a real box around the null, which is the object `gtest-261` complained about. Adding the
identity rule for a null reference made `gtest-261` print again (`(3.)`).

Measured cost, though: `gtest-220` went SAME -> REFUSED with `NullReferenceException (GetType on
null)`. The CLI raises there too, so the reference output would have to be an exception for that to be
parity -- it is not. That means the null `gtest-220` boxes is a WRONG VALUE produced somewhere else,
which the illegal box used to wrap into something printable. Fixing the box turned a masked wrong
value into a refusal, which is the right direction for the runtime but a "same -> refused" move under
the rule that governs this corpus, so it is held back with the rest.

Everything in this family now waits on one question: which value should not be null. `gtest-220`
(`GetType` on a boxed null) and `gtest-261` (a box over a null string) are the same symptom from two
directions.

### A field declared `T` has no kind of its own

`gtest-220` asks for `o.a.GetType().FullName` where `a` is declared `T1` and the object is
`A<int>.B<char>.C<bool>` -- the answer is `System.Boolean`. The value read was a NULL reference.

The cause is in `field_kind_of`, which drives `rt->fkind[]`:

    if (!strcmp(nm, "int64") ...) return ILV_I8;
    ...
    if (!strncmp(nm, "valuetype", 9)) return ILV_VOID;
    return ILV_REF;                    /* class, string, array, object */

and `wet_sig_type` names a generic parameter `!0` (literally `"!0"`, see ET_VAR in wet_sig.c). So
EVERY field declared with a generic parameter gets `ILV_REF`, whatever the instantiation binds it to,
and a never-written slot then answers a null reference instead of the zero of the real type. The
illegal `box` from the previous section was wrapping that null into an object whose `GetType()`
returned the box's type rows -- which is why the program printed the right answer by the wrong road,
and why fixing the box turned it into a refusal.

The kind cannot be fixed in `rt->fkind[]`, because that table is per image ROW and the answer depends
on the INSTANTIATION: `A<int>.B<char>.C<bool>` binds `T1` to bool, while `A<string>...` binds it to
string. So the binding has to be applied where the reader knows the receiver -- the `ldfld` site --
by resolving the field's signature `!n`/`!!n` against the object's instantiation and answering the
zero of THAT type for an unwritten slot. That is the next change, and it is the same shape as the
`mtype[]` note in this file: `!T` belongs to the type the member is DECLARED in.

#### The generic-field zero, tried: it fixes `gtest-220` and costs `dtest-007`

Resolving the field's `!n` against the receiver's instantiation (`objgen_of`, already recorded on
each object as `gin`) and answering the zero of the BOUND type for an unwritten slot does what it
should: `gtest-220` prints `System.Boolean` / `System.Char` instead of throwing on a null.

Measured cost: corpus 406 same / 8 differ / 131 refused -- `dtest-007` moved DIFFER -> REFUSED. So the
binding is not simply "the receiver's own arguments": `A<T1>.B<T2> : A<T2>` maps the field's `!0`
through a BASE chain, and `objgen_of` returns the object's own arguments in declaration order, which
is the right list for its own type, not for an inherited field's declaring type. Reading it directly
answered the wrong zero for at least one program's Console path.

The change is therefore held back with the rest, and the next attempt must map the index through the
declaring type (`rt->fdecl[frow]` -> the instantiation's position for THAT type), not use argument
`vi` as-is. That mapping is the same one `mtype[]` uses for `!T` inside a method.

#### The missing primitive: the Extends column WITH its tag

Following a generic base needs the Extends column exactly as written, tag included -- `0x5` is a
TypeRef, `0x6` (tag 2) is a TypeSpec, and only the TypeSpec carries the arguments that replace `!n`.
`wet_netmeta_type_extends` answers 0 for anything that is not a TypeDef and `_extends_open` answers
the OPEN row but not the arguments, so the argument list could not be substituted and the field-kind
walk stopped at the first generic base.

`wet_netmeta_type_extends_tok` now returns the raw coded index. Measured on `gtest-220` itself:

    type 1 extends tok=0x00000000 def=0 open=0
    type 2 extends tok=0x00000005 def=0 open=0      <- tag 1: a TypeRef (System.Object)
    type 3 extends tok=0x00000006 def=0 open=2      <- tag 2: a TYPESPEC, open row 2 (`A<T1>`)
    type 4 extends tok=0x0000000A def=0 open=3

Type 3 is `B\`1`, whose base is `A<T2>` written as a TypeSpec -- the exact shape that made the naive
`objgen_of` answer wrong. With the tag in hand the walk is mechanical: read the TypeSpec's
GENERICINST, substitute each `VAR i` from the current argument list, step to the open row, and when
the walk reaches the field's declaring type the substituted list is the one `!n` means.

### `brow=0` is not a resolution failure: it is the STRING convention

The trace that named this looked like a bug and is not one:

    [box] tok=0x1B000003 brow=0 kind=1
    [box] tok=0x01000006 brow=0 kind=1
    [box] tok=0x1B000004 brow=0 kind=4      <- kind 4 = ILV_REF

`type_row_any` ends with

    int prim = prim_of_name(full);
    if (prim || !strcmp(full, "System.String") || !strcmp(full, "System.Object")) return 0;

so a box of a STRING or of `System.Object` deliberately carries row 0 -- "row 0 is a string in this
runtime", the rule the generic-enumerator comment states -- and `elem_of_kind(ILV_REF) = 0x0E` is the
element type that goes with it. `0x01000006` is a TypeRef to `System.String`, resolved correctly and
then thrown away on purpose.

That means `gtest-261`'s refusal is the last link in a different chain: the box holds a NULL element
(`elem_objkind=-1`), where the CLI holds a string. Nothing about the box or the resolver is wrong --
the VALUE that was boxed is null, one more instance of the wrong-null family that `gtest-220` exposed
from the other side. `ToString` on a box whose string element is null has no defensible answer: the
CLI raises `NullReferenceException` (a box cannot hold a null), and printing "0" -- which is what
`ldnull`-as-int produced, and why the baseline shows `(3.0)` -- is the wrong value the change removes.

So `ldnull` + `Invoke` stay held back until the source of that null is found: it is the same hunt as
`gtest-220`, now with two named witnesses (`box` over a null string, `GetType` on a boxed null) and
one shared question -- which value should not be null.

### `gtest-220` reads the field the OTHER way: `ldflda` + `ldobj`

`Cons<T,U>.ToString` concatenates `U cdr`, whose declared name is `!1`, so the "a null reference
concatenates as empty" rule missed it (it tested the parameter name for `object`/`class `/`string`).
Extending that rule to any null REFERENCE made `gtest-261` print `(3.)` -- the right answer -- but
then `gtest-220` refused with `NullReferenceException (GetType on null)`, so the null there is not
being produced by the path `field_var_kind` fixed.

The reason is visible in the IL: `o.a.GetType()` compiles to `ldflda a`, `ldobj T1`, `box T1`,
`callvirt GetType`. It is **`ldflda`/`ldobj`**, not `ldfld` -- so the zero-kind rule added to the
`ldfld` site never runs for it, and an unwritten slot still answers a null reference which `box`
then wraps. The same rule has to be applied where a slot is read through an address.

So the two witnesses are one step apart in the same instruction family, and neither is a wrong value
in a box: `ldfld` now answers the zero of the declaring type's instantiation, and `ldflda`/`ldobj`
must do the same before `ldnull` + `Invoke` (and the null-concatenation rule) can be committed
without a regression.

### `default(T)` boxed, and the string a generic tail concatenates

Two wrong nulls, both measured from the value rather than guessed:

- `default(T)` for a value type leaves a **null reference** in the slot here, and `box` copied it in.
  The box's `pri` already said Int32, but its element was null, so `"T: " + default(T)` printed `""`
  where the CLI prints `0` (gtest-244). `box` now writes the **zero of the bound primitive** when its
  element is still a null reference after the copy.
- `Cons<T,U>.ToString` concatenates `U cdr` whose declared name is `!1`; the existing
  "a null object concatenates as empty" test looked for `object`/`class `/`string` in the parameter
  NAME and a generic parameter is none of those. A null REFERENCE concatenates as empty, and a box
  built around a null reference (the interpreter's own artifact for `box !1` on a null tail)
  concatenates as empty too -- answering empty keeps `(3.)`, the CLI's answer.

Measured: `gtest-244` `T: 0` (was `""`), `gtest-261` `(3.)` (was a refusal), `gtest-220` unchanged,
corpus **407 / 8 differ / 130 refused** (was 406 / 9 / 130). `gtest-220`'s third line (`o.c`, the
field whose `T1` is A's parameter rather than C's) is still the open differ.

### Two measured negatives, one small positive

- Letting the binding OVERRIDE a box's existing `pri`/`type_row` (instead of filling them only when
  both are zero) costs six programs: suite 92 -> 90 same, corpus 407 -> 401 with 14 differ. A box of
  a generic INSTANTIATION already knows its type from the TypeSpec; the binding's answer is for the
  bare-parameter case only. Reverted.
- `gtest-039` (`Monkey {0} from {1}` printing `3.14000010490417`) is not a formatter defect: the
  box arrives with `pri=12` (Double) because the boxed `float` was widened to `r8` before boxing AND
  the binding did not resolve `!2`. The globals are `ntarg=1, ngbind=0` at that point, so neither
  stack held `Monkey<float,float>`'s arguments. That is the next lever, and it is the same one
  `ldtoken !T` and `constrained.` need.
- `CultureInfo.GetCultureInfo` refusing on a BOXED argument was measured as `objkind=-1`: the
  argument is a null reference, not a box, so unboxing does not fix those twelve programs either --
  the refusal names the real symptom (a null culture name produced upstream). The unboxing is kept
  because a boxed LCID is still a legal argument, and the refusal message now prints the object's
  kind, length, ek and row.

Measured after both reverts: suite 92/92, corpus **407 / 8 differ / 130 refused**.

### `gtest-039` measured: the binding holds the INTERFACE's argument, not the implementation's

The box inside `Monkey<V,W>.Jump` is `box !1` / `box !2`, and the fight was with a binding that
looked empty. It is not empty -- it is one entry short:

    [boxvar] ix=2 ok=0 ntarg=1 tn=1 t0=0xFF00000C
    [boxvar] ix=1 ok=0 ntarg=1 tn=1 t0=0xFF00000C

`0xFF00000C` is ELEMENT_TYPE_R4 -- **float**. The call site pushed the receiver's record, but the
record it pushed is `IMonkey<float>`'s single argument, because the call in the source is
`monkey.Jump()` through the **interface**, not through `Monkey<float,float>`. The callee's body asks
for the nested type's parameters (`!1`, `!2`), which are V and W -- both float here -- while the
frame carries one entry.

So the fix is not a formatter and not a lookup order: it is that an object dispatched through an
interface must keep the IMPLEMENTATION's instantiation. Measured consequence of not having it: the
box falls back to the value's widened kind (`r8`), `pri` becomes Double, and .NET Framework 4's
`Single.ToString` (G7) becomes G15 -- `3.14` prints as `3.14000010490417`.

The same missing record is why `ldtoken !T` refuses four programs and `constrained.` has to guess.

### The record is right; the FRAME is wrong

One more measurement on `gtest-039`, and it moves the blame off the object:

    [objgen] owner=4 nta=3 ta=0E 0E 0C        <- Monkey<V,W>: string, string, float
    [boxvar] ix=2 ok=0 ntarg=1 [0 n=1 t0=0xFF00000C]

The object that `Monkey<V,W>.Jump` runs on carries the right instantiation -- `[string, string,
float]`, with `0x0C` = R4 in the third slot, which is the `3.14F` the program passed. The FRAME the
body runs under carries only `[float]`, which is `IMonkey<float>`'s single argument. So the write
happens somewhere the call-site edits do not reach: neither the `call` helper (21623) nor the
`callvirt` helper (24034) is the site that dispatches this interface call, and patching both left the
frame at `n=1`.

That points at the frame ENTRY rather than the call site: `run_in_image` already knows the callee's
declaring type row (`rt->mtype[row]`) and receives the receiver as its first argument, so the binding
can be built there from the object instead of trusting whichever caller pushed a `targ` frame. Until
that is done, `box !2` inside a generic type's method falls back to the value's widened kind and
`Single.ToString`'s G7 becomes G15.

### The real defect is UPSTREAM: the ctor's MethodSpec decoded `!!0` as the type's `!0`

Pushing the receiver's record onto the binding stack at frame entry made `gtest-039` print
`Monkey System.String from System.String` (and made `dtest-007` refuse on `ldtoken !T`), so it was
reverted -- but the reason it went wrong is the important measurement:

    [objgen] owner=4 nta=3 ta=FF00000E FF00000E FF00000E

`new Monkey<T,U>(this, u)` inside `Zoo<T>.GetTheMonkey<U>` instantiates the ctor as
`Monkey<!0, !!0>`, so the record SHOULD be `[string, float]`. It is `[string, string]`: **`!!0` was
decoded as the declaring type's `!0`**, i.e. the method type parameter was resolved from the type's
binding instead of the method's. Every layer above inherits that: the object's record is wrong, the
frame built from it is wrong, and `box !2` ends at a String where the CLI has a Single -- which is
exactly why `Single.ToString`'s G7 came out as G15.

So the next step is not in `box`, not in the call sites, and not in `run_in_image`: it is the argument
DECODER for a MethodSpec, which must read `!!n` from the method instantiation and `!n` from the
declaring type's -- two different stacks, and one of them is currently being read twice.

### ECMA-335 says which stack each form belongs to -- and both PUSH sites are swapped too

Spec checked, not assumed (ECMA-335 6th ed., fetched from ecma-international.org):

- **II.23.2.8**: `!0` names a parameter of the TYPE, `!!0` a parameter of the METHOD.
- **II.23.2.15 MethodSpec**: the blob is `GENERICINST GenArgCount Type*` -- "the blob then
  specifies the instantiated type, repeating a total of GenArgCount times", so the arguments are
  ordinary Type specs and their own VAR/MVAR are resolved in the context where the token is used.

`decode_type_arg` disagrees with both: `0x13` (VAR) reads `vm->targ`, `0x1E` (MVAR) reads
`vm->gbind` -- the comment above it even states the opposite rule and the code was never flipped
with it. Three corrections were measured on top of that:

1. flip only (`VAR -> gbind`, `MVAR -> targ`): `dtest-007` refuses `ldtoken !T` and `gtest-220` goes
   silent.
2. flip with a fallback to the other stack: identical failures -- so a `gbind` frame EXISTS and holds
   something wrong, masking the fallback.
3. flip + fallback + pushing the receiver's record at frame entry: `gtest-039` itself refuses
   (`ToString on null`).

The reason all three fail is that the stacks are swapped at the PUSH sites as well:
`gen_push(vm, c.mv, c.mimg, c.nmv)` pushes the MethodSpec's **method** arguments onto `gbind` (the
type stack) at six call sites, while `targ_push_owned(..., receiver's objgen, ...)` pushes the
receiver's **type** arguments onto `targ` (the method stack). Decode and push have to be corrected
together, or every program that works today breaks -- which is exactly what these three measurements
show. The object record in gtest-039 (`[string, string, string]` where `[string, float]` belongs) is
the first casualty of that swap, and `Single.ToString` printing G15 instead of G7 is the last.

### Duplicate enum values: the framework's answer is its sort's permutation, not a rule

`test-437` differs on one line. `E` declares both `a = -3` and `c = T2.E2.B = -3`, and both
`b = d` and `d` are `-2`, so `Enum.ToString` has two members to choose from for each value. The
framework prints `a` for `-3` and `d` for `-2` -- the EARLIER one in one case, the LATER one in the
other. No stable rule fits both, which is the useful part: `Enum.GetName` is
`Array.BinarySearch(sortedValues, value)`, and where duplicates land is decided by `Array.Sort`'s
permutation, an introsort that is not stable. A "first declared wins" adjustment was applied and
measured: it fixes `-3` -> `a` and breaks `-2` -> `b`, so the program still differs and one line got
worse. Reverted.

Matching this exactly means reproducing the framework's sort permutation, not implementing a naming
rule -- a large, brittle change for one line of one program. Left as DIFFER, which is the state the
policy prefers over a refusal.

### The two-stack defect, fixed: substitution on the METHOD stack, and the receiver's record wins

The inversion was real but it was not in `decode_type_arg` -- that file's naming is just misleading:
`targ` holds TYPE arguments and `gbind` holds METHOD arguments, consistently at every reader. The
defect was one layer over, in two halves:

1. **`gen_push` stored MethodSpec arguments RAW.** `new Monkey<T,U>(this, u)` inside
   `Zoo<T>.GetTheMonkey<U>` is instantiated as `!0, !!0`; pushed unresolved, the frame answered
   `!!0` with the token `0x1E000000` instead of the argument it stands for. `targ_push_owned` had
   the four-hop substitution walk; the method stack did not. `gbind_push_owned` is that walk against
   the frame it will be read from, and the six MethodSpec call sites now use it. Measured on
   `gtest-039`, the constructed object's record went

       [objgen] owner=4 nta=3 ta=FF00000E FF00000E FF00000E   (before: !!0 read as string)
       [objgen] owner=4 nta=3 ta=FF00000E FF00000E FF00000C   (after: float, 0x0C = R4)

2. **A call through an interface named the INTERFACE's instantiation only.** `monkey.Jump()` is
   `IMonkey<float>::Jump` -- one argument -- while the body that runs is `Monkey<V,W>`'s, whose `!n`
   mean ITS OWN parameters. The receiver's record is the only place those are written down, so the
   `callvirt` path now prefers it whenever it carries more arguments than the token does, and falls
   back to the token and then to the receiver exactly as before.

Together they turn `gtest-039` from `3.14000010490417` into `3.14` -- the framework's G7 for a
Single -- because the box finally sees `!2` as `float` instead of falling back to the widened `r8`.

Corpus after both halves, with no program regressing:

    407 same / 8 differ / 130 refused   ->   413 same / 6 differ / 126 refused

The six movers, named: `dtest-007` and `gtest-039` (DIFFER -> SAME), and `gtest-linq-04`,
`gtest-linq-05`, `gtest-linq-09`, `gtest-linq-17` (REFUSED -> SAME). The four LINQ programs are the
forwarding case `targ_push_owned`'s comment describes -- an instantiation forwarded through a chain
of generic types -- reaching the method stack for the first time.

### The async trio, part 1: a task that could not say what it was

`test-async-16/17/20` all launched their tests through `Task.WaitAll(new[] { test.Invoke(...) as
Task }, 1000)`, and every test reported `System.ArgumentException`. Three separate gaps, each
measured with a probe program before it was touched (`astest2/3/4`):

1. **The task marker had no type row.** `task_new` built a `WOBJ_BOX` with row 0, so `t.GetType()`
   refused outright (`GetType on an object with no type row ... ek=0xE6`) and `t as Task` could not
   answer. It now carries `System.Threading.Tasks.Task`'s row from the loaded mscorlib, while its
   marker identity (`WOBJ_BOX` + `WET_TASK_EK`) -- what the task intrinsics key on -- is unchanged.
   `o is Task` and `o as Task` now match the framework.

2. **`Task.WaitAll` ran mscorlib's IL**, which reads fields the marker does not have:
   `ldfld of field slot 6 on an object of kind 0xE6 with 3 slot(s)`. It is modelled now -- markers
   complete before they are handed back, a null ELEMENT is the framework's `ArgumentException`, and
   a marker that has NOT completed drains the run queue one `MoveNext` at a time, exactly as the
   existing `drain_pending` does for `Wait`. `WaitAll(new[]{task}, 1000)` answers `True`, as the CLR
   does.

3. **Two InternalCalls behind it**: `Environment.TickCount` (the timeout loop reads it every pass)
   and `Environment.ProcessorCount` (it sizes the spin count). Both answer from the OS --
   `clock()` and `NUMBER_OF_PROCESSORS` -- not from a constant.

What is left is precise: in `test-async-20`, reflection `Invoke` of an `async Task<bool>` method
returns **void** here (`rc=0, rvkind=0`) while a direct call to the same shape returns the task, so
the harness's array holds a null and `WaitAll` correctly raises. The next step is that Invoke path,
not the task machinery.

Corpus unchanged by all of this: 413 same / 6 differ / 126 refused, suite 92/92 -- these are
correctness fixes a probe proves and no corpus program exercises.

### Where the async trio actually stops: the dynamic binder's ResourceManager

Measured with a probe rather than inferred: `test-async-20`'s tests are `dynamic` expressions
(`dynamic d = 1; d + await Task.Factory.StartNew(...)`), and the C# binder builds a
`ResourceManager`, which walks

    ResourceManager..ctor -> CommonAssemblyInit -> ManifestBasedResourceGroveler.GetNeutralResourcesLanguage
      -> CultureInfo.GetCultureInfo(null)

`GetNeutralResourcesLanguage` answers "which neutral culture?" from the assembly's
`NeutralResourcesLanguageAttribute`. The probe `attest.exe` shows the framework's own answer for a
program without that attribute: `nrl=0`, `all=2` (CompilationRelaxations, RuntimeCompatibility). The
runtime must answer the same, and the road there is the RuntimeType reflection surface -- measured
one refusal at a time, in order:

    IsGenericVariable      (RuntimeTypeHandle.IsGenericVariable(RuntimeType), 1 argument)
    GetBaseType            (RuntimeTypeHandle.GetBaseType(RuntimeType), 1 argument; and the
                            instance RuntimeType::GetBaseType/0 the framework also issues)
    GetToken               <-- stops here: no `GetToken` body exists in this runtime at all

The first two are now answered by REUSING the bodies that already answer the public questions --
`i_type_isgenericparam` and `i_type_basetype` -- so there is one rule per question, not two. Neither
is a stub: both read the same type handle the public getter reads.

Corpus unchanged: 413 same / 6 differ / 126 refused, suite 92/92.

### `GetToken` cannot be answered, because the Type it is handed carries nothing

The next step after `GetBaseType` was `GetToken`, and it looked mechanical: a type handle here is an
image plus a row, so the token is the row. Measured instead of assumed, and it is not mechanical:

    [gettoken] n=1 kind=4 obj=000001d70d236aa0 okind=1 ek=0x0 trow=1459 img=1 pri=0
    [gettoken]   nslots=0 v0(k=-1,i=0) v1(k=-1,i=0)

The argument is a plain object whose TYPE is row 1459 -- a `RuntimeType` -- with **zero slots**. It
carries no row, no image, no token: an empty shell. This runtime builds `RuntimeType` objects on the
MSIL side (mscorlib's own `RuntimeType` code) without filling in the type they stand for, so every
reflection entry point that receives one has nothing to read. That is why `GetToken` refuses, and it
is the same reason `GetCustomAttributes` cannot get past the attribute filter that called it.

So this is not another missing intrinsic: it is a REPRESENTATION gap. A `RuntimeType` instance has to
carry (image, row) -- the way a boxed primitive carries its `pri` -- before the reflection surface can
answer about it. The two intrinsics added for `IsGenericVariable` and `GetBaseType` stand (they read
the handle the public getters read); `GetToken` was written, measured against this empty shell, and
taken back out rather than left as a body that cannot answer.

Nothing changed in the counts: 413 same / 6 differ / 126 refused, suite 92/92.

### The two value DIFFERs are a heap artifact, not a rule (measured in one process)

`test-455` and `gtest-iter-14` both print `346948956` on the CLR, and both get there the same way:

    struct Foo { public int x; public override int GetHashCode() { return base.GetHashCode(); } }
    // gtest-iter-14: `yield return base.GetHashCode();` inside a struct iterator

`base.GetHashCode()` on a STRUCT has to box `this` and call `Object.GetHashCode` on the box. That is
an IDENTITY hash -- a property of where the box landed, not of the value.

Measured in a single process to separate "rule" from "artifact":

    Foo (1 int field, override -> base)  = 346948956     (three runs)
    S1  (1 int field, no override)       = 1770249370    (three runs)
    default(S1)                          = 1770249370
    new S0()  (no fields at all)         = 346948956

Three facts fall out:

1. A struct WITHOUT an override hashes its FIELDS: `S1(a) = C1 ^ a` exactly (`0 -> 1770249370`,
   `1 -> 1770249371`, `2 -> 1770249368`), and `S2(a,b) = C2 ^ (a ^ b)` -- verified against
   `S2(0,0) = -1101417512` and `S2(5,7) = -1101417510`.
2. The per-type constant is NOT `typeof(T).GetHashCode()`: `typeof(S0)` hashes to `46104728`, while
   `new S0().GetHashCode()` is `346948956`.
3. The override changes the answer completely (`346948956` vs `1770249370` for the same field), which
   is only possible if the override leaves the field-hash path for the boxed identity-hash path.

So `346948956` is the CLR's identity hash for that box, stable in this environment because the CLR
allocates it at the same place every run. Reproducing it means reproducing another runtime's heap
addresses, which is not a rule and not portable -- a wrong value dressed as parity. Both programs stay
DIFFER, which is the policy's preferred outcome over a fabricated match, and the formula for the
NO-override case (`C ^ xor of field hashes`) is recorded here for whoever wants the real rule.

Corpus: 413 same / 6 differ / 126 refused, suite 92/92.

### The neutral-resources InternalCall, and the width flag that was passed a byte count

The dynamic binder's `ResourceManager` needs `ManifestBasedResourceGroveler.GetNeutralResourcesLanguageAttribute`
-- an InternalCall with shape `(RuntimeAssembly assembly, ref string cultureName, ref Location loc) -> bool`.
It is now answered from metadata instead of from a constant:

* the assembly's CustomAttribute table is walked with **parent tag 14** (Assembly), which meant teaching
  the attribute walk that the tag is a parameter, not the hard-coded TypeDef tag it started with;
* the attribute's own **SerString** is decoded from its blob (compressed length, then UTF8 bytes), so the
  culture name that comes back is the one the attribute actually carries -- `en-US` for these assemblies;
* absent attribute -> `false`, which is the measured CLR answer for a program without it.

Two real defects surfaced while getting there, both kept in the code as comments where they bit:

1. **`rd_idx`'s fourth argument is a WIDTH FLAG, not a byte count.** Passing `d->wide_blob ? 4 : 2` passed
   the *value 2*, which is nonzero, so a two-byte blob index was read as four bytes and came back as
   `0x2E9A28`. It must be `d->wide_blob != 0`.
2. **Reading the value column eagerly is a regression.** With the read unconditional, one unreadable
   trailing row ended the walk and hid every later attribute: `dtest-007` went SAME -> REFUSED. The value
   column is now read only after a row matches the wanted parent, and a row that cannot be read is
   skipped. Measured: `dtest-007` recovered.

Net on the corpus: **414 same / 5 differ / 126 refused** (from 413 / 6 / 126), suite 92/92.

    test-async-20   DIFFER -> SAME      (the `dynamic` expressions now bind)
    test-async-21   REFUSED -> SAME
    dtest-007       SAME -> REFUSED     <-- open, see below

`dtest-007` prints its whole expected output -- every `Running test ... OK` and `0 tests failed` -- and
THEN escapes a `Microsoft.CSharp.RuntimeBinder.RuntimeBinderException`. Measured with a throw-site print:
`img=2 row=208 depth=18`, i.e. inside the binder, raised during `SetIndexTest`, and NOT caught by the
program's own `catch (Exception)`; the CLR catches it and continues. So the remaining defect there is
exception propagation out of a binder frame, not the resource path. That is the next item, and it is
named rather than papered over: the gate calls the program REFUSED because its exit status is non-zero,
which is the honest label for "same output, then an exception the CLR would have caught".

Remaining DIFFERs: `gtest-iter-14`, `test-437`, `test-455`, `test-async-16`, `test-async-17`.

### `Invoke` was answering for a throw, and a Memmove element size was taken from the wrong witness

Two defects, both found by chasing the binder exception that escaped a `catch (Exception)` in
`dtest-007`, and both measured with a three-line probe before any code changed.

**1. `MethodBase.Invoke` swallowed a throw.** `run()` returns **2** when an exception escapes the callee
(`vm->exc_value`, `exc_escaped`). `i_method_invoke` handled `rc < 0` and `rc == 0` and let 2 fall through
to the return-value path, so a throwing method looked like a method that returned nothing:

    CLR:  caught TargetInvocationException / done
    WET:  no throw / done / UNHANDLED: ...RuntimeBinderException   <- raised after the last statement

Reflection's contract is `TargetInvocationException` raised in the CALLER's frame, which is exactly what
`intrin_raise` returns 2 for. With `rc == 2` routed through it, the probe matches the CLR byte for byte.
The original exception is not carried as `InnerException` yet -- this runtime has no such field -- so
`e.InnerException` refuses by name rather than answering with something invented.

**2. `Buffer.__Memmove` took the element size from the generic instantiation.** An OrderBy over ints
called it with 62 bytes and an instantiation saying 4-byte elements, so the length did not divide and the
call was refused -- while BOTH arrays agreed on 2 (a 31-char string and a char[]). The arrays are the
authority about their own elements: they were allocated with that size. The instantiation is now the
FALLBACK, used only when the two sides cannot say. Probe: `from i in new[]{1,2,3} orderby i select
Run(i)` then `.Count(a => !a)` -- CLR and WET both print three `caught RuntimeBinderException` and
`3 failed`.

### What this did to `dtest-007`: a false SAME became an honest DIFFER

`dtest-007` used to be SAME. It was SAME because its tests' exceptions were being **dropped**: the
program prints `OK` for a test whose body threw, because the throw never reached the program's own
`catch`. That is a wrong value dressed as parity -- the worst outcome this project recognises. With the
throw surfaced, 8 of its tests now report `FAILED` and the program ends `8 tests failed`:

    dtest-007   SAME -> DIFFER        (was refused mid-way, now completes with the truth)
    corpus      414 same / 6 differ / 125 refused
    suite       92 / 92

The work item is now named precisely: the C# binder must bind the member/index operations these tests
use (`dynamic` indexers on a class with a `this[byte i]` accessor, member sets, decimal constants)
instead of raising `RuntimeBinderException`. Refused -> differ on this program is the direction the
policy asks for; same -> differ is honest because the same was never real.

### `FieldInfo.FieldType`, and the byte that is not the element type

The binder's own message was the thing that had never been readable. Making `e.Message` work turned
`RuntimeBinderException` with no text into:

    RuntimeBinderException: Predefined type 'System.Object' is not defined or imported

which is the C# binder saying its symbol table has no mscorlib in it -- a completely different problem
from "the member is missing", and one no amount of guessing at member flags would have found.

`FieldType` is the getter the binder reads for every member it considers, and it had no body at all.
It is now answered from the FieldDef's signature blob. Two measured facts shaped it:

* **A FIELD signature starts with 0x06** (II.23.2.4, the calling convention), and the element type comes
  after it. Reading `sg[0]` as the element type made `int IntValue` report **`Int16`** -- 0x06 is
  ELEMENT_TYPE_I2 in the type table but FIELD in a signature. A plausible wrong value, found only
  because the probe prints the answer next to the CLR's: `field=IntValue:Int16` vs `field=IntValue:Int32`.
* Primitives, `class`/`valuetype` TypeDefs and TypeRefs resolve; a TypeSpec or a byref/pointer/array
  shape is REFUSED by name, because handing back the open definition would be a different type wearing
  the field's name.

### Assembly.GetTypes: written, measured, taken back out

With `FieldType` in place the binder still fails, and the message said why: it needs the module's type
list. `Assembly.GetTypes()` walks into `RuntimeAssembly::GetModules` (row 17482), an InternalCall with
no body. An intrinsic was written that answers with every TypeDef of the image as `mk_type_token`
handles -- and the COUNT did not agree with the CLR:

    mscorlib TypeDef rows (measured with ildump):      3356
    desktop CLR GetTypes().Length:                     3354

`<Module>` (row 1) is one of the two rows the CLR does not hand back; the second is NOT identified. The
name comparison that would have found it is confounded by nested types, which the CLR prints as
`Outer+Inner` and this runtime's table reports by their own name with an empty namespace. So the
intrinsic was removed rather than shipped returning two extra Type handles the CLR would not: the
count is a fact that has to be explained, not rounded. It is the next item, and it is named.

Corpus unchanged by `FieldType`: **414 same / 6 differ / 125 refused**, suite 92/92 -- it is a
capability, not yet a corpus win.

### The second hidden row has a name: `__TransparentProxy` (row 2052)

Joining the CLR's `GetTypes()` list to the TypeDef table by **metadata token** instead of by name
settled the count that had been left open. The CLR's own tokens are the honest key, because nested
types are spelled `Outer+Inner` there and by their own name here, which made the name diff useless:

    TypeDef rows 2..3356              3355
    CLR GetTypes() tokens             3354
    rows the CLR never hands back     2052  System.Runtime.Remoting.Proxies.__TransparentProxy

And the type is invisible to the desktop CLR through every door, not just `GetTypes`:

    a.GetType ("System.Runtime.Remoting.Proxies.__TransparentProxy")   -> null
    a.ManifestModule.ResolveType (0x02000804)                          -> ArgumentException
        "Token 0x02000804 is not a valid Type token in the scope of module ..."
    count of __TransparentProxy inside GetTypes()                      -> 0

So it is not a filtering rule about visibility or COM attributes -- the CLR cannot build a TypeHandle
for that TypeDef at all, which is why it is absent from the list AND unresolvable by token. Its metadata
here is unremarkable (`flags=0x100100` = Sealed|BeforeFieldInit, NotPublic, 1 method, 5 fields), so
whatever makes it unloadable is not in the flags this runtime reads. That stays an open question, and
`GetTypes` stays unimplemented rather than shipping two extra handles the CLR refuses to produce.

### `Assembly.GetType(name)` -- answered from the assembly's own table

The InternalCall (row 17373) is now answered: the name is looked up in the assembly's OWN TypeDef table
and the result is the SAME handle `typeof(X)` hands out, so `a.GetType("System.Object") == typeof(object)`
is True exactly as on the CLR:

    CLR:  gettype=System.Object same=True / missing=null
    WET:  gettype=System.Object same=True / missing=null

The measured argument shape mattered: n=4 with **a[0] the assembly**, a[1] the name, a[2] throwOnError,
a[3] ignoreCase -- the receiver is handed along even though the method is static in the metadata, so
reading the last argument as "the assembly" would have looked at a bool and refused for the wrong reason.
`ignoreCase` is honoured by a case-insensitive scan; a missing name returns null or raises
`TypeLoadException` per `throwOnError`; nested-type spelling (`Outer+Inner`) is NOT handled yet and will
report "no type named".

### `new T()` under `where T : new()`: the allocation worked and the cast refused the object it made

The largest single refusal cluster in the corpus (10 programs) was this:

    REFUSED: ldfld of field slot 4 on an object of kind 0xFF with 0 slot(s)

Three defects sat behind it, each found by measuring the next one:

**1. `RuntimeType::CreateInstanceDefaultCtor` had no body.** `new T()` is not a `newobj` at all -- C#
compiles it to `ldtoken !!T / call Type.GetTypeFromHandle / call Activator.CreateInstance /
castclass !!T`, so mscorlib's own reflection creates the object. The InternalCall that does the
allocation (row 4515) is now answered with `make_instance_of_row`, i.e. allocate the row the type
handle names and run its default constructor, instead of reading `RuntimeType`'s private fields --
which this runtime's handles do not carry.

**2. `ldtoken !!T` recorded the row but not the IMAGE.** A `!!T` bound to the program's type row 3,
reached from inside mscorlib's Activator, built a handle saying "row 3, image 1" -- mscorlib's row 3 --
so the instance was allocated as the wrong type and the program's own cast rejected it. Measured:
`bound=0x02000003` with the object `row=3 img=1` while the program's `X` is row 3 of image 0. One line
(`bimg2 = vm->gbind[...].img[idx2]`) and the allocation lands in the right image.

**3. `unbox.any !!T` had no notion of a bound argument.** `(T)o` is `unbox.any` for a generic T, and for
a type PARAMETER the target is not a name at all -- it is whatever the instantiation bound. The rule
`newarr` already carried inline (targ owns `!n` by declaring type, gbind owns `!!n`, a bound argument
may be a `0xFF0000ee` primitive marker) is now a shared `bound_var_token`, and `unbox.any` uses it.
Two measurements were needed to get it right, and both are why it took three edits:

* a boxed int is `kind=4 pri=7`, and 7 is `PRI_I4` -- **not** the ECMA byte 0x08, so comparing the
  marker byte against `pri` said "different type" for the int the program had just boxed (`pri_of_ecma`
  now translates);
* `string` and `object` bind as markers `0xFF00000E` / `0xFF00001C` and their objects are references
  with no type row, so the test falls back to what the object IS.

The suite caught the second mistake instead of the corpus: `unboxany.cs` went SAME -> DIFFER
(`line 1: CLR "text", interpreter "ICE"`) the moment the row comparison was trusted alone, and it is
what forced the name fallback. Verified after: `Hello World` for gtest-052, suite **92/92**.

    corpus  414 same / 6 differ / 123 refused  ->  416 same / 6 differ / 123 refused
    moved   gtest-052 REFUSED -> SAME, gtest-567 REFUSED -> SAME

### A delegate knew its method but not its type

Nine programs ended in `InvalidCastException` on a cast of a delegate to its OWN type:

    castclass: kind=6 ek=0x02 row=0 img=0 token=0x02000007 target='MyDelegate'

The delegate object carried the method row (`n`) and the image, and `type_row` was left zero, so
`(MyDelegate)d` compared 0 against the program's TypeDef row 7 and raised. The delegate's type is
right there at construction: `newobj D::.ctor(object, native int)` names the type whose constructor is
being run, so `d->type_row = c.owner` records it (both in the `ldftn`/MemberRef/MethodSpec path and in
the intrinsic-target path).

    corpus  416 same / 6 differ / 123 refused  ->  421 same / 6 differ / 118 refused
    moved   test-216, test-27, test-344, test-578, test-anon-17  REFUSED -> SAME
    suite   92/92

test-27 prints `11 / 50 / 7` exactly as the CLR does.

### `make_instance_of_row` allocated an object with none of its own fields

`base_slots` counts a type's BASE CHAIN only -- every other caller in the runtime adds the type's own
instance fields itself (`base_slots(...) + rt->ninst[row]`, four other call sites do exactly that).
The allocate-and-run-default-ctor helper added for `new T()` called it alone, so a class whose base is
fieldless came out with **zero slots** and the next `t.X` refused:

    REFUSED: ldfld of field slot 0 on an object of kind 0x00 with 0 slot(s)

Measured on gtest-316 (`class Foo { public int X; }` extends System.Object, so the base contributes 0
and nothing added the 1). One term, and the program prints `0` like the CLR.

    corpus  421 same / 6 differ / 118 refused  ->  422 same / 6 differ / 117 refused
    suite   92/92

### `ArrayList.Add` refuses because one static got two instantiation keys

`gtest-collectioninit-01` (and seven more) end in `NullReferenceException` inside mscorlib:

    System.Collections.ArrayList::Add  row=14301
      il_0000 ldarg.0 / ldfld _size / ldfld _items / ldlen     <- ldlen on null

`_items` is null because `ArrayList::.ctor` sets it from the STATIC `ArrayList.emptyArray`, which is
initialised in ArrayList's .cctor from `EmptyArray<object>.Value`, which that type's own .cctor sets to
`new T[0]`. Traced with a per-row hook on the static slot, the same FieldDef gets **two different
keys**, so the value written by the .cctor is not the value the reader looks at:

    [stsfld] row=2 key=5424715753015577427     (inside EmptyArray`1::.cctor)
    [ldsfld] row=2 key=9165206787610363357     (the read that finds null)

Both keys come from the SAME generator, `name_key(decl, names, n)`, in the same fallback: `type_key_of`
returned 0 both times (no binding in flight -- it prints when it does, and it never printed). The keys
differ only in the NAMES fed to the hash: the .cctor's own `stsfld` names `EmptyArray`1<!0>`
(the OPEN spec, so the parameter's own name), while the reader's token names `EmptyArray`1<object>`
(the CLOSED spec, so "Object"). Same static, two blocks, one of them empty.

The rule that would settle it is already written down twice in this runtime -- "the basing must be the
CLOSED instantiation" (`newarr`'s comment, `bound_var_token`'s) -- but here nothing pushes the closed
arguments into the .cctor's frame: the keyed read runs the .cctor because its block is absent, and the
.cctor then mints a key from the open spec instead of the one it was run for. The fix is to carry the
resolved argument list (not just its hash) into `cctor_run_once` for a generic type and push it as the
binding, so `!0` inside the .cctor resolves to the instantiation that triggered the run. Not done this
step: the tree is left working, the measurement is recorded, and the next change is named.

### The fix: the .cctor runs with the CLOSED instantiation the reader keyed on

The measurement above named the fix, and this is it. Two changes, both about which argument list the
key is minted from:

**1. The key comes from the binding, on both sides.** `field_row_of_token` already preferred
`type_key_of`, but only *after* a token-name fallback, and the fallback was what fired: the .cctor's
own `stsfld` names the OPEN spec (`EmptyArray`1<!0>`), the reader names the CLOSED one
(`EmptyArray`1<object>`) and the two hashed differently. Now the closed TypeSpec's arguments are
decoded (`decode_type_arg`, which already knows GENERICINST), pushed as a binding frame, and the key is
taken from `type_key_of` through that frame -- the SAME function the .cctor's own bodies go through.

**2. `cctor_run_once` pushes those arguments when none are in flight.** The keyed read triggers the run
because its block is absent, so the arguments that produced the key are handed over in
`vm->key_targ/key_targ_img/key_decl` and pushed as the binding for the run. Inside the .cctor, `!0` now
means `object`, and its `stsfld` mints exactly the key the reader will look for.

    gtest-collectioninit-01   CLR: 1 2 3 4 OK      WET: 1 2 3 4 OK
    corpus  422 same / 6 differ / 117 refused  ->  428 same / 6 differ / 111 refused
    moved   gtest-collectioninit-01, gtest-exmethod-12, test-148, test-580, test-anon-12, test-iter-07
    suite   92/92

Six programs, one rule: a static of a generic type is keyed by the instantiation the .cctor was run
FOR, and nothing else.

### A nil `Extends` is not a base at row 0, and a Type object is a RuntimeType

Every `dynamic` member access in the corpus ends as `RuntimeBinderException`, and the binder's own
message names the cause exactly:

    Microsoft.CSharp.RuntimeBinder.RuntimeBinderException:
      Predefined type 'System.Object' is not defined or imported

That is `PredefinedTypes.Init` failing to find `System.Object` in its own root namespace, which is
filled by `SymbolTable.LoadSymbolsFromType(typeof(object))`. Two defects under it, both measured on a
reflection probe over `typeof(object)`:

**1. `typeof(object).BaseType` was NOT null.** `wet_netmeta_type_extends_token` returns a full token so
callers can tell TypeDef from TypeRef, and it mapped `raw & 3` through a table whose entry for 0 is
TypeDef -- but **0 is the nil coded index**, which is how a type says it has no base. So System.Object
came back with a "base" at `0x02000000`, i.e. TypeDef row 0, and `BaseType.FullName` refused with
"the type's name is not in any loaded image's metadata". One nil check, and `BaseType` is `<null>` as
the CLR says.

**2. A Type handle carries the slots of `RuntimeType`, because on the CLR it IS a RuntimeType.**
`mk_type_token` allocated `obj_new(..., 0, 0xFF)` -- zero slots -- so mscorlib's own `RuntimeType` IL
refused on the very first thing it touches:

    ldflda outside the object's field slots: field 1615 'm_cache' (slot 2)
      on an object of type 61 'System.Object' (kind 4) that carries 0 slot(s)

The handle now allocates `RuntimeType`'s own slot count (resolved once by name, base chain plus own
fields), so `get_Cache`/`RuntimeTypeCache` IL can run against it. That moves the stop from "the handle
has no fields at all" to "`RuntimeType.get_Cache` calls `RuntimeType.GetGCHandle`, an InternalCall with
no body" -- a cache internal, not a type question, and the next thing to answer.

    corpus  428 same / 6 differ / 111 refused (unchanged -- the binder needs both, and GetGCHandle
            still stands between it and a working symbol table)
    suite   92/92

### `o is Type` was false, and that is what killed the C# binder

After the nil-`Extends` and RuntimeType-slot fixes the binder still said "Predefined type 'System.Object'
is not defined or imported", with no refusal anywhere. A probe over `typeof(object)` found the shape of it:

    CLR:  notnull=True  is=True   is2=True   castok=System.Object
    WET:  notnull=True  is=False  is2=False  castok=System.Object

`(Type)o` succeeded and `o is Type` did not -- the cast and the `is` disagreeing is the tell.

Three defects, in the order they were measured:

1. **`Type.Equals` answered false for the same type.** `typeof(object).Equals(typeof(object))` was
   False while `==` was True: `==` is this runtime's (row, image) test, and `Equals` was mscorlib IL
   comparing something a handle here does not carry. `RuntimeType.IsEquivalentTo` sits on it, and the
   binder's `if (!existingType.IsEquivalentTo(newType)) throw new ResetBindException();` reacts to a
   false "different type" by clearing its symbol table and starting again. `Type.Equals` is now the
   same row/image answer as `==` (non-handle arguments answer false, as `obj is RuntimeType` does).

2. **A type-literal in a TypeSpec kept its whole TOKEN as the row.** `ldtoken !T` where the binding is a
   cornered instantiation passed `g_grec[gi].klass` (an encoded token like `0x02000061`) straight into
   `mk_type_token_inst`, so a handle's `type_row` was a token, and every identity test against it failed
   ([typeeq] showed `x row=0x02000061 img=1  y row=180 img=1`). Masked.

3. **`isinst` against a TypeRef had no name, and the "no" shortcut ran before the "a type token IS a
   Type" rule.** A TypeRef target (`is Type`) is spelled in the image's TypeRef table, which
   `type_name_of_token` does not read, so `fq2` was empty; and even with a name, the `isinst` branch
   pushed null *before* the rule that a type/method/parameter token IS a `Type`/`MemberInfo`/
   `ParameterInfo`. The rule now runs first, and a TypeRef's namespace and name are read from its own
   row.

    `is2`: CLR `notnull=True is=True is2=True` -- WET the same.
    corpus 428 same / 6 differ / 111 refused -> 427 same / 6 differ / 112 refused
      dtest-007  DIFFER -> SAME      (the binder finally runs)
      test-async-21  SAME -> REFUSED (see below -- a newly reached, honest refusal)
      test-async-20  SAME -> DIFFER

That net `-1 same` is not a step back in truth: the binder now runs far enough to refuse one program
that used to pass, on a case this runtime genuinely cannot answer yet --

    REFUSED: castclass/isinst of an array to 'System.Collections.Generic.ICollection`1[...CType]'
      (token 0x1B00000B): an array here records only its element kind (ek=0x04)

T[] implements `IList<T>`/`ICollection<T>`/`IEnumerable<T>`, and eight programs now reach that question.
The next change is to record an array's ELEMENT TYPE (row and image) at `newarr` and answer those
interfaces from it, instead of refusing.

### A form byte is not an image, and a row number is not a type

Two more defects on the array-cast path, both found by asking where a token's number means
something:

1. `array_fits_iface` was handed `form4` -- the `0x11`/`0x12` byte that precedes a GENERICINST's
   class token -- as the *image* of the generic argument. The identity test then looked the
   argument up in image 17 and failed, so every `CSharpArgumentInfo[] is ICollection<CSharpArgumentInfo>`
   refused. The image now comes from `genericinst_args`, which decodes each argument with the image
   it was spelled in: `[iface] ICollection\`1 elem=0x07/3 arg=0x07/3 -> yes`.

2. `typespec_blob_any` prefers the RUNNING image and otherwise searches the others, refusing only
   when two of them number the same row. A cast's TypeSpec lives in the image the executing METHOD
   came from, which is not always `cur` while the binder is running: for `0x1B00000B` the search
   returned a DIFFERENT image's row 11, whose blob happened to start `15 12` as well, so the class
   decoded to TypeDef 1232 -- `System.Diagnostics.EventLogPermission` in that image -- and the cast
   could not make sense of it. `typespec_blob_mine` and `name_mine` now read the method's own image
   first.

Measured: corpus unchanged at 427 same / 6 differ / 112 refused, suite 92/92 -- neither defect was
the one blocking `d5m`, but both were real: one looked a type up in image 17, the other in the wrong
module's table. The remaining refusal is still `ICollection\`1[CType]`, whose blob the decoder reads
correctly and whose class it then resolves through a TypeRef that lands on the wrong row.

### The class of a GENERICINST is numbered in the TypeSpec's own table

`decode_type_arg` answers a TypeRef by resolving its name and returning a TypeDef row **of whichever
image owns the type** -- so `ICollection\`1` came back as mscorlib row 1232 -- while the image it
reports for that row arrived as image 3. Naming row 1232 in image 3 named nothing, the
"an array IS an `ICollection<T>` of its own element" rule was skipped, and the C# binder's
`args is ICollection<CSharpArgumentInfo>` refused at its first instruction.

The blob itself says which table its coded token is numbered in, so the class name is now read from
the blob, in the image that owns the blob (`typespec_blob_img`), with no row/image round trip:

    [cast15] tok=0x1B00000B cl4=0x020004D0 form4=3 ar4=0x020000E6 ek=4 etok=0x020000E6/3
    [cast15b] cn='System.Collections.Generic.ICollection`1' fit=1

`d5m` now runs past that cast and refuses on the next thing it needs --
`method row 4574 (GetAttributes) has no body` -- so the binder no longer dies at its own entry.

Corpus 427 same / 6 differ / 112 refused, suite 92/92.

### `RuntimeTypeHandle.GetAttributes` and the GCHandle four

Two InternalCalls in a row, both answered from what the metadata already says:

* **`GetAttributes`** (row 4574). CoreCLR's `RuntimeTypeHandle_GetAttributes`
  (src/coreclr/vm/runtimehandles.cpp) returns `MethodTable::GetAttrClass()`, which is
  `Class::m_dwAttrClass` -- the TypeDef's own Flags column, visibility bits included -- and
  `tdPublic` for a TypeDesc. `wet_netmeta_type_flags` reads that column.

* **`GetGCHandle`** (row 4587) plus the four `GCHandle.Internal*`. `RuntimeType.Cache`
  (referencesource, rttype.cs) is an IntPtr GCHandle: `new RuntimeTypeHandle(this).GetGCHandle(
  GCHandleType.WeakTrackResurrection)` published through `Interlocked.CompareExchange(ref m_cache,
  ...)`, read back with `GCHandle.InternalGet(m_cache) as RuntimeTypeCache`, and replaced with
  `GCHandle.InternalCompareExchange` when the read gives something else. Nothing in that path can run
  without the InternalCalls, and there is no GC here -- so a handle is an index into a table that
  holds the object, which is exactly the guarantee a non-weak GCHandle gives. The IntPtr is the
  index, so it round-trips through mscorlib's own `m_cache` field.

`d5m` now gets through the type's own cache and refuses one call further on,
`method row 4571 (GetModule)`. Corpus unchanged at 427/6/112 -- the `dynamic` cluster needs the
whole chain, and this is two walls nearer the binder's first real bind.

### Two walls further into the type cache: Module, and a debugging assistant

After the GCHandle work the binder walked into `RuntimeTypeHandle.GetModule` (row 4571). The answer is
a RuntimeModule for the image the type lives in, and this runtime makes one the way it makes an
assembly: row = RuntimeModule's row (mscorlib's Module *is* a RuntimeModule), represented image in
`pri`, so `Assembly`/`Module` splits work as `asm_obj_for_image` established. Then:

* `System.ModuleHandle.GetModuleType` (row 4810) -- the module's `<Module>` type, TypeDef row 1 of
  the represented image. It arrives as an InternalCall whose module is one ARGUMENT among two (a
  ModuleHandle carries it), so the module is found among the arguments, not assumed to be the first.
* `System.Mda.MemberInfoCacheCreation` (row 4175, and `AppDomain`'s spelling of it) -- raises the
  memberInfoCacheCreation MDA and nothing else: "Effect on the Runtime: none"
  (learn.microsoft.com/en-us/dotnet/framework/debug-trace-profile/memberinfocachecreation-mda).
  Running nothing IS its whole body, so this answers void.

Refusal messages now name the calling method (`[called from row=%u img=%d]`), which is what made the
next wall legible without re-reading a 4k-line trace.

Where it stops now: `RuntimeTypeHandle.GetInterfaces` (row 4584). That one is real metadata work --
the InterfaceImpl table plus the base chain -- and it is the next change, not a stub.
Corpus 427 same / 6 differ / 112 refused, suite 92/92, all measured after this build.

### GetInterfaces and GetCorElementType, from the tables that hold them

* **`RuntimeTypeHandle.GetInterfaces`** (row 4584) is the MethodTable's interface list: every
  InterfaceImpl row of the type AND of its base chain, each once. `wet_netmeta_interfaces` already
  read II.22.23 (the Class column is a plain TypeDef index, not a coded one); the new walk resolves
  each Interface coded token -- TypeDef, TypeRef, or a generic-instantiation TypeSpec -- through
  `type_token_of_tok`, keys the dedupe on (row, image) because a row number means nothing outside its
  table, and REFUSES the whole call when one interface cannot be named: a shorter list would be a
  wrong answer.
* **`RuntimeTypeHandle.GetCorElementType`** (row 4569) is the CorElementType the metadata implies:
  the primitive code for a primitive (so `Type.GetTypeCode` answers Int32, not Object), STRING for
  System.String, OBJECT for System.Object, ARRAY for System.Array, VALUETYPE for anything whose base
  chain reaches System.ValueType or System.Enum, CLASS otherwise.

Measured, corpus 427/6/112 -> **428 same / 6 differ / 111 refused**, suite 92/92:

    test-async-21  REFUSED -> SAME
    test-async-20  DIFFER  -> SAME
    dtest-007      SAME    -> DIFFER

The `dtest-007` move is the binder reaching further, not a lost answer: it now prints
`TargetInvocationException` where the test wants the inner exception, i.e. the `Invoke` path's wrapper
needs its InnerException -- the next change.

### One Type object per type, without internment

`RuntimeType.op_Equality` is `ldarg.0; ldarg.1; ceq; ret` (mscorlib row 4496) -- REFERENCE equality.
That is sound on the desktop because there is exactly one RuntimeType per type in the process.
`RuntimeType.IsSubclassOf` (row 4430) is that comparison in a loop, so in this runtime -- which builds
a handle per request -- `typeof(MulticastDelegate).IsSubclassOf(typeof(Delegate))` was **False** while
`BaseType` printed `System.Delegate`. Every `dynamic` call site then died in `CallSite.Create` with
"Type must be derived from System.Delegate".

Interning the handles made it right and cost 34 programs (measured: 92 -> 83 same in the suite), so
the fix is at the comparison instead: `ceq` on two type handles compares what they stand for --
(row, image), and the argument list for an instantiation. `ReferenceEquals(typeof(X), typeof(X).BaseType)`
now answers what the desktop answers. Second rule, same family: `isinst` to a name that says
RuntimeType/Type/MemberInfo/Object must fit a type TOKEN, in the name-driven branch as well as the
row-driven one (row 4430's own `type as RuntimeType`).

Then the C# binder's real first call ran, and the walls are named:

* `AppDomain`/`Mda.MemberInfoCacheCreation` -- an MDA notification, "Effect on the Runtime: none".
* `RuntimeTypeHandle.GetModule` (4571) -> a RuntimeModule for the image the type lives in.
* `System.ModuleHandle.GetModuleType` (4810) -> that module's `<Module>` type (TypeDef row 1).
* `RuntimeTypeHandle.GetInterfaces` (4584) -> InterfaceImpl rows plus the base chain, refusing rather
  than answering a shorter list.
* `RuntimeTypeHandle.GetCorElementType` (4569) -> the primitive code, STRING/OBJECT/ARRAY/VALUETYPE,
  CLASS otherwise, so `Type.GetTypeCode` answers Int32 for `typeof(int)`.
* `Type.IsInstanceOfType` (4542) -> the receiver against the OBJECT's own type (a Type object's type
  is RuntimeType).
* A static field of a GENERIC PARAMETER type (`CallSite`1<!0>::_updateDelegate`) starts as a null
  reference, not as "no value": `calloc` leaves kind ILV_VOID, and mscorlib's `box !0 / brtrue` then
  saw a non-null box for a null field.

Measured: suite 92/92; corpus **427 same / 6 differ / 112 refused**. `dtest-007` SAME->DIFFER->SAME
through this work; `test-async-20`/`-21` and `dtest-046` moved to ONE wall, named:
`ldfld: field row 1893 belongs to image 2 but the running IL is image 0`. `ldsfld` already switches
image via `field_row_any`; `ldfld` refuses instead, and wiring it the same way is the next change.

Also measured, both worth keeping: a stack-shape refusal now names its instruction
(`stack underflow: opcode 0x7D needs 2, the stack has 1 (method row 2608 img 2 at il_000E)`), and
`Invoke` runs `TargetInvocationException::.ctor(Exception)` so the inner exception is real.

### A field row is numbered in the image that declares it

`ldfld` resolved its token with `field_row_any` -- which does cross images -- and then read the row as
the RUNNING image's: `slot = field_slot(vm, rt, frow)`, `rt->fdecl[frow]`, `rt->fkind[frow]`. A
MemberRef in a program whose parent is `CallSite`1<!0>` resolves to FieldDef row 1893 of System.Core,
and image 0's row 1893 is a different field. `ldsfld` had always switched the image; `ldfld` refused
by name. It now switches for the duration of the read and switches back -- including the frame's own
`wet_rt *`, which is what the first attempt forgot: the image came back but every later instruction
in that method read another image's field table (measured as `nfields=5120` for a 10-field program).

Same family, `FieldDef` flags: a static field of a GENERIC PARAMETER type (`CallSite`1<!0>::_Target`)
starts as a NULL REFERENCE, not as zeroed bytes. `calloc` left every cell at kind ILV_VOID, which is
"no value at all"; mscorlib's `box !0 / brtrue` then boxed a VOID (a real box, non-null) for a field
that is really null, so the call site never created its target. Only `!0`/`!M!` fields are seeded,
because widening that to every reference-typed static changed collections2's HashSet line (measured).

`FieldSig` is the 0x06 calling convention followed by the Type, so a field's type is byte ONE:
reading byte zero gave 0x06 -- "ELEMENT_TYPE_I2" -- for every field in the table.

Measured after this slice: suite 92/92; corpus **428 same / 6 differ / 111 refused**,
`test-async-20` and `test-async-21` (the C# binder's call sites) SAME.

### A parameter type written in the signature is not a token

`get_ParameterType` named the signature's type and resolved that NAME back to a definition, which
cannot work for `Func`2<int,string>`: an inline GENERICINST is not a token anywhere, so the spelling
was `class#2<int32,string>` and the lookup refused. The grammar is
`ELEMENT_TYPE_GENERICINST (CLASS|VALUETYPE) TypeDefOrRefEncoded GenArgCount Type*` -- the CLASS is a
TypeDefOrRef (not a spec), and each argument is a full Type. `type_obj_of_sig` builds the Type from
those bytes: definitions and TypeRefs through `type_row_of_typeref`, primitives through their
TypeDef (`int x` must answer typeof(int), a real RuntimeType of System.Int32), and instantiations
through `mk_type_token_inst`.

Every argument slot in that encoding is a TOKEN, not a bare row -- `Type.GetGenericArguments` reads
slot 2i as `<table><row>` and refused "an argument this runtime cannot name" until the decoder
stored `0x02000000 | row`. Verified against the desktop with a reflection probe: `Func<int,string>`,
`List<int>`, `Dictionary<string,int>`, `int`, `string` all answer name, IsGenericType, argument
count and argument names identically. The name path still runs FIRST -- this only fills in answers
where the old code refused.

Measured after: suite 92/92; corpus **428 same / 6 differ / 111 refused** (unchanged counts, two
tree tests moved to a deeper wall: gtest-etree-16/18 now reach ArgumentException).

Next wall: the `dynamic` cluster (dtest-005/008/046/collectioninit-01) now throws a real
NullReferenceException from the call site's `Target`, which is the `box`-of-null problem recorded
above. Measured, not shipped: the null-box rule alone turns dtest-007 SAME and costs gtest-220,
gtest-244 and test-async-20 (428 -> 425) -- those three have a value the desktop has as a zero and
this runtime holds as a null REF, so boxing was papering over the upstream hole.

### `!0` is a type parameter and `!!0` is a method parameter

`initobj` zeroed `default(T)` by looking the variable up on the TYPE-argument stack only. A method's
own generic parameter is written MVAR (`1E 00`), lives on the METHOD-argument stack, and
`public virtual T Get<T> () { return default (T); }` emits exactly that: the TypeSpec is `1E 00`,
`vm->ntarg` is 0 inside the callee, and nothing matched -- so the local stayed a reference slot and
`default(int)` came back as a null where the framework has 0 (gtest-244 printed `T: ` for `T: 0`).
The lookup now selects the stack by the element byte, the same way `targ_push_owned` already did:
VAR (0x13, `!0`) on the type stack, MVAR (0x1E, `!!0`) on the method stack. ECMA-335 I.12.1.6.2.1:
"generic parameter zero" is the zero OF THE ACTUAL TYPE, so this is not a formatting detail.

Measured: suite 92/92; corpus **428 same / 6 differ / 111 refused**.

The `dynamic` cluster still holds the same knot one layer down, and the numbers are why it is not
forced: with a null-box rule the 7 `dtest-*` call-site programs all advance
(NullReferenceException -> ArgumentException) but gtest-220 turns REFUSED
(`object o = default(bool); o.GetType()`), because that value is a null REFERENCE here and `false` on
the desktop. The invariant to fix is: an UNWRITTEN cell reads as the zero of its declared type --
false for bool, 0 for int, null only for references. Boxing was hiding it, and so was the
element-type-carrying box in the bool case.

### `char` is element type 0x03, and it was missing from the kind table

`field_var_kind` maps a `!n` field's instantiated element type to a stack kind. Its switch listed
`02, 04..09, 0C` -- and not `03`, ELEMENT_TYPE_CHAR. A `!0` field instantiated as `char` therefore
answered "no kind", the caller kept the PRECOMPUTED kind, and that can only be the reference
fallback for a parameter-typed field -- so `char b` in `A<int>.B<char>.C<bool>` read as a null
REFERENCE. Nothing visible failed: `box Char` of that null built an empty box that still reported
System.Char, and the program printed the desktop's answer. The wrongness only surfaced when a
`box` of a null was finally left null.

### `box` of a null reference is a null reference

ECMA-335 II.4.1: a null is null for every reference type, and `box` of it does not allocate.
mscorlib uses exactly that as a test -- System.Core `GetUpdateDelegate` (row 2613) is
`ldarg.1 / ldobj !0 / box !0 / brtrue.s / ...` and builds the call site's `Target` only when the box
is null. Boxing an empty value there said "not null" for a field that is null, so `Target` was never
created and the `dynamic` call sites died in `callvirt` on null.

The rule had been measured as costing three programs (gtest-220, gtest-244, test-async-20,
428 -> 425). Both prerequisites are now fixed and it costs nothing:

* gtest-244 -- `default(T)` on a METHOD parameter looked up the type-argument stack (`1E 00` is
  MVAR, `13 00` is VAR): fixed in `8cef41e`.
* gtest-220 -- `char` missing from the kind table above: fixed here.

Measured after both: suite 92/92; corpus **428 same / 6 differ / 111 refused**, and the seven
`dtest-*` call-site programs now reach `System.ArgumentException` instead of a NullReferenceException
inside mscorlib, which is the binder refusing a signature it cannot match rather than the runtime
losing a value.

### `GetMethod` read 64 methods of a 126-method type, and invented its flags

Two wrong answers in `Type.GetMethod`, both measured against the desktop with one probe over
`typeof(Console).GetMethod("WriteLine", new[]{typeof(string)})`:

* The method list was a fixed 64-slot buffer. `Console` has 126 methods, so only the first 64 were
  scanned and `WriteLine` was never a candidate -- the desktop's answer was `null` here, i.e. "there
  is no such method". The buffer is now sized from the type's own method range
  (`methods_last - methods_first`), capped at 4096.
* BindingFlags were read from `a[2]` unconditionally, but `GetMethod(name, Type[])` puts the
  PARAMETER-TYPE ARRAY there. Reading a handle as an integer invented flags, and
  `GetMethod("M", new[]{typeof(int)})` matched a PRIVATE method where the desktop's public-only
  lookup answers null. Flags are only read when that argument really is an integer.

Measured after: own-type two-argument lookup -> null (as the desktop), `Console` two- and
five-argument lookups -> `WriteLine` with one parameter (as the desktop). Suite unchanged at 92/92.

Still different: `GetMethod(name)` with no parameter types and several overloads. The desktop raises
`AmbiguousMatchException`; this runtime returns the first name match. That is a wrong answer where a
refusal belongs, and it is the next thing to fix on this path.

### A MethodDef row's ParamList is not at a fixed offset

`wet_netmeta_param_owner` answers "which method declares this Param row", and it answered from the
MethodDef table by reading `ParamList` at a hardcoded `o + 12`. A MethodDef row is
`RVA(4) ImplFlags(2) Flags(2) Name(#Strings) Signature(#Blob) ParamList(#Param)` -- and in mscorlib
BOTH index columns are four bytes (the heaps are large), so `ParamList` lives at `o + 16`. The read
at `o + 12` landed inside the Signature index, so every owner it produced was a number taken from a
blob offset.

Measured consequence: Param row 18901, declared by `EventSource::GetName` (MethodDef 13437), was
attributed to MethodDef 1625, and `ParameterInfo.ParameterType` for it answered
`IFormatProvider` where the desktop answers `Type`.

Two things were checked before changing it, so this is not a guess:

* The Param table here has **no** Owner column. Its stride is provably 8 -- `(next_table_off - off) /
  nrows` equals the model's `rowsize` exactly (8 for `#Param` over 38810 rows, 18 for `#MethodDef`
  over 29257) -- and the bytes of a row are exactly `Flags Sequence Name` with nothing left over.
  ECMA-335 II.22.33 lists `Owner`, but this image does not carry it, so ownership must come from the
  MethodDef ranges.
* The column widths are read from the heap-size flags (`wide_str`, `wide_blob`) and the ParamList
  width from the Param row count, never assumed to be two bytes.

After the fix `GetName`'s parameter answers `Type`, as the desktop does. The parameter-owner lookup
is not a detail: any reflection walk that reads member signatures goes through it.

### Named arguments in a custom attribute are applied through the setter

A custom attribute blob is `Prolog 0x0001`, the fixed arguments, `NumNamed` (a u16), then that many
`NamedArg` (ECMA-335 II.23.3): a kind byte (`FIELD 0x53` / `PROPERTY 0x54`), a `FieldOrPropType`, a
SerString name, and the value. This runtime refused any attribute that carried one, which was the
right refusal -- an attribute missing an argument prints a default, and a default is a wrong value --
but it left `[EventSource(Name = "...")]` unread, so every provider name came out empty.

The constructor now runs first, then each named argument is decoded and applied to the instance
through the property's setter (`wet_netmeta_props_of_type` -> `setter` -> `run_in_image`). A `FIELD`
named argument still refuses, because storing it needs the frame's slot rules and a wrong store is
worse than the refusal. An `ENUM` type byte (`0x55`) reads its underlying element from the enum's
`value__` field; a boxed `TYPE` (`0x50`) refuses.

Measured on `typeof(FrameworkEventSource).GetCustomAttributes(false)` -- byte-identical to the
desktop now:

```
CLR: attrs=2 name='System.Diagnostics.Eventing.FrameworkEventSource'
WET: attrs=2 name='System.Diagnostics.Eventing.FrameworkEventSource'
```

Also measured: `EventSource.GetName(typeof(ActivityTracker))` answers `ActivityTracker` on the
desktop (no attribute -> the type's own name) and throws `NullReferenceException` here. That is the
next defect on this path, not a consequence of this one.

### The call ring is a log of entries, not a stack

`vm->callring` records bodies as they are ENTERED and is never popped on return, so a trace that
prints it in reverse order looks like a stack but is not one: entries from calls that already
returned sit next to live frames. Reading it as a stack attributed the seven `dtest-*`
`ArgumentException`s to `Statics::CheckName` for several turns.

Measured, with operands printed at the branch in question (`WET_CMP`):

```
[cmp] k=0x30 v1=0 v2=-1 take=1 ka=1 kb=1 sp=0
```

`CheckName`'s own IL is `... callvirt String::IndexOf ; bgt.s ret`, and with `IndexOf` answering -1
the branch IS taken, so that body returns normally and throws nothing. The ArgumentException's
message string (`0x7000180E`) is reached only on the other side of that branch, which this run never
takes. The ring entry therefore came from an EARLIER, completed call.

Rule for later work: a ring entry is evidence that a body ran recently, never that it is on the
stack now. Stack attribution needs a real stack walk, or a trace inside the suspect body.

## An intrinsic cannot yet build a framework object

Three refusals keep surfacing in different clothes, and they are one gap:

- `System.AppDomain::get_SetupInformation` (3 programs) must answer an `AppDomainSetup`
  instance filled from the host, not a name.
- `System.Environment::GetVersion` (behind the eleven `dynamic` programs) must answer a
  `System.Version`.
- `Microsoft.Win32.UnsafeNativeMethods::GetTimeZoneInformation` (3 programs) must fill a
  `TimeZoneInformation` whose fields are **not** a flat blob.

`raise_bcl` shows why this bites: an exception raised from C is an object with `type_row=0`
and `img=255` carrying only a name, because there is no way for an intrinsic to run a managed
constructor. `obj_new` can allocate, but nothing maps "the type named `X`" to its field table
and slot numbers, so a C-side caller cannot fill one either. Until that helper exists
(`alloc_bcl_object(vm, rt, "System.AppDomainSetup", &row, &img)` plus a set-field-by-name),
every InternalCall that answers an object stays refused, one program group at a time.

### `TimeZoneInformation` is marshalled, not memcpy'd

Checked against referencesource (`microsoft/win32/win32native.cs`): .NET Framework declares

```csharp
[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
internal struct TimeZoneInformation {
    [MarshalAs(UnmanagedType.I4)] public Int32 Bias;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string StandardName;
    public SystemTime StandardDate;
    [MarshalAs(UnmanagedType.I4)] public Int32 StandardBias;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string DaylightName;
    public SystemTime DaylightDate;
    [MarshalAs(UnmanagedType.I4)] public Int32 DaylightBias;
}
```

`StandardName` is a **managed string** marshalled inline as `WCHAR[32]`, so the managed object
and the Win32 buffer do not share a layout: passing `o->xb` at kernel32 would write a
`WCHAR[32]` where the runtime holds a reference. The call must go into a local 172-byte buffer
and then be unpacked field by field (Bias @0, StandardName @4, StandardDate @68,
StandardBias @84, DaylightName @88, DaylightDate @152, DaylightBias @168).

### Sequential layout has no offset table

`ExplicitLayout` types carry a FieldLayout row per field, which `wet_netmeta_field_layout_offset`
reads. `SequentialLayout` carries only field ORDER: offsets must be computed (each field aligned
to its own size, nested value types sized recursively, `ByValTStr`/`ByValArray` counted at their
declared size, the whole padded to the largest alignment). `Marshal.SizeOfHelper` currently
approximates this by summing field widths; the exact computation is the same piece of work.

### A reflection proxy is not a `RuntimeMethodInfo`

`RuntimeMethodInfo::get_Signature` is real IL that reads `m_signature` (slot 8). A method handle
here is a `WOBJ_BOX` with `ek=0xFD`, zero slots and the declaring type row, so the read refuses
with `kind 0xFD with 0 slot(s)` (6 programs: `gtest-etree-05/20`, `test-562`,
`test-async-14/18/56`, the latter three on builders, `kind 0xE6`). Either the proxy must carry
the field-table size of the type it stands for, with its payload kept out of band, or the
accessors (`get_Signature`, `GetParameters`, ...) must be answered from metadata directly.

### Tracing is a performance change

`intrin_find` runs on every call. A `getenv("WET_INTR")` added there to see why a
`System.Environment::GetVersion` entry never matched turned `zzperf` from `same` into
`TIMEOUT: still running after 30000 ms` while all 92 other programs stayed green. Diagnose with a
static flag compiled in (or a print outside the loop), and after adding any trace re-read the
suite totals, not just the probe that motivated it.

### The layout engine, specified

Four walls wait on one function, so its rules are fixed here rather than rediscovered:

- Fields in metadata order; the type alignment is its largest field alignment, capped by
  `StructLayout.Pack` (absent → **8**, verified against the `StructLayoutAttribute` docs and the
  2004 MSDN note: "the default packing size is eight bytes").
- Each field starts at the next offset that is a multiple of `min(fieldSize, Pack)`; the total is
  padded to the type alignment. `StructLayout.Size`, when present, overrides the total.
- Scalar sizes: `bool`/`i1`/`u1` 1, `char`/`i2`/`u2` 2, `i4`/`u4`/`r4` 4, `i8`/`u8`/`r8`/native 8.
  A reference is pointer-sized (8 here) — **unless** it carries `[MarshalAs]`.
- `UnmanagedType.ByValTStr` + `SizeConst` is inline `SizeConst * 2` bytes under `CharSet.Unicode`
  and `SizeConst` bytes under Ansi; `ByValArray` + `SizeConst` is `SizeConst * elementSize`. Both
  live in the **FieldMarshal table (0x0D)**, which this metadata layer does not read yet — that
  read is what makes `OSVERSIONINFO.szCSDVersion` and `TimeZoneInformation.StandardName`
  measurable, and it is the reason filling those structs by field order produced a wrong value.
- A nested value type is laid out by recursion (its own size and alignment), not as a pointer.

Until FieldMarshal is read, a struct containing a marshal-attributed string must stay
**unmeasurable** (return 0), and callers keep their previous behaviour rather than a guess.

### `AppDomain.get_SetupInformation`, ready to implement

Measured with `build/fmprobe.exe <mscorlib> AppDomainSetup` (17 instance fields, printed):

```
_Entries 934   _LoaderOptimization 935   _AppBase 936
_AppDomainInitializer 937   _AppDomainInitializerArguments 938
_ActivationArguments 939    _ApplicationTrust 940   ...
```

`ApplicationBase`'s getter reads `_AppBase` directly, so an intrinsic can answer without running
`AppDomainSetup`'s constructor: build the object with `bcl_obj_make(vm, rt, "System.AppDomainSetup",
names, vals, nv)` and set `_AppBase`. `_Entries` is the ordered dictionary the *setters* use and is
correctly null on an object the host filled.

Strings come from `mk_str(vm, rt, const int64_t *units, int n)` after `u8_units(utf8, units, cap)`
— both already in `wet_ilvm.c`.

**Blocked on one lookup:** the value must be the *guest* assembly's directory, and that path has to
come from the VM's own record of the loaded image (the desktop answers
`AppDomain.CurrentDomain.SetupInformation.ApplicationBase` with a trailing backslash). Using this
host process's own module path would be a wrong value, so the intrinsic must refuse until the image
path is found in the VM state rather than guessed.

### Refuted on the `dtest-005` `ArgumentException`

Two guards in `Marshal.SizeOf` were checked directly, both identical to the desktop:
`typeof(int).GetType()` = `System.RuntimeType` with `IsInstanceOfType` true, and `IsGenericType`
false for non-generic types (true for `List<int>` and `List<>`). The exception is thrown below both,
so it is neither the RuntimeType check nor the non-generic check.

### The registry wall, measured

Three programs (`gtest-optional-24`, `test-74`, `test-async-80`) now stop at
`Microsoft.Win32.Win32Native::RegOpenKeyEx` row 168 (`flags=0x2093`, no body), called from
`System.AppContextDefaultValues::TryGetSwitchOverridePartial` row 526 — the compatibility-switch
lookup that reads `HKLM\SOFTWARE\Microsoft\.NETFramework` for `Switch.*` values.

`Microsoft.Win32.SafeHandles.SafeRegistryHandle` declares **zero** instance fields: the `HKEY`
lives in the inherited `SafeHandle.handle`. So `bcl_obj_make` cannot fabricate one, and the missing
primitive is **call a managed constructor from an intrinsic** — the ctor `(IntPtr, bool)` runs
`SafeHandle`'s base ctor, which is IL this VM can already execute via `wet_ilvm_call`. That
primitive is reusable for any framework object whose state its own ctor sets.

The registry must be read for real rather than answered as "no switches configured", because a
machine that does set one would then be given a wrong answer. Finalizers never run here, so
`SafeHandle.ReleaseHandle` will not close the key: a leak, not a wrong value.

### Diagnostics: `[called from row=]` used to name the callee

The no-body refusal printed `vm->mrow`/`vm->mimg`, which are the *current* method, so it read as a
method calling itself (`row 168 ... called from row=168`) and sent a reader hunting a caller that
was already in hand. It now prints the frame below on the depth-indexed `stkrow`/`stkimg` stack and
says `[called from the entry point]` when there is none.

### Refusal census at 435 same / 6 differ / 104 refused

Grouped from `WET_CORPUS=hosted/mono ./build/gate.exe programs`; the head of the distribution:

- **8** `ldfld of field slot N on an object of kind 0xFD/0xFC with 0 slot(s)` — reflection proxies
  (`RuntimeMethodInfo::get_Signature` reads `m_signature` slot 8; `ParameterInfo` slot 13). The
  object exists with no slots because the proxy carries its type out of band; ldfld cannot read
  what was never stored, so either the proxy gets its type's field-table size with real payload or
  those accessors become intrinsics.
- **8** `ldfld ... kind 0xE6 with 3 slot(s)` (3 of these) plus 5 `IsCompleted: recv kind=5` — the
  `Task`/async state machine group; `tast_of` only recognises the builder-owned marker.
- **6** `dtest-*` escaping `System.ArgumentException` — the `dynamic`/`DynamicObject` cluster
  (`CallSite<T>.Create`); its frames do not compose into a stack because nested runs interleave,
  and it is the hardest group in the census.
- **4** `GetTimeZoneInformation: the TIME_ZONE_INFORMATION argument is not a byte image` — now
  reachable: the field table is measured (`ByValTStr` 0x17 SizeConst 32, nested `SystemTime`), so
  filling by field name is possible.
- **4** `Array.GetUpperBound: only a one-dimensional array has a modelled bound` — rank>1 arrays.
- **4** `castclass/isinst: kind=N ek=0xX rank=N n=N` — array-to-array casts.
- **4** `WaitForSingleObject would block` — threading.
- **3** `Assembly.GetManifestResourceStream('codepages.nlp')` — embedded resources.
- **2** `CreateFile has no body` — file I/O.

### Reading a refusal: the FIRST failure is the one you get

`fail()` keeps the first message and drops every later one (`if (vm->error) return;`). Every
"extended the refusal text and no message appeared" measurement in this project is therefore only
valid when nothing failed earlier on that run. The reliable instrument is the trace line:

```
WET_TRACE=1 ./build/runmain.exe prog.exe ... 2>&1 | grep '\[fail\]'
[fail] NullReferenceException (ToString on null) (method=11335 img=1)
```

That names the **method and image** of the first failure. On `gtest-056` it was
`System.Security.Util.StringExpressionSet::StaticProcessWholeString` (row 11335), not the
`String.Join`/`String.Replace` frame the message text suggested -- two turns were spent editing
intrinsics that were never reached. Rule: before editing a refusal site, run the trace and take the
`method=` from the first `[fail]` line.

`[tostring-null] argkind=1 i=47` -- a raw `ILV_I4` cell reaching `Object.ToString`. A raw primitive
cell IS its own box, so `i_obj_tostring` formats it; only a null `ILV_REF` is a null dereference.

### `SecurityRuntime.GetSecurityObjectForFrame`, measured

`ecall.cpp` maps `GetSecurityObjectForFrame` straight to `SecurityRuntime::GetSecurityObjectForFrame`
(the one entry in `gCOMSecurityRuntimeFuncs`). The managed declaration is
`FrameSecurityDescriptor GetSecurityObjectForFrame(ref StackCrawlMark, bool create)`.

The two callers differ in the `create` argument, and that difference is the whole behaviour:

- `PermissionSet::Assert/Deny/PermitOnly` pass **true** and `FailFast` when the result is null.
- `SecurityRuntime::RevertAssert` (row 7736, called from `PermissionSet::RevertAssert` row 7453)
  passes **false** and throws `InvalidOperationException("ExecutionEngine_MissingSecurityDescriptor")`
  when the result is null.

So answering **null** is only correct for `create == true`. For `create == false` the desktop
returns the frame's real descriptor and calls `RevertAssert()` on it, which is a no-op when the frame
holds no asserts. Measured consequence of returning null unconditionally: `gtest-056`/`gtest-072`/
`test-233` now get past the CAS wall and die at

```
[throw] from method row=7736 il=32 img=1 exc=System.InvalidOperationException
```

That is the missing-descriptor throw, i.e. our null was believed — the wrong answer is now visible
instead of hidden behind a refusal.

**Next step:** for `create == false`, build a `FrameSecurityDescriptor` (the type exists in mscorlib;
`bcl_obj_make` plus its ctor) and return it. Its `RevertAssert()` over an empty assert list is the
no-op the desktop performs. Do not answer null for `create == false` again.

Also measured on the same run: `[throw] row=14466 il=22 exc=System.ArgumentNullException` (a
`Hashtable.get_Item(null)` inside `PermissionTokenFactory::GetToken`) — that one is a **correct**
framework throw, and it is caught; it was not the escaping exception even though `exc_row` reported
14466 at first. The escaping throw is the *second* one, at row 7736.

### The `decimal?` refusal is nullable modelling, measured

`gtest-435`/`gtest-644` refuse in `Decimal.FCallCompare`. The instrumented compare prints, after
dereferencing both `ILV_ADDR` arguments:

```
[deccmp-deref] v0.kind=4 v0.i=0 d0=-1 d0n=-1 | v1.kind=4 d1=5 d1n=4
```

- `v1` is a real decimal: `WOBJ_VAL` with 4 slots. Correct.
- `v0` is a **null reference** (`kind=4 ILV_REF`, `i=0`).

The source explains it -- the program is a nullable value-type test, not an arithmetic one:

```csharp
DateTime? dt = null;
decimal? D1 = null;
```

So a `Nullable<decimal>` with `HasValue == false` is handing a **null reference** where the
comparison needs `default(decimal)`. `wetdec_read` refuses, and refusing is right: comparing a
decimal against null as if it were zero would be a wrong value.

Rule: for a value-type argument the NULL REFERENCE case means `default(T)` of the declared type, not
"no object". Fix the representation at the nullable unwrap, not in `Decimal`.

Also measured on the same path: `FCallCompare(ref decimal, ref decimal)` really is by-ref -- both
arguments arrive as `kind=5 ILV_ADDR` -- so the dereference added before `wetdec_read` is required
regardless of the nullable fix.

### The 8-program `ldfld … 0 slot(s)` group, identified

Measured on `gtest-optional-01`:

```
REFUSED: ldfld of field slot 13 on an object of kind 0xFC with 0 slot(s)
         [row=18493 img=1 type_row=1 frow=7677]
Field row=7677 owner='System.Reflection.RuntimeParameterInfo' flags=0x102100 name='m_noMetadata'
method row=18493 = System.Reflection.RuntimeParameterInfo::GetDefaultValue
```

So the group is **ParameterInfo**: the receiver is an `ek == 0xFC` proxy from `mk_row_token`
(with no slots), and `RuntimeParameterInfo.GetDefaultValue` reads `m_noMetadata` off it. The proxy
is a token carrier, not an instance, so every declared field read on it refuses -- correctly, since
inventing `false` for `m_noMetadata` would claim metadata exists for every parameter.

**The enabling primitive is a Param Row Constant lookup**, which this metadata layer does not have:
`wet_netmeta_field_constant` reads table 0x0B for FIELD rows, and `CODED_HASCONSTANT` already
covers `{Field, Param, Property}` -- so the HasConstant tag 1 path is the missing branch, not a new
table walk. With it, `GetDefaultValue` is: HasDefault (Param Flags 0x1000) clear -> DBNull.Value,
otherwise the table 0x0B value boxed per its element type.

Order: add `wet_netmeta_param_constant` beside `wet_netmeta_field_constant` -> verify with a probe on
a parameter that HAS a default (`optional-01` exists for exactly this) -> then either give the proxy
a real payload or make the parameter accessors intrinsics. Do not answer `m_noMetadata = false`.

## A field's offset is metadata, and a field's type is not the first byte of its signature

Reading mscorlib's own code page table (`codepages.nlp`) put two layout facts under the knife, and
both had been assumed rather than read:

- **`CodePageDataFileHeader` and `CodePageIndex` are EXPLICIT layouts.** Their offsets are the
  FieldLayout rows (II.22.16), not a sequential walk: the header puts `TableName` at 0, `Version`
  at 0x20, `CodePageCount` at 0x28 and the index array at 44, while the sequential walk produced
  0/2/4/6/8 and read the file's UTF-16 name text as an index entry. `CodePageIndex` is
  `char CodePageName[16]` at 0, `short CodePage` at 0x20, `short ByteCount` at 0x22 and
  `int Offset` at 0x24 — 40 bytes, which the measured pointer stride of 40 confirmed.
- **A FIELD signature starts with the FIELD calling convention byte 0x06**, and the element type
  is the byte after it (II.23.2.4). Taking the first byte as the type made every `int` field look
  like an `int16`: `CodePageIndex.Offset` came back as the low half of 120904 sign-extended,
  **-10168**, instead of the offset. The read itself was four bytes wide; only the decode was two.

And the resources block stores each resource **length-prefixed**: at mscorlib's `codepages.nlp`
offset 390040 the first four bytes are 612764, and 390040 + 4 + 612764 is exactly the end of the
1002808-byte block. The prefix is used only when that arithmetic is exact, so a resource that is
not prefixed is read as-is rather than shifted by four invented bytes.

With all three, `Encoding.GetEncoding(437)` finds 437 at index 33 of 109 entries and builds the real
SBCS encoding; the three programs now stop further in, at `SBCSCodePageEncoding.LoadManagedCodePage`
wanting `Win32Native.CreateFileMapping` for the shared `prcp.nlp` section. Measured: corpus
**467 same / 14 differ / 64 refused**, suite **92/92** — no count moved, because the wall moved.

## The shared section, read from the metadata instead of from the IL

`nativeCreateOpenFileMapping` answers **the mapped address**, not a status code. Its own metadata
says so: row 12121's signature is `00 03 0F 05 0E 08 10 18` — static, three parameters, return
`0F 05` = `int32*` — i.e. `static extern unsafe int* nativeCreateOpenFileMapping(string, int,
out IntPtr)`. `GetSharedMemory` (sig `20 01 0F 05 08`, also `int32*`) returns the local the call
filled: `ldloc.2; ret`. Reading that as "return the HRESULT" inverted the contract; answering `1`
made the caller add its offsets to 1 and dereference 0x10201.

Two rules follow, and they are symmetric:

- **The return kind must be I8.** An I4 cell holding a 64-bit address truncates at the caller's
  first `add` — measured: the deref went through 0x89E20200 instead of 0x21D6FD30000.
- **`stind.*` takes a native int as well as a managed pointer** (III.4.9), exactly as `ldind.*`
  does. Refusing one while accepting the other stopped the section's own initialization marker.

Then `GetFileType` answers as the OS answers it (this process's stdout is a pipe: handle 740 → 3),
and `System.Mda.IsStreamWriterBufferedDataLostEnabled` answers false, because an MDA only runs when
a debugger session enables it (Microsoft Learn, "streamWriterBufferedDataLost MDA") — it changes no
correct program's output. The codepage table is now **filled from `prcp.nlp`** into the real
section, and `Encoding.GetEncoding(437)` hands `Console.Out` a genuine SBCS encoding.

## A name-keyed intrinsic must not answer for a body it did not model

`Encoding.GetBytes` was refused on an encoding "this runtime does not model" — but
`SBCSCodePageEncoding::GetBytes` is IL this interpreter had just finished preparing the tables for.
Two rules:

- **A `callvirt` names the receiver's runtime type** (III.4.2). When that type declares the method
  itself **with IL**, that declaration is the target; a base-type intrinsic may answer only for a
  bodyless (abstract/native) declaration, which is exactly what a marker encoding has.
- **An encoding we do not model may still be one the framework models.** `GetBytes`/`GetString`
  delegate to the receiver's own declaration (depth-capped, so a delegation that comes back to the
  same body refuses instead of looping) rather than refusing a call the framework can run or
  inventing bytes for a page whose tables nobody read.

Two more members of the same family, each answerable:

- `String.CopyTo(int, char[], int, int)` — the one String method that writes into a caller's buffer.
  Its checks and their **order** are the reference's: null destination, then the three negative
  indices, then the two ranges, because a caller with two faults sees the first one the reference
  checks and a different exception name is a wrong answer even when a refusal is defensible.
- `Buffer.InternalBlockCopy(Array, int, Array, int, int)` — the InternalCall behind `Buffer.BlockCopy`,
  a **byte** copy between primitive arrays. Our arrays carry one element per cell, so the copy is
  element-wise and only where the byte arithmetic is exact (same element size, offsets and count
  whole multiples of it); a raw byte copy between `int[]` and `byte[]` refuses rather than treating
  a cell as a byte range.

Measured: **test-358, test-partial-31, test-xml-027 moved REFUSED → DIFFER** — the direction the
census is supposed to move first. Corpus **467 same / 17 differ / 61 refused**, suite **92/92**.

Next wall, named by measurement: test-358 now reaches `EncoderNLS.GetBytes` and delegates into
`SBCSCodePageEncoding::GetBytes`, which returns 0 bytes — so the writer flushes an empty buffer and
prints nothing where the reference prints `1.97626258336499E-323` twice. The call arrives through a
MemberRef (`c.row == 0`, `cc=0x20`, 5 parameters) whose arguments read
`(ref, addr, i4, addr, i4, ref)`, while the delegated body took a 5-parameter signature whose
parameter list has not yet been read from the blob: **dump the MemberRef's signature** before
touching the delegation again — with a name+arity key, "same name, same arity" is not "same method".

## Pointer comparisons have unsigned forms, and the encoder loop is written with them

`blt.un` is how every buffer loop in the framework is spelled — `for (; chars < charsEnd; chars++)`
in `SBCSCodePageEncoding::GetBytes` is `ldarg.1; ldloc.2; blt.un`. The branch table folded the long
forms onto the short ones (`0x3B..0x44` → `0x2E..0x37`) and then implemented only `0x2E..0x33` when
either side was a pointer or a raw address, with `default: 0`. So every unsigned comparison of two
addresses answered **false**: the encode loop never ran, `GetBytes` returned 0 for a non-empty
string, the writer flushed an empty buffer, and the program printed nothing where the reference
printed `1.97626258336499E-323` twice.

With `0x34..0x37` implemented (`bge.un` = `!(a < b)` … `blt.un` = `!(a >= b)`, ECMA-335 III.4.2),
**the first line is now byte-identical to the reference**.

## "Same name, same arity" is not "same method"

`Encoding.GetBytes` has a five-parameter pointer overload (`GetBytes(char*, int, byte*, int,
EncoderNLS)`, sig `20 05 08 0F 03 08 0F 05 08 12 A9 A4`) and a five-parameter array overload, and
delegating one's arguments into the other's body is a **wrong value**, not a slow answer. The
delegation now parses the target's own signature (`wet_sig_method.params`, the parser's names:
`int32`, `char`, `char*`, `string`, `class <table>#<row>`) and requires every argument to fit its
parameter kind, refusing by name and position when one does not:

> `GetBytes delegated to row 26836 whose parameter 2 is 'char*' but the argument is kind 4`

Measured: corpus **467 same / 14 differ / 64 refused**, suite **92/92** — the three programs that
had reached DIFFER are back to REFUSED for a reason that is *further along*, and the census note
that goes with it: the gate counts an unhandled exception as REFUSED, so "refused" here means
"printed the right first line and then raised", not "refused to start".

## Named next wall: culture data

All three now stop at the same place, and it is not the encoder:

```
UNHANDLED: System.IO.IOException
  raised in row=11857 il_0025            (System.Globalization.CultureInfo::.ctor)
  stack: … 15741 Thread::get_CurrentCulture → 15743 GetCurrentCultureNoAppX
         → 11883 CultureInfo::get_DefaultThreadCurrentCulture → 11941 .cctor
         → 11851 Init → 11853 InitUserDefaultUICulture → 11872 GetCultureByName
```

`CultureInfo::.ctor` at il_000E tests its `name` argument and throws at il_0025 when it is null; the
name came back null from the culture lookup. Two separate things to measure before touching it:
the exception the framework actually throws there (`newobj 0x060009A6` — the reporter's own label
says `System.IO.IOException`, and a wrong exception NAME is a forbidden failure in its own right),
and where the current culture's name is supposed to come from.

### What the trace says, measured rather than assumed

After the unsigned-pointer fix, `test-358` prints its first line byte-identically and then stops.
`WET_TRACE` gives the throw and the ring:

```
[throw] from method row=5780 il=536 exc=System.IO.IOException
  callers: … __ConsoleStream::Write/5764 … __Error::WinIOError/5780
           Win32Native::GetMessage/28 … CultureInfo::get_UserDefaultCulture/11878 …
[throw-slot] 3 obj=3 "String reference not set to an instance of a String."
```

Two facts worth separating, because they are two different defects:

- The **message** carried by the thrown object is `ArgumentNull_String`'s
  ("String reference not set to an instance of a String.") — the text `CultureInfo::.ctor` produces
  when its `name` argument is null. So `vm.exc_name` (`System.IO.IOException`) and the object's own
  message disagree: the exception reporter is naming an exception that was raised earlier and caught.
  A stale name is a forbidden failure by this repo's own rule, and it is fixed before the culture
  work, not after it.
- The Win32 path shows `__ConsoleStream::Write` reaching `__Error::WinIOError`. Our `WriteFile`
  intrinsic records a `[writefile] … failed` line when the OS refuses the write, and **it never
  printed**, so the OS write did not fail: the error code WinIOError is dressing came from elsewhere
  in that path.

Next measurements, in order: (1) clear `vm.exc_name` when a caught exception is resumed so the
reporter never shows a tombstone; (2) find which `MakeHRFromErrorCode` source feeds
`__ConsoleStream::Write` in this window; (3) then the culture name itself
(`CultureInfo::get_UserDefaultCulture` / `GetCultureByName(null)`).

## Working the refused set from the back: `Type.FindMembers` (test-xml-037/038)

Back to front means the last two refused programs first, and both are the same call:
`typeof(XmlDocument).FindMembers(MemberTypes.All, ..., Type.FilterName, "NodeInserted")`.
Running it instead of refusing it exposed four separate holes, each named by its own measurement:

1. **A string is a System.String, but `isinst` said no.** A string object carries no type row
   (`obj_new(…, WOBJ_STR, 0, n, 0)`), so `is_a(rt, 0, StringRow)` was false and mscorlib's own
   `__Filters.FilterName` threw `InvalidFilterCriteriaException` on a criteria that really was a
   String. The same-image `isinst` path now answers a string from String's own InterfaceImpl rows
   (via a synthetic object carrying String's real row), and String being sealed makes "no" a
   definite answer for every other class.
2. **`RuntimeTypeHandle.IsInterface`** (InternalCall, row 4598): one bit of the TypeDef flags,
   `TypeAttributes.Interface = 0x20`, asked by `MemberInfoCache`1::GetListByName`.
3. **`RuntimeTypeHandle.GetToken`** (row 4578): the TypeDef token, `0x02000000 | row`.
4. **`RuntimeType.GetMethods` / `GetFields`** were not answered here, so mscorlib's member cache ran
   and needed `_GetMetadataImport` — the native metadata engine this runtime deliberately does not
   have. Both now answer from the metadata, the way `GetProperties` already did.

Measured after all four: the next wall is `RuntimeType::GetEvents` (row 4406) →
`RuntimeTypeCache::GetEventList` → `MemberInfoCache`1::PopulateEvents` → `_GetMetadataImport`. That is
the honest next step and it is a table we do not parse yet: **EventMap 0x12 / Event 0x14** (II.22.12,
II.22.14) with MethodSemantics AddOn 0x08 / RemoveOn 0x10 / Fire 0x20, plus a `RuntimeEventInfo`
handle (ek 0xFE is the PropertyInfo marker — the event handle needs its own, and `get_MemberType`
answers 16 for 0xFE and would need 2 for it). `NodeInserted` is an event, so the answer cannot be
right without it.

Corpus and suite unchanged at **467 / 14 / 64** and **92/92**.

### The Event table, and the member handle's GetType

`RuntimeType.GetEvents` reached mscorlib's member cache and stopped at
`RuntimeTypeHandle._GetMetadataImport`; `GetNestedTypes` stopped at `ModuleHandle._GetMetadataImport`
the same way. Both are now answered from the metadata, and the two programs at the back of the
refused list are **SAME**:

```
same     test-xml-037.cs      System.Reflection.RuntimeEventInfo ×2
same     test-xml-038.cs      System.Reflection.RuntimeEventInfo
```

What that took, in the order the measurements named it:

- **EventMap 0x12 / Event 0x14** (II.22.12, II.22.14) parsed in `wet_netmeta.c`, with the
  MethodSemantics pass reading **tag 0** as the event (tag 1 is the property) and the three bits
  0x0008 AddOn / 0x0010 RemoveOn / 0x0020 Fire. The row's TypeDefOrRef column is the *delegate* the
  event carries, not the type that owns it, so it is deliberately left undecoded.
- **Accessibility lives on the add method, not the Event row.** EventAttributes has no accessibility
  bits at all; filtering on the Event row's own flags answered every event as public. The filter now
  reads the AddOn method's MethodAttributes (Public 6 in the 0x0007 mask, Static 0x0010), and an
  Event whose add row cannot be parsed refuses rather than guessing.
- **`Type.GetEvents` had to be registered on `System.Type`**, not only on `System.RuntimeType`: the
  call site's MemberRef names `System.Type`, which is bodyless, so that is where the intrinsic lookup
  happens (`intrinsic 0 (replace=-1)` in the trace was the missing registration); dispatch only falls
  back to RuntimeType's body afterwards.
- **A member handle's `GetType` must name its Runtime*Info class.** `mk_prop_handle` stores the
  metadata row in `type_row`, and `i_obj_gettype` read it as a TypeDef row — which is exactly the
  "single control byte" the old comment described. Member handles (FieldInfo 0xFB, ParameterInfo
  0xFC, MethodInfo 0xFD, PropertyInfo 0xFE, EventInfo 0xF0) now answer GetType through
  `recv_runtime_type`, the same table that already knew which class each marker is.
- **EventInfo needed a marker**: 0xFB..0xFE were taken, so events use **0xF0**, stated in one place
  (`recv_runtime_type`), with `get_MemberType` answering 2 and `MemberInfo.get_Name` forwarding to
  the Event row.

Corpus: **469 same / 14 differ / 62 refused**. Suite unchanged at 92/92.

### Two natives answered the wrong CONTRACT, and three programs became SAME

`test-358`, `test-partial-31` and `test-xml-027` were all stopped by the same pair of mistakes, both
of which looked like working code because both returned a plausible number:

- **`CultureInfo.InternalGetUserDefaultUILanguage(IntPtr)`** is a QCall that *writes the culture name
  through the string handle* the caller built with `JitHelpers.GetStringHandleOnStack`, and answers
  **bool**. The intrinsic answered the **LANGID**. The framework's own `GetUserDefaultUILanguage`
  (row 11937) read that nonzero int as `true`, returned its still-null local, and
  `CultureInfo::.ctor` threw `ArgumentNullException` for the current culture — which is a
  `Console.WriteLine` of anything that formats. It now writes the OS's own name
  (`GetUserDefaultUILanguage` → `LCIDToLocaleName`) and answers true, or false so the framework
  takes its documented fallback.
- **`__ConsoleStream::WriteFileNative`** answers **0 or a Win32 error code**, not the number of bytes
  written: `__ConsoleStream::Write` reads the result as `int errorCode` and calls
  `__Error.WinIOError(errorCode)` when it is nonzero. Answering "23 bytes written" made every
  successful write throw `IOException`. A genuine `WriteFile` failure now hands back
  `GetLastError()` so the framework raises its own catchable `IOException`.

Corpus: **472 same / 14 differ / 59 refused** (three REFUSED → SAME, no other program changed).
Suite 92/92. `test-358` now prints `1.97626258336499E-323` twice, byte-identical to the reference.

### A generic parameter is a `System.Type`, and its attributes hang off a GenericParam row

`test-partial-26` called `ga[0].GetCustomAttributes(false)` on the answer to
`MethodInfo.GetGenericArguments()`. The runtime already modelled a generic parameter as a Type
object with `type_row == 0` and its GenericParam row in `etok` — but "no type row" is also the test
for "this is a string", so the callvirt branch looked the method up as
`System.String::GetCustomAttributes/1`, found nothing, and refused. Two corrections:

- the callvirt string branch now keys on whether the receiver is a **generic parameter** (then it is
  `System.Type`, and Type's virtual targets are the ones to look up) rather than on the absence of a
  type row;
- `i_type_getattrs` reads attributes from where a generic parameter's actually live: the
  HasCustomAttribute **tag 19** (GenericParam row), not tag 3 (TypeDef row).

Corpus: **473 same / 14 differ / 58 refused**. Suite 92/92.

### MoreSects is a fat-header flag: a tiny method has no EH table

`wet_cil_eh_parse` re-read the header flags for a tiny-format method by testing `flags & 0x08` on the
one-byte header. That byte is `Size<<2 | CorILMethod_TinyFormat(0x02)` — the size lives in bits 2..7,
so a 5- or 7-byte method always has bit 3 set by its own length. The parser then read an EH section
header out of the opcodes that follow and produced clauses like

```
[eh]   [12] kind=0 try=il_8A1C..il_8A27 handler=il_0200 done=0
REFUSED: catch clause names a token this interpreter cannot match (token=0x34782802 tbl=0x34)
```

which is what stopped `test-async-80` in mscorlib's 7-byte `Task.Run`. ECMA-335 II.25.4.2 gives the
tiny header no flag positions beyond the two format bits, and II.25.4.6 attaches the EH table to the
fat header's MoreSects — so a non-fat method now has no clauses, full stop. The earlier claim here
that a small header could carry sections (from "eight dtest-005 frames unwound with clauses=0") was
wrong: those frames have no EH table, and a wrong clause list is worse than an empty one.
`WET_EHDBG=1` prints `code_off/code_size/fat/flags/section kind/dsize/clause count` for every method,
which is what named it.

### `AppDomain.DomainManager` is null, and the synthetic one was a mistake

The runtime used to hand `AppDomain.get_DomainManager` a marker object (BOX, ek 0xE3, one empty
slot) to stop an earlier refusal. mscorlib's own consumer proves the live path is null:
`HostExecutionContextManager.GetCurrentHostExecutionContextManager` (row 15444) reads it into a local
and branches `brfalse` straight to `ldnull; ret`. With the empty marker, the framework asked that
object for `HostExecutionContextManager` instead — per-host state that cannot be invented. This
runtime simulates no CLR host, so **no AppDomainManager was ever installed** and the answer is null.

### `RoGetActivationFactory` answers REGDB_E_CLASSNOTREG

`AsyncCausalityTracer`'s type initialiser activates
`Windows.Foundation.Diagnostics.AsyncCausalityTracer` through `InternalGetActivationFactory` →
`Microsoft.Win32.UnsafeNativeMethods::RoGetActivationFactory`. There is no WinRT metadata resolver
here, so activation cannot succeed; returning `0x80040154` (not throwing from the VM) lets the
framework's own error handling run, exactly as on a desktop .NET Framework process without the
diagnostics class registered.

Corpus after these three: **474 same / 14 differ / 57 refused** (`test-async-47` REFUSED → SAME, no
program regressed). Suite 92/92.

### The async path now runs mscorlib's own `Task.Run`, and the ETW/pool natives it needs

Chasing `test-async-80` through the refused list turned up six natives and one field that the
framework's own initialisers needed, each measured by the refusal that followed the previous one:

- **`AsyncCausalityTracer` (mscorlib row 15893..)** — its initialiser activates
  `Windows.Foundation.Diagnostics.AsyncCausalityTracer` through `RoGetActivationFactory`; there is no
  WinRT resolver here, so the answer is `REGDB_E_CLASSNOTREG` and the framework's own catch runs.
- **`TplEtwProvider`'s initialiser** then registered its ETW provider and called
  `EventSetInformation`; both answer ERROR_SUCCESS with a handle no session can enable (the same
  bargain `EventRegister` already made — a failing status makes mscorlib throw from inside the
  initialiser).
- **`RuntimeModule`'s assembly field** is `m_runtimeAssembly` in .NET Framework mscorlib (Field row
  7616), not `_assembly`; the module object's slot was empty, so `module.Assembly` was null and
  `ReflectionExtensions.ReflectionOnly(null)` threw NullReferenceException. The slot is now filled
  from the image the module represents — the field's own meaning.
- **`Assembly.IsReflectionOnly`** is a native; every assembly this runtime loads is a normal load, so
  it answers false (and `ReflectionOnlyLoad` is not offered at all).
- **`ThreadPool.IsThreadPoolHosted` = false**, `InitializeVMTp(ref bool)` writes false and returns,
  `RequestWorkerThread` answers true: this runtime has no pool and runs work inline, which is who
  runs it.
- **`Task.Run` is modelled like `StartNew`** — mscorlib's own `Task.Run` builds a real Task and hands
  it to the CLR pool, which ended in "Result of a task built by mscorlib that has not completed".
  `Func<Task>` is unwrapped the way the reference unwraps it: the outer task takes the inner task's
  state and result.

Corpus: **476 same / 15 differ / 54 refused** (`test-async-80` and `test-async-61` REFUSED → SAME;
`test-async-56` REFUSED → DIFFER, which is the direction the policy asks for, and no program
regressed). Suite 92/92.

### `Interlocked.Exchange` was registered at an arity no overload has

The table held `{"System.Threading.Interlocked", "Exchange", 0, ...}` — zero parameters — while every
Exchange overload is `(ref T, T)`. A `call` resolved the normal way therefore found no intrinsic, ran
no body (the MethodDef is native), and left the caller **one value short**: the next instruction in
mscorlib's `Task::FinishContinuations` was `stloc.0` and underflowed
(`stack underflow: opcode 0x0A ... il_0010`, test-async-55). `intrin_find_loose` had been rescuing the
call sites that went through the bodyless-MethodDef road, which is why nothing caught it sooner.

Fixing the arity exposed the second half: an **unwritten field's value is the type's default, not
"void"**. `Interlocked.Exchange(ref m_continuationObject, sentinel)` on a field that was never written
answered a zeroed `wet_ilv` (kind ILV_VOID), and the caller's push is `rv.kind != ILV_VOID` — so the
answer was dropped again, identically. Exchange and CompareExchange now answer the default of the
value being exchanged when the slot is empty, which is exactly the field's declared type.

Corpus totals unchanged (476/15/54): test-async-55 runs further and stops at a different wall
(`ldind` on a null reference in `TaskCompletionSource.SetResult`), but both are contract fixes measured
to matter, and both are recorded in `docs/net-parity.md` rather than reverted.

### A canceled task is not a faulted task, and ContinueWith is answered at the call site

`test-async-32` asks three questions of a task object and this runtime answered two of them wrongly:

- **`AsyncTaskMethodBuilder.SetException` marked EVERY exception FAULTED.** The reference separates
  `OperationCanceledException`: the task becomes CANCELED, `IsCanceled` answers true, `Exception`
  stays null, and a continuation sees that. The name is read off the exception object itself and
  compared to `System.OperationCanceledException`; state 3 is canceled.
- **`get_IsCanceled` was a constant `false`** (it shared `i_false_` with other getters). It now reads
  the state slot: 1 completed, 2 faulted, 3 canceled.
- **`get_Exception` was not modelled at all**, so a faulted task's `Exception` read a field the marker
  does not have and came back null (`return 22`). It now builds the `AggregateException` the
  reference returns, with the fault in `m_innerException` — the field that type declares, so its own
  `InnerException` reads it back.
- **`ContinueWith` could not be resolved by name and arity**: mscorlib declares two overloads of two
  parameters that differ only by the delegate type (`Action<Task<T>>` vs `Func<Task<T>,TResult>`), and
  the MemberRef names neither. The call site knows the argument, so it is answered there: the
  continuation runs now with the antecedent as its only argument — which is what
  `ExecuteSynchronously` asks for — and the returned task carries the continuation's outcome.

`test-async-32` prints `ok`. Corpus **477 same / 15 differ / 53 refused**, suite 92/92.

### The CA decoder: null SerStrings, narrow integrals, name/arity gaps, and how an array is built

Four refusals out of `GetCustomAttributes` were one function reading slightly less than the blob
format defines (ECMA-335 II.23.3):

- **`0xFF` is the null `SerString`**, not a length. `[Attr(null)]`, and an `object` argument whose tag
  is `0x0E` and whose value is null, refused with "argument whose element type is 0x1C". The answer
  is a null reference; an empty string would be a different value (test-492).
- **The narrow integrals are legal attribute arguments** and the blob stores them at their own
  width: `byte`, `sbyte`, `short`, `ushort`, `char`. Only int32/int64 were read, so a `byte`
  argument refused ("element type 0x05"). Each is now extended the way its ECMA type says, and
  U4 no longer sign-extends (test-492: `Test.My1Attribute` … `Test.My2Attribute`, matching the
  reference).
- **`0x51` is FieldOrPropType's BOXED** — the spelling a NAMED argument of type `object` uses, where
  a fixed argument uses `0x1C`. Both hold a TaggedObject and are now read by the same case. A boxed
  ARRAY carries its element type after the tag (`1C 1D 0D …`), which the reader now consumes
  (test-39).
- **Named FIELD arguments were not applied at all** ("applies only PROPERTY arguments with a
  setter"). A field named argument stores straight into the slot `base_slots + fslot` — there is no
  setter to run — and the instance is sized for the whole chain before its ctor runs, so the slot is
  inside it.

Two more came out of printing what the decoder built:

- **An array built from a CA is built like `newarr` builds one**: `ek` is the kind of its SLOTS
  (ILV_I4/I8/R8/REF) and the element's identity is the token it records (`0xFF00000D` for double).
  Storing the ECMA element code in `ek` made `(double[])` a failed cast — `arr->ek == want4`
  compares slot kinds — and left ToString unable to name the array (test-39).
- **`Console.Write(char[])` writes the characters**, not the array's type name; the element token
  says which array is a char array (test-273 prints an attribute's `char[] Separator`).

Corpus **481 same / 15 differ / 49 refused** (test-492, test-329, test-39, test-273 REFUSED → SAME),
suite 92/92.

### Culture data, one native at a time -- and an assembly object that has to be ONE object

`dtest-046`/`dtest-035` walk mscorlib's culture machinery, and each refusal named the next native:

- **`CultureInfo.nativeGetLocaleInfoExInt(string, int)`** is `GetLocaleInfoEx` with
  `LOCALE_RETURN_NUMBER`; the answer is the number the OS writes into the buffer, 0 for a field it
  does not know (the reference's own default). `nativeGetLocaleInfoEx(string, int)` — the sibling in
  *this* mscorlib build — answers the field as a **string** (2 arguments, not a buffer).
- **`DateTime.LegacyParseMode()`** is an InternalCall the CLR answers from the AppDomain's compat
  configuration; its default is FALSE, which is why `DateTimeFormatInfo.InitPreferExistingTokens`
  returns false unless a legacy switch is set (referencesource: datetimeformatinfo.cs).
- **`CalendarData.nativeGetCalendars(string, int, CalendarId[])`** — three arguments, and the second
  is the locale's default calendar, handed in by the framework's own caller. One calendar is
  answered, the id it was given (or the OS's `LOCALE_ICALENDARTYPE` when that says nothing).
- **`Type.GetGenericArguments` on an OPEN definition** was a refusal ("stores one row per open
  type"): the answer is the definition's own generic parameters, which this runtime already builds
  Type objects for (`mk_gparam_token` — the GenericParam row and its image), the same ones
  `MethodInfo.GetGenericArguments` answers. `gtest-385` becomes SAME.

And one that was not a native at all: **`RuntimeAssembly` handles must be ONE object per image**.
mscorlib's `CultureInfo.CheckDomainSafetyObject` compares `obj.GetType().Assembly` with
`typeof(CultureInfo).Assembly` using `!=` — plain reference equality, since `Assembly` overloads
nothing — and a fresh handle per call made the same assembly unequal to itself, raising
InvalidOperationException from inside `CultureInfo`'s constructor.

Corpus **482 same / 15 differ / 48 refused**, suite 92/92.

### A parameter with no Constant row has a default: `DBNull.Value`

`ParameterInfo.GetDefaultValue` on a parameter with no Constant row answers the **DBNull singleton**
on the desktop -- not null, and not a refusal, because the object itself is what
`HasDefaultValue`/`DefaultValue != DBNull.Value` compares against. It is cached here for exactly that
reason: two distinct DBNull objects would compare unequal. (Built from the TypeDef directly rather
than through `bcl_obj_make`, which resolves `System.DBNull` only when the parameter's own image is
current.)

`gtest-optional-01` then walks on to its next gap -- a `decimal` default, which metadata cannot store
in a Constant row at all (C# emits `DecimalConstantAttribute`), so it now DIFFERS instead of refusing.

### Assembly: `GetModules`, `GetCodeBase`, `GetSimpleName`

- **`GetModules()`** answers one module -- the one the image IS (`module_obj_for_image`), the same
  object `Module.Assembly` points back at.
- **`RuntimeAssembly.GetCodeBase`** has THREE arguments and is static: it takes the assembly's file
  name, not the handle. The only image this runtime was told a path for is the guest one, so the name
  must match its file name and the answer is `file:///` + that path with `/` separators; anything
  else refuses rather than borrowing the guest's path.
- **`RuntimeAssembly.GetSimpleName()`** (2 arguments) answers the Assembly table's Name, read from the
  image the handle names -- `wet_netmeta_assembly_name`, the same string the loader matches.

`test-607` now walks deeper into `AssemblyName.FullName` (next: `GetPublicKey`) rather than stopping at
the first bodyless member, and `test-230` reaches its own NRE inside the framework. Neither is SAME
yet; the counts are unchanged at **482 / 16 / 47**.

### A member handle must be as big as the mscorlib class that reads it

`ldfld of field slot 0 on an object of kind 0xFD with 0 slot(s)` (test-885, test-562) is not a
program bug: mscorlib's own `RuntimeMethodInfo` methods take the handle as `this` and read instance
fields of the class they belong to. `mk_row_token` now allocates the handle with
`base_slots + ninst` of the matching `System.Reflection.Runtime*Info` class (method, constructor,
field, property, parameter, event), numbered the same way `field_slot` numbers the declaring type's
table. Both programs moved past the bounds refusal.

**Measured non-fix, kept as a note:** filling the handle's `m_handle` slot with a one-slot struct
pointing back at the handle changed nothing -- mscorlib's `ldfld m_handle` still reached
`RuntimeMethodHandle.GetDeclaringType` with `kind=-1` (ILV_VOID), i.e. the argument was never pushed,
so the slot content was not the missing piece.

And the same family of bug in the decimal intrinsics: **an unmaterialised struct slot is the default
of its declared type**. A `decimal` local never stored to is one flat zero cell here, not four slots,
so `wetdec_read` could not see it; zero is also a valid decimal (mag 0, scale 0) and the intrinsic's
parameters are decimals by signature, so the default is the honest answer.
`gtest-435` and `gtest-644` become SAME; corpus **484 / 16 / 45**.

### A generic base is a TypeSpec, and a silent zero names its own culprit

`Type.BaseType` refused with "the base is not a TypeDef or TypeRef" whenever the base is CLOSED:
`class D : Base<int>` extends `GENERICINST CLASS Base`1 <int32>`, which is a TypeSpec (0x1B), not a
row. The TypeSpec is decoded in the image the type handle names, the parent token resolved (TypeDef or
TypeRef) and the arguments carried into the answer through `mk_type_token_inst` -- the open `Base`1`
would be the wrong type.

Also: an intrinsic that answers 0 without setting `vm->error` used to surface only as "the body
stopped without a reason". The dispatch now names it (`[intrin] Console.WriteLine answered 0 with no
reason (np=1)`), because a silent zero is a bug in the native, not in the program.

`gtest-282` moves past the BaseType refusal; its next wall is `Console.WriteLine` of a type handle,
which answers 0 without a reason.

### An unwritten cell holds the default of its type, and a primitive marker is a token

`ldflda` hands out the address of a field no constructor has written yet; `ldobj T` then asks for the
value there. Copying the VOID cell through handed the caller a value the CLI stack cannot hold --
measured on test-567, where `Volatile.Read<T>(ref T)` (`ldarg.0; ldobj !0; stloc.0; ...; ldloc.0;
ret`) answered VOID for an unwritten `CerHashtable.m_table` and the caller's `stloc.0` underflowed.
`ldobj` now answers the default of the type the token names when the cell is unwritten (null for
everything that is not a value type).

A generic binding stores a primitive argument as a **marker** (`0xFF000008`), and ECMA-335 II.23.1.16
gives its low byte the ELEMENT_TYPE meaning, so the marker names `System.Int32` exactly as a TypeDef
row would. Naming it is what makes `Console.WriteLine(stack.Test())` answer `System.Int32[]` for a
`new T[5]` inside `Stack<int>` (gtest-029).

**And the char[] overload comes first**: `Console.WriteLine(char[])` writes the CHARACTERS, so the
array-name branch must not fire for an element token of `0xFF000003` -- naming it printed
"System.Char[]" where the CLR prints "A" (test-273, which was SAME and is SAME again).

Corpus **485 / 16 / 44**, suite 92/92.

### An Assembly answers from its own metadata -- and the answer channel is part of the contract

`test-607` walks `AssemblyName`/`RuntimeAssembly` and refused one InternalCall at a time, so each was
answered from the Assembly row of the image the handle names, and from nothing else:

- **GetPublicKey** -- MEASURED as **two** arguments (`[nobody] row=17459 ... nargs=2`, and both arrive
  as REFs: `k0=4 k1=4`), answering through its **return**. The blob is the row's own PublicKey column
  (right behind Flags); an assembly with no key answers **null**, not a zero-length array.
- **GetVersion** -- MEASURED as **five** arguments whose last four are `ref int` slots (row 17445's
  wrapper is `ldarg.0; call ...; ldloca.s 0; ldloca.s 1; ldloca.s 2`). A byref argument does not always
  arrive as a managed pointer here; `ldloca` reaches an intrinsic as a REF to the slot OBJECT, so a
  writable argument is "a cell, or else the object's first cell" -- and a call with neither refuses
  rather than dropping the answer.
- **GetLocale** (2 args, out the return): the Culture column; a zero index is `neutral` and answers
  **""**, which is not null.
- **GetHashAlgorithm** (2 args) and **GetFlags** (2 args): the HashAlgId and Flags columns.
- **GetManifestModule** (1 or 2 args): the image itself, the same `module_obj_for_image` object that
  `Module.Assembly` points back at.

Next wall: `GetMDStreamVersion` (row 4814). Corpus 485 / 16 / 44, suite 92/92 -- the chain is deeper
but crosses no program yet, which is the honest state of it.

### Object.ToString is the fallback, not the answer -- and a table offset is stream-relative

`test-607` went REFUSED -> SAME, and the three defects on the way are all of the same kind: a
plausible value wearing the right shape.

- **A table-stream offset is not a file offset.** `d->off[T_ASSEMBLY]` counts from `img->tbl`, the #~
  stream's first byte; reading it off `buf` landed 860 bytes early and answered version **0.0.0.0**
  and flags 0x2008 for an assembly whose own row (file offset 1208, `03 80 00 00 07 00 00 00`) says
  7.0.0.0 and 0x4100. The name had always been right because `wet_netmeta_assembly_name` reads
  through `img->tbl` -- the reader was correct, the new callers were not.
- **`ModuleHandle.MDStreamVersion` is the STREAM's version, not the root's.** The metadata root says
  1.1 while the #~ header says 2.0; the CLR answers 0x00020000, so reading the root would answer
  0x00010001 -- measured by walking the fixture's own PE/metadata headers byte by byte.
- **`GetPEKind`** is the PE reader's algorithm: ILOnly (1) from COMIMAGE_FLAGS_ILONLY, Required32Bit
  (2) from 32BITREQUIRED, PE32Plus (4) when the optional-header magic is 0x20B, else Preferred32Bit
  (0x10) from 32BITPREFERRED; the machine is the COFF FileHeader's own field.

And in the interpreter itself:

- **`Object::ToString` is the fallback for types that declare none.** Switching the intrinsic off
  (`c.intrin = 0`) left the resolved row at 0, so the run executed OBJECT's body and
  `Version.ToString()` answered "System.Version" -- 14 characters of wrong value against the
  desktop's "7.0.0.0". The override has to be RESOLVED (own TypeDef, own image, by name and arity)
  and RUN. `dispatch_in_image` takes a TypeDef row; `dispatch_method` takes an index into the
  image's runtime type table -- handed a row it searched an unrelated type and answered
  `Object::ToString` again. A depth guard keeps Object's own body (`GetType().ToString()`) from
  re-entering the search, and the host-service value types (TimeSpan, DateTime, DateTimeOffset,
  Guid, Decimal) are answered before the search, or `"" + guid` loses its override.
- **`StringBuilder.Insert(int, char)` is a different overload from `Insert(int, string)`.** Only the
  string one was handled, so a character value had `m = 0` and the builder came back UNCHANGED
  (`sb.Insert(0,'7')` left `Length == 0`). `Version.ToString()` is built on exactly that call
  (`AppendPositiveNumber` does `Insert(start, (char)('0' + digit))`), which is why the version
  printed "..." -- three separators and four empty fields.
- **`RuntimeAssembly.GetSimpleName` is a VOID native with two arguments**; its answer leaves through
  the ref argument, so a value in `*out` was dropped and `AssemblyName.Name` came back empty.

Corpus 486 / 16 / 43, suite 92 / 92 -- measured after the change, both directions.

### An array is a value, and only a reference-element array is the params list

`test-anon-63` (SF.net bug) prints `Console.WriteLine("args: {0}", args)` where `args` is `int[]`; the
desktop prints `System.Int32[]`, this runtime printed `4` -- the FIRST ELEMENT. The `params object[]`
unwrap took any array argument as the argument list. Covariance is the rule that decides: at the IL
level a `string[]` really is an `object[]`, so `Console.WriteLine("{0}", stringArray)` must treat it as
the argument list (the desktop prints `q`), while an `int[]` is a single value. The element identity
comes from the array's own element token -- a TypeRef (measured: `0x01000004` System.Int32,
`0x01000006` System.String), since an array has no TypeDef of its own -- resolved and asked whether it
derives from `System.ValueType` or `System.Enum`. Same change gave an array its own `ToString`: an
array has no row to name, so `"x" + array` used to REFUSE; it answers `<element>[]` now, from the same
element token.

Two more of the same shape came out of the same probe:

- **`call_tostring_override` was indexing the runtime type table with a METADATA row.** `rt->types[t-1]`
  and `rt->ext[t]` are positions in that table, not rows; handed row 348 (System.Version) it searched an
  unrelated type and ran ITS ToString, which is how `Version.ToString()` answered "System.Version". A row
  the table does not hold is not this path's business: it returns 0 and the caller names the type.
- **A struct's `GetHashCode` is `method-table-pointer XOR the first usable field`** -- measured on the
  desktop: `F1{int x}` hashes 346948956 for x=0 and 346948953 for x=5 (exactly `base ^ 5`), and
  `F3{string s}` hashes -1101417512 when null and -2129550 for "abc", which is `-1101417512 ^
  "abc".GetHashCode()`. The pointer half is a load address, stable on this machine but not derivable
  from metadata, so `test-455` and `gtest-iter-14` (which print `base.GetHashCode()` of a struct) are
  printing an ADDRESS: they stay DIFFER, and that is the honest answer rather than a fabricated
  constant. Corpus 487 / 15 / 43, suite 92/92.

### `.un` on reals is UNORDERED, not unsigned

`test-233`'s `test_15_float_cmp_un` failed with 3 of 15 comparisons passed; the desktop passes all 15.
The failing form was `NaN <= NaN` -- and with it every `<=`/`>=` involving NaN, for `double` and
`float`: this runtime answered True where the desktop answers False. ECMA-335 III.1.1.6/III.1.1.7 make
`cgt.un` and `clt.un` TRUE when either operand is NaN (the "un" is *unordered*, the unsigned reading
is for the integer case only), and C# compiles `a <= b` as `cgt.un; ldc.i4.0; ceq` -- so a plain
`x > y` in the real branch made the negation constant. Measured with a csc probe over all six
relations in both operand orders, plus the branch forms: the BRANCHES (`bge.un`, `blt.un`) were
already right, which is why only the value-producing form showed up, and `==`/`!=` were right too.
Corpus 488 / 14 / 43, suite 92/92.

### Duplicate enum values are the native sort's tie order, not metadata order

`test-437` still answers "c" where the desktop answers "a" for `-3`: the enum declares `a = -3` AND
`c = -3`. `Type.GetEnumName` (row 5265) calls `Type.BinarySearch` (5266), which converts the values to
`ulong[]` and calls `Array.BinarySearch` -- so the answer for a duplicated value is whichever index
that search lands on, and the order of the equal elements is set by the runtime's own (unstable)
native sort. A csc probe with four duplicate patterns shows the CLR picking index 1, 2, 0 and 1
depending on the shape, which is not reproducible from metadata order; the stable sort + binary search
here cannot match it. Left as DIFFER rather than faking a rule that the measurement contradicts.

### The clock: `Now` is local, and `dt_offset_min`'s 1 means "no offset"

`gtest-056` print `DateTime.Now` and were caught being five hours out on a UTC-5 host: the desktop
printed `12/5/2026 6:36:50 AM` and this runtime `11:36:51 AM`, which is exactly UTC. Two defects:

- **`DateTime.Now` read `gmtime` and threw the conversion away.** It built the fields from UTC and then
  called `mktime` on them and discarded the result, so `Now` answered what `UtcNow` answers. Measured
  with a csc probe printing both: `now 2026-12-05 06:37:52 / utc 2026-12-05 11:37:52` on the desktop,
  `11:37:52` for both here. Now reads `localtime` (with `gmtime` only as the failure fallback).
- **`ToLocalTime` asked `dt_offset_min(ticks, 1)`, and 1 is that helper's "UTC, no offset" fast path**,
  not "the local instant". A fixed instant `2000-01-01 12:00Z` stayed 12:00 with `Kind=Local` where the
  desktop says 07:00, and `ToUtc → ToLocal → ToUtc` landed five hours late. The local instant is 2.

Those two programs cannot be compared byte for byte: they print the wall clock to the second, so two
processes started a second apart cannot agree and a SAME there would be luck. They are EXCLUDED, in
`hosted/mono/exclude.txt`, with that reason -- and the signal they carried is kept by a new program,
`hosted/mono/wet-now-01.cs`, which asserts what the clock MEANS instead of printing it: `Kind` for both,
`Now.ToUniversalTime() == UtcNow` within 3 s, `UtcNow.ToLocalTime().ToUniversalTime() == UtcNow`, and a
fixed instant surviving the round trip. It fails on both defects above and passes now (`ran 8, failed
0`). The gate's reference cache is keyed on the exe only ("same binary, same answer"), which is true
except for a program that reads the clock -- one more reason not to keep those in the compared set.

Corpus 546 programs (the new check included): **489 same / 12 differ / 43 refused / 2 excluded**;
suite 92/92.

### A delegate over an intrinsic still has a receiver

`gtest-398` binds `new ToStr(field.ToString)` where `T : IFormattable` and calls `str("x", null)`; the
desktop answers `63` (99 in hex), this runtime answered `x` -- the format string. Measured with a probe
that binds the same method group three ways: `s1("x",null)` (a `constrained.` `ldftn` through the
field) answered `x`, while `s2("x",null)` (a plain instance method of the same class) answered `63` and
so did a direct `field.ToString("x", null)`. The trace named the difference: s1's delegate is an
INTRINSIC delegate (`ek=1`, table entry `System.IFormattable::ToString`) -- the intrinsic path dropped
the target, so `IFormattable::ToString` received the FORMAT STRING as its receiver, and a string's
ToString ignores the spec. The multicast path and `dl_run_now` both prepend `Target` already; this
branch did not. An intrinsic delegate over an instance method carries its receiver as argument 0, and
the arity passed on is the declared parameters plus that receiver.

Also measured on the way: `ValueType.GetHashCode` is `MethodTable pointer XOR the first usable field` --
the pointer half is a load address, so `test-455`/`gtest-iter-14` print an address and cannot be made
equal from metadata; they stay DIFFER by construction. `test-437`'s remaining line is the duplicate-enum
tie order described above.

Corpus 546: **490 same / 11 differ / 43 refused / 2 excluded**; suite 92/92.

### A decimal default is an ATTRIBUTE, not a Constant row

`gtest-optional-01` returns 21 -- `info[0].DefaultValue.GetType() != typeof(decimal)` -- for
`void TestC (decimal d = decimal.MaxValue)`. Measured with the existing `[pdef]` trace: the parameter's
Constant row lookup answers `okc=0` for the decimal where the two before it answer `okc=1`. Decimal is
not one of the constant element types ECMA-335 II.22.9 allows, so C# carries the default in
`DecimalConstantAttribute(scale, sign, hi, mid, lo)` on the parameter, and `DefaultValue` answering
DBNull was a wrong value rather than a missing one. The attribute's blob is prolog `01 00`, scale (u8),
sign (u8), then hi, mid and lo as u32 little-endian; the walk is
`wet_netmeta_parent_attr_blob(buf, len, 4 /* HasCustomAttribute: Param */, row, name, &blob_idx)`.
The answer is a boxed `System.Decimal` so its `GetType()` is decimal, and the program's own
`== decimal.MaxValue` check validates the field order -- 0xFFFFFFFF in all three words, and the run
answers `ok`.

Corpus 546: **491 same / 10 differ / 43 refused / 2 excluded**; suite 92/92.

### `box !!T` needs the METHOD's binding, and a bound parameter is not a token

`gtest-117` returned 5 -- `TestB(a)` answered false for `int[] a; o is int[]` -- and then refused at its
last check. Both are the same hole. `box !!T` (TypeSpec 0x1B, blob `1E 00`) substitutes the instantiation
before deciding whether a box is needed at all, and the substitution had three defects at once:

- **it read `targ[]` only** (`!0`), never `gbind[]` (`!!0`), so `box !!T` inside a generic METHOD was
  never substituted;
- **it required the DECODED token to look like `0xFF000013`/`0xFF00001E`**, and a bound MVAR decodes to
  `0xF0000001` -- decode_type_arg's GENERIC RECORD encoding (`0xF0000000 | index`, klass `0x1D` for an
  array, a type token for a constructed generic). The guard skipped exactly the case it exists for;
- **a record whose klass is `0x1D`/`0x14` IS an array**, and an array is a reference, so `box !!T` on it
  is identity (ECMA-335 III.4.1: boxing a reference type changes nothing). Without that the array was
  wrapped in a WOBJ_BOX and the following `isinst int32[]` compared an array against a box.

The last check, `Check2<int>(E.Item)` with `e is T`, is `box !!T; isinst !!T`: a cast whose TypeSpec blob
is MVAR/VAR had no name (`fq2` empty), so the cast was "answerless" and refused. It now substitutes the
binding in flight -- `gbind` for `1E`, `targ` for `13` -- and names the result (a primitive marker
becomes its type's name), which is why a boxed `E` against `T = int` answers FALSE, as the desktop does.

Corpus 546: **492 same / 9 differ / 43 refused / 2 excluded**; suite 92/92.

### `Task.Status` is a native here, and an instantiation survives a copy

`test-async-14` returned 2 on `t.Status != TaskStatus.RanToCompletion` for a task that had finished and
whose `Result` was already right. Measured with a probe over the same `async Task<int>`: the desktop
printed `status=RanToCompletion` and this runtime `status=Created`. The CLR's `Task.get_Status` reads the
task's own `m_stateFlags`; this runtime's task is a MARKER object, so mscorlib's body read zeros and
answered `Created` (0) for everything. It is a host service, like `IsCompleted`/`IsFaulted`, and now has
an intrinsic: the marker's 0/1/2/3 (created/completed/faulted/canceled) maps onto TaskStatus 0 / 5 / 7 / 6.

`gtest-205` printed `Bar\`1` (open) where the desktop prints `Bar\`1[System.Int32]` (closed) for a boxed
struct. Three separate reasons, found in that order:

- a struct with no constructor never goes through `newobj`; `new Bar<int>()` is
  `ldloca; initobj Bar\`1<int32>`, so the instantiation has to be recorded there;
- `initobj` hands the token to `zero_value`, which builds the shape but not the closure;
- **`copy_val` copied the row, the image, the slot count and the element code, and not `gin`** -- and a
  struct of a constructed generic is copied by value on nearly every use, so the closure was dropped
  between `initobj` and `box`. The instantiation travels with the copy for the same reason the image
  does: the pair (row, image) names the type and the arguments close it.

`gtest-205` also prints `DateTime.Now` to the second, so it is EXCLUDED from the comparison like
gtest-056/072 -- but its first four lines are checked by hand (both programs print the same five type
names, and the clock's own format matches to the character).

Corpus 546: **493 same / 6 differ / 44 refused / 3 excluded**; suite 92/92.

### A scheduled task is not a Created task -- record the framework's own flag

`test-async-56` calls `Start()` and then `RunSynchronously()` on the task an `async Task<int>` returned,
expecting `InvalidOperationException` from both; this runtime returned normally and reported 1. The
reference throws because `Task.Start` refuses a task that has already been scheduled, and every one of
those checks reads `m_stateFlags` -- so the fix is not an intrinsic that guesses, it is the flag: a
marker produced by the async builder records `TASK_STATE_WAITINGFORACTIVATION` (0x2000000,
referencesource Task.cs) in the same mscorlib slot the framework reads, and mscorlib's own IL then
throws exactly as it does on the desktop. `Status` reports `WaitingForActivation` (1) for it, and
`i_bld_setresult` now goes through `task_set_state`, so the framework field moves with the runtime's own
state cell instead of drifting from it (`Status` said `RanToCompletion` while the field said nothing).

Corpus 546: **494 same / 5 differ / 44 refused / 3 excluded**; suite 92/92. The five that remain are
named: `test-455`/`gtest-iter-14` print a struct hash built from a MethodTable pointer, `test-437` needs
the runtime's unstable native sort order for duplicate enum values, and `dtest-007`/`dtest-050` are the
System.Core DLR cluster.

### An awaiter is a struct, an exception keeps `_innerException`, and a runtime belongs to its image

`test-async-17` refused at four different points in a row, each one a wrong assumption of its own.
`test-async-17` moves REFUSED -> DIFFER (six of its seven checks pass; the seventh asks for
`e.StackTrace`), and `test-async-02` REFUSED -> DIFFER with it.

- **`i_task_getawaiter` answered the receiver.** When the awaitable is a REAL mscorlib struct
  (`ConfiguredTaskAwaitable`1::.ctor` builds one) its single field, `m_configuredTaskAwaiter`
  (measured with reflection on both the generic and non-generic form; it is NOT `m_awaiter`), is the
  awaiter, and that is what `GetAwaiter` answers. Answering the receiver put the awaitable into the
  awaiter local, and `IsCompleted` then asked an awaitable for its completion state. And an ADDRESS
  must never leave a call: the awaiter local was receiving a raw `ldloca` pointer that died with the
  frame (`recv kind=5 ... cellkind=-1`).
- **`IsCompleted`/`GetResult` must find the task through the awaiter**: `ConfiguredTaskAwaiter` is a
  value type handed to its methods by address, so neither the ADDR nor the cell is a task -- the
  `m_task` field is. `awaiter_task_of` reads exactly that field, which is the reference's own
  definition of the property.
- **`bcl_obj_make` sized an object by its OWN TypeDef and index its per-image table with another
  image's runtime.** An `AggregateException` declares one field but its base chain declares the rest,
  and `rt->ext[57]` read through the PROGRAM's runtime answered `0x5C3A433D` -- a word of somebody
  else's memory -- so the object came out one slot wide and the framework's own
  `Exception.get_InnerException` refused on slot 5. The object is now as wide as
  `base_slots + own_slots` computed on the runtime that OWNS the image, and each named value is put
  at the slot `type_field_slot_named` computes for ldfld, so the two can never disagree.
- **The inner-exception field is `_innerException` on this framework**, not CoreCLR's
  `m_innerException` (reflection on Exception's DeclaredOnly fields is the evidence). Asking only the
  CoreCLR name found slot -1 and built an AggregateException with a null inner, which is what the
  harness reported as "FAILED with wrong exception" -- the value was present and put nowhere.
- **`await` rethrows the FIRST INNER exception**, never the AggregateException (referencesource
  `TaskAwaiter.GetResult` -> `ThrowForNonSuccess` -> `throw edi.InnerException`). The unwrap asks the
  type by name, so an exception that merely chains an inner one keeps its own identity.

Corpus 546: **494 same / 7 differ / 42 refused / 3 excluded**; suite 92/92. Two refusals became
named DIFFERs (`test-async-02`, `test-async-17`), which is the direction the rule asks for.

### A stack trace is stamped at the throw and re-appended at the rethrow

`test-async-17` now passes all seven checks (SAME), and the corpus moves to
**495 same / 6 differ / 42 refused / 3 excluded** with the suite at 92/92.

- **`Exception.StackTrace` was null because nothing filled `_stackTraceString`.** mscorlib's own
  getter answers that field (`GetStackTrace`: "if (stackTraceString != null) return
  stackTraceString"), so a program that asked for `e.StackTrace` got null and the next `.Contains`
  raised a NullReferenceException *inside the catch* -- the harness reported "FAILED with wrong
  exception" while the original exception was perfectly correct.
- **The frames are the real stack**, `vm->stkrow`/`vm->stkimg` indexed by depth, rendered the
  desktop's way: `   at Ns.Type.Method(ParamType, ...)`. A frame this runtime did not execute does
  not appear -- no synthesized `ExceptionDispatchInfo.Throw` line for a native we run in C.
- **A frame's type name is the NESTING CHAIN with dots.** `mname_in_image` answers `Type::Method`
  and a nested TypeDef's own name is only `<T7>d__2`; the desktop prints
  `P.<T7>d__2.MoveNext()`. The separator between a type and its method is `.`, never `::`, and
  `Contains(".MoveNext")` is false for `::MoveNext` -- a wrong separator is a wrong name.
- **A rethrow keeps the original trace and APPENDS the rethrow frames** after
  `--- End of stack trace from previous location where exception was thrown ---` (measured on
  `probe-t7.exe`: the separator is exactly that line). The desktop gets there through
  `ExceptionDispatchInfo.Throw`; here `GetResult` is a native, so the appended frames are the ones
  that really exist -- `<T7>d__2.MoveNext()` among them, which is what the test asks for.
- The same text is what `Exception.ToString()` now shows, since it reads `StackTrace`.

### A struct's default hash is a type term XOR its fields

`test-455` is SAME and the corpus reaches **496 same / 5 differ / 42 refused / 3 excluded** (suite
92/92). The old answer was an FNV mix of the type's NAME and every slot -- a wrong value, not a
refusal, and it could never agree with the desktop.

The desktop's `ValueType.GetHashCode` is `typeTerm ^ fieldContribution`, and all three parts were
MEASURED (probe-vhash2..5):

- **The type term is a linear function of the TypeDef ROW**, not of the name and not of the module:
  eight consecutive rows answered 0x14AE055C, 0x6983DC9A, 0xBE59B3D8, 0x132F8B16, 0x68056254,
  0xBCDB3992 -- an exact arithmetic sequence with step 0x54D5D73E -- and two separately compiled
  assemblies that put their first struct at row 2 both answered 0x14AE055C (`A1` and `Empty`
  agree at the same row, so the name is not an input).
- **No reference fields and no padding**: XOR every 4-byte word of the value's storage.
  `{int a; int b}` answered T^a^b; `{long l}` answered T^l_lo^l_hi (`l = 0x200000003` gave T^3^2).
- **A reference field**: the same XOR, but a STRING field contributes `String.GetHashCode`, so two
  different instances of "abc" agree (`{string t; int a}` with t="abc", a=5 answered
  T^Hash("abc")^5; with t=null it answered T^5).
- **Padding and no references**: the type term ALONE. `{byte b; int i}` answered T for b,i =
  (0,0), (1,0), (0,2), (1,2), and `{short s; byte b}` answered T for every s and b. A struct that
  `CanCompareBits` cannot take the fast path and no reference field exists to fall back on.
- **A value reached through a managed pointer arrives WRAPPED**: `ldloca.s; call
  base.GetHashCode()` produced a one-slot value of the same type whose only slot is a reference to
  the value itself, so the term was XORed with a second copy of itself and every Foo answered 0
  (`foo0=0, foo5=5` -- the field XOR with no type term at all). The wrapper is unwrapped first;
  after that foo0 = 346948956, foo5 = 346948953, {int,int} = 1770249369, matching the desktop value
  for value.

`gtest-iter-14` remains DIFFER and is a different animal: its `base.GetHashCode()` sits in the
compiler's iterator CLASS, so the reference's number is an `Object.GetHashCode` identity hash. Those
are stable across runs on the desktop (measured: two objects in one process answered 46104728 and
12289376, identical on every run) but they come from the runtime's own counter, not from metadata,
so this runtime answers the structural value hash (t(row)) instead. Named, not hidden.

### When two enum literals share a value, the NAME the reference prints is its own sort's doing

`test-437` prints `E.a` where the enum declares `a = -3` AND `c = T2.E2.B = Test.E.a = -3`. The value
is right (`-3`); the NAME differs (`a` on the desktop, `c` here), and the reason is not the value
lookup but the reference's own ordering, measured on `probe-enum4/5`:

- `Enum.GetNames` comes back sorted by the UNSIGNED 64-bit value, so negatives sort after positives
  (`f,h,g,a,c,d,b,e` for `{a=-3,b=d,c=-3,d=-2,e=-1,f=2,g=12,h=4}`), and `GetEnumName` is a PLAIN
  `BinarySearch` over that array: `-3` lands on index 3 (`a`), `-2` on index 5 (`d`).
- The order WITHIN a duplicate group is whatever the reference's input array had, and that array
  comes from its reflection cache, not from metadata order: `{a1=-3,b1=7,c1=-3,d1=7,e1=-3}` comes
  back `d1,b1,c1,a1,e1` -- the 7's reversed, the -3's rotated. `{x=5,y=1,z=5,w=1,v=5,u=5}` comes
  back `w,y,z,v,x,u`. No rule over declaration order reproduces those; they are the CLR's hash-table
  enumeration feeding an unstable sort.
- This runtime's sort is by the SIGNED value and stable, which is why `-2` answers `d` (matching the
  desktop by landing on the same index) while `-3` answers `c`.

Switching to the unsigned order would fix `-3` and break `-2`: both arrays agree on which index the
search hits, they disagree on WHICH NAME sits there. Named as a known DIFFER; the value is correct.

### An array remembers the TypeSpec row it was created from -- but not in `type_row`

`test-684` is SAME and the corpus reads **497 same / 5 differ / 41 refused / 3 excluded**.
`bar = (double[,][]) foo.Clone()` refused with "an array here records only its element kind
(ek=0x04)"; the array in fact recorded rank 2, element size 8 and one element, and the clone had
`type_row=0`. The TypeSpec blob decode was never even tried (`blob0=0x00`), because the identity
check asked `bo->type_row == r4` and the creation path never stored a TypeSpec row anywhere.

Storing the row in `type_row` had already been tried and REVERTED once: that field is where an
object's TYPE NAME is read from, so a TypeSpec row there made the cast answer
InvalidCastException -- a wrong answer where the desktop succeeds. Measured again here, and the
lesson stands. Instead the object now has its own pair, `stok`/`simg` ("the TypeSpec token this
array was CREATED from, and its image"), set from `c.arr_spec` -- which the call resolver had been
filling in all along -- and copied by `Array.Clone`, because a clone is the same array TYPE.

A cast to that same row in that same image is an identity; nothing about the element is guessed
from the row, and a cast naming a DIFFERENT row that denotes the same shape still refuses rather
than comparing names.

### An explicit interface implementation lives under a mangled name in ANOTHER image too

`test-220` is SAME and the corpus reads **498 same / 5 differ / 40 refused / 3 excluded**.
`Dictionary.Add(v.Name, v)` inside `class FooList : DictionaryBase` refused with "dispatch: 'Add'
with 2 argument(s) has no body on the runtime type chain; type 'MonoBUG.FooList' declares 0
method(s) of that name and arity". The trace showed the candidate FooList::Add being rejected with
the RIGHT reason (`np def=1 call=2` -- it is the one-argument overload) and then the search walking
into `System.Collections.DictionaryBase` in mscorlib and finding nothing.

DictionaryBase does not declare `Add`. It implements `IDictionary.Add` EXPLICITLY, so its metadata
name is `System.Collections.IDictionary.Add`; the exact-name search in the base image could not see
it, and the mangled-name rule (private + dotted name = the implementation of that interface member)
only ran over the receiver's OWN image type chain. `find_in_image_mangled` runs the same
type/signature walk against the base image with the mangled name admitted, and the dispatch's
cross-image step now falls back to it. The output is the desktop's, line for line.

### A FieldInfo handle is a RuntimeFieldInfo, and it is as wide as that class

`test-382` (`(Decimal) typeof(Dec).GetField("MinValue").GetValue(fi)`) walked four obstacles, each
one hiding the next, and is NOT yet SAME -- recorded because the chain is the map:

1. `dispatch: 'GetValue' with 1 argument(s) has no body ... type '<Module>' declares 0 method(s)`.
   A field handle is a `WOBJ_BOX` with `ek=0xFB` whose `type_row` is a **FieldDef row**; every
   other member marker (0xFF type, 0xFD method, 0xFE property, 0xF0 event, 0xFC parameter) already
   translated its row to the `Runtime*Info` class, and 0xFB was simply missing from that table, so
   row 1 was read as a TypeDef -- `<Module>`. Added, with `RuntimeFieldInfo` as the name to fall
   back to.
2. `ldfld of field slot 8 on an object of kind 0xFB with 1 slot(s)`. `RtFieldInfo`'s own IL reads
   its instance fields, so the handle has to be as wide as that class: both creation sites now ask
   `handle_slots_for(..., 0xFB)` instead of hard-coding one slot.
3. `Type.get_DeclaringType on something that is not a type handle [kind=4 ek=0xFB ...]`.
   `MemberInfo::get_DeclaringType` is abstract and this runtime's intrinsic answered only type
   handles; a field handle asks it too. The answer is the TypeDef whose FieldDef span
   (`fields_first`/`fields_last`) holds the row.
4. `method row 4768 (IsSecurityCritical) has no body`. `FieldInfo.get_IsSecurityCritical` calls
   `RuntimeFieldHandle::IsSecurityCritical`, InternalCall. MEASURED (probe-secfield2.exe): True for
   a const field, an instance field and a `[SecurityCritical]` field alike, SafeCritical False for
   all three -- an assembly with no `SecurityRulesAttribute` is level-1 transparent, where an
   unmarked FIELD is critical. Registered with those values.

What is left is named: `NullReferenceException in row=17959 il_0014` -- mscorlib's own
`RtFieldInfo.GetValue` dereferences slots of the handle (`m_declaringType` and friends) that this
runtime never fills, so the handle has the right WIDTH but not the right CONTENTS. Filling them --
or answering `GetValue` at the handle -- is the next step, not a guess at what the IL wanted.

### A handle's slots have to be FILLED, not just sized

The next three obstacles in `test-382`, each read out of the binary rather than assumed:

- After the width fix, `NullReferenceException in row=17959 il_0014` -- `RtFieldInfo.CheckConsistency`.
  Its two `ldfld` tokens are 0x04001CBC and 0x04001CBF; `ildump '#field'` names them
  `m_declaringType` (RuntimeFieldInfo row 7356) and `m_fieldAttributes` (RtFieldInfo row 7359), and
  the failing instruction is `m_declaringType.IsInstanceOfType(target)`. A handle this runtime built
  had both zero. `field_handle_fill` writes them by SLOT NAME over the handle class's base chain, so
  no slot number is assumed: the flags, and a RuntimeType token for the owning TypeDef.
- `RuntimeTypeHandle::_IsVisible` (InternalCall, row 4599) reached from `Type.get_IsVisible`: the
  type and every ENCLOSING type are public (TypeAttributes.VisibilityMask 0x7: Public 1,
  NestedPublic 2). The receiver arrives as a one-slot RuntimeTypeHandle struct in one path and as
  the type token itself in the other, so both are unwrapped.
- `RtFieldInfo.PerformVisibilityCheckOnField` (InternalCall, FIVE parameters -- the trace says
  `nparams=5`, which is why a 1- and 2-argument entry never matched): the reference walks the stack
  and throws FieldAccessException for a field the caller may not see. Nothing here enforces access
  and compiled IL does not attempt illegal access, so "the check passed" is the reference's answer
  on every path this corpus takes.

The refusal now names the real remaining gap: `RuntimeFieldHandle::GetValue` (row 4762,
InternalCall, 5 parameters). `RtFieldInfo.UnsafeGetValue` (row 17964) is the caller that spells them
out: `(field, target, declaringType, refType, ref bool)`, with `refType` null on the path taken when
the field is not on a typed reference. That is the next piece: read the value from the FieldDef row
(constant/decimal-constant for a literal, the type's statics for a static, the object's slot for an
instance).

### A `const decimal` read through reflection is a DecimalConstantAttribute on the FIELD

`test-382` is SAME and the corpus reads **499 same / 5 differ / 39 refused / 3 excluded**.
The value never came from the field's storage at all: `RuntimeFieldHandle::GetValue` (InternalCall,
row 4762, FIVE parameters -- `RtFieldInfo.UnsafeGetValue` row 17964 spells them out as
`(field, target, declaringType, refType, ref bool)`) is asked for a LITERAL, and a decimal constant
has no Constant row (ECMA-335 II.22.9 does not permit decimal), so C# stores it in
`DecimalConstantAttribute` on the field -- HasCustomAttribute tag 1, the same rule the parameter
default already used with tag 4.

Two traps, both measured rather than reasoned:

- The span test that finds a field's owner trusted `fields_first` alone when `fields_last` was zero.
  `<Module>` records `fields=1..0` (an INVERTED span), so every FieldDef row "belonged" to
  `<Module>` and `const decimal MinValue` came back as FieldDef row 1 with no flags at all. Both ends
  of the span must be real, with an enumeration fallback -- the same walk `owner_type_of_method`
  does.
- The Literal bit is not the evidence. The flag word of that `const decimal` field came back without
  0x40 in it, so gating the attribute lookup on "is it literal" skipped the one thing that says what
  the value is. The attribute is decisive; the flag is not.

A non-decimal literal, a static read and an instance read now refuse BY NAME with what they would
need (the Constant table, the type's static storage, the object's slot) instead of dying three
frames down inside mscorlib.

### A field read through reflection follows the field, not the flag word

`RuntimeFieldHandle::GetValue` now answers all three shapes, and nine field reads measured against the
desktop agree byte for byte (const int / const string / const double, static int / static string /
static decimal, instance int / double / decimal, each with the right BOXED type):

- **constant** -- any element type, from the Constant table (has-constant tag 0 = Field). The
  integer-only decoder in `wet_netmeta` was not enough: a `const string` fell through to the field's
  static storage, which for a literal is EMPTY, so the intrinsic returned no value at all and the
  interpreter died with `stack underflow: opcode 0x0D needs 1, the stack has 0` on the very next
  instruction of `RtFieldInfo.UnsafeGetValue`. `wet_netmeta_field_constant_raw` returns the blob, and
  a string is UTF-16LE out of it. When the element type is one this runtime does not decode the
  answer is a named refusal, never a fall-through -- falling through is what produced the underflow.
- **static** -- the type's static storage through `static_slot_k`, which runs the .cctor first, as
  `ldsfld` does.
- **instance** -- the target object's slot through `field_slot`, with the null target and
  out-of-range slot named separately.

A value-type read is boxed on the way out (a decimal cell is a reference to a WOBJ_VAL, so its box is
the one-slot wrapper the decimal-constant path already built); a reference read is returned as is.

### An InternalCall method is still a method the overload search can find

`test-649` is SAME and the corpus reads **500 same / 5 differ / 38 refused / 3 excluded**. Three
separate mechanisms had to agree:

- **`new decimal(double)` has no IL in mscorlib** -- the float and double constructors are
  InternalCall (rows 3349/3350), so a dispatch that skips every `rva == 0` candidate cannot find
  them and reports "the type declares 0 method(s)" about a type that declares eight. Body-less
  candidates are now matched by signature too, but only when nothing else answered, only when the
  match is unique, and never when the method is Abstract -- an interface's own declaration has no
  body either, and letting it win stole four LINQ programs from the explicit-implementation walk.
  A body-less candidate must also never touch the loose name+arity counters, which is what made two
  `Select` calls ambiguous.
- **The conversion is `%.15g`, exactly.** The Double overload rounds to fifteen significant digits;
  glibc's conversion is correctly rounded, so the digits it prints ARE the nearest 15-digit decimal
  to the double, and they are then held exactly as mag/10^scale. Only an exponent needing more than
  28 fractional digits rounds further (half to even, digit by digit). Measured: the whole of
  `test-649` agrees, including the `13.053438` line, which is the rounding case the program exists
  to show.
- **The call site's DECLARED parameter type decides how the raw bits are read.** `(uint)4000000000`
  arrives as an ILV_I4 holding -294967296, so reading the kind alone answers a negative decimal.
  `set_cparams` was missing from the newobj intrinsic path (it recorded whatever the previous call
  site left: measured `p0='string' p1='object'` while converting a double), and not every intrinsic
  invocation path records it even now -- so when no numeric parameter type is recorded the VALUE's
  kind picks the signed conversion, which is named in the code rather than presented as complete.

### `MethodBase.GetCurrentMethod` is the interpreter's own frame, not a stack walk

`test-885` is SAME; the corpus reads **501 same / 5 differ / 37 refused / 3 excluded**.

mscorlib cannot answer this one: its body builds a `RuntimeMethodHandleInternal` and reads the
physical stack (row 18164 -> `RuntimeType.GetMethodBase` 4367 -> `RuntimeMethodHandle.GetDeclaringType`
4690, InternalCall). The failure looked like a missing handle slot -- the argument arrived as
ILV_VOID, kind=-1 -- and a previous segment had already recorded the experiment of filling that slot
as a measured NON-fix.

The missing piece was the interpreter's own state: `vm->mrow` was **zero while a method's IL was
running**, so an intrinsic that has to name the executing method has nothing to read. `run()` now
publishes `(row, vm->cur)` as `(mrow, mimg)` for the duration of the body and restores the caller's
pair on the way out, and `GetCurrentMethod` answers a 0xFD member handle from it. That handle is
exactly the shape the member-handle hooks already read, so `GetCustomAttributes(false)` on it goes
through the attribute tables directly and the attribute's `double` comes back through
`DecimalConstantAttribute`-independent blob decoding.

### An array's Type is its ELEMENT's type with the array marker

`gtest-188` is SAME and the corpus reads **502 same / 5 differ / 36 refused / 3 excluded**
(`array.GetType().IsArray` -- an array object has no TypeDef row, so `GetType` refused).

The runtime already had the shape and only the construction was missing: `Type.GetType("System.Int32[]")`
builds the element's type token and sets `pri = 2`, and both `IsArray` (pri == 2) and
`GetElementType` (type_row is the element) read exactly that. So an array object now answers with
its element's token plus that marker, taken from, in order: a TypeDef-form `etok`, a TypeRef-form
`etok` resolved through the image, or the TypeSpec the array was created from -- whose element is
the name `wet_sig_type` renders off the blob (`1D` wrappers skipped) and which then resolves back to
a TypeDef row the same way `Type.GetType("...")` resolves a name. A shape whose element cannot be
named still refuses rather than answering a guessed `System.Object[]`.

### A primitive generic argument is a TYPE, not an empty token

`Type.GetGenericArguments` decoded this runtime's `0xFFxxxxEE` argument encoding (EE = the
ELEMENT_TYPE code; measured `0xFF000008` for `Func<T?,bool>` instantiated with `S<int>`) into
`mk_type_token(0, ...)` -- a type token with no row and no TypeSpec, which is not "unknown" but
EMPTY.  The expression-tree parser asks `Type.GetTypeCode` of every such argument, and an empty
token has nothing to name, so `gtest-etree-03` refused with
`GetTypeCode on something that is not a type handle this runtime can name
[ek=0xFF type_row=0 etok=0]`.  An all-zero code stays an empty token (an open generic parameter has
no TypeDef row), everything else resolves through `prim_full_of_elem` + `prim_typedef_row`.

Measured: corpus 502/5/36/3 and suite 92/92 unchanged -- this is correction of a wrong encoding, not
a program win.  The same fixture then refuses one step earlier and more honestly:
`GetGenericArguments: an argument this runtime cannot name [i=0 at=0xF0000000 ai=0 of 2]`, i.e. the
`Func<Nullable<!0>, bool>` it is asked about was built with an UNBOUND `!0` (0xF0) -- the TypeSpec
containing `!0` was decoded where no instantiation was in flight.  That is the remaining gap, not
the encoding.

### A generic base's TypeSpec holds a CODED token, not an element type

`gtest-282` is SAME and the corpus reads **503 same / 5 differ / 35 refused / 3 excluded**;
both sides print `C`1[Foo+Bar]`.

`class Foo : C<Foo.Bar>` gives Foo an Extends column pointing at a TypeSpec whose blob is
`15 12 08 01 12 10` -- GENERICINST, CLASS, coded token 8, arg count 1, CLASS, coded token 4.
`get_BaseType` skipped the first two bytes to reach "the class" and handed that offset to
`decode_type_arg`, which reads an ELEMENT_TYPE there: it saw `0x08`, ELEMENT_TYPE_I4, and answered
`0xFF000008`. The base therefore became a type token for **row 8**, a row no image has, so nothing
could name it and `Console.WriteLine` returned 0 with no reason (which is how the program surfaced:
`the body of row 4 stopped at il_0010 without a reason`, with the stack one slot short).

After `15 <form>` comes the TypeDefOrRef **coded** token, whose low two bits are the kind --
0 TypeDef, 1 TypeRef (resolved through the image), 2 TypeSpec (a nested instantiation, not a base's
open type). Reading it that way makes the base `C`1` with argument `Foo+Bar`, which is the token the
name builder already knows how to print.

Two diagnostics were added and kept, because the failure was silent both times:
`Console.WriteLine` on a type token whose name cannot be built now says so with the token's numbers,
and `Type.get_BaseType`/`GetGenericArguments` print the raw encoding under `WET_TRACE`.

### A constructed generic type ARGUMENT is a generic record, and it can be named

`Type.GetGenericArguments` handled two encodings -- `0xFFxxxxEE` (a primitive) and `0x02xxxxxx` (a
TypeDef) -- and refused the third, `0xF0000000 | index`: a **generic record** holding a constructed
generic. That is not an exotic shape, it is every `Func<T?,bool>`-like argument. Measured on
`gtest-etree-03` (`struct S<T>` with `Expression<Func<T?,bool>>`):

```
[grec] new #0 klass=0x02000163 n=1 arg0=0xFF000008 mrow=1 ntarg=1   -> Nullable<int32>
[grec] new #1 klass=0x02000046 n=2 arg0=0xF0000000 mrow=1 ntarg=1   -> Func<Nullable<int32>,bool>
```

Record #1's argument 0 is record #0: fully BOUND, nothing missing but the naming. A record whose
klass is a type token is an instantiation of it (`mk_type_token_inst` over the record's own argument
list); a record whose klass is `0x1D000000` is an `SZARRAY` of its single argument, which takes the
same `pri = 2` marker an array Type carries.

Measured: corpus stays 503/5/35/3 and suite 92/92 -- but `gtest-etree-03` and `gtest-etree-20` both
move from this refusal to the same deeper one, together, which is the evidence that the two shared
one cause. The next wall is real: the fixture calls `e.Compile()`, and what it reaches is an
`ArgumentException` raised inside `System.Linq.Expressions` while the tree is BUILT (row 4515 of
System.Core, `call` 0x06001625 then `throw`). The exception's own message came through empty --
`UNHANDLED: System.ArgumentException` with no `message:` line -- so the next measurement is why
`vm->exc_msg` is not filled for an exception the BCL constructs with a string.

### An exception's text lives in the field named `_message` on `System.Exception`

The `throw` opcode recorded only the TYPE: `UNHANDLED: System.ArgumentException` with no message,
although `runmain` had printed `message:` for raises the interpreter itself made. For a BCL-built
exception the text is the whole diagnosis -- and here it turned out to be the answer:

```
ParameterExpression of type 'System.Nullable`1[System.Int32]' cannot be used for
delegate parameter of type 'T'
```

`System.Exception` declares `private string _message;` (referencesource spelling; CoreCLR uses
`m_message`), so the field is read BY NAME, not by slot. Walking the object's own Extends chain was
tried first and broke on the first TypeRef base -- measured `row=8388640` out of a coded-token
decode -- so the row is resolved by full name (`System.Exception`) instead, trying the object's own
type first in case a subclass redeclares the field, with the UTF-16 units converted to UTF-8 the way
the console writer does. Verified against a probe (`throw new ArgumentException("the rejected
argument is xyz")` prints `message: the rejected argument is xyz`); gate neutral: 503/5/35/3 and
92/92.

**What that message says about the DLR cluster** is the real finding: the parameter expression is a
correctly-bound `System.Nullable`1[System.Int32]` while the DELEGATE type's parameter is still `T`.
So the `Func<T?,bool>` delegate type is being built with `!0` UNBOUND somewhere in `S<int>.Test`,
even though `ntarg` was 1 when the records were built (`[grec] new #1 ... ntarg=1`). A Type object
whose argument decoded to a generic-parameter token is a different type from one whose argument is
Int32, and `Expression.ValidateLambdaArgs` compares them -- the desktop never sees two.

### A method of a CLOSED generic type has a CLOSED parameter type

`MethodInfo.GetParameters()[i].ParameterType` on a method of `Func<Nullable<int32>,bool>` answered
`T` -- the OPEN parameter -- because the substitution step found the declaring type instantiated
(`[ptype-sub] num=0 on=2 ot0=0xF0000000 gin=4`) but its argument was a **generic record**, and
`open_type_of_token` answers nothing for a record. The code then fell through to the
generic-parameter fallback, silently. `Expression.ValidateLambdaArgs` compares exactly those two
types, so it rejected a tree the desktop builds without noticing:

```
ParameterExpression of type 'System.Nullable`1[System.Int32]' cannot be used for
delegate parameter of type 'T'
```

A record whose klass is a type token is an instantiation of it, so the substitution now answers
`mk_type_token_inst` over the record's own argument list. That one line moved three programs deeper
with no regression (503/5/35/3, 92/92):

- `gtest-etree-03` and `gtest-etree-20` no longer raise inside the BCL at all; they now reach
  `e.Compile()` and refuse at `filter clauses are not implemented` -- the expression COMPILER
  (System.Core's LambdaCompiler) uses an exception filter.
- `dtest-046` moved from `nativeGetCalendarData` to `MakeGenericType`.

**Next target is now named by three programs at once**: exception FILTER clauses (ECMA-335 II.25.4.6,
`FILTER` handlers, flags word 0x0001 in the small exception-handling table). `gtest-etree-05` was
already refused for the same reason, so implementing filters is worth four programs.

### PLAN: exception filters (four programs and the expression compiler wait on this)

Named by `gtest-etree-03`, `gtest-etree-20`, `gtest-etree-05` and `dtest-046`, all refused at
`filter clauses are not implemented` (eh_throw's last line). Measured facts before writing code:

- **The parser already does its half.** `wet_cil.c:265-268` maps the clause flags to
  `e->kind` (`0` catch, `1` filter, `2` finally, `3` fault) and stores the filter offset in
  `e->filter_off` (`e->filter_off = e->class_token`, the two share one 4-byte word).
  ECMA-335 II.25.4.6, read from the cached full text: small clause words are Flags(2) TryOffset(2)
  TryLength(1) HandlerOffset(2) HandlerLength(1) then **ClassToken or FilterOffset**, one word; the
  flag values are `0x0000` typed, `0x0001` filter, `0x0002` finally, `0x0004` fault.
- **The interpreter does not.** There is no `endfilter` (0xFE 0x11) anywhere in `wet_ilvm.c`, and
  `eh_throw` (28741) only walks catch/finally/fault. A filter is a FIRST-PASS construct: the filter
  body runs with the exception object pushed on the stack, before any unwinding, and its answer
  decides whether the handler runs at all (II.19.1.5; the spec's own example at the cached
  `III.3.34 endfilter` entry shows `pop; ldc.i4.1; endfilter`).

So the work is three parts, in this order:

1. `endfilter` (0xFE 0x11): pops an int32 and ends a filter body. It needs somewhere to return
   to -- the cleanest shape in this interpreter is a nested run of the same method from
   `filter_off` with a one-item stack, i.e. a `run_filter(vm, rt, f, row, filter_off, exc)` that
   runs IL in the frame until `endfilter`, then restores the frame's stack and pc. `run_body`
   (30316) starts at the method's first instruction and pushes arguments, so it cannot be reused
   as-is; the loop body is the part to factor out.
2. `eh_throw`: for each clause with `kind == 1` whose try range covers the throw and is not already
   done, call the filter; non-zero -> resume in `c->handler_off` with the exception pushed, exactly
   as the catch branch does today (`f->sp = 0; f->st[f->sp++] = f->uw_exc;`), and mark the clause
   done so it cannot run twice.
3. A filter that throws: the filter's own exception replaces the original (II.19.1.5), and any
   `finally` the filter's try protects still runs.

Verification: `gtest-etree-05` is a filter-only fixture and is the first target; then the three
others, then the whole corpus. Do not implement filters by catching everything and comparing inside
the handler -- the filter must run BEFORE unwind so that `finally` blocks in the frames below do not
run for an exception a filter rejects.

### Filter clauses run in a frame of the same method, before the unwind

Implemented (replacing the plan below). `gtest-etree-03`, `gtest-etree-05` and `gtest-etree-20`
all move off `filter clauses are not implemented`; gate 503/5/35/3 and suite 92/92 unchanged, so
this is capability, not yet a program.

Three pieces, all measured before writing:

1. **Entering the filter body.** The body is IL inside the SAME method body at the clause's
   `FilterOffset` (`wet_cil.c` already parses it: `kind = 1`, `filter_off = class_token`, the small
   clause's last word being ClassToken OR FilterOffset). `run_body` now honours a one-shot
   `g_filter_enter`: it starts at that offset with the exception object as the ONLY stack item
   (`f.sp = 1`), clearing the flag first so a filter that raises cannot re-enter itself. The frame
   gained a `row` field because the entry needs the MethodDef row the frame is running.
2. **`endfilter` (0xFE 0x11).** The answer is the int32 the filter leaves; it leaves as the frame's
   own RETURN VALUE, and `ok = 2` exits the loop the way `leave` does, so the epilogue still runs
   and a real `value` comes back instead of "body ended without ret".
3. **The first pass in `eh_throw`.** For `kind == 1` covering the throw (and not a `leave`), the
   filter runs right there; non-zero resumes in `handler_off` exactly as the catch branch does
   (`f.sp = 0; f.st[f.sp++] = uw_exc; ... memset(eh_done)`), zero continues to the next clause,
   `fr == 2` (the filter raised) lets the new exception win, and any other result is a refusal --
   never a silent "no".

The next wall for all three is now the same one: `newobj on a type outside this assembly
[token=0x0A00120A table=0x0A name='.ctor' np=0 mrow=6122 mimg=2]` inside System.Core's
LambdaCompiler -- a ctor MemberRef whose parent is not a plain TypeDef/TypeRef of the current image.

### OPEN: a TypeRef that names a type the same search finds from another image

`gtest-etree-03/05/20` all stop at `newobj on a type outside this assembly
[token=0x0A00120A table=0x0A name='.ctor' np=0 mrow=6122 mimg=2]`. Measured chain:

- MemberRef 4618 of System.Core: parent `0x1B000531`, `.ctor`, sig `20 00 01` (HASTHIS, 0 params).
- TypeSpec 1329 blob `15 12 81 5D 01 12 89 EC` = GENERICINST of TypeRef 87
  `System.Collections.Generic.Stack`1` over `!!0`.
- `open_type_of_token` decodes it correctly (`[ts-open] row=1329 coded=349 ck=1 cr=87`) and then
  `type_row_of_name` answers **hits=0**: `System.Collections.Generic.Stack`1 is not defined in any
  loaded image`.
- It is, though: `[ts-ref] nimg=3 img0(nt=2,len=5632) img1(nt=3356,len=5495096) img2(nt=1176,len=1540408)`
  -- three images searched, mscorlib's type table complete -- and a probe that does
  `new Stack<int>()` from the PROGRAM's own IL prints `1` and `7` correctly, i.e. the same name
  resolves from image 0 and not from image 2.

So the miss is a function of WHICH image asks, not of the name. Next measurement: instrument
`type_row_of_name`'s inner loop to print the first type whose name STARTS WITH "Stack" in image 1
during this call -- if none is even seen, the type table handed to the loop is a window or a stale
cache rather than mscorlib's full table, and `wet_netmeta_types_cached`'s contract is the thing to
read (it takes a buffer AND returns a count, which is where a window would hide).

### FOUND (part 2): mscorlib's type table is missing `Stack`1` but holds its NESTED types

The scan answers the open question above. During the failing `type_row_of_name` call, image 1
(mscorlib, nt=3356) yields:

```
[ts-scan] img=1 i=2260 ns='System.Runtime.CompilerServices' name='StackCrawlMarkHandle' row=2261
[ts-scan] img=1 i=2992 ns='' name='StackEnumerator' row=2993
[ts-scan] img=1 i=2993 ns='' name='StackDebugView' row=2994
```

`StackEnumerator` and `StackDebugView` are the NESTED types of `System.Collections.Generic.Stack`1`
-- they are right there, positions 2992/2993 -- and the generic type that DECLARES them is not in the
table at all, although the loop printed every entry whose name starts with `Stack`. So this is not a
name comparison, not an image switch and not a window: `wet_netmeta_types()` is DROPPING some
TypeDefs, and the dropped ones are generic.

That also explains why the program's own `new Stack<int>()` works: image 0 resolves it through a
different route (a TypeRef row in the same image), never through the name table.

Next: read `wet_netmeta_types()` and find what makes it skip a TypeDef -- the count for mscorlib
(3356) against the TypeDef row count is the first number to compare, and a type whose row is followed
by a GenericParam row is the first shape to suspect.

### CORRECTION: the nested types were the NON-generic Stack's, and the table is not dropping generics wholesale

The conclusion two entries up was WRONG and is retracted. `StackEnumerator` / `StackDebugView` /
`SyncStack` belong to **`System.Collections.Stack`, the non-generic one** (row 1170,
`ns='System.Collections' name='Stack'`, `ildump #type 1170` agrees), not to `Stack`1`. I had read a
`tail -8` of the scan and mistaken a truncated list for evidence.

What the full tables actually say:

- Generic types ARE in the table WITH their arity suffix: `Comparer`1`, `Dictionary`2`, `List`1`,
  `KeyValuePair`2`, `IEnumerable`1`, ... 42 distinct names in `System.Collections.Generic`.
- Missing from that same namespace: `Stack`1`, `Queue`1`, `HashSet`1`, `SortedList`2`,
  `SortedDictionary`2`, `SortedSet`1`, `LinkedList`1`, `KeyedCollection`2`, `Collection`1`,
  `ReadOnlyCollection`1`. Every one of those is a type a program creates with `new`.
- mscorlib has exactly 3356 TypeDefs (`#type 3356` exists, `#type 3360` does not), so the table is
  not truncated -- the rows are there and their NAMES are wrong or empty.

So `type_row_fill` mis-reads a specific subset of rows, and the subset is not random: it is the
collection types that a program constructs. Next measurement: take `Stack`1`'s own row (find it by
`nested_in` from a nested type that is definitely its own, e.g. `Stack`1+Enumerator`) and compare
what `ildump #type` prints for that row against what the in-memory table holds for it -- `ildump`
reads the same metadata through `wet_netmeta`, so a disagreement localises the bug to
`type_row_fill`'s name read (string-heap offset) rather than to the table walk.

### MEASURED NON-FIX (reverted): loading the TypeRef's assembly inside `open_type_of_token`

The chain is now fully explained, and the explanation is not "a missing type":

- `System.Collections.Generic.Stack`1` is **in System.dll**, not mscorlib, in this framework. Proven
  by a working probe: `[resolve] generic TypeRef 4 -> have=1 'System.Collections.Generic.Stack`1'`
  then `generic System.Collections.Generic.Stack`1 in image 2: '.ctor' row 9378` -- image 2 IS
  System.dll, loaded on demand by `asm_load_once` from the TypeRef's scope.
- System.Core's TypeRef 87 reaches the type by name through `open_type_of_token`, which called
  `type_row_of_name` directly and never asked for the load. That IS the defect, and it is a
  resolution-layer one.

Adding `asm_load_once(vm, r)` + one retry at that site DOES resolve the type: `gtest-etree-05` went
from `REFUSED: newobj on a type outside this assembly` to `UNHANDLED: System.NullReferenceException
raised in row=9394 il_000C` -- row 9394 is `Stack`1::Push`, i.e. it got INTO the BCL generic.

But it was **reverted**: with the retry in place a single fixture took 9.4s instead of 2.5s and the
546-program corpus stopped finishing inside ten minutes, and the negative-name memo (64 names) did
not recover it. A resolver that goes to the assembly loader from inside a speculative name probe is
the wrong place for the load; the corpus is the measurement that matters and it said no.

Next attempt must keep the load out of the name-probe path: do it where a MEMBER is being resolved
(the `newobj`/`call` parent TypeSpec repair block), so only real member resolutions pay for a load,
and only for assemblies the asking image's AssemblyRef table actually lists.

State at this point: HEAD `c94ef8d` + this note; suite 92/92 in 25s; corpus needs re-timing (a 546
run did not finish in 600s on the machine in this session, which the note above does NOT explain --
measure it first thing, on a quiet machine, before reading anything else into a timing change).

### The corpus that "hung" was my own trace: `getenv()` inside the TypeDef loop

Retraction of the last entry's open question. The 546-program corpus did not hang and the machine was
fine. The `[ts-scan]` / `[ts-gen]` / `[ts-near]` diagnostics I added called `getenv("WET_TS")` once
per TypeDef -- 3,356 rows per image, per name lookup -- and that alone was the cost. A/B on the same
fixture, same machine, minutes apart:

- `wet_ilvm.c` from `713113f` (before the trace): **146 ms**
- HEAD with the trace: **8,241 ms** (56x)
- same code with the flag read ONCE through `ts_trace_on()`: **158 ms**

Corpus after the fix: 5.2s, 503 same / 5 differ / 35 refused / 3 excluded; suite 92/92.

Lesson for this repo: a diagnostic inside `type_row_of_name` is inside the hottest loop the
interpreter has. Never call `getenv`, `strcmp` twice, or format a message there without a cached
flag and a guard that costs one predictable branch.

### The narrowed assembly load: cheap, and it gets INTO `Stack`1`

`asm_load_once` now runs only where a MEMBER is being resolved: a one-shot `g_allow_asm_load` flag is
set around the `newobj` parent-TypeSpec repair and nowhere else, and `open_type_of_token` uses it for
one retry. Measured on a clean build:

- `gtest-etree-05`: **186 ms** (baseline 158 ms, the rejected always-on version was 8,241 ms) and it
  now reports `UNHANDLED: NullReferenceException raised in row=9394 il_000C` -- row 9394 is
  `System.Collections.Generic.Stack`1::Push`, so the type resolved and the BCL generic executed.
- Corpus: 5.1s, **503 same / 5 differ / 35 refused / 3 excluded**; suite 92/92. `gtest-etree-03/05/20`
  changed from `REFUSED: newobj on a type outside this assembly` to the same unhandled NRE -- refused
  -> differ, which is the direction this project moves in.

The new wall, measured from the metadata:

```
Stack`1::.ctor  row=9378 : ldarg.0; call Object::.ctor; ldarg.0; ldsfld 0x0A0007FC; stfld 0x0A0007FD
                          ldarg.0; ldc.i4.0; stfld 0x0A0007FE
Stack`1::Push   row=9394 : ldarg.0; ldfld 0x0A0007FE; ldarg.0; ldfld 0x0A0007FD; ldlen   <- NRE
```

`.ctor` stores the empty array into the field its `stfld 0x0A0007FD` names, `Push` loads
`ldfld 0x0A0007FD` and finds NULL. Same token, same object, different answer -- so the two MemberRefs
(for the same field, under a generic parent TypeSpec) are resolving to different FieldDef rows, or
one of the two stores is being dropped. Next measurement: print the FieldDef row each time a
field MemberRef of a generic parent is resolved, for both instructions, and compare.

### MEASURED: the field resolves identically; the STORE is what is lost

Instrumented `field_row_of_token` (a `WET_FVK`-gated wrapper, flag cached once) and the two
`field_slot` sites. For `Stack`1`, both instructions agree on everything except the value:

```
[ftok]  tok=0x0A0007FD row=8234 ok=1 key=0                   mrow=9378   (.ctor, inst_key passed NULL)
[ftok]  tok=0x0A0007FD row=8234 ok=1 key=7994381151415515011  mrow=9394   (Push, inst_key requested)
[fslot] tok=0x0A0007FD row=8234 slot=0  mrow=9378
[fslot] tok=0x0A0007FD row=8234 slot=0  mrow=9394
```

So: same FieldDef row, same slot, same object type. The `key` difference is an artifact of one caller
passing NULL for `inst_key`, not a resolution difference. Yet `Push`'s `ldfld slot 0` yields NULL, so
the **store did not land** (or landed on something that is not this object's slot 0).

Leading hypothesis, named so the next measurement can kill it: the ctor's value comes from
`ldsfld 0x0A0007FC` (`Stack`1::EmptyArray`, a per-instantiation STATIC with key=9404605129471279389).
If that static reads NULL -- because the instantiation's `.cctor` never ran or its key differs from
the read's -- the ctor stores NULL, and `Push`'s `ldlen` sees exactly what it reports.

Next measurement: print the KIND and nullness of the value at the `stfld`, and the value produced by
`ldsfld` of that static. If the static is NULL, this is generic-static initialization, not layout --
and it is the same mechanism every BCL generic collection depends on.

### The store is REAL: `Stack`1::.ctor` writes a non-null array into slot 0

```
[ftok ] tok=0x0A0007FC row=8239 ok=1 key=9404605129471279389  mrow=9378   (EmptyArray, per-inst static)
[fsval] tok=0x0A0007FD kind=4 refptr=2349009246112 objref=2349015821408  mrow=9378
[fsval] tok=0x0A0007FE kind=1 refptr=0            objref=2349015821408  mrow=9378
```

The hypothesis above is dead: `ldsfld` of `EmptyArray` yields a real reference (`kind=4`, non-zero) and the
`stfld` into slot 0 targets object `2349015821408`. Nothing is NULL at store time.

And the same BCL code WORKS outside this fixture: a probe that does `new Stack<int>(); s.Push(7);
s.Count; s.Peek()` in a plain method prints `1` and `7` under this interpreter.

So the difference is the CALLER, not the BCL: `gtest-etree-05` reaches `Stack`1::Push` from inside
System.Core's expression compiler, i.e. from a generic method with a binding in flight (`ngbind > 0`,
and indeed the same field answered `key=7994381151415515011` there and `key=0` from the ctor).
Leading hypothesis now: the receiver reaching `Push` is not object `2349015821408` -- the Stack is
being copied (boxed/copied as a value) or the receiver slot is re-read after a generic rebind.

Next measurement: print `objref` at the `ldfld` inside `Push` and compare with `2349015821408`.
Equal -> the store was later zeroed or the slot read is from a different layout; different -> this is
a receiver/copy bug in generic call dispatch, which is where the real money is.

### THE RECEIVER IS A DIFFERENT OBJECT: 2112833449056 constructed, 2112833448352 used

```
[fslot] tok=0x0A0007FD slot=0 mrow=9378 sp=3 top=2112826876736 under=2112833449056   (.ctor writes into 9056)
[fslot] tok=0x0A0007FE slot=1 mrow=9394 sp=1 top=2112833448352 under=0              (Push reads from  8352)
```

Two distinct objects, 704 bytes apart, both alive. `.ctor` fills `...9056`; `Push` is invoked on
`...8352`. So nothing is lost and nothing is mis-resolved: **`newobj` hands the constructor one object
and pushes a different one**, or the receiver is copied somewhere between `newobj` and the call.
That is the whole bug, and it is not Stack-specific -- it is every `new X()` whose result is then
called from generic or expression-tree context.

Next measurement: in `newobj`, print the pointer the allocation returns, the pointer pushed on the
stack, and the receiver the `.ctor` frame actually receives (`f.st[0]` as the `this` of the ctor).
Three numbers, one run; whichever two differ names the copy.

### The `Stack`1` instance is NOT made by the `newobj` case we traced

Instrumented `newobj` (owner, isval, nslots, allocated pointer, pushed pointer) under `WET_FVK`.
Across the whole `gtest-etree-05` run the only constructions are:

```
[newobj] owner=1215 img=1 isval=0 nslots=10 ninst=10   -> made=2386184738864 pushedptr=2386184738864
[newobj] owner=1215 img=1 isval=0 nslots=10 ninst=10   -> made=2386184739184 pushedptr=2386184739184
[newobj] made=2386203241952 pushedptr=2386203241952
[newobj] owner=61   img=1 isval=0 nslots=0  ninst=0    -> made=2386196731184 pushedptr=2386196731184
```

No `owner=<Stack`1>` line at all, and every allocation that IS reported pushes the same pointer it
made (`isval=0`, `ref_of(o)`), so this path is not the one producing the two-object divergence.

Therefore the `Stack`1` that `.ctor` fills and the one `Push` receives come from some OTHER
construction path -- an intrinsic constructor branch, `objgen_of`, or the delegate/TypeSpec path --
and `newobj`'s own accounting is honest.

Next measurement: instrument `obj_new` itself (kind, owner, returned pointer) and correlate the two
pointers `2112833449056` / `2112833448352` with the site that created each. That names the copy
directly instead of inferring it.

### MEASURED: the Stack`1 is ALLOCATED TWICE, both by `obj_new(WOBJ_OBJ, row=966, n=4)`

```
[fslot] ... mrow=9378 under=2005954260064      (.ctor's receiver)
[fslot] ... mrow=9394 top  =2005954259360      (Push's receiver)
[objnew] ptr=2005954259360 kind=1 row=966 n=4 ek=0
[objnew] ptr=2005954260064 kind=1 row=966 n=4 ek=0
```

Both pointers are distinct `obj_new` allocations of the SAME type row (966) with the same slot count,
one immediately after the other -- so the runtime builds the Stack twice: one instance is passed to
`.ctor` and a second, freshly zeroed one is what `Push` receives. That is why slot 0 reads NULL
without any store being lost.

Prime suspect for the second allocation: `wet_ilvm.c:29651`
`wobj *inst = obj_new(vm, rt, WOBJ_OBJ, decl, need > 0 ? need : 1, 0);` -- an instantiate helper that
is not the `newobj` case (that one logs its own `[newobj]` line and never fired for row 966).

Next measurement: log the caller at that site (and at 4559 / 22240, the other two literal-row
allocations) -- whichever double-allocates row 966 is the copy, and the fix belongs there.

### MEASURED: both allocations come from the SAME call site, in the SAME method frame

```
[objnew] ptr=2468974160992 kind=1 row=966 n=4  mrow=6122 depth=6
[objnew] ptr=2468974161696 kind=1 row=966 n=4  mrow=6122 depth=6
```

Identical method row (6122, System.Core), identical depth (6), and an identical return address for
both calls. So this is ONE instruction path allocating twice -- not two `newobj` executions in two
functions, and not a loop.

Which means `newobj` (or the `resolve_call`/intrinsic plumbing it calls) pre-creates an instance and
then the ordinary path creates the real one; the constructor fills the FIRST and the stack gets the
SECOND. That is the defect shape, and it is exactly what a `new X()` looks like from inside
System.Core's expression compiler.

Next measurement: print inside the `newobj` case a counter/flag around `resolve_call` and the two
`obj_new` calls it can reach (33032 intrinsic branch, 33287 ordinary branch) for row 966 -- if both
fire in one `newobj`, the fix is to make the intrinsic branch RETURN the instance it made instead of
allocating a second one.

### Not `newobj`, not 4559, not 22240, not 29651: the row-966 allocations have their own caller

With `[nbj] enter` at the top of the `newobj` case and `[objmk]` tags at the three literal-row
allocation sites, a full `gtest-etree-05` run shows:

- `newobj` is entered for owners 1215, 1219, 61 -- **never 966**, so `Stack`1` is not built by the
  `newobj` case (`mrow=6122` builds it some other way);
- 4559 fires twice, both for row **1459**;
- 22240 and 29651 never fire.

So the two `Stack`1` instances come from one call site that is none of the ones tagged, and its
return address was identical for both calls. Next step is mechanical, not speculative: tag EVERY
`obj_new` call site (there are a handful) and read which one produces row 966 twice.

### ROOT CAUSE FOUND: the first `new Stack()` resolves its owner as 0, so its ctor never runs

The trace interleaving (log lines 1341-1351) settles it:

```
[nbj] enter tok=0x0A00120A owner=0    depth=6          <- first newobj, parent could NOT be named
[newobj] owner=966 img=3 isval=0 nslots=4 ninst=4      <- ...yet it allocates a Stack
[objnew] ptr=1721045019040 ... row=966                 <- object A
[newobj] pushedptr=1721045019040                       <- A is pushed, unconstructed
[nbj] enter tok=0x0A00120B owner=966  depth=6          <- a SECOND, different newobj instruction
[objnew] ptr=1721045019744 ... row=966                 <- object B
[ftok] tok=0x0A0007FC ... mrow=9378                    <- B's .ctor runs here
```

There is no double allocation of one instruction. There are **two different `newobj` instructions in
System.Core's IL** (MemberRef 0x0A00120A and 0x0A00120B). For the FIRST, `resolve_call` answers
`owner=0` -- the parent TypeSpec could not be named -- and the `newobj` case then still allocates an
instance of row 966, pushes it, and calls no constructor at all. That unconstructed object is the one
`Push` later receives, which is exactly the NULL in slot 0.

The correct behaviour, per this repo's own rule (a wrong value is worse than a refusal): when the
`newobj`'s owner cannot be resolved, REFUSE -- never push an unconstructed instance. And the
resolution itself must be fixed for 0x0A00120A, which is the same "parent TypeSpec under a generic
context" path the narrowed `asm_load_once` was added for; it evidently does not cover this token.

### FIXED: `dispatch_method` was searching the CALLER's metadata for the OWNER's type row

`[ctor] tok=0x0A00120A owner=966 ctor=554 cimg=1` against
`[ctor] tok=0x0A00120B owner=966 ctor=9378 cimg=3` -- the same type row, two different
"constructors", one of them mscorlib row 554. The cause is that `dispatch_method` reads
`vm->buf` (the CURRENT image) for the type's flags and method table: with `vm->cur` still the
caller's image, a System.dll row was matched against mscorlib's metadata and answered a row that
means something else entirely. The object was then built and its real constructor never ran -- which
is what `Stack`1::Push` saw as a NULL array.

The `newobj` case now switches to the owner's image around the dispatch and restores the caller's
afterwards. Result: `gtest-etree-05` gets past `Stack`1` construction (the NRE is gone) and stops at
a clean `REFUSED: dispatch: 'get_Count' ... type 'System.Linq.Expressions.Compiler.VariableBinder'`;
`etree-03/20` stop at `method row 4819 (GetSignature) has no body`. Corpus 503/5/35/3, suite 92/92.

This was a WRONG VALUE, not a refusal: any `newobj` whose type lived in another image could run an
unrelated body as its constructor. Worth remembering when reading the remaining refusals.

### NEXT WALL: a STATIC method is dispatched with the caller's `this` in its first argument slot

After the dispatch fix, `gtest-etree-05` refuses (cleanly) at:

```
dispatch: 'get_Count' ... [owner=1206 ownerimg=1 rtype=646 ntypes=1176 cur=2 mrow=5008]
```

- `mrow=5008` = `System.Linq.Expressions.ExpressionVisitor::Visit`, flags `0x96` = public + hidebysig
  + **Static**, i.e. the .NET 4.0 helper `static ReadOnlyCollection<T> Visit<T>(ReadOnlyCollection<T>
  nodes, Func<T,T>)`.
- Its IL at `il_0004` is `ldarg.0; callvirt 0x0A00102D`, and MemberRef 4141's parent is TypeSpec 1190
  = `GENERICINST ReadOnlyCollection`1 over !!0` -- so `ldarg.0` is the `nodes` PARAMETER.
- The receiver our runtime hands that call reports `type_row=646, img=2` = `VariableBinder`, i.e. the
  caller's `this`, not the parameter.

So the argument slots of a static generic method are being filled as if the method were an instance
method (or the callee frame starts one slot early). Measured, not assumed: the refusal now prints the
owner, the owner image, the runtime type row, the type count, the current image and the method row,
so the next run of any similar failure is self-describing.

### FIXED: `ldvirtftn` did not pop its object, so every later argument in the frame was shifted by one

ECMA-335 III.4.15 is explicit: `ldvirtftn` is `..., obj -> ..., ftn`. The handler pushed the token and
left `obj` on the stack, so a frame grew by one value at every `ldarg.0; dup; ldvirtftn; newobj Func`
and every subsequent argument in that frame moved one slot.

Measured in `System.Linq.Expressions.ExpressionVisitor::VisitListInit` with a per-instruction stack dump
(`WET_OP_TRACE=5039`):

```
[op] il_0019 25 sp=4 |3 r646(this) |2 r328 |1 r607 |0 r583
[op] il_001A 07 sp=5 |4 r646 |3 r646 |2 r328 |1 r607      <- ldvirtftn: 5 -> 6, net +1 (wrong)
[op] il_0020 73 sp=6 |5 v1 |4 r646 |3 r646 |2 r328
[op] il_0025 28 sp=5 |4 k6(delegate) |3 r646 |2 r328 ...
```

`call Visit(ReadOnlyCollection<T>, Func<T,T>)` then received `this` (the visitor, r646) in the
`ReadOnlyCollection` slot -- which is what the old refusal reported as
`dispatch: 'get_Count' ... rtype=646 VariableBinder`. After the pop, `gtest-etree-05` gets past that
wall and stops at `method row 4819 (GetSignature) has no body`, as `etree-03/20` already did.
Corpus 503/5/35/3, suite 92/92 -- the counts did not move, but this was a stack-shape bug that
silently shifted arguments, i.e. a wrong-value generator, not a refusal.

How it was read: ildasm from the .NET 4.8.1 SDK (`ildasm /text /item:...`) confirmed the IL, our own
ildump agreed with it byte for byte, and then the per-instruction dump named the exact opcode whose
stack delta was wrong. Two independent decoders plus the spec, not a guess.

### NEW SAME: test-562 -- `Signature::GetSignature` and `RuntimeMethodHandle::GetMethodDef`

Corpus **504 same / 5 differ / 34 refused / 3 excluded** (was 503/5/35/3). `test-562` moved from
`REFUSED: method row 4819 (GetSignature) has no body` to SAME.

What was needed, all measured from mscorlib's own IL rather than assumed:

- **`Signature::GetSignature`** (row 4819). `RuntimeConstructorInfo.get_Signature` does
  `newobj Signature::.ctor`; that ctor empties the object and calls this InternalCall with
  `sig = NULL`, `csig = 0`, a default `RuntimeMethodHandleInternal`, and the member as the
  `IRuntimeMethodInfo` keepalive. The runtime side must FILL the object: `m_arguments` (RuntimeType[]
  of the parameter types), `m_returnTypeORfieldType`, `m_keepalive`, and
  `m_managedCallingConventionAndArgIteratorFlags` (lowest byte = CallingConventions). The types are
  built with the same `type_obj_of_sig` the parameter getter uses -- one signature decoder, not two.
  The calling-convention byte is the only derived value there (metadata DEFAULT 0x00 -> Standard 0x01,
  VARARG 0x05 -> VarArgs 0x02, else Any 0x03, with HasThis/ExplicitThis copied): stated as derived,
  not measured.
- **`RuntimeMethodHandle::GetMethodDef`** (row 4694). Its consumer `RuntimeParameterInfo.GetParameters`
  (row 18481) hands the result to `MetadataToken.IsNullToken(int32)`, so the answer is the int32
  metadata TOKEN, not a pointer: `0x06000000 | MethodDef row`, and 0 for a member this runtime did not
  produce (the documented "no token" case, not a plausible wrong one).
- **`ConstructorInfo`/`RuntimeConstructorInfo`/`RuntimeMethodInfo` `GetParameters`** are answered from
  metadata by the same intrinsic as `MethodBase.GetParameters`, so the call never enters mscorlib's
  `RuntimeParameterInfo.GetParameters`, which wants a ParameterInfo layout this runtime does not build.
- **`method_row_of_token` now dereferences an ILV_ADDR receiver.** `ldarga.s rmh; call instance native
  int RuntimeMethodHandle::get_Value()` passes an ADDRESS, and `obj_of` on an address is NULL -- the
  refusal read `h == NULL` while the stack slot held the struct.

### PARKED: the `gtest-etree-*` cluster needs Reflection.Emit, not a reflection fix

After those fixes all three stop at `newobj System.Reflection.Emit.DynamicMethod` (MemberRef 4511 of
System.Core, called from `LambdaCompiler::.ctor` row 5925). Expression-tree compilation emits IL into
a DynamicMethod; that is a subsystem this runtime does not have, so these three are not a small
InternalCall away and are recorded as such rather than chased.

### NEW CAPABILITY: `RuntimeTypeHandle::GetElementType` (row 4575)

`gtest-exmethod-01` no longer stops there. An array's Type in this runtime already IS its element token
carrying `pri == 2`, so the element is that token and the marker -- no lookup, and a non-array handle
answers null exactly as the desktop does. The next wall on both it and `test-397` is
`ModuleHandle._GetMetadataImport` (row 4816): that InternalCall hands mscorlib a `MetadataImport`
struct whose every consumer is itself an InternalCall (GetParamDefProps, GetTypeDefProps, ...), so it is
a subsystem rather than one function. Recorded, not attempted blind.

### FIXED (LATENT, NO MEASURED CHANGE): `intrin_find(...) >= 0` was true for "no entry"

`intrin_find` answers 0 for "no entry" and index+2 for a hit, so the inheritance-conflict check read
"the intrinsic table owns this name" for every type name it was given. It now compares `> 0`. Corpus
stayed 504/5/34/3 and suite 92/92 -- this closed a latent wrong branch, not a refusal: the path it
guards (a method found up the inheritance chain whose name an intrinsic also carries) is rare in this
corpus. Recorded as a no-change fix rather than claimed as progress.

### PLAN (measured, not yet implemented): answer `MetadataImport` at its PUBLIC methods

`test-397` and `gtest-exmethod-01` now both stop at `ModuleHandle._GetMetadataImport` (row 4816).
The consumer chain is measured exactly:

```
RuntimeModule::get_MetadataImport (18392)
  -> ModuleHandle._GetMetadataImport (4816)            InternalCall
  -> RuntimeParameterInfo::GetParameters (18481)
       MetadataImport.EnumParams(ref MetadataEnumResult, int token)   18081, instance
       MetadataEnumResult.get_Length / get_Item                       18068 / 18069 (managed IL)
       MetadataImport.GetDefaultValue(int token, out ConstArray)      18086, instance
       newobj RuntimeParameterInfo                                     18480+ (managed IL)
```

The `_Xxx(scope, ...)` InternalCalls (about twenty of them) are what mscorlib's PUBLIC `MetadataImport`
methods wrap. So the cheap door is not the private natives: register intrinsics on the public methods
and answer them from the metadata this runtime already parses.

1. `_GetMetadataImport(RuntimeModule)` -> a `MetadataImport` struct whose single pointer slot holds the
   module object; the intrinsics below ignore it and use the token's own image.
2. `EnumParams(ref MetadataEnumResult, int methodToken)` -> write the Param rows of
   `0x06000000 | row` as `0x08000000 | paramRow` (sequence 0 skipped), set the struct's length, leave
   the rest of the buffer alone.
3. `get_Length` / `get_Item` are managed IL over that struct, so they need nothing.
4. `GetDefaultValue(int token, out ConstArray)` -> `false` (no default) unless the Constant table says
   otherwise; returning `false` where a default EXISTS would be a wrong value, so the Constant row must
   be checked before answering rather than assumed absent.

### IMPLEMENTED: `_GetMetadataImport`, `MetadataImport.EnumParams`, `GetDefaultValue` (no count change)

The public-method door works: `ModuleHandle._GetMetadataImport` (row 4816) now answers a MetadataImport
struct carrying the module, `EnumParams` fills `MetadataEnumResult.largeResult` with `0x08000000 | ParRow`
for the method's parameters (sequence 0 skipped) and sets `length`, and `get_Length`/`get_Item` read
that through their own managed IL -- the small fixed buffer is never touched once `largeResult` is
non-null. `GetDefaultValue` answers `false` only after checking ParamAttributes.HasDefault (0x1000):
with a Constant row present it REFUSES rather than report "no default", because the Constant table is
not parsed here and a false "no default" is a wrong value.

Corpus stayed 504/5/34/3: both consumers now walk one step further, to
`MetadataImport.EnumCustomAttributes` -> `_Enum` (rows 18080 / 18077), the raw metadata enumerator. That
is the next wall and it is a different subsystem (attribute enumeration), so it is recorded rather than
guessed at.

### IN PROGRESS: `MetadataImport.EnumCustomAttributes` -- matched, but its `out` struct is not reachable

The intrinsic is reached (the refusal text below is its own), and the row walk behind it is written:
`wet_netmeta_parent_attrs(tag, row)` returns every CustomAttribute row for a parent, using the 5-bit
HasCustomAttribute tag (MethodDef 0, Field 1, TypeRef 2, TypeDef 3, Param 4, MemberRef 6, Module 7,
Property 9, Event 10, TypeSpec 13, Assembly 14) -- the table id is NOT the tag, which is why the switch
is spelled out. `_Enum`'s IL (`ldarg.0; ldc.i4 0x0C000000; ldarg.1; ldarg.2; call`) also confirms
`scope` is the struct's own ADDRESS, so no native scope has to be modelled.

What is missing: the result argument. Measured shape `ak=5 cp=1 rk=-1` -- an ADDRESS with a live cell
whose value is still not a REF after up to four dereferences. So the byref chain for an `out` struct in
this interpreter terminates somewhere `cell_of` does not follow, and the next measurement is what that
cell holds (its kind and `i`) rather than another guess.

Gate: corpus 504/5/34/3 and suite 92/92 unchanged -- both programs still refuse, one wall further in.

### FIXED: an `out` struct argument is an ADDRESS to a NULL cell

Measured, not assumed: `c0k=1 c0i=0` -- the byref's cell holds a NULL REF, because in this runtime a
struct local only becomes a wobj on first touch. `resolve_obj` (the helper `ldfld`/`stfld` already use
for exactly this: "a zeroed local is a zeroed struct") materialises it, keyed by the struct's type row,
so `MetadataEnumResult` is created on demand and written back into the cell. Both enum intrinsics now
go through `mdresult_of` instead of a hand-rolled dereference chain.

Wall cleared on both programs -- `EnumCustomAttributes` no longer refuses anywhere:

- `gtest-exmethod-01` -> `MetadataImport._GetCustomAttributeProps` (row 18114)
- `test-397`          -> `InternalCreate` (row 661, called from 662)

Corpus still 504/5/34/3 and suite 92/92: both moved one wall in without a count change yet.

### MEASURED: why the reflection cluster needs CANONICAL RuntimeType identity, not more intrinsics

`gtest-exmethod-01` is the probe: `typeof(SimpleTest).IsDefined(typeof(ExtensionAttribute), false)`.
The whole MetadataImport chain now answers (scope resolves to the user image, `nca=6`, the CA row is
found, its ctor MemberRef resolves to TypeRef 0x01000006, `GetParentToken` names it), and
`ModuleHandle.ResolveType` returns a type object -- yet IsDefined answers FALSE where the desktop says
true. Two facts, both measured:

1. **No equality intrinsic exists.** The intrinsic table has GetModule, GetToken, GetBaseType,
   GetAttributes, IsInterface, GetElementType, ... but no `RuntimeTypeHandle.Equals` / `op_Equality`,
   so mscorlib compares HANDLE VALUES, and a handle here is the marker object's own address.
2. **`mk_type_token` builds a NEW wobj on every call** (`obj_new(vm, rt, WOBJ_BOX, row, ...)`), so two
   RuntimeTypes for the same type are never the same object, and identity comparison can never hold.

So the fix is one canonical marker per type, keyed by **(image, row, TABLE)**. The table must be in the
key: TypeDef and TypeRef rows share row numbers inside one image (mscorlib alone has 1176 TypeDefs and
hundreds of TypeRefs), so an (image,row) cache would merge `TypeDef 6` with `TypeRef 6` -- the exact
class of hardcoded shortcut that produces wrong values instead of refusals. `mk_type_token` has **44
call sites**, several of which pass TypeRef rows (e.g. the typeref path at the `type_obj_of_sig`
return), which is why this is a mechanical refactor and not a patch.

Plan: `mk_type_token_tbl(vm,rt,row,img,tbl)` with a cached table; `mk_type_token(vm,rt,row,img)` keeps
today's fresh-object behaviour for call sites whose table is not yet established; the identity-critical
paths (ldtoken type, ResolveType, Type.GetTypeFromHandle at ~5603) opt in with their table. Verify with
`typeof(X) i.eq. ResolveType(token)` for a TypeDef, a TypeRef, and a nested type before re-enabling
ResolveType.

## NEW SAME: gtest-exmethod-01 (REFUSED -> SAME)

`typeof(SimpleTest).IsDefined(typeof(ExtensionAttribute), false)` now prints `1foo` like the desktop.
The fixture walked this chain, each wall measured before it was answered:

`RuntimeModule::get_MetadataImport` (18392) -> `ModuleHandle._GetMetadataImport` (4816) ->
`RuntimeParameterInfo::GetParameters` (18479/18481) -> `MetadataImport.EnumParams` (18081) ->
`EnumCustomAttributes` (18080) -> `_Enum` (18077) -> `GetCustomAttributeProps` (17809) ->
`AptcaCheck` (17487) -> `_GetMemberRefProps` (18112) -> `ConstArray.get_Item` (18044) ->
`IntPtr.ToPointer` (4002) -> `RuntimeTypeHandle.GetDefaultConstructor` (4617) ->
`IsCAVisibleFromDecoratedType` -> `RuntimeAssembly.GetToken` (17488) -> `RuntimeMethodInfo.GetRuntimeModule`.

Corpus: **505 same / 5 differ / 33 refused / 3 excluded** (546). Suite unchanged: 92/92.

Corrections to earlier reasoning that this slice forced, all of them the same class -- a value read
off the wrong object:

* **`ModuleHandle._GetMetadataImport` returns `intptr`, not a struct.** Measured:
  `[intrin] System.ModuleHandle._GetMetadataImport ret='intptr' np=1 rvkind=4`. Returning a REF put a
  struct where a native int belongs and `md_buf` then read that struct's UNINITIALISED `pri` as an
  image index. It agreed with the truth by accident.
* **The intrinsic serves two receiver shapes.** `RuntimeModule.ResolveType` passes a RuntimeModule
  OBJECT (`mhrow=1550 mhek=0x00 mhpri=0`), whose `pri` IS its image; `ModuleHandle.ResolveType` passes
  a STRUCT whose `m_ptr` holds the module. Reading the object as a handle looked like "the scope is
  mscorlib" for two windows.
* **`[ecattrs] img=-1` was my own print's fallback**, not an image index: `-1` means "not the
  executing buffer". The user assembly was selected correctly all along.
* **`AptcaCheck` returns a bool.** `call AptcaCheck; brtrue.s` at il_00B5/il_00BA left `brtrue` with an
  empty stack when it answered void.
* **`IntPtr.ToPointer` must answer the pointer VALUE.** mscorlib reaches it as
  `ldflda m_constArray; call ToPointer`, and the address-of-a-field-of-a-native-int path answered 0,
  so the following `add`/`ldind.u1` read int 0 instead of the blob.
* **Parameter count comes from the MethodDefSig, not from Param rows.** A zero-parameter `.ctor`'s
  Param rows are bracketed by its neighbours', so counting rows made `GetDefaultConstructor` answer
  null and mscorlib threw `MissingMethodException(".ctor")`.
* **`RuntimeMethodInfo.m_reflectedType` is not materialised on a handle marker**, so mscorlib's
  `ldfld m_reflectedType; callvirt GetRuntimeModule` threw NRE. Answering the public method is exact:
  a handle's `img` IS the image holding its MethodDef.

### MEASURED (wrong method, not a missing feature): the DLR cluster calls the wrong body

`dtest-005` / `dtest-011` / `dtest-collectioninit-01` refuse inside `System.DateTime::ToString`
(mscorlib row 1608), whose very first instruction is `ldarg.0; ldobj DateTime`. The `this` that
arrives is an ordinary `WOBJ_OBJ` of type `System.Runtime.CompilerServices.CallSite`1 -- System.Core
row 315, `isval=0`, i.e. a CLASS. Two independent facts pin the defect:

* `mimg=1` (mscorlib) while `type_row=315 img=2` (System.Core): the receiver and the resolved method
  belong to DIFFERENT assemblies. `CallSite`1 has no `ToString` of its own, so the correct answer is
  `System.Object::ToString`; the runtime instead chose `DateTime::ToString`, which for a CLASS
  receiver is a wrong name -- the forbidden failure class, not a refusal.
* mscorlib row 315 IS a type (the row exists), so a lookup that reads the System.Core row number 315
  against mscorlib's TypeDef table finds a plausible, entirely unrelated type. This is the per-image
  row collision the `constrained.` path was already fixed for; the plain `callvirt` path still has it.

Next measurement: in the `callvirt` that enters `DateTime::ToString`, print `recv->type_row`,
`recv->img`, and the `rtype/img` pair handed to `dispatch_method`. If the pair differs from the
receiver's own, the fix is to refuse a row that is not valid in the receiver's image rather than
scan the running image's tables.

### MEASURED: the DLR rule's `Invoke` names `MulticastDelegate` and still runs `DateTime`

| step | measurement |
|---|---|
| MemberRef parent | `[mr2] row=12 parent=0x1B000002` -- a TypeSpec, as the file says |
| TypeSpec -> type | `[ts] tok=0x1B000002 ok=1 row=71 img=1` -- mscorlib row 71 = `System.MulticastDelegate` |
| the call | `[rc] tok=0x0A00000C name='Invoke' row=0 img=1 owner=71 nparams=2 cur=0` |
| what runs | `DateTime::get_Year` (1586) then `DateTime::ToString` (1608), both with the rule's `(CallSite, test-object)` |

So resolution is not the problem and the parent is not the problem: a call whose owner is
`MulticastDelegate` and whose name is `Invoke` proceeds to **receiver dispatch by name**, and a
delegate's `Invoke` has no body anywhere -- it is the runtime's job (II.14.5, "a callvirt to a
delegate's Invoke calls the delegate's target").

REVERTED NON-FIX (measured, corpus 505 -> 460 same, suite 92 -> 70): restoring `owner`/`img` onto
the call at resolve time. It fixes this call but pins every call that legitimately dispatches by
name on the receiver's RUNTIME type to the static parent, which is why the drop is 45 fixtures wide.
The parent must be used where the receiver is KNOWN, not where the token is resolved.

The correct place is the callvirt/call body, where the receiver value is in hand: when the receiver
is a delegate object and the name is `Invoke`, run its target (the machinery already exists as
`dl_run_now`, used for `ldftn` delegates and by `i_task_startnew`) instead of entering name+arity
search. The probe `[inv]` printing receiver kind/type_row/img at `do_call`'s entry fired for NO
call, which proves `callvirt` does not go through `do_call` -- the patch belongs in the inline
`case 0x6F` body, next to the constrained-prefix branch.

## MEASURED (accepted): ask BOTH images instead of picking one (dtest-050 refused -> differ)

A delegate's type row and its image are paired differently by different constructions, so
`obj_fits_name` now asks the object's own image and, failing that, the image in `eimg` (a shallow
copy with `img` redirected; the recursion cannot loop because the copy's `img` equals its `eimg`).
The invoke path likewise takes `eimg` only when that image really contains the MethodDef row in
`n` (`method_row_in_img`), else stays on `img` -- the pair is validated, never guessed.

Measured: corpus 546 = 505 same / 5 differ / 33 refused / 3 excluded; suite 92/92.
`dtest-050` moved REFUSED -> DIFFER and no fixture regressed. Per policy that is a gain: differ is
the stage before same, and dtest-050's output already disagreed with the CLR before it was refused.
`dtest-005` still refuses, now at `ldobj ... type_row=315 img=2` (the call site calling the wrong
body again), which is the construction-side pairing, not this reader.

## MEASURED (accepted): a delegate's `Invoke` is answered where dispatch has already failed

`Invoke` has no IL body in metadata -- the body is the target the delegate holds. The
"no IL body (abstract or native)" path in `run_body` now answers it with `dl_run_now` when the
first argument is a delegate. That location is the whole point: by then dispatch has already failed
to find a body, so a delegate can never shadow a real method. A hook at the top of `callvirt` was
measured earlier and rejected (corpus 505 -> 503, suite 92 -> 84).

Measured: corpus 546 = 506 same / 5 differ / 32 refused / 3 excluded; suite 92/92.
`test-26` REFUSED -> SAME ("Delegate invocation of one returned : 5 ... All tests pass").

## MEASURED (neutral, kept for the next step): an array's runtime type is System.Array

An unresolved call whose receiver is an array object now dispatches against the `System.Array`
TypeDef, which is the CLI rule (every array's base type is System.Array). Corpus unchanged:
506 same / 5 differ / 32 refused, suite 92/92 -- the fixture refuses one step later instead of at
resolution, now on NAME+ARITY matching inside the generic `Array.Sort<T>(T[], Comparison<T>)`
overload (`type '?' declares 0 method(s) of that name and arity`). Kept because the rule is the
standard's, not a guess, and the next failure is sharper.

## MEASURED (accepted): generic-instantiation spellings resolve by name; dispatch takes the target image's rt

Three measured defects chained inside `Array.Sort(string[], Comparison<string>)`
(`gtest-lambda-31`), each invisible until the previous was fixed:

1. The System.Array dispatch handed `dispatch_method` the CALLER image's `rt` (program,
   `ntypes=2`) with an mscorlib type row (85), so `dispatch_once`'s chain guard exited before
   looking at any candidate -- trace showed the `[dispatch]` header and no candidate lines.
   Routed through `dispatch_in_image`, which switches image and takes that image's `rt_get`.
2. A generic instantiation in a signature spelled `class#1233<!!0>` -- `wet_sig.c` dropped the
   TypeDefOrRef table tag, and `sig_type_name` only resolved the tagged `ref#/type#/spec#`
   forms, so def and call site compared per-image row spellings and never matched. The parser
   now keeps the tag (`class type#1233<!!0>`), and `sig_type_name` resolves it by name,
   preserving and recursively expanding `<args>` (and any `[]`/`&` suffix, which it used to
   drop). `ret_ok`'s `#`-as-agreement rule is unchanged for spellings that do not resolve.
3. Inside the generic METHOD `Sort<T>`, `Comparer<T>.Default` read only the type-argument
   stack (`ntarg=0`) while `!!0` was bound in `ngbind`. It now falls back to the method
   binding -- the same rule `decode_type_arg` already applies to VAR/MVAR.

One regression measured and fixed in the same pass: the explicit-interface loose pass in
`dispatch_once` compared raw def sigs to resolve-expanded site sigs, so its
generic-instantiation parameters stopped matching (`gtest-linq-05`). It now expands def
PARAMETERS the same way; expanding the RETURN instead was measured (488 same / 51 refused,
19 iterator fixtures lost) and reverted -- an explicit iterator `GetEnumerator`'s declared
return names the state-machine type, and `ret_ok`'s `#`-wildcard is what lets it answer an
interface call.

Measured: corpus 546 = 507 same / 5 differ / 31 refused; suite 92/92. Verdict diff against
the pre-fix baseline is exactly `gtest-lambda-31` REFUSED -> SAME ("ok" = CLR "ok").

## MEASURED (accepted): the generic-binding stacks size for DEPTH, not arguments (gtest-linq-23)

A three-key `orderby` sorts through `EnumerableSorter`2.CompareKeys` recursing once per key,
each level entering `GenericComparer<T>.Compare`. At the third level `!0` inside Compare
resolved to Foo (the sorter's element type) instead of int32, and the `constrained.`
`IComparable<T>.CompareTo` callvirt raised NullReferenceException on an int value cell.
Trace pinpointed it: `[enter] Compare ... ntarg=8` at every level -- the third comparer's
targ frame was never pushed, because `WET_ILVM_GENSTACK` was 8 and `targ_push_owned` refuses
at the cap. The constant's own comment sized it by ARGUMENTS per frame (`t[4]`) while it also
bounds frame DEPTH, and depth is generic call nesting -- sorter chain x comparer -- which
ECMA-335 does not limit. Raised to 64; the refusal at the cap is unchanged in kind (a silent
non-push), so the cap must stay above realistic nesting.

Measured: corpus 546 = 508 same / 5 differ / 30 refused; suite 92/92. Verdict diff: exactly
`gtest-linq-23` REFUSED -> SAME. Build trap measured the same day: `wet_ilvm.h` is not a
listed dependency of `build/runmain.exe`, so a header-only change silently keeps the old
binary until a listed source is touched.

## MEASURED (neutral, kept for the next step): field handles are objects; encoding markers are their concrete classes

`ldtoken field` pushed the raw FieldDef token as an I4 integer. mscorlib's own
`FieldInfo.GetFieldFromHandle` IL then read the RuntimeFieldHandle struct's `m_ptr` field off
that integer as null, `IsNullHandle` answered true, and the reference's ArgumentException
surfaced as UNHANDLED on expression-tree programs (gtest-etree-04/08, row 17896 il_0018).
The token now pushes an ek=0xFB handle object naming (FieldDef row, image) with slots filled
by name, `GetFieldFromHandle` (both arities) is an intrinsic mirroring `GetMethodFromHandle`
-- the reference IL interprets `m_ptr` as a native FieldDesc pointer, which cannot run here --
the castclass handle set gained the FieldInfo names, and `RuntimeHelpers.InitializeArray`
unwraps the handle (legacy integer shape still accepted).

Same pass, second latent wrong value: encoding markers were typed as abstract `Encoding`.
Measured by probe both sides, `Encoding.UTF8.GetType()` answered System.Text.Encoding where
the CLR answers System.Text.UTF8Encoding; and virtual GetByteCount dispatch on an
Encoding-typed receiver cycled Encoding's own forwarders (char* -> array -> abstract char[]
-> char*) until the host stack died (test-567, depth 278). Markers are now typed
UTF8Encoding/ASCIIEncoding/UnicodeEncoding. test-567 went REFUSED -> DIFFER mid-pass and
back to REFUSED at the Encoding.GetBytes char* wall with this typing; the differ state was
the crash-loop, never shipped.

Measured: corpus 546 = 508 same / 5 differ / 30 refused; suite 92/92; verdict diff against
the pre-change baseline is EMPTY. Next walls named in the case modules: Nullable<Foo>
generic-parameter read (etree-04, row 1656), GetDeclaringType receiver shape (etree-08),
Encoding.GetBytes char* overload (test-567).

## MEASURED (neutral, kept for the next step): handle unwrapping is metadata-driven everywhere in the handle paths

Measured defect class, found by audit rather than by one fixture: framework handle structs
were unwrapped by reading slot 0, FD handle boxes never filled the `m_handle` IntPtr slot
framework IL reads by name, one ldtoken site minted a 0-slot FD box bypassing the central
mint, and five mint sites clamped slot counts at an arbitrary 63 (`wobj.n` is int32 over a
flexible array -- there is no 63 bound in the representation). All replaced centrally:

- One unwrap core per handle kind (`method_handle_row_img`, `field_handle_row_img`,
  `type_handle_unwrap`) resolves every shape -- handle box, managed pointer, framework
  handle struct (slot found BY NAME via type_field_slot_named: m_handle/m_value/m_ptr/
  m_type), and the packed IntPtr -- with decode validated against the target image's own
  tables. `method_row_of_token` (slot-0) is deleted; its 8 callers and GetDeclaringType,
  GetFieldFromHandle, GetTypeFromHandle, GetRuntimeModule all run on the cores. A raw
  `(wobj*)v.i` guess in GetRuntimeModule is gone.
- Mint-time fills by name: FD boxes fill `m_handle` in BOTH the RuntimeMethodInfo and
  RuntimeConstructorInfo layouts (which layout a read uses is the field token's declaring
  class); field boxes fill `m_fieldHandle`. Packing: row low half, image+1 high half, zero
  the null handle -- the same answer the reference's IntPtr.Zero gives IsNullHandle.
- All five `slots > 63` clamps removed; slot counts come from the type's own layout and
  obj_new's checked calloc is the only bound.
- MakeGenericMethod with a constructed generic argument encodes the argument as a generic
  record (grec_token_for) instead of refusing: mk_type_token_inst already stored arguments
  as (token,image) slot pairs, which are read back as-is.

Measured chain for the struct shape (etree-03): CallSite row18481 -> GetMethodDef ->
IsNullToken -> RuntimeMethodHandle.GetDeclaringType IL 4691 -> IRuntimeMethodInfo.Value
17663 (`new RuntimeMethodHandleInternal(m_handle)` ldfld of the FD box slot) -> intrinsic
4690. With m_handle filled at mint, the struct carries the packed pointer and the intrinsic
decodes it. Walls moved, none closed: etree-03/05/08/20 now stop at `_GetMetadataImport`
(row 4651, InternalCall) from the same CallSite code; dtest-046 at `nativeGetCalendarData`
(row 11754). Corpus 546 = 508 same / 5 differ / 30 refused before and after; suite 92/92;
verdict diff EMPTY.

## MEASURED (neutral, kept for the next step): MetadataImport scopes unified; ParameterInfo answers both minting authorities

Two scope conventions for MetadataImport existed and mixing them segfaulted: the older
md_buf expected a module-object host pointer in the struct's first slot (slot-0 read + raw
cast + unvalidated pri deref), while the new _GetMetadataImport answered a packed
(row,image) integer that md_buf dereferenced as an object. One convention now: scopes are
module-object addresses (RuntimeTypeHandle._GetMetadataImport answers the same form as
ModuleHandle._GetMetadataImport), decoded by ONE helper (md_scope_img: m_metadataImport2
by NAME, heap-membership validation before any deref, pri range-checked). _Enum and
_GetParamDefProps are intrinsicked over the metadata layer; the pre-existing EnumParams
handler's swapped token/out arguments are fixed. GetConstructorImpl expands candidate
signatures in their own image before comparing (the blob decoder's `type#<row>` spellings
named nothing). ParameterInfo getters resolve through one param_ref core accepting WET's
FC handles and framework-minted RuntimeParameterInfo objects alike (named fields:
m_tkParamDef, m_scope, MemberImpl, PositionImpl, AttrsImpl, ClassImpl/NameImpl caches).

Measured: corpus 546 = 508 same / 5 differ / 30 refused before and after; suite 92/92;
verdict diff EMPTY. Next wall: Signature.nInit (row 17573) from Signature..ctor (17570),
called by the expression-tree compiler's parameter-type reads.

## MEASURED (neutral, kept for the next step): AssemblyName.nInit parses display names; row-keyed debug probes removed

AssemblyName.nInit (InternalCall) is answered by a display-name parser over the named
fields (_Name/_Version/_CultureInfo/_PublicKey/_PublicKeyToken/_Flags): comma-separated
key=value parts, quoted segments, hex components to byte arrays, Version components with
unspecified = -1, Culture through the existing CultureInfo mint. The parse-and-resolve
(raiseResolveEvent) form refuses by name. Also removed: four env-gated debug probes keyed
to specific mscorlib MethodDef rows (14076/1608/18044) -- row literals in behavior code,
exactly the hardcoding class; generic WET_MDDBG/WET_PDBG instrumentation (name/token-keyed)
remains.

Measured: corpus 546 = 508 same / 5 differ / 30 refused before and after; suite 92/92;
verdict diff EMPTY. Next wall: AssemblyBuilder nCreateDynamicAssembly (row 18720) on the
expression-tree compile path.

## MEASURED (neutral, kept for the next step): framework struct fields by name, everywhere they were assumed

Census pass over every remaining slot-0 read/write in wet_ilvm.c. Framework-layout sites
converted to named-field lookup (type_field_slot_named over the object's own type): the two
remaining type-handle slot-0 unwraps (RuntimeTypeHandle._IsVisible fallback,
GetDefaultConstructor) now run on type_handle_unwrap; IntPtr.ToPointer reads m_value;
TimeSpan reads _ticks; DateTimeOffset mints by m_dateTime/m_offsetMinutes with the type's
own slot count (was a literal 2); Guid mints/reads _a.._k by name with the metadata slot
count (was a literal 11 -- the legacy 4-slot packed representation remains as a documented
fallback in guid_read only); Decimal wetdec_read/wetdec_store resolve flags/hi/lo/mid by
name at both ends (vm threaded through ~30 call sites). Remaining slot-0 sites audited and
left as definitional WET representations, each with its reason at the site: 1-slot surrogate
objects WET itself mints (byref slots, string handles), WET BOX wrapping chains (box
opcode's own layout), single-field structs where slot 0 is the only field by metadata,
instantiated-type slot pairs, and string code-unit cells.

Measured: corpus 546 = 508 same / 5 differ / 30 refused before and after; suite 92/92;
verdict diff EMPTY. Next concrete build is Reflection.Emit (AssemblyBuilder/TypeBuilder/
ILGenerator + runnable synthetic methods) for the expression-tree Compile path at
nCreateDynamicAssembly (row 18720) -- a subsystem, not a wall: no synthetic-method
machinery exists to build on yet.

## MEASURED (neutral, kept for the next step): culture-data InternalCalls answered from the OS; QCall out-objects follow m_ptr

CalendarData.nativeGetCalendarData fills the object's named fields from
GetCalendarInfoEx/EnumCalendarInfoExEx (day arrays reordered Sunday-first as .NET
expects, era enum count -> iCurrentEra, two-digit-year-max only on success so the ctor's
2029 default survives unknowns); CultureData.LocaleNameToLCID,
nativeEnumCultureNames (EnumSystemLocalesEx) and nativeEnumTimeFormats
(EnumTimeFormatsEx) answer from the same OS tables. One mechanism worth naming:
QCall out-object arguments arrive wrapped in an ObjectHandleOnStack whose m_ptr slot
holds the managed pointer to the caller's local -- qcall_out_slot follows both
dereferences (writing the struct slot itself destroyed the pointer and Sort received
null, measured). Byref slots in the new intrinsics resolve through arg_byref_slot /
qcall_out_slot rather than cell_of alone, covering the REF-to-slot-object shape too.

Measured: corpus 546 = 508 same / 5 differ / 30 refused before and after; suite 92/92;
verdict diff EMPTY. dtest-046's next wall is dynamic-binder Invoke dispatch: the
CallSite<Func`4> callsite resolves to DateTime.Parse instead of the delegate target.

## MEASURED (mixed verdict, kept for the next step): delegate (row,image) chosen by signature + assignability

Delegate invokes chose between the object's two image fields by mere existence of the row
in eimg first. Mscorlib has a method at most row numbers, so that picked DateTime.Parse
(row 1588 img1) for a delegate whose method is UpdateAndExecute2 (row 1588 img2) -- measured
end-to-end in dtest-046. delegate_method_image now scores both candidate images by
signature arity against the call (open-instance adjusted) and, for instance delegates,
declaring-type assignability from the target's runtime type; ties keep the historical
eimg-first preference that test-async-21/dtest-050 measurements established. Both invoke
sites use it. Delegate mints now stamp gin from the delegate type token's argument pairs
(a Type object's own gin is always 0), and the invoke path pushes delegate args[1..] as
the target method's generic bindings when the callsite recorded none -- without them
UpdateAndExecute2's castclass decode leaves !!1/!!2 unbound and LambdaSignature throws.

Measured: corpus 546 = 508 same / 4 differ / 31 refused (was 508/5/30); suite 92/92.
test-async-21 is SAME through the correct UpdateAndExecute1 path; dtest-050 moves
differ -> refused (its previous same-looking run executed DateTime.get_Year as the
delegate by accident; the real binder path now refuses honestly at rule production:
Bind returns a null rule delegate, NRE at UpdateAndExecute1 il_012D endfinally).
dtest-046 remains refused one step deeper (UpdateAndExecute2 il_0139). Same-count
failures, honest direction; the accidents are gone.

## MEASURED (reverted, kept for the next step): binder path fixes flip test-async-21 through hash-order luck

Three individually-correct fixes were applied, measured, and reverted together because the
combination flips test-async-21 same -> refused in the gate (508 -> 507 same). Bisect,
against the committed baseline, attributed the flip first to the 0xF0 open-type case and
then to the boxed-null branch -- i.e. to the fixes being correct. Baseline async-21 "same"
runs through an accidental path (BindCore's boxed-null test takes the wrong branch and the
run reaches `ok` anyway); every correct step lands on the next real binder wall.

- `box !!0` of a null generic result stayed a box OBJECT: BindCore's `result != null` test
  (token 0x1B0000A9) boxed and branched wrong. Fix measured: identity for reference-type
  box tokens (ECMA-335 III.4.6; value-type tokens still box, gtest-220/244 unaffected) plus
  the missing 0xF0 generic-record case in open_type_of_token (the !!0 binding substitutes
  to a grec token, which open could not name). dtest-046 then advanced into the binder.
- `ComBinder.TryBindInvokeMember` is a STATIC in System.Dynamic.dll, named in
  Microsoft.CSharp only by TypeRef 115's ResolutionScope. The MemberRef-parent resolve
  branch searched loaded images only; adding the asm_load_once scope-load retry (the retry
  type_row_of_typeref already had) reached the real body.
- Bounded intrinsics measured on the way: Enum.InternalHasFlag (UInt64 mask test),
  Marshal.IsComObject = false, RemotingServices.IsTransparentProxy = false (no COM or
  remoting objects exist in this runtime).

With box+scope-load active, dtest-046/050 advance to honest walls (GetType on a typeless
SZARRAY object; Array.UnsafeSetArrayElement row 24015) but test-async-21 refuses with an
array-bounds failure inside ContractUtils.RequiresNotNullItems' IList get_Item -- and the
outcome flips with ANY address perturbation (argv spelling, env presence, batch vs single),
which sequential identity hashes (the CLR's sync-block scheme, tried and also reverted: it
made the refusal deterministic) did not fix. The underlying defect is order-sensitive
collection execution in the binder caches (mscorlib Hashtable walks over decl 1215 precede
the divergence in traced runs), not the hash distribution. Next step: find that collection
bug under a fixed probe order, then re-land box identity + scope-load + the intrinsics.
Gate after revert: 508 same / 4 differ / 31 refused, verdict diff empty; suite unchanged.

## MEASURED (accepted): the array-interface block leaked the receiver; the binder fixes re-land

Root cause of the hash-order flips: the WOBJ_ARR interface block in callvirt (get_Count,
get_Length, get_IsReadOnly, get_Item, GetValue, SetValue, CopyTo) popped the ARGUMENTS but
never the RECEIVER cell beneath them, leaking one stack cell per call. A following
two-operand branch then compared against the leaked receiver's address --
`ContractUtils.RequiresNotNullItems`' `i < coll.Count` check read the collection pointer as
the index operand, taken or not by the sign of its low 32 bits, which is why the outcome
flipped with argv spelling, environment, and batch vs single mode alike. Every case now
consumes receiver + arguments (`f.sp -= 1 + an`).

Also landed: `type_key_of`'s owner-blind gbind fallback removed -- method-var bindings have
no owner, so keying a type's statics by the top gbind put CallSite statics in a different
block per caller (order-dependent cache splits). The targ search is owner-verified and a
TypeSpec token names its instantiation itself, so the fallback only ever fired wrongly.

And the previously reverted set: `box` identity for reference-type tokens (TypeSpec
included, ECMA-335 III.4.6; value types still box), the 0xF0 generic-record case in
open_type_of_token, the MemberRef-parent scope-load retry (System.Dynamic.ComBinder),
and Enum.InternalHasFlag / Marshal.IsComObject / RemotingServices.IsTransparentProxy.
Measured: corpus 546 = 508 same / 4 differ / 31 refused, verdict diff vs the pre-fix
baseline EMPTY; suite 92/92. test-async-21 batch passes repeatedly through the correct
binder path. dtest-046 next wall: GetType on a typeless SZARRAY (kind=6 ek=0x02 type_row=0);
dtest-050: Array.UnsafeSetArrayElement (row 24015, called from Microsoft.CSharp row 246).

## MEASURED (neutral, kept for the next step): JitHelpers.UnsafeSetArrayElement

`System.Runtime.CompilerServices.JitHelpers.UnsafeSetArrayElement(object[], int, object)`
(InternalCall, referencesource: set without type or range checks) implemented as a checked
store -- out-of-range refuses by name, a value element into a reference array boxes as
stelem does. Gate: 508 same / 4 differ / 31 refused, verdict diff empty; suite 92/92.
dtest-050 advances past it to a null CType element reaching TypeArrayKey..ctor's
GetHashCode XOR (SymbolTable.LoadSymbolsFromType -> GetCTypeFromType returns null for an
interface Type -- WET's Type identity for that interface does not match the SymbolTable
cache key). Next: trace which Type GetInterfaces hands LoadSymbolsFromType and why its
CType lookup misses.

## MEASURED (neutral, kept for the next step): constructed Type handles are not boxed primitives

isinst/castclass took the boxed-primitive path for any WOBJ_BOX with pri != 0 -- but a
constructed Type handle carries pri=1 (its instantiation flag), colliding with prim id 1.
Every `isinst Type` on IComparable<Boolean> answered false, so the binder's declaration-
chain walk never matched the constructed interfaces and LoadSymbolsFromType returned null
CType elements (NRE in TypeArrayKey..ctor). Handle markers (ek 0xFB..0xFF) are now excluded
from the primitive path; a boxed primitive's ek is its element byte, never in that range.

Also landed, measured against the CLR by probe: Type.get_IsGenericParameter answers from the
handle's etok (was constant 0); get_GenericParameterPosition from the GenericParam Number;
get_GenericParameterAttributes from the metadata flags; get_DeclaringMethod via a new
wet_netmeta_gparam_owner (the Owner coded index); get_BaseType on a parameter answers its
class constraint or System.Object; and get_FullName spells constructed types with
assembly-qualified arguments (SHA1 public-key token via the existing netmeta helper) --
byte-identical to the reference on System.IComparable`1[[System.Boolean, ...]].

Gate: 508 same / 4 differ / 31 refused, verdict diff empty; suite 92/92. dtest-050's next
wall: ImplicitConversion.typeSrc holds a Type token where a CType is expected (dispatch of
CType::IsErrorType through RuntimeType misses); the isolated probe additionally hits
RuntimeParameterInfo::GetOptionalCustomModifiers reading a null m_signature.

## MEASURED (not landed): EXPR.type receives a Type token for a LocalVariableSymbol (dtest-050 wall)

Traced end to end: ExprFactory.CreateLocal (736) stores LocalVariableSymbol.GetType()'s result
into EXPRLOCAL.type (field 1693, slot 7). The value read is an ek=0xFF Type token naming
LocalVariableSymbol itself (row 142), where a CType is required; ImplicitConversion then
dispatches CType::IsErrorType through RuntimeType and misses. SetType (1132) is the ONLY
store to VariableSymbol.type (1645, slot 8) in the whole run and it stores a correct CType
(AggregateType, ek=0) -- so the LocalVariableSymbol CreateLocal receives is not the instance
SetType wrote, or its slot 8 was never written by stfld at all (no other store to that slot
exists in the trace). Next: identify the second LocalVariableSymbol instance's origin
(SymbolTable.CreateLocal row 178's argument) and why its type slot holds a token.
Gate unchanged at 508 same / 4 differ / 31 refused (no code change).

## MEASURED (not landed): binder GetName cycle (dtest-050)

SymbolTable.GetName(Type) (227) -> GetName(string) (228) -> NameManager.Lookup/Add (324/323)
-> NameTable.Lookup/Add/AddEntry (335/333/337) repeats with depth growing ~1 per cycle until
CALLMAX refuses (356 enters of Add 333; AddEntry 337 runs 157x and stores). So the miss after
a store is downstream of the store: hash/text/bucket readback in Lookup (335), or the
declaration chain from BuildDeclarationChain (240) never terminates (BaseType of Object).
Next: read back entry.Name.Text + entry.hash inside Lookup (335) for the cycle's name, and
dump 240's loop exit. Gate unchanged at 508 same / 4 differ / 31 refused (no code change).

## MEASURED (not landed): binder cycle is a depth corruption, not a lookup miss (dtest-050)

Readbacks this round: Entry stores (2131 name / 2132 hash / 2133 next, slots 0/1/2) and Lookup
reads agree; seed field 260 reads 0 on both tables; ComputeHashCode (336) reproduced exactly
in Python from the IL (seed 0: 'System' -> -459811602, '.ctor' -> -1651239076, matching stored
values); String.Equals from Lookup (335) always answered 1 with correct strings. The trace
instead shows ONE garbled resolve line (`[resolve]   intrinsic <NULs>`) at the exact point
vm->depth jumps 61 -> 291 between adjacent trace lines with no [enter] between -- memory
corruption in the resolve/dispatch path (second resolve of String.get_Length MemberRef 477),
after which CALLMAX eventually refuses. methods_of's small-buffer path already caps at 256.
Next: ASAN build (mingw gcc -fsanitize=address) over the probe, or a gdb hardware watchpoint
on vm->depth. Gate unchanged at 508 same / 4 differ / 31 refused (diagnostics removed).

## MEASURED (not landed): priming recursion 236<->245 (dtest-050, after depth-leak fix)

LookupSym (1342) hits (1892x, stable interned Name objects); the recursion that remains is
LoadSymbolsFromType (236) <-> AddAggregateToSymbolTable (245) <-> GetCTypeFromType (244)** during
binder priming over MulticastDelegate/ICloneable/ISerializable/Object, depth growing ~1 per
level until CALLMAX. Suspect: FindCorrectKind (1345) kind-mask match -- LookupSym walks the
nextSameName chain requiring (kind & 8); CreateAggregate (1254) symbols get kind from 245's
loc1 branches (interface=3 etc.). If the created kind never has bit 8, LookupSym always misses
for primed aggregates and 236 re-enters 245 forever. Next: print created symbol kind in
CreateAggregate (1254) vs mask 8 in FindCorrectKind for the cycling name. Gate unchanged
508 same / 4 differ / 31 refused (diagnostics removed; depth-leak fix landed in 8800861).

## MEASURED (not landed): priming recursion persists; every mechanism checks out (dtest-050)

FindCorrectKind (1345): created AggregateSymbol kind=3, mask()=1<<(3&31)=8, LookupSym mask=8 --
matches. Key.Equals (2327) always 1 with identical name+parent pointers; same SYMTBL and dict
objects at insert (1344) and lookup (1342); IsNullableType (268) always 0 for the cycling types
(MulticastDelegate/ICloneable/ISerializable/Object tokens). Yet 236<->245 nesting during priming
grows depth ~1/level to CALLMAX, LookupSym alternating hit/null for the same Name at depth ~500.
Next: print LookupSym's parent argument vs the inserted symbol's parent field for the cycling
name (MulticastDelegate), and 245's il_0052/il_0208 branch results. Gate unchanged 508/4/31
(diagnostics removed).

## MEASURED (not landed): priming loop via InitializePredefinedType (dtest-050)

Parent identity is consistent (one SymbolTable/TypeManager; inserted sym.parent == lookup
loc4 object; ildump's m_typeManager name for field 226 is offset). The remaining cycle:
236 -> 245 -> PredefinedTypeFacts::IsPredefinedType (1740, Dictionary<Type,int> ContainsKey)
-> InitializePredefinedType (1721) -> 1075/1077/1094 -> 236... Types cycling: MulticastDelegate,
ICloneable, ISerializable, Object, Func`1. Suspect the done-guard inside 1721's callees
(1075/1077) or Dictionary<Type,int> key equality for fresh Type tokens (ContainsKey by
(row,img) vs pointer). Next: name 1075/1077/1094, print InitializePredefinedType entries at
depth with its guard outcome. Gate unchanged 508/4/31 (diagnostics removed).

## MEASURED (not landed): KeyPair`2 Equals unbox path (dtest-050 next wall)

After the gparam fixes the probe reaches TypeManager's Dictionary<KeyPair<CType,CType>,CType>:
KeyPair`2::Equals (1923) reads m_pKey1 (field 1836) on the unboxed `other` and gets an I4 cell
(i=3) instead of the struct: the ek=0x08 box (elem_of_kind default for a non-I4/I8/R8/REF source)
reaching unbox.any at 1924 il_0012 was not created by a `box` instruction with a VAL source in
the trace (no vkind=5/ADDR boxdbg lines); ObjectEqualityComparer.Equals (14984) arguments are
correct REF-to-VAL row236 cells. Suspect the constrained. receiver boxing in 14984
(ldarga.s 1 + constrained. !0 + callvirt Object::Equals): an ADDR cell boxed raw, or the
box at 14984 il_0013 storing the ADDR instead of the struct copy. Next: print the constrained.
box payload kind at creation vs the [ua] ek=0x08 box. Also open: gparam Name answers 'gBSTR'
instead of 'TResult' (probe-gp) -- i_type_name on gparam handles.

## MEASURED (not landed): Dictionary entry key slot corrupted to I4 (dtest-050 next wall)

KeyPair`2.Equals (1923) crashes reading m_pKey1 on an I4 cell (i=3). Chain measured: FindEntry
il_0063 ldfld Entry.key (frow 13808, slot 2 correct) returns an I4 cell for one entry; that I4
flows into ObjectEqualityComparer.Equals (14984) as x, the constrained. prefix cannot resolve
the receiver, the boxing case (34854) boxes the I4 (ek=0x08), unbox.any at 1924 yields the I4,
and 1923's second ldfld dereferences it. So the corruption is at INSERT: Entry slot2 (key)
holds an I4 where the KeyPair struct reference should be. Next: print slot2 kind at Insert
(14936) stfld key and at FindEntry (14934) ldfld key for the TypeManager dictionary, and
check UnsafeSetArrayElement's boxing condition (arr->ek == ILV_REF) against the entries array.
Gate unchanged 508/4/31 (diagnostics removed).

## MEASURED (neutral, kept): box/constrained generic-binding hygiene (dtest-050 progress)

Five fixes, gate-neutral (508/4/31, suite 92/92, verdict diff empty): (1) identity hash is a
sequential allocation id (wobj.hid), replacing address-derived hashes at both GetHashCode sites
-- probe order no longer varies with allocator addresses. (2) `box` copies the source VAL's
instantiation (gin) onto the box. (3) run_call dereferences an ADDR receiver when looking for
the receiver's instantiation record. (4) `box !0` substitution is owner-filtered two-pass
(declaring type's targ frame first), and decode_type_arg's innermost-frame pre-substitution no
longer pre-empts it (tx reset to 0). (5) constrained. direct calls push the RECEIVER object's
instantiation as the callee frame (by target-method owner), not the prefix-token decode.
Measured effect: KeyPair`2.Equals cascade (1923 box !0 answering the whole KeyPair type) is
gone; probe/dtest-050 now reach `get_ReturnType` refusal on Func`1.Invoke (row 589, sig
`20 00 13 00` ret !0, FD gin=0). Next wall: Invoke FD boxes minted without gin on the
MakeUpdateDelegate path.

## MEASURED (neutral, kept): reflection generic-parameter answers (dtest-050 progress)

Gate-neutral (508/4/31, suite 92/92, verdict diff empty). Fixes: GetMethods stamps closed-type
gin via stamp_method_gin (shared with GetMethod); get_ReturnType answers the generic PARAMETER
type for unbound !n/!!n (CLR oracle: typeof(Func<>).Invoke.ReturnType is the parameter type);
constructed returns (Expression<T> from Lambda<T>) substitute from the handle's instantiation
record, with open parameters encoded as 0xFF01<GenericParamRow> pairs that GetGenericArguments
turns back into parameter tokens; DeclaringType of a METHOD parameter is its method's declaring
type (oracle-measured, was null); param_skip_elem GENERICINST now consumes the 0x11/0x12 form
byte; type_obj_of_sig handles SZARRAY/ARRAY (pri-2 marker); GetGenericArguments on a pri-2 array
token answers empty; enc_type_name handles grec records and 0xFF01 parameter pairs;
type_has_gvars no longer answers true for every closed generic instantiation (pri gate);
DeclaringType reads m_declaringType for PropertyInfo/EventInfo handles; castclass/isinst fits
FE/F0 handles against PropertyInfo/EventInfo names. Probe now reaches binder Lambda compile:
Expression.GetInvokeMethod sees a STRING "!0" as this.Type -- next wall (some getter returns a
sig-name string where a Type belongs).

## MEASURED (neutral, kept): PropertyMap run end; type-token identity (dtest-050 progress)

Gate-neutral (508/4/31, suite 92/92, verdict diff empty). wet_netmeta_props_of_type read the
next run's PropertyList start at the next row's Parent column (missing +wpar), so every type's
property run extended to the table end: GetProperties returned supersets whose later entries
belonged to other types (measured: CallSite`1.Update minted correctly but the binder's
PropertyExpression for CallSite.Update read a neighbouring type's property). handle_same_type
(IsEquivalentTo) compared RuntimeType cache slots, so two Object tokens compared unequal and
LoadSymbolsFromType reset-looped into RuntimeBinderInternalCompilerException; identity is now
(row, image, pri, argument pairs). Property handles minted from closed receivers now carry the
instantiation (gin), and PropertyType substitutes !n from it. Binder now reaches DynamicMethod
compilation: dtest-050 joins the Reflection.Emit cluster at nCreateDynamicAssembly (18720).
Open: GetProperties(CallSite<>) enumerates Update but not the inherited Binder (probe-cs).

## MEASURED (neutral, kept): Emit recording phase 1; binder reaches Lambda compile

Gate-neutral (508/4/31, suite 92/92, verdict diff empty). Reflection.Emit model phase 1:
nCreateDynamicAssembly/DefineDynamicModule markers, DynamicMethod ctor recording (name, return
type, parameters, staticness), GetILGenerator marker, ILGenerator.Emit recording with a patch
list (tokens/labels/strings/locals/switch), DeclareLocal/DefineLabel/MarkLabel, EH block
recording (catch/filter/finally/fault clauses). OpCode.Value decoded from m_s1/m_s2/m_size.
Supporting fixes: field search walks chunked (OpCodes has 227 fields, searches capped at 128);
Array.Clear intrinsic; SZARRAY IList<T>.IndexOf/Contains in the array-interface block;
DynamicMethod Name/IsStatic answers. dtest-050's binder now reaches Lambda compile and fails
binding && (RuntimeBinderException at SubmitError) before CreateDelegate -- candidate
evaluation rejects the operators under our reflection answers; root not yet isolated.
CreateDelegate execution (synthetic image from the recorded IL) is the next phase.

## MEASURED (neutral, kept): DynamicMethod execution; FD identity; token interning

Gate-neutral (508/4/31, suite 92/0/0, verdict diff empty vs 0c71378). Emit phase 2:
CreateDelegate compiles the recorded IL into a synthetic PE image (one MethodDef, fat
header, EH clauses, locals sig; MemberRef/TypeRef/TypeSpec/MethodSpec rows repointed at
the real images the recorded operands named) and registers it as a normal image, so the
existing delegate machinery runs it. A standalone dynamic `a && b` over operator-true/false
struct runs end-to-end under it (probe). Supporting fixes found en route: dm_emit_opcode
wrote the wrong second byte for two-byte opcodes (0xFE01 came out FE FE); a method/field
handle's Equals was always false and GetHashCode was identity (hid), which made the binder's
FindMethodFromMemberInfo miss every primed method -- handles now compare/hash by
(row, image, instantiation); plain type tokens are interned per (row, image, cache gen)
(a RuntimeType is a singleton on the CLR; binder ReferenceEquals comparisons on
GetGenericTypeDefinition results depended on it), with fresh variants at the sites that
mutate a token into an array marker; gm_collect read at most 256 methods per type, which
silently dropped Expression's Lambda overloads (399 methods) from priming; the domain
marker (ek 0xE2) now dispatches as System.AppDomain; objgen records reset per VM (they
filled their 1024 cap in ~24 batch fixtures, after which generic bindings silently became
gin 0 -- test-async-20 Add_1 FAILED in batch only); the metadata parse cache cap rose
8 -> 64 and synthetic image buffers are forgotten/freed with their VM (leaked synth images
filled the 8 slots in batch processes until new assemblies could not be parsed). dtest-050
(binder `&&` over bool/dyn operands) still refuses: the binder now gets past Lambda
loading and spins in priming (repeated NameTable hashing) -- TypeTable interning of
aggregates by KeyPair(TypeArray, Type) misses because TypeArray hashes by identity, so
Expression re-primes per lookup. Next: intern TypeArrays or key LookupAggregate by Type
alone for open aggregates.

## MEASURED (docs only): binder priming spin is AggregateSymbol churn

probe-and2 (`Return(false) && d`, d dynamic int) spins in priming: AddAggregateToSymbolTable
(245) ran >20 times in 15s with LookupAggregate (1927) MISSing every time (InsertAggregate
1928 follows each). Measured key parts: LookupAggregate's Name is stable/interned; the
AggregateSymbol argument is a NEW instance every call (SymFactory.CreateAggregate makes one
per prime, keyed Dictionary<KeyPair<Name,AggregateSymbol>> can never hit on a fresh second
component -- on the CLR the same code terminates because LoadAggregateType/priming guard
(ProcessSpecialTypeInChain 239 / GetCTypeFromType 244) returns the already-primed aggregate
before re-CreateAggregate). NS-chain lookups (LookupGlobalSymCore/SYMTBL.LookupSym for
System/Linq/Expressions) are stable (same Name+parent ptrs, FindCorrectKind hits) -- so the
break is in the per-type primed guard inside 236/239, not namespace resolution. Depth grows
slowly (~+6/level over nested-type/member priming: Expression -> LambdaExpression -> params).
At 8s budget the run dies later with RuntimeBinderException 'Missing compiler required member
Expression.Lambda' (priming never finished). Next: dump 239's IsEquivalentTo (268) call and
236's loc5/loc12 guard flow against CLR behavior; the guard likely keys on AggregateType
identity reachable via aggSym.GetThisType() field594, which our priming may leave null
(getThisType 1047 stores into field 0x594=1436 only via the 1851 path).

## MEASURED (win): etree-03/05/08/20 SAME (508/4/31 -> 512/4/27)

Expression<T>.Compile's `unbox.any TDelegate` refused InvalidCast (row5114 il_0007) from three
stacked defects: bound_var_token skipped 0xF0 targ entries and answered from a leaked outer
frame (element token 0xFF000008); add_image reset g_ngrec on every assembly load, dangling live
0xF0 tokens (measured token 0xF0000001 with g_ngrec==1); grec_token_for returned bare indices on
dedupe hits. Fixes: owner-matched grec resolution at the unbox consumer (klass row/img vs the
delegate's stok/simg, stok==0 not auto-accepted when a binding exists); g_ngrec reset moved to
VM free; encoded dedupe return; type_row_of_name skips synthetic images (placeholder
System.Object). Gates: mono 512/4/27, suite 92/0/0, verdict diff shows only the four
etree fixtures refused->same.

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

## MEASURED (neutral cleanup): raw pointer casts + ek magic literals

Hardcoding census pass 1 (gate-neutral: 512/4/27, suite 92/0/0, verdict diff empty):
(a) Three raw `(wobj *)(intptr_t)` sites that bypassed the cell discipline now go through
validated helpers: generalized the module-scope heap scan into `wobj_at(vm, ptr)` (md_module_obj
wraps it); String.Replace diagnostic uses obj_of; the MetadataImport scope read uses
md_module_obj; builder_of compares via wobj_at. (b) 152 ek-literal comparisons/assignments
replaced with named constants (WET_EK_TYPEBOX 0xFF, METHHANDLE 0xFD, FLDHANDLE 0xFB,
PARAMHANDLE 0xFC, PROPHANDLE 0xFE, EVTHANDLE 0xF0, DOMAIN 0xE2, ILGEN 0xE5; TASK_EK already
named). Remaining census: #define MAX caps audit (silent truncation?), slot-0 framework reads,
76 getenv debug switches.

## MEASURED (neutral cleanup): frame caps fixed (stack/locals/EH/grec/intern/enum)

Hardcoding pass 2 (gate-neutral 512/4/27, suite 92/0/0, empty verdict diff): STACKMAX 64->256
with entry refusal when a body declares maxstack > STACKMAX-4, plus a loop-top overflow guard
(was: NO guard -- pushes wrote past st[64] into adjacent frame fields). LOCALMAX 32->128;
locals beyond the cap now REFUSE (was: silently truncated to 32, corrupting ldloc layout).
EHMAX 16->64. GRECMAX 512->4096, INTERNMAX 512->32768 (both reset per VM; both previously
degraded silently -- gin0 tokens and non-canonical interned strings). enum_literals now walks
fields in 128-chunks (same pattern as field_row_of_token) and REFUSES on literal-buffer
overflow instead of returning a truncated name list. WET_EV_MAX/FINMAX already fail honestly.

## MEASURED (neutral cleanup): hardcoded Emit type rows -> resolved identity

Pass 3 (gate-neutral 512/4/27, suite 92/0/0, empty diff): Label/LocalBuilder matched by literal
mscorlib rows 1604/1605 and DynamicMethod by row 1592+img1 -- replaced with name-resolved
(row,img) identity cached per type, and dynmeth records validated by a registry of live pointers
plus a magic field (dereferencing an unchecked slot-0 I8 to test magic SEGFAULTED on
test-async-20 -- registry membership is by equality, no deref before proof). Slot-0 census:
remaining ->v[0] reads are our own representations (boxes, string chars, surrogate mints),
definitional; framework-struct slot reads were already converted to by-name in earlier passes.
No hardcoded method-row dispatch remains in code (mtype[] reads only). Next: targ push/pop
pairing audit (leaked frame answered unbox in etree), getenv consolidation.

## MEASURED (neutral cleanup): env switches cached; targ pairing audited

Pass 4 (gate-neutral 512/4/27, suite 92/0/0, empty diff): all 75 boolean `getenv("WET_*")` sites
now go through one cached table (`wet_env_flag`, parsed once per name -- getenv rescans the
environment block on Windows and several switches sat in dispatch/allocation paths); value knobs
(WET_OP_TRACE/WET_BUDGET/WET_TIMEOUT_MS) keep plain getenv at their single parse sites. Targ
push/pop audit: every targ_push_owned/gbind_push_owned site pops on all exits (run_in_image
returns are popped unconditionally); no leak found in current code -- the etree stale-frame
answer came from bound_var_token pass 1 (no owner filter), mitigated at its sole consumer
(unbox) by owner-matched grec resolution. No literal image-index dispatch remains (one img==255
runtime-raised sentinel, definitional). NET_CACHE_MAX full -> parse refusal (honest). Remaining:
binder priming speed/pair-saturation (dtest-050), type_row_of_name intrinsic sites (legitimate).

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

MEASURED (ec31f55, gate-neutral 512/4/27 suite 92/0/0, verdict diff vs g80 EMPTY):
gtest-186 (BinaryFormatter round-trip) advanced through ~15 walls to the Decoder.GetChars
pointer-form refusal; still REFUSED (neutral). Kernel: CreateFile/ReadFile/GetFileSize are
real kernel32 calls; InternalDispose/ReleaseHandle/CloseHandle now close OS handles (the
registry-only InternalDispose leaked every file: serialize/Close/reopen failed sharing).
handle_fits_name factored from the TypeRef castclass branch and wired into the TypeDef
fallback (member-is-FieldInfo answered false on TypeDef tokens). FieldType decodes
GENERICINST + TypeSpec + VAR via the handle's stamped gin. GetCustomAttributes(Type,bool)
filters by assignability including cross-image extends walks. Resolve now refuses
undecodable generic args (open VAR preserved as parameter tokens; ARRAY parents no longer
misread as GENERICINST). Encoding guard: modeled encodings keep DECODE intrinsics only.
Remaining refused census: see gate /tmp/g84.txt (27).
MEASURED (90d49d6, 513/4/26 suite 92/0/0): gtest-etree-27 refused->same. Member handles
interned per (row,image,table,instantiation) like type tokens (MethodInfo.op_Equality
short-circuits false for distinct RuntimeMethodInfo boxes; desktop handles are canonical).
GetMethodFromHandle(handle, declaringType) stamps the closed token; get_ParameterType
re-enters the method image for owner lookups. Next walls from g86 census: WaitForSingleObject
(2), InternalCreate 661, GetStubIfNeeded 4720, SetStart 15711, _Enum kind 0x14, task result.

MEASURED (this commit, 514/4/25 suite 92/0/0): test-397 refused->same. MemberInfo-level
GetCustomAttributes intercept extended to PropertyInfo/EventInfo handles (tags 9/10) with
the (Type,bool) filter applied there too; CA enum-typed fixed arguments resolve their
underlying integral via value__. Array.InternalCreate implemented (packed MT unwrap,
lengths/bounds pointer reads, obj_new_mdarr). MetadataImport._GetSigOfMethodDef fills
ConstArray from the image blob; _Enum gains the Event table (0x14); GetParentToken gains
Field/Property/Event parents. CAS: CheckLinktimeDemands no-op. NOTE: type-token m_handle
fill was tried and REVERTED same-day: it tips dtest-035/050 from timeout-refused to
differ (binder priming completes into the pre-existing &&-conversion semantics bug);
restore it together with that fix. Push/Pop SecurityContextFrame registrations removed
(unneeded since the MemberInfo intercept; measured neutral).
MEASURED (this commit, 515/4/24 suite 92/0/0): test-567 refused->same. MetadataImport.
_GetName answers the token's #Strings name (raw for TypeDef/TypeRef, Event/Property/
MethodSpec shapes included). Utf8String.EqualsCaseSensitive/EqualsCaseInsensitive read
bytes from raw or cell pointers. RuntimeTypeHandle.GetBaseType shared implementation:
the no-base answer is now a null REF (a void-shaped zero was not pushed and stloc
underflowed), and handle-struct receivers unwrap. String.GetLegacyNonRandomizedHashCode
(DJB 5381). Type.GetEvent walks the extends chain; EventInfo.GetAddMethod/GetRemoveMethod
answer the MethodSemantics rows hidden only when private and nonPublic is false.
MEASURED (this commit, gate-neutral 515/4/24 suite 92/0/0): RuntimeMethodHandle gains
GetStubIfNeeded (identity: no stubs here), IsConstructor, HasMethodInstantiation (gin),
GetAttributes. MethodBase.ContainsGenericParameters gets its OWN intrinsic (closed
instantiation answers false; it was aliased to IsGenericMethodDefinition). Type CGP
registrations restored (bodied RuntimeType.CGP reads handle fields we leave zero).
DeclaringType unwraps framework-shaped copies (RuntimeMethodInfo instances: stored
m_declaringType, else handle walk); handle unwraps accept class instances, not only
VAL/BOX. gtest-349 advances to the CGP-on-Invoke wall (MemberInfoCache reflected token
is the open definition; closed instantiation does not survive the packed-handle path).
MEASURED (this commit, gate-neutral 515/4/24 suite 92/0/0): delegate mints from newobj
now record the type instantiation (c.ta) on the delegate object (was gin 0: GetType()
answered the open definition); DynamicMethod.CreateDelegate records from the pri token.
RuntimeMethodHandle gains IsGenericMethodDefinition/IsGenericMethod (gin-aware),
GetMethodInstantiation, GetMethodFromCanonical (identity), GetSpecialSecurityFlags (0),
InvokeMethod (fast invoke runs the named method with the target/args array). Type.
IsInstanceOfType closed-token identity compares via the OBJECT's gin record (token arg
slots are overwritten by framework RuntimeType cache writes -- measured heap pointer in
arg slot 1). gtest-349 advances through CGP + target checks to InvokeMethod's receiver
shape (delegate object where the EE expects the method handle struct).
MEASURED (this commit, 516/4/23 suite 92/0/0): test-19 refused->same. Cooperative
threads: SetStart records the delegate, Start marks it, Join runs it inline (output
order matches the CLR on test-19). Delegate mints now resolve their owner when the
MemberRef left it 0 (isinst ThreadStart on a ThreadStart delegate answered false and
SetStartHelper took the Parameterized branch). Object.MemberwiseClone/Delegate.Clone
shallow-copy. Multicast invoke runs each element through delegate_method_image +
delegate_virtual_row like the single path (it ran the row in the TYPE's image:
IAssemblyEnum::Clone for B::TestB on test-703, caught by the gate).
MEASURED (this commit, 517/4/22 suite 92/0/0): gtest-etree-04 refused->same. GetConstructor
on a generic type now matches !k parameters against the receiver instantiation's
arguments (Nullable<T>.ctor(T) answered null before); the not-found answer of
GetMethodImpl is a null REF (was an I4 zero, which the emitter read as a numeric token
and wrote token 0 into the synthetic image). DynamicScope.GetTokenFor staging ints are
mapped back to their handle objects and rewritten as token patches at Emit. LocalBuilder
mints at the real field layout with m_localIndex/m_localType by name (was 4 slots:
ldfld slot 4 refused).
MEASURED (this commit, gate-neutral 517/4/22 suite 92/0/0): type-token identity is
(row, image, effective arguments) for hash and equals -- a closed type minted pri-style
and pri0+gin now hash/compare equal (binder dictionaries keyed on Type). GetHashCode
answered at RuntimeType/Type and via Object.InternalGetHashCode (bodied Object.
GetHashCode still runs, so anonymous-type field hashes are untouched; an Object-level
GetHashCode/Equals intrinsic was tried and REVERTED: it preempted bodied overrides
(suite 92 -> 81). Grec tokens name canonically through type_name_of_token (record
index no longer enters statics keys).
Delegate stok strictness at bind/newobj mints likewise reverted (broke test-async-20:
stok/simg mismatched the binder's unbox target). dtest-046 advances through priming
to a delegate castclass refusal, still refused.
MEASURED (this commit, gate-neutral 517/4/22 suite 92/0/0): castclass/isinst of a
delegate whose type is recorded (gin/stok) answers definite NO as a catchable
InvalidCastException / null (the binder's MarshalByRefObject test on the update
delegate) instead of an uncatchable refusal; unbox.any of a delegate matches by the
gin record's klass name when no stok was stamped. dtest-046 advances to the binder's
Missing-Lambda wall (PredefinedMembers lookup), still refused.
MEASURED (this commit, 518/4/21 suite 92/0/0): __arglist varargs end to end -- sig
parser reads the 0x41 VARARG sentinel (fixed vs vararg counts), MemberRef parents
that are MethodDef rows resolve to the definition, call/callvirt gather varargs into
an ek-0xEB arglist box appended after the fixed parameters, the arglist opcode (FE00)
returns that box, ArgIterator (ArgPtr/RemainingArgs/ArgCookie fields) and
TypedReference.ToObject/InternalToObject intrinsics walk it (struct receivers via
ADDR materialise the zeroed local on first touch, resolve_obj's contract).
test-269 refused->same (CLR-identical output).
MEASURED (this commit, 519/4/20 suite 92/0/0): reflection Invoke end to end --
RuntimeMethodHandle.InvokeMethod normalised for the static EE shape (target, args,
sig, isCtor); the method identity rides in Signature.m_pMethod (packed by
IRuntimeMethodInfo.Value/get_Value and filled by Signature.GetSignature, which now
unwraps a MethodInfo-shaped member to its row and substitutes generic parameters
from the declaring instantiation, falling back to the open parameter token);
bodyless delegate Invoke dispatches through dl_run_now and prim results box;
Type.CheckValue intrinsic judges values against a generic parameter's constraint;
bare-row handle packs resolve their image, and CGP answers from the declaring
type's instantiation when no handle box survives. gtest-349 refused->same.
MEASURED (this commit, 520/4/19 suite 92/0/0): module reflection path --
Assembly.GetModules arity fixed (1 param was registered 0, so the bodied path
answered null); RuntimeModule objects mint with their OWN image's field layout
(was the caller image's, giving 0 slots); ModuleHandle.GetToken returns the
module token 0; SecurityContextFrame.Push/Pop (System.Reflection.*) full-trust
no-ops; type tokens carry RuntimeTypeHandle.m_handle again (retried after the
earlier revert: gate-neutral this time, dtest-035/050 unchanged);
Module.GetCustomAttributes answered from the Module row's custom attributes
(HasCustomAttribute tag 7) with (Type,bool) filtering. test-230 refused->same.
MEASURED (this commit, 521/4/18 suite 92/0/0): Reflection.Emit DynamicMethod path --
RuntimeMethodHandle.GetCallerType registered at its true arity (1) with replace;
RuntimeTypeHandle.GetAssembly answered from the handle's image;
System.Reflection.Emit.DynamicMethod 6/7-parameter ctors modelled (owner-based
staticness); delegate objects allocate the full Delegate+MulticastDelegate field
shape (allocation recorded in pri; the logical `n` stays the method row dl_run_now
reads there); Delegate.FindMethodHandle and RuntimeTypeHandle.HasInstantiation /
IsGenericTypeDefinition intrinsics; MethodInfo.CreateDelegate unwraps
framework copies and routes DynamicMethod receivers to the dynmeth builder;
synthetic-image operand encoding accepts a RuntimeMethodInfo copy as a method
operand. test-anon-172 refused->same.
MEASURED (this commit, 525/3/15 suite 92/0/0): Task.Factory.StartNew is deferred
(queued work runs at Wait/Result/WaitForSingleObject drains, the CLR inline rule);
the run queue carries continuation and StartNew work in one FIFO. AsyncVoidMethodBuilder
Start/AwaitOnCompleted/AwaitUnsafeOnCompleted modelled like the Task builder;
SynchronizationContext.Current/SetSynchronizationContext stored, and await
continuations POST through the captured context before queueing (counters/signals
in overrides observe it). TypeRef resolution is scope-aware (assembly scope and
Module scope in type_row_of_typeref; nested parents resolved scoped in
open_type_of_token), decode_type_arg routes TypeRefs through it, constrained. !!T
resolves its binding in the recording image, unbox_val walks nested boxes and
address cells, obj_fits_name compares full names (leaf spellings still accepted),
generic-name truncation only at an arity digit, Exception.GetStackTracesDeepCopy
no-op. test-async-01/02/07/23 refused-or-differ->same.
MEASURED (this commit, 526/3/14 suite 92/0/0): enum/nullable value semantics --
Type.GetType unwraps managed pointers to structs; Enum.GetValue instance intrinsic
(underlying primitive boxed from slot 0, inline or through the pointer);
Enum.ToString computed from the Constant table (0x0B) member values for unboxed
receivers (existing boxed path kept), with Nullable<Enum> unwrapped (empty string
when null); struct_obj_of finds a VAL by field-cell containment; callvirt resolves
ADDR receivers for dispatch naming; obj_fits_name compares both leaf and full
names (nested targets spelled either way); generic-name truncation only at an
arity digit. gtest-453 refused->same. NOTE: inst-token RuntimeType sizing and
full-name-only fits were tried and reverted same-day (measured regressions:
485/2/56 suite 78, then restored).
MEASURED (this commit, 527/3/13 suite 92/0/0): TaskFactory`1.StartNew registered
(the generic factory derives from Object in metadata, so the non-generic
registration never matched through the base walk). test-async-26 refused->same.
MEASURED (this commit, 528/3/12 suite 92/0/0): queue discipline + thread identity --
a suspended continuation runs only once its awaited task completes (deferred items
rotate in the drain instead of faulting GetResult early); awaiter_task_of accepts
the task itself when the cell names its first slot; queued work and continuations
run on pool thread ids (3, 4, ... allocated per item, restored after), so
ManagedThreadId and Thread.CurrentThread observations match the pool schedule;
TplEtwProvider.RunningContinuation no-op. test-async-55 refused->same.
MEASURED (this commit, 529/3/11 suite 92/0/0): a delegate minted inside a generic
method captures the method's instantiation in its gin record (after the delegate
type's own arguments), re-pushed at invoke, so typeof(T) in the body still answers
after the minting frame returned. test-anon-143 refused->same.
MEASURED (this commit, 531/3/9 suite 92/0/0): serialization + fixture cwd batch --
gate runs each fixture with cwd = its corpus directory (test-74 opens its own .cs);
Encoding.GetChars returns the decoded count (it returned void) and reads the pointer
overload's maxChars argument as capacity, not charIndex; StringBuilder.Append's
(value,int,int) slice forms no longer read startIndex as a repeat count;
Type.GetType(string,...) answered by parsing assembly-qualified names directly
(generic [[args]], bracketed arguments, SZARRAY, program-image leaf preference);
FormatterServices.GetEnableUnsafeTypeForwarders (false) and
nativeGetUninitializedObject (zeroed, correctly sized slots);
RuntimeFieldHandle.SetValue (unboxing field store). gtest-186 and test-74
refused->same. NOTE: a stale CLR reference cache masked the cwd fix for one run
(test-74 differ) until build/cache/ref/test-74.txt was regenerated.
MEASURED (this commit, 532/3/8 suite 92/0/0): typed references modelled -- mkrefany
mints a TypedReference (Value = the target cell, TypeHandle = the operand's type
token), refanyval (0xC2) yields the value cell's address for the following ldind,
refanytype is the FE-prefixed 0x1D (not single-byte 0xC3: measured from the emitted
bytes). test-811 refused->same.
MEASURED (this commit, 533/2/8 suite 92/0/0): enum name resolution matches the EE
cache order -- members sorted by the value zero-extended from the underlying width
with a Bentley-McIlroy qsort (the CRT family's partition artifact decides duplicate
values), then binary-searched: this reproduces both duplicate shapes measured on
the desktop CLR (probe {a=-3,b,c=-3,...} and test-437). Enum.GetName and
InternalGetNames/InternalGetValues answered from the same collected table;
Enum.InternalBoxEnum boxes by the underlying element kind. test-437 differ->same.
NOTE: one 254-tie order in the hand probe (GetEnumNames listing) still differs from
the desktop ([d,b] vs [b,d]); no gated fixture depends on it.
MEASURED (this commit, 534/1/8 suite 92/0/0): EE value-type hash reproduced --
term = typeID*711650207 + 2506965631 with typeID assigned lazily in first-hash
touch order (3,5,7,...; touch order, not TypeDef row: the row-linear fit from an
earlier probe was confounded by touch order == row order there), XOR packed-word
storage when bit-comparable, else first-non-null-field hash; CanCompareBits and
FastEqualsCheck intrinsics share the packed layout. gtest-iter-14 differ->same.
MEASURED (this commit, 534/1/8 suite 92/0/0): castclass/isinst of a delegate to a
VAR/MVAR target resolves the binding (bound_var_token) and compares the delegate's
recorded instantiation argument-for-argument; RuntimeMethodHandle.InvokeMethod no
longer wraps binder/compiled-delegate exceptions in TargetInvocationException
(wrap kept for ordinary reflection callers, whose bodied wrapper spins in resource
formatting here). dtest-007 stays differ (5 of 13 subtests: binder priming paths
still diverge); a gin-klass delegate-identity fallback for unbox.any was tried and
reverted same-day -- accepting delegates on klass alone broke binder priming
(test-async-20 Add_1 timeout), measured.

MEASURED (this commit, gate-neutral 534/1/8 suite 92/0/0; vs the 533 gate only
gtest-349 refused->same): SZARRAY type predicates fixed at the root -- Type.Name
carries `[]` (without it the binder's name lookup found the ELEMENT aggregate for
`ParameterExpression[]` and threw ResetBindException), IsGenericType excludes the
pri==2 array marker (it counted every array as generic), GetArrayRank registered,
RuntimeTypeHandle.MakeByRef FCALL with a pri==3 byref token + IsByRef + equality
discriminating pri2/pri3, 0xFF01 generic-param tokens decoded with a 16-bit mask
at all four sites. stfld now crosses images like ldfld does (field_row_any +
switch), which binder-generated IL writing program fields needed. TypeDef-target
isinst falls back to obj_fits_name so interface targets in the same image answer
(bool binder payloads: `payload is ICSharpInvokeOrInvokeMemberBinder`).
array_fits_iface falls back to the blob image when the recorded arg image misses.
Prim->object boxing at bodied-call entry (the dynamic call sites pass a literal
with NO box opcode -- measured bytes `ldloc d; ldc.i4.2; callvirt Invoke` -- and
the CLR boxes at the boundary), including MVAR params resolved through the
in-flight bindings (UpdateAndExecuteVoid2<T0,T1> with T=object). initobj's
prim-marker arm now writes a null reference for STRING/OBJECT bindings instead of
an I4 zero (which the boxing then turned into a boxed 0 where the CLR prints
null). ldind accepts a REF-to-BOX as a pointer into box storage (what unbox
yields and what a value-type `this` is when called on a box), and
i_obj_tostring skips the bodied-override search for primitive boxes (fmt_prim
answers the same digits; the bodied Int32.ToString ends in the FormatInt32
FCALL). Number.FormatInt32/UInt32/Int64/UInt64/Single registered over num_format
(StringBuilder.AppendFormatHelper's fast path). dtest-046 advances past
Missing-Lambda (name/`IsGenericType`) and ResetBind and the binder ICE to the
Expression.Compile wall; probe-dyn (minimal `dynamic d = 40; d + 2`) still stops
in the binder's mustCast with the argument EXPRLOCAL typed as System.Type --
the LocalVariableSymbol for the argument carries the wrong CType, source not yet
isolated (PopulateLocalScope's SetType never fires during the bind).

- MEASURED (this commit, gate-neutral 534/1/8 suite 92/0/0): binder MemberInfoCache thread.
  Fixes, each measured in isolation: (1) resolve_obj seeds slot0 from a flattened primitive
  struct cell (MoveNext read IntPtr.Zero for real handles); (2) Encoding.GetBytes(char*,...)
  RAW branch wrote at dp+byteCount instead of dp -- the search name landed 12 bytes into
  MemberInfoCache's localloc buffer behind a zero prefix, so every name hash missed;
  (3) GetGenericParameterConstraints resolved tokens after restoring the caller's image
  (ValueType minted in image 3); (4) method_handle_row_img learns the <<24 pack form;
  (5) RuntimeMethodHandle.GetSlot implemented (newslot counting, decoded-signature override
  matching); _GetUtf8Name/MatchesNameHash FCALLs; MakeSZArray (wrapper replacement, out-slot
  writeback is a by-value copy through MethodSpec dispatch); IsEquivalentTo; ldtoken of an
  SZARRAY grec record mints the pri2 element token; MethodBase.ToString answers the name;
  targ-owner-filtered ldtoken !T. dtest-005 advances from priming through TryGetMember
  override detection into Expression.Compile (ParameterExpression type resolution); dtest-035
  to the Nullable..ctor predefined-member lookup. Neither flips yet.

- MEASURED (this commit, gate-neutral 534/1/8 suite 92/0/0): gm_collect no longer skips
  .ctor unconditionally (GetConstructors returned empty for every type; the binder's
  Nullable..ctor lookup died on it) -- the skip now applies only to plain GetMethods
  walks, and GetConstructors() defaults to DeclaredOnly (constructors are not inherited;
  test-287/test-partial-11 caught the base walk). FNPTR element code corrected in
  param_skip_elem (0x1B fnptr, 0x1C object, 0x0F ptr: GetModifiers refused object params).
  gin stamps: obj_new stamps the innermost targ frame for VAL mints; newobj falls back
  to the targ frame / receiver record when the call token names the open type. dtest-035
  advances to Expression.Constant type validation (a gin-less Nullable value).

- MEASURED (this commit, gate-neutral 534/1/8 suite 92/0/0): struct instantiation
  identity. obj_new stamps the innermost targ frame's record on VAL mints; newobj falls
  back to that frame / the receiver's record (binder AggregateSymbol code minting
  `new Nullable<T>` off the open token); ldtoken !T falls back to the RECEIVER's recorded
  arguments when no owned targ frame is in flight (PrimitiveParameterExpression<T>.Type
  read an Expression frame and named CipherMode for GetMemberBinder); IsAssignableFrom
  compares a value's gin record against the declared token's inline arguments with both
  spellings resolved (prim codes vs TypeDef rows), plus a Constant-frame-scoped arm for
  records whose argument was stored unresolved. dtest-035 advances to the binder's
  '+=' conversion verdict; dtest-005 to CallSite delegate assignment validation.

- MEASURED (this commit, 534/2/7 suite 92/0/0): image-table caps. WET_ILVM_IMAGES
  48->256, WET_ILVM_LOADED 16->48, NET_CACHE_MAX 64->512: binder priming loads many
  assemblies and every Expression.Compile mints a synthetic image, none reclaimable
  while its delegate is cached in a CallSite; the parse cache hit its bound first
  (measured: [cur=64 nimg=65 why=parse] on dtest-008). Module.GetTypes FCALL
  implemented (Assembly.GetTypes wrapper calls it; receiver is the Module object).
  dtest-008 refused->differ is the same fixture progressing to a spin: binder
  priming loops on a cyclic owning-aggregate chain (A->B->C->A measured in the
  trace) -- open.

- MEASURED (this commit, 535/2/6 suite 92/0/0): dtest-001 refused->same. GetMembers
  now appends declared properties and events (the method/field walks never named
  them, so GetMember("Prop") answered an empty array); ParameterInfo handles join
  the GetCustomAttributes dispatch (ParamDef tag 4); MethodBase.get_ReturnParameter
  minted as the seq-0 ek0xFC handle; callvirt on a method handle looks intrinsics
  up on the MethodBase chain (its type_row is a MethodDef row, so the receiver-name
  lookup spelled garbage and the bodied override ran instead).

- MEASURED (this commit, gate-neutral 535/2/6 suite 92/0/0): two identity-namespace
  fixes found via dtest-046. (1) ldtoken !T: the gbind fallback branch lacked the
  !okbind guard the targ branches carry, so a receiver-gin answer was overwritten
  by an unrelated gbind frame (PrimitiveParameterExpression<int>.Type answered the
  enclosing Func`4 instantiation, and Expression.Constant rejected the binder's
  literal restriction). (2) objgen dedupe: record_class ignored the image and the
  klass-less recorder reused class-stamped records, so gin indices crossed
  identities. dtest-046 advances to LambdaCompiler.EmitDynamicExpression
  (CallSite.Create returns a zero cell there -- open).

- MEASURED (this commit, gate-neutral 535/2/6 suite 92/0/0): delegate image convention
  normalized. Two mint sites recorded (img,eimg) in opposite orders (bodied ldftn:
  img=type image, eimg=method image; Delegate.CreateDelegate intrinsic: swapped), so
  delegate_method_image's tie-break picked the delegate TYPE's image half the time and
  ran whatever method shares the row there (CallSite`1::Create 2611 ran as an unrelated
  mscorlib method returning a zero cell). Both mints now record img=type image /
  eimg=method image. Exception objects minted by raise paths are also sized to their
  type's field table (0-slot mints refused bodied catch handlers reading _message).
  dtest-046 advances to DynamicMetaObjectBinder.Bind receiving a null args array from
  the compiled UpdateAndExecute body.

- MEASURED (docs only, HEAD 1b03ae0, gate 535/2/6): dtest-035 root narrowed. Binder
  priming is correct (InitializePredefinedType stamps object agg pt=15, int agg pt=2,
  distinct pointers), and BindCore args/metaobjects are correct (null metaobject
  Value=null, Expression=plain ParameterExpression). The failure is CType identity at
  bind time: the object EXPRLOCAL's CType wraps the INT AggregateSymbol
  (m_pOwningAggregate points at int's agg, m_iPredef=2), so BinOpArgInfo.pt1=PT_INT
  for an object operand and no binop signature matches, ending in
  BadOperatorTypesError ('object' and 'int'). Suspects, in order:
  LoadSymbolsFromType's LookupSym(name,parent) returning the wrong child symbol, or
  the IsEquivalentTo guard accepting a wrong-name hit. TYPEBOX Equals/GetHashCode
  dispatch itself verified (System.Type fallback reaches i_type_equals).

MEASURED (name_key fix, gate pending): name_key stripped each type-arg name at its LAST dot, collapsing every closed generic name to its final argument (`Func`4[CallSite,Int32,Object,Object]` and the all-object Func`4 both hashed "Object]"), so generic-type statics (CallSite`1._CachedUpdate, LambdaSignature`1._instance) were shared across instantiations. Fix: canonicalize only primitive short spellings, hash the full name otherwise. dtest-035 advances from BadOp (row208) to InvalidCastException (row617); spots unchanged (test-async-20 OK, gtest-349 OK, dtest-046 row1688 wall, dtest-005 row208 wall).

MEASURED (binder type-answer batch): box int32 by TypeDef token now stamps pri (was tbl==0x02 skipped; Convert.ChangeType boxes failed prim unbox.any in CONSTVAL.SpecialUnbox). MethodInfo.ReturnType VAR arm routes grec arguments through type_obj_from_arg_token (closed Nullable<int> instead of open row). New type_token_of_generic_name builds closed/open constructed types from sig_type_name spellings (`Nullable`1<!0>`) for ParameterType (params + return), substituting !n from the handle gin record or answering the open parameter token when the handle carries no instantiation; Type.GetGenericArguments answers VAR arguments with the GenericParam token itself. dtest-035 advances BadOp -> InvalidCast -> LambdaSignature cctor refusal -> binder ICE row236; spots unchanged (async-20 OK, gtest-349 OK, dtest-046 row1688).

MEASURED (gate /tmp/g195.txt): mono 536/2/5, suite 92/0/0. Only flip vs g193: dtest-035 refused->same. Fix in this entry: Type.GetGenericTypeDefinition on a pri0+gin closed token answers the open token (was returning the closed receiver, ResetBind-looping the binder in LoadSymbolsFromType).

MEASURED (speed batch, this commit; gate /tmp/g197.txt mono 536/1/6 in 65s, suite 92/0/0 in 2s; only flip vs g195: dtest-008 DIFFER->REFUSED, the known synth-image wall): binder-heavy fixtures were dominated by name/type RESOLUTION, not IL execution (gdb sampling on dtest-035: resolve_call/intrin_find/wet_netmeta_types/type_row_of_name leaves). Fixes: intrin_find/loose/any hashed (1047-entry linear scan per callvirt -> open addressing, first-registration-wins preserved); type caches no longer wiped by every add_image (reset moved to run_one and wet_ilvm_free, where image buffers actually die), type/nested caches 8->64 round-robin; per-image (ns,name) hash index + wet_netmeta_find_type replaces full-table scans in type_row_of_name; hot wet_netmeta_types rebuild callers converted to the cached table; type_row_by_fullname positive cache (gen+buf validated); wet_env_flag last-hit cache. Timings (median of 3, same box, runmain-old vs new): dtest-035 20.7s->7.0s, dtest-046 7.0s->2.2s, test-async-20 0.49s->0.23s, gtest-349 0.02s unchanged.

MEASURED (dict model + cache batch, this commit; gate mono 537/3/6->537/3/3 vs b02bfaa's 536/1/6, suite 92/0/0): modelled Dictionary`2 (Add/TryGetValue/ContainsKey/Item/Remove/Clear/Count/GetEnumerator + Key/ValueCollection + SyncRoot), GATED at resolve to key types whose default equality is reference identity (no Equals override in chain), string content, or primitive values -- anything else keeps the bodied Dictionary. Fail-closed on inconclusive walks; verdicts memoized. ReferenceEqualityComparer<T> accepted as identity mode (pri=2). Enumerators returned BOXED (unboxed VAL refs cloned per ldloc, resetting index -- measured List ctor loop). Flips vs b02bfaa: dtest-011/035/050 refused->same; test-async-20 same->differ (Convert_1 synth zero-arg, open); dtest-008 differ->refused. Fixes along the way: wet_netmeta_typeref_scope coded-index width (was string width; garbage enclosing rows in large images); typename cache restricted to context-free tokens (VAR/MVAR TypeSpecs took names from the binding in flight -- gtest-400 Foo<string> answered with Foo<bool>'s name); ldtoken !T accepts TypeRef bindings; sid3 receiver name uses full nested name (type_full_in); rt_build isval via ext-chain walk. Caps removed as counts: VM tables (pending/bld/raw/named/tids) and metadata caches (netcache/typecache/nested) grow; image indices widened int8->int16 (WET_ILVM_IMAGES 1024).

MEASURED (hive arena + rt-cache-loss batch, this commit; gate mono 537/2/4, suite 92/0/0; only flip vs 0b135a3: dtest-collectioninit-01 differ->refused, still non-same): all wobj minting bump-allocates from ONE vendored WuBuHIVE wb_tagheap arena per VM (oversize >half-block falls back to tracked calloc); wet_ilvm.img/loaded are growable arrays (WET_ILVM_IMAGES/LOADED caps deleted). Peak RAM on binder-heavy fixtures: dtest-035 818MB WS/4038MB commit -> 69MB/88MB, dtest-046 289/1326MB -> 55/75MB, wall 4.1s->2.9s. Root cause of most of it was NOT the objects: rt_build(mscorlib) ran 278 times in dtest-035 (~3.9GB of leaked tables) because ~215 manual `vm->img[X].rt = vm->rt` stores misfiled the CURRENT image's rt into other slots (seeding img_switch's mismatch-clear cycle: slot holds program rt -> cleared -> vm->rt NULL -> rebuild). Manual stores deleted (img_switch already stores on every switch); rt_get stores immediately (validated by for_buf) and rt_for validates slot->for_buf. wet_ilvm_free now disposes EVERY image's rt (baseline freed only the current image's and leaked the rest) and resets process-wide object caches (tcanon, asm_objs, gch, tokcache, hcache, coop threads, Thread/DBNull singletons) whose entries pointed into the freed arena -- batch mode answered etree/linq fixtures with a previous program's objects until reset. Vendored wb_tagheap fix: a just-filled block must stay in_use (its allocations are live); the old code released it and wb_tagheap_block_new immediately reused/overwrote it.

MEASURED (object image indices widened int8->int16, commit 3b0352b; suite 92/0/0, mono 537/4/2/3-excluded on the clean build; pushed): every `uint8` truncation of an image index on a wobj/tt/method field (`img`,`eimg`,`sidx`,`here`,`dbi`, callringimg, stkimg) was changing to `int16`. The fields are int16, so a uint8 cast silently wrapped any index above 255 to 0 -- the program image -- and an object minted in a framework image beyond 255 then *claimed* to live in image 0. A boxed delegate or value token minted that way is dispatched in the program image: the call re-enters `Main`, the recursion never returns, and the depth guard reports `call depth exceeded` with a ring of the same frames. That is the dtest-008 spin (it used to fail as an NRE at row 4 / then as a refusal, now it recurses) and any boxed-delegate path past 255 images. Widening the stores cannot change behaviour while indices fit, so suite and mono are unchanged by construction; measured again on the cleaned build to confirm. No RAM change (index width only, no allocation path touched).

KNOWN WALL 1 -- `constrained. !0` on a value type that does not declare the method (minimal repro `pfh1.cs`): `struct S { public int X; }` + `new Dictionary<S,int>` + `d[a]=2` (and directly `EqualityComparer<S>.Default.GetHashCode(s)`) recurses 14985 ObjectEqualityComparer`1::GetHashCode -> 14960 EqualityComparer`1::get_Default -> row 4 GetHashCode -> 14985 until the depth guard. `o.GetHashCode()` on a boxed S is correct (ph2), so it is the constrained-by-address path, not hashing: the IL is `ldarga.1; constrained. !0; callvirt GetHashCode`, `!0` is VAR (0x13) bound to the program's `S` (TypeDef row 2, image 0), and the inherited `GetHashCode` is entered through a path that re-enters the comparer. `ArrayList` (class enumerator) dynamic foreach works, `List<T>` (struct enumerator) spins, which is the same family: a value type reached by constrained dispatch is being handled as if it were the wrong type. Not fixed -- the branch that must produce the value type's own `ValueType.GetHashCode` is the `vtok 0x02` / WOBJ_VAL path at the end of the `constrained.` block, and a wrong edit there risks the 92 suite fixtures, so it stays a known wall with a 12-line repro until it can be changed with a full gate behind it.


MEASURED (the six non-same mono fixtures, named, with first-line diffs; /tmp/g213.txt on commit 3b0352b+ledger): DIFFER dtest-007 (line 1: CLR "Running test GetIndexError_Null OK", interpreter "FAILED" -- one subtest of 13), DIFFER dtest-008 (CLR "8", interpreter TIMEOUT 30s), DIFFER dtest-046 (CLR "action", interpreter a raw 0x02 byte), DIFFER dtest-collectioninit-01 (CLR "OK", TIMEOUT), DIFFER test-async-20 (line 3: Convert_1 FAILED (Timeout)), REFUSED dtest-005 (ArgumentException "Expression of type 'System.Dynamic.GetMemberBinder' cannot be used for parameter of type 'System.Security.Cryptography.CipherMode...'"). The gate prints these as DIFFER/REFUSED in uppercase; an earlier grep for lowercase missed all six.

NEW WALL -- dynamic invocation of a GENERIC delegate. Reproduced in isolation: `dynamic f = (Func<int,int>)(l => 4+l); Console.WriteLine(f(3));` spins (30s timeout, trace churns through Type/GetBaseClass/AssociatedSystemType and a List Add/EnsureCapacity at depth ~33 with no progress); the same shape stored in a dynamic FIELD throws `ArgumentException: Invalid argument value` from the DLR's ContractUtils.Requires (pd2). Control probes: non-generic delegates all work -- `dynamic f = (Action)(() => Console.WriteLine("hi")); f();` prints hi (pd9) and a custom `delegate int D(int)` called dynamically prints 7 (pd10) -- and a direct (non-dynamic) `Func<int,int>` call works (pd3), as does a dynamic *method* call `d.M(3)` (pd7). So the gap is specifically the binder's invoke on a CONSTRUCTED GENERIC delegate type, not dynamic dispatch and not delegates generally. The code already carries the prior fix for this area (`GetParameters()` must carry the instantiation's `gin`, wet_ilvm.c ~12380, for `typeof(Func<int,string,bool>).GetMethod("Invoke")`), and `typeof(T).GetMethod("Invoke")` handling at ~16220/16407, so the remaining gap is a different step of the same lookup: the binder still ends up with open/unsubstituted parameter types for the constructed delegate's `Invoke`, which both spins (re-bind loop) and trips ContractUtils.Requires. This is the shared root of dtest-046 and dtest-005 as well.


FOLLOW-UP (same batch, dynamic BCL generic delegate wall): the spin's core is a SELF-RECURSIVE `System.Object::GetHashCode` (mscorlib row 559: the trace shows 559 -> 559 at depth ~17, period 1). It is not the plain case -- `new object().GetHashCode()` returns 1, `((object)42).GetHashCode()` returns 42, and `Func<int,int> f = M; f.GetHashCode()` returns a value (pd17) -- so the binder is hashing a specific object kind whose WET representation makes the hash path call back into GetHashCode, while the same operation on a plain object, a boxed primitive and a delegate all work. Separately, `f.Method` on a delegate refuses with `stfld outside the object's field slots` (pd17 line 2) -- a distinct small bug in the `Delegate.Method` property path, worth its own fix.


DELEGATE FIELD-SLOT DIAGNOSIS (this batch, and a NEGATIVE result worth keeping): delegate objects carry the method/type identifier in o->n (obj_new is called with the type_row or an iid -- `n=1` for a closed `Func`2`, the type_row for others) while the real allocation is recorded in o->pri (8 slots); that is why `f.Method` on a `Func<int,int>` refused with `stfld outside the object's field slots` (slot 1 >= o->n=1) for `Delegate._methodBase`. The broad fix (an obj_slots() helper using o->pri for WOBJ_DELEGATE in the stfld/ldflda guards) is CORRECT as a diagnosis but WRONG as an implementation: it regressed 8 mono programs -- dtest-011/035/046/050, dtest-collectioninit-01, gtest-etree-04/08/20, test-async-20/21 -- to printing a literal 0x02 on line 1, and it did not even reach the goal (f.Method then died on a separate `RuntimeMethodInfo`-as-handle representation: `get_Name on a receiver that is not a type token from GetType`, `IsGenericMethodDefinition on something that is not a method handle`). Reverted; tree clean; baselines restored (programs 92/0/0/1, mono 537/4/2). The 0x02 regression is unexplained and must not be re-introduced by a blind pri fix -- if the slot bound is ever changed it needs a per-program A/B first. The real blockers remain: (a) dynamic invocation of a BCL generic delegate (Func/Action with type args) still spins (pd8/pd13/pd14; non-generic Action and user generic Conv<int> work), and (b) f.Method stops at RuntimeMethodInfo representation.


DYNAMIC-BCL-DELEGATE SPIN -- ROOT CAUSE TRACED (this batch): pd8 `dynamic f=(Func<int,int>)(l=>4+l); f(3)` is not a generic-delegate binding gap at all. The trace shows the spin is a self-recursive `System.Object::GetHashCode` (mscorlib row 559, "body -> intrinsic 0") reached from the DLR binder's own machinery: ObjectEqualityComparer<SYMTBL+Key>.GetHashCode (row 14985) -> constrained call on `Key` (type 308) -> Key.GetHashCode (row 2328) -> ... -> Object.GetHashCode (559) -> 559 again, depth ~19, churning List growth. So the binder hashes a SYMTBL Key whose hash resolves back into Object.GetHashCode and recurses; the BCL generic delegate is only the trigger that drags the binder into comparing/hashing SYMTBL keys. Non-generic Action (pd9) and user generic Conv<int> (pd12) never enter that path, which is why they work. Baselines with the clean (reverted) build: programs 92/0/0/1, mono 537/4/2 (the 4 differing mono fixtures are all this wall: dtest-005, dtest-008, dtest-046, dtest-collectioninit-01). The fix must be in constrained-call/GetHashCode resolution for a struct type parameter (or the Object.GetHashCode intrinsic's struct path), not in delegate binding.


CORRECTION to the previous line: the constrained-call/GetHashCode path is NOT generally broken -- pd20 (`H2<T>(T t)=>t.GetHashCode()` on a struct with a `string name`, both the constrained generic call and the boxed call) returns the correct value on WET and matches the CLR. So the trigger is specific to the binder's SYMTBL+Key (its `name` field + the comparer path), not a general constrained-call or struct-hash defect. The recursion is `Object.GetHashCode` (559) entered from ObjectEqualityComparer<SYMTBL+Key>.GetHashCode via a constrained call on Key; pinning exactly why 559 recurses for Key but not for pd20's struct or a plain object needs SYMTBL+Key's own metadata/representation, which is the remaining unknown before this wall can be fixed.


SYMTBL+Key DEFINED (this batch, Microsoft.CSharp.dll): Key is TypeDef 308, nested in SYMTBL (168), with fields 2306 'name' and 2307 'parent', BOTH typed Key (type_row=308) -- a self-referential type -- and `Key::GetHashCode` (2328) = `name.GetHashCode() ^ parent.GetHashCode()` (two `ldfld` + `callvirt GetHashCode` + xor). The spin is that recursion: ObjectEqualityComparer<Key>.GetHashCode (14985) calls Key.GetHashCode (2328), whose inner callvirt on the Key-typed `name` field does not dispatch to 2328 but lands on Object.GetHashCode (559), and 559 re-enters for Key -> cycle. Either the inner callvirt dispatch on a Key-typed field is failing (fixable in virtual dispatch) or WET builds a cyclic parent chain where the CLR builds an acyclic one (fixable in binder key construction). The CLR runs the same metadata correctly, so this is a WET-side dispatch or construction defect, not a CLR one. This is the single wall behind all four remaining mono diffs.


LOOP MECHANISM (this batch, decisive): VM row 559 -- mislabeled by ildump as Object.GetHashCode, but the body the VM actually executes is `ldfld frow=2307 'parent'` (Key.parent) then `callvirt GetHashCode` on the result, which resolves through NamespaceSymbol (type 149) and cycles back. So the spin is a recursive `GetHashCode` that walks a `.parent` symbol chain and re-enters: a cyclic (or extremely deep) symbol parent chain in the interpreted DLR binder's SYMTBL/symbol keys, not a simple 559 intrinsic bug. The CLR runs the same Microsoft.CSharp metadata correctly, so WET either builds a cyclic parent chain where the CLR builds an acyclic one, or mis-resolves a parent/field on the way. Surrounding churn is the binder rebuilding its symbol tables (Dictionary buckets/freeCount). Fix candidates: break the cycle in binder symbol construction, or make the parent-walking hash cycle-safe -- both need a careful, A/B-validated change; a blind edit regressed 8 mono programs last time. Baselines held: programs 92/0/0/1, mono 537/4/2.


CONFIRMED CYCLE (this batch): pd8 prints 7 on the CLR and NEVER finishes on WET -- 90s timeout, no output (earlier 20/30s timeouts were the same cycle, not slowness). So the remaining 4 mono diffs are a true infinite recursion (the .parent-walking GetHashCode), not a performance/depth issue.
