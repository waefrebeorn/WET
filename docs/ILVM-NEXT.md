# ilvm: state and the next slice

Handoff notes for whoever picks this up next (human or agent). Everything here was measured on
this machine; the narrative and the reasons live in `docs/net-parity.md`.

## Measure first, always

    make test CC=gcc                 # 8 gates, all of them must print 0 fail
    make dotnet-coverage CC=gcc      # the two coverage numbers and the blocker ranking
    make fixture CC=gcc              # objmodel.dll (csc) + throwfix.dll (ilasm)

Last measured: **`bodies=25252 opcode_clean=23980 (94.96%) call_closed=16691 (66.10%)`**.

`opcode_clean` counts bodies whose every opcode is implemented. `call_closed` also requires every
`call`/`callvirt`/`newobj` target to be a MethodDef with an IL body in this image. Never quote one
as the other; that mistake is why the old 19.99% had to be re-labelled.

## What the interpreter is

One image, reference types only:

* arithmetic, branches, `switch`, conversion, `dup`/`pop`, `ret`, calls and tail markers;
* the object model: instance/static fields laid out base-first over the type chain, `newobj`,
  `callvirt` dispatch by name + signature over the runtime type, `ldstr`, arrays, `box`/`unbox.any`,
  `castclass`/`isinst`;
* exception handling: `throw`, `leave`/`leave.s`, `endfinally`, `rethrow`, catch/finally/fault
  clauses, propagation across frames;
* managed pointers: `ILV_ADDR` is a `wet_ilv*` into a field, an element, a static slot or a frame
  local, and `ldind`/`stind`/`ldflda`/`ldelema`/`ldobj`/`stobj`/`cpobj` work against it.

Every refusal names its reason (`vm->error`), and unsupported opcodes name the opcode and the IL
offset. `WET_TRACE=1` in the environment prints the call/dispatch/stop trace.

## Deliberate boundaries (do not "fix" by guessing)

* **One assembly.** A `MemberRef` whose parent is a TypeRef/TypeSpec is refused: no cross-assembly
  metadata, no generic instantiation. `System.Object::.ctor()` is the single exception, because the
  CLI defines it as a no-op and every constructor calls it.
* **Structs yes, inline structs no.** A struct value is a `WOBJ_VAL` whose slots are its fields,
  copied at every load and store; `newobj`/`initobj`/`sizeof`/`box`/`unbox.any` work on them.
  What is NOT modelled is inline byte storage, so a struct that must live at a fixed address
  (a pinned buffer, `fixed`, a union laid over an array) is out of reach.
* **No filters** (mscorlib has none), **no typed references** (`mkrefany`/`refanyval`), **no
  `localloc`**, **no runtime handles** (`ldtoken`, `ldftn`, `ldvirtftn`).
* `tail.` runs as a normal call, so tail recursion costs stack and can hit the call-depth limit.

## The next three slices, in the order the counts support

0. **The image boundary, before any more opcodes.** Every remaining opcode blocker
   (`ldtoken`, `constrained.`, `ldftn`) is consumed by a call into another assembly, and
   `call_closed` -- 66.10% -- is the fraction of bodies whose calls all land in this image.
   Loading mscorlib as a second image (per-image `rt` cache and buffer, `MemberRef` with a
   `TypeRef` parent resolved by name into the other image) is worth more than the next three
   opcode slices together. Measure bodies that become *runnable*, not opcode-clean.

1. **Runtime handles** -- `ldtoken` 788, `ldftn` 152, `ldvirtftn` 10. Needs a handle value kind and
  something for a method pointer to mean. Most uses feed `Type.GetTypeFromHandle` / delegates, which
  are themselves outside one image, so measure how many bodies become *runnable* and not just
  opcode-clean before investing here.
2. **Value types** -- `initobj` 541, `constrained.` 201, `sizeof` 69, plus struct fields generally.
  This is the biggest correctness win and the biggest change: slots become byte offsets, a field's
  type comes from its signature, and `box`/`unbox.any` stop being one-slot copies. Start by parsing
  field signatures (`wet_sig` already decodes the Type grammar) and computing sizes.
3. **Checked arithmetic** -- `.ovf` forms ~87. The arithmetic is trivial; the overflow path needs an
  `OverflowException`, which does not exist without the BCL. Implement the arithmetic and refuse on
  overflow with a message that names the missing object, or wait for slice 2 + an intrinsic table.

## Fixtures: why there are two

`hosted/fixtures/objmodel.cs` is C#, compiled by the Framework's `csc`, and its probes are compared
against the CLR running the same IL -- that is the oracle.

`hosted/fixtures/throw.il` exists because C# will not emit `throw` of a non-`Exception` (CS0155) and
every exception type lives in mscorlib, so the throw path has no CLR oracle. It is assembled by
`ilasm` and checked against ECMA-335 II.25.4.6 / III.3.41 instead. State that split whenever you
report an EH result.

## Two bug classes already paid for

* **Coded index tag widths.** `TypeDefOrRef` is 2 bits; `MemberRefParent` is 3. Getting one wrong
  shifts every parent by a table and produces plausible-looking nonsense (a base-constructor call
  resolving to an attribute type).
* **One-byte opcode tables.** `stind.i4` is 0x54, `ldind.ref` is 0x50. A shifted `ldind`/`stind`
  table reports a failure from inside a callee while the caller looks correct.
