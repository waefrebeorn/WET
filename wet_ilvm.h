/* wet_ilvm.h -- a minimal CIL interpreter.
 *
 * The sixth slice of "sense B" and the first that RUNS code rather than reading it: a
 * stack machine over the opcode subset that arithmetic helpers in the BCL are written in,
 * with recursive `call` into other methods of the same assembly.
 *
 * This is deliberately not a JIT, not a GC, and not the whole instruction set. It exists to
 * turn "the metadata parses" into "a real method from a real assembly computes the value
 * the CLR computes".
 */
#ifndef WET_ILVM_H
#define WET_ILVM_H

/* The run queue and builder table GROW: how many continuations a run suspends is a fact about
 * the program (binder priming alone mints builders past any fixed count), never a limit to
 * refuse at. Capacity fields live beside each table in wet_ilvm. */

#include "wet_cil.h"
#include "wet_netmeta.h"
#include "externals/wubuhive/wb_tagheap.h"

#include <stddef.h>
#include <stdint.h>

typedef enum { ILV_VOID = 0, ILV_I4, ILV_I8, ILV_R8, ILV_REF, ILV_ADDR, ILV_RAW } wet_ilv_kind;

typedef struct {
    wet_ilv_kind kind;
    int64_t i;          /* I4 values are kept sign-extended from 32 bits; ILV_REF keeps a
                         * pointer here so dup/pop/branch tests need no second code path */
    double d;
} wet_ilv;

/* On-demand assembly loading: the host hands the VM bytes for the assembly a TypeRef's
 * ResolutionScope names, when it was not already loaded. */
typedef uint8_t *(*wet_asm_fetch)(void *ud, const char *asmname, size_t *len);
/* Image and loaded-buffer tables are GROWABLE pointer arrays (imgcap/loadedcap beside them):
 * binder priming loads many framework assemblies and every Expression.Compile mints a
 * synthetic image, none reclaimable while its delegate is cached in a CallSite (measured:
 * 48 exhausted, then 120 on dtest-collectioninit-01). A fixed inline array also charged the
 * full table to every VM struct including stack copies. Image indices are int16_t throughout
 * (targ/gbind/objgen/grec/wobj). */
/* assemblies this VM loaded itself, on demand, from a TypeRef's scope; it owns their bytes */

/* The ambient culture's NUMBER FORMATTING, filled by the host from the OS locale -- the same
 * source the CLR reads through GetLocaleInfoEx. `got` false means the host supplied none, and
 * the culture-dependent formats (N, P, C) keep refusing rather than answering invariantly: an
 * invariant answer is right for an invariant process and wrong for the en-US one the differential
 * gate compares against.
 *
 * The pattern indices are the ones the CLR reads from the same calls:
 *   LOCALE_INEGNUMBER (0x1010), LOCALE_IPOSITIVEPERCENT (0x75), LOCALE_INEGATIVEPERCENT (0x74),
 *   LOCALE_ICURRENCY (0x1B), LOCALE_INEGCURR (0x1C). */
typedef struct {
    int got;
    char dec[8];            /* NumberDecimalSeparator */
    char grp[8];            /* NumberGroupSeparator */
    char negsign[8];        /* NegativeSign */
    char posign[8];         /* PositiveSign */
    char pct[8];            /* PercentSymbol */
    char cur[16];           /* CurrencySymbol */
    char curdec[8];         /* CurrencyDecimalSeparator */
    /* The SPECIAL VALUES are culture data too, and the two cultures disagree: en-US writes
     * infinity as the single character U+221E while InvariantCulture writes the WORD "Infinity"
     * (measured). Both are read here rather than hardcoded. NaN is "NaN" in both. */
    char posinf[20];        /* PositiveInfinitySymbol (LOCALE_SPOSINFINITY) */
    char neginf[20];        /* NegativeInfinitySymbol (LOCALE_SNEGINFINITY) */
    char nansym[20];        /* NaNSymbol (LOCALE_SNAN) */
    char curgrp[8];         /* CurrencyGroupSeparator */
    int groups[8];          /* NumberGroupSizes, most significant first */
    int ngroups;
    int curgroups[8];
    int ncurgroups;
    int negpat;             /* NumberNegativePattern 0..4 */
    int ppospat;            /* PercentPositivePattern 0..3 */
    int pnegpat;            /* PercentNegativePattern 0..11 */
    int cpospat;            /* CurrencyPositivePattern 0..3 */
    int cnegpat;            /* CurrencyNegativePattern 0..15 */
    int curdigits;          /* CurrencyDecimalDigits */
    /* ---- the date side. A DateTime's standard formats ARE the culture's patterns, so they are
     * read from the same place the number separators are: this host's locale. Windows spells its
     * date patterns in the letters .NET uses (M/d/yyyy, hh:mm:ss tt), so no translation is needed
     * -- what is needed is that they are READ rather than guessed. */
    char dshort[40];        /* LOCALE_SSHORTDATE */
    char dlong[80];         /* LOCALE_SLONGDATE */
    char tshort[24];        /* LOCALE_SSHORTTIME */
    char tlong[24];         /* LOCALE_STIMEFORMAT */
    char monthday[40];      /* LOCALE_SMONTHDAY */
    char yearmonth[40];     /* LOCALE_SYEARMONTH */
    char am[16];            /* LOCALE_S1159 */
    char pm[16];            /* LOCALE_S2359 */
    char dsep[8];           /* LOCALE_SDATE */
    char tsep[8];           /* LOCALE_STIME */
    char mon[13][28];       /* SMONTHNAME1..12, index 1..12 */
    char monab[13][20];     /* SABBREVMONTHNAME1..12 */
    char dow[7][24];        /* SDAYNAME1..7 -> Sunday..Saturday */
    char dowab[7][16];      /* SABBREVDAYNAME1..7 */
} wet_culture;

/* One loaded assembly. The interpreter keeps the CURRENT image's buffer, length and runtime
 * tables in wet_ilvm itself and swaps them at a cross-image call boundary: a call runs to
 * completion before returning, so a frame never observes a different image mid-instruction. */
typedef struct {
    const uint8_t *buf;
    size_t len;
    void *rt;               /* that image's lazily built type/field cache */
    int binder;             /* Microsoft.CSharp: refuses by name, see wet_ilvm_add_image */
} wet_ilvm_image;

/* Depth of the generic-binding stacks (type arguments and method arguments alike). Four
 * instantaneous arguments is what a MethodSpec in this corpus carries -- that bounds the
 * ARGS per frame (`t[4]`), not the frame DEPTH. Depth is call nesting through generic
 * instantiations and ECMA-335 sets no limit on it: a three-key `orderby` holds sorter +
 * comparer frames for all three keys at once and needs 9 (measured on gtest-linq-23, where
 * the 9th push was refused silently and `!0` resolved against the caller's frame, naming
 * Foo where int32 belonged). 64 frames covers realistic LINQ/generic nesting; each frame is
 * a few dozen bytes. */
#define WET_ILVM_GENSTACK 64

typedef struct {
    const uint8_t *buf;
    size_t len;
    int depth;              /* call depth, for recursion guard */
    /* The last few bodies entered, so a depth or recursion refusal can name them instead of
     * saying only that depth was reached. */
    /* 128 deep: the ring is what names a failing call path, and 16 entries only reached the
     * exception-construction frames -- the caller that STARTED the construction was cut off. */
#define WET_CRING 128
    uint32_t callring[WET_CRING];
    int16_t callringimg[WET_CRING];
    int callringn;
    /* The real stack, indexed by DEPTH: entering depth D writes slot D, and a return needs no pop
     * because the next call at that depth overwrites it. `callring` is a log of entries and must
     * not be read as a stack (it keeps bodies that already returned). */
    uint32_t stkrow[WET_CRING];
    int16_t stkimg[WET_CRING];
    /* The guest assembly's own path. `AppDomain.SetupInformation.ApplicationBase` is its directory,
     * so the VM has to be told it: the loader receives a buffer and the path was never handed on. */
    char asm_path[512];
    /* The stack AS IT WAS WHEN AN EXCEPTION LEFT: by the time the run unwinds, `depth` is 0 and the
     * depth stack has been popped, so the frames that name the throw are gone. */
    uint32_t exc_stkrow[64];
    int16_t exc_stkimg[64];
    int exc_depth;
    uint32_t exc_row;      /* the method the escaping exception was RAISED in, named exactly */
    uint32_t exc_pc;
    int budget;             /* instructions remaining, so a loop cannot hang a test */
    const char *error;      /* set when the run stops; always points at errbuf */
    char errbuf[768];       /* the message itself: a refusal must outlive the frame that named it */
    void *rt;               /* lazily built field/type cache (see wet_ilvm.c) + heap */
    int exc_escaped;        /* an exception left a frame: the value is in exc_value */
    char exc_name[96];      /* full type name of a runtime-raised exception ("System.OverflowException") */
    char exc_pre[4][200];  /* frames the raise happened THROUGH that this runtime implements as
                            * intrinsics: the desktop reports them, and a raise from an intrinsic
                            * otherwise reports only the caller (zts51) */
    int exc_pren;
    char exc_msg[512];     /* what the runtime said when it raised it (FX FileNotFound messages run ~180 chars; 128 truncated test-795 parity) */
    wet_ilv exc_value;
    wet_ilv *tr_gen_cell;   /* cell from the last generic-token refanyval (FX BadImageFormat road) */
    wet_ilvm_image *img;          /* growable: one slot per loaded/synthetic image */
    int nimg, imgcap;
    wet_asm_fetch asm_fetch;
    void *asm_ud;
    uint8_t **loaded;               /* growable: buffers this VM fetched itself */
    int nloaded, loadedcap;
    /* `localloc` buffers: raw byte memory that lives until the frame that asked for it returns
     * (see run()). ILV_RAW is a real address into one of these, which is the one place this
     * runtime addresses bytes rather than wet_ilv slots. */
    void **raw;
    int nraw, rawcap;
    int cur;
    wet_culture cul;        /* the host's number formatting, filled on first use */
    /* Named cultures read from the OS by name. A CultureInfo object here is a host object whose
     * slot 0 is its NAME (empty = invariant); slot 1, when present, is 1 + the index into this
     * table, so a `new CultureInfo("de-DE")` formats with ITS decimal separator rather than the
     * host's. The data is read from GetLocaleInfoEx by locale NAME -- the same source the host
     * culture comes from -- never invented. */
    wet_culture *named;
    char (*named_name)[32];
    int nnamed, namedcap;
    /* Generic method instantiations in flight, outermost first. A MethodSpec call binds the
     * callee's `!!T`s here; the callee's `constrained. !!T` reads the top frame's binding.
     * A stack, not a field on the frame, because run_in_image recurses in C: the binding is
     * pushed immediately before the call and popped immediately after it returns. */
    /* Each binding carries the IMAGE its token indexes. A method's `!!T` is a row number that
     * only means something in the image that wrote it: `Array.Sort<Color>` is a MethodSpec in the
     * program, and mscorlib forwarding that `!!0` into `Comparer<T>.Default` must not re-tag Color
     * as mscorlib row 2 (an anonymous type). */
    struct { uint32_t t[8]; int16_t img[8]; int n; } gbind[WET_ILVM_GENSTACK];
    int ngbind;
    /* A call on a generic TYPE's instantiation (`Dictionary<int,string>::Add`): the type's
     * ARGUMENTS, which is what `!0` means inside a method that declares none of its own. Kept
     * apart from gbind because `!0` and `!!0` are different parameters and must not alias. */
    struct {
        uint32_t t[8];
        int16_t img[8];
        int n;
        /* WHICH type this frame instantiates. `!0` is relative to the type a method is declared
         * in, and a nested `Q<A,B>` inside `C<X,Y>` pushes its own frame: without the owner,
         * resolving `!T` in C's method picked the nested type's arguments (measured on
         * gtest-203: float where the CLR answers int). */
        uint32_t owner;
        int16_t owner_img;
    } targ[WET_ILVM_GENSTACK];
    int ntarg;
    /* Reflection-invoke boundaries for stack-trace segmentation (measured on
     * dtest-003): FX captures the INNER exception's trace only down to the invoked
     * method, and the TargetInvocationException's trace starts at the reflection
     * frames (InvokeMethod/UnsafeInvokeInternal/Invoke) and continues with the
     * invoker. inv_bound[k] is the invoker's frame index; inv_kind 0=method, 1=ctor. */
    int inv_bound[16];
    int inv_kind[16];
    int ninv;
    /* The CLOSED argument list of the generic instantiation that a keyed static read is about to
     * run a .cctor for. `cctor_run_once` pushes it as the binding so the body's OPEN tokens
     * (`Foo`1<!0>::tag`) resolve to the SAME key the reader computed -- otherwise the .cctor mints
     * a key from the open parameter's name and the reader looks at a different, empty block
     * (measured: the same FieldDef with key 5424715753015577427 written and 9165206787610363357
     * read, which is why `new ArrayList().Add` saw a null `_items`). */
    uint32_t key_targ[8];
    int16_t key_targ_img[8];
    int nkey_targ;
    uint32_t key_decl;
    int resolving_mspec; /* set while a MethodSpec's own MemberRef is being resolved */
    int mspec_arity;     /* how many type arguments that MethodSpec instantiates: the ONLY
                          * thing that picks between a generic and a non-generic overload of
                          * the same name and arity (ECMA-335 II.22.29: a MethodSpec's Method
                          * column names a generic method definition, so a candidate with a
                          * different generic arity cannot be the target) */
    int no_chain_walk;   /* set while asking whether a type DECLARES a method: a body inherited
                          * from a base is not a declaration, and `constrained.` must box instead */
    /* The DECLARED parameter types of the intrinsic call in flight, from the call site's own
     * signature. The intrinsic table matches on (type, name, parameter count), so without this a
     * `bool` and an `int` argument are indistinguishable -- WriteLine(true) would print 1. The
     * call site fills this immediately before invoking an intrinsic. */
    char cparam[8][64];
    int ncparam;
    /* The CLR hands an entry point an EMPTY string[] when the image starts with no arguments. Set
     * before wet_ilvm_call and `Main(string[] args)` receives that array instead of nothing at all
     * (which underflows the frame); a `Main()` is unaffected. */
    int entry_args;
    /* WHICH method body is executing, and its image. A trace could print a pc but not say which
     * method the pc belonged to, so a wrong value on the stack could not be traced back to the
     * instruction that left it -- and reading the surrounding IL is what turns "a string is here"
     * into "this opcode put it there". Set on every frame entry, restored on exit. */
    uint32_t mrow;
    int16_t   mimg;
    /* The run queue: continuations of suspended state machines, drained when the program blocks
     * on a task. Opaque here (wobj lives in the .c), so the array is void *. */
    void    **pending;
    int      pendcap;
    void    *sync_ctx;              /* SynchronizationContext.Current, as set */
    uint32_t *tid_keys;             /* (row<<8 | img) -> EE type id, assigned in first-hash touch order */
    uint32_t *tid_vals;
    int      n_tid, tidcap;
    uint32_t next_type_id;          /* 0 until first assignment (which is 3), then += 2 */
    int      cur_tid;               /* ManagedThreadId of the code running now (0 = main, 1) */
    int      next_tid;              /* next pool thread id to hand a queued item (0 = start at 3) */
    int8_t   *pkind;                /* 0 = suspended continuation, 1 = StartNew work */
    void    **pdel;                 /* kind 1: the delegate to run */
    void    **ptask;                /* kind 1: the task it completes */
    uint32_t *prow;                 /* the MoveNext row each continuation resumes */
    int16_t   *pimg;
    int      npending;
    /* The async builders this run created, by identity. A builder is a struct the compiler keeps
     * as a local and passes by managed pointer, so `<address> == builder object` is how SetResult
     * and get_Task find the ONE builder the state machine writes through -- matching on the
     * struct's VALUE would let a copy complete a task nobody is waiting for. */
    void    **bld;
    int      nbld, bldcap;
    /* The object arena: every wobj this VM mints bump-allocates from ONE WuBuHIVE tagheap
     * instead of its own calloc (measured baseline: dtest-035 peaked at 818MB working set /
     * 4GB private commit on per-object malloc; binder priming mints millions of small
     * objects). Oversize allocations (more than half a block) fall back to calloc and are
     * tracked in `big`. Freed wholesale in wet_ilvm_free. */
    wb_tagheap arena;
    int        arena_up;
    void     **big;
    int        nbig, bigcap;
    /* Virtual-dispatch resolution cache: (dimg,row,timg,trow) -> (row,out_img). The binder's
     * bodied paths dispatch tens of thousands of callvirts against a handful of receiver
     * types, and the uncached walk re-fetched up to 256 methods per hierarchy level per call
     * (measured: zzgen70 11.5s for one dynamic bind). Lazily allocated at 8192 entries. */
    uint64_t  *vc_key;
    uint32_t  *vc_val;
    int16_t   *vc_img;
    int        vc_n, vc_cap;
} wet_ilvm;

/* Register another assembly whose types and methods calls may resolve into. Image 0 is the
 * one the vm was initialised with. Returns the image index (>= 1), or -1 when full.
 * Without this, a `call` into another assembly is refused -- which is the honest boundary
 * for a one-image interpreter, not a limitation to paper over. */
int wet_ilvm_add_image(wet_ilvm *vm, const uint8_t *buf, size_t len);

/* On-demand assembly loading. The CLR resolves a TypeRef through its ResolutionScope and loads the
 * named assembly when it is not already in the AppDomain -- which is how an attribute whose type
 * lives in System.dll can be READ by Microsoft.CSharp when the program never referenced System.dll.
 * A runtime that only looks at the images it was handed can only refuse that read, so it must be
 * able to ask its host for one more file. The host returns a malloc'd copy it does not keep (the
 * VM owns and frees it) and NULL when the assembly cannot be found. */
typedef uint8_t *(*wet_asm_fetch)(void *ud, const char *asmname, size_t *len);
void wet_ilvm_set_asm_loader(wet_ilvm *vm, wet_asm_fetch fn, void *ud);

/* Execute a MethodDef row with the given arguments. Returns 1 on success; on failure
 * `vm->error` names the reason ("unsupported opcode 0x..", "budget", ...). */
int wet_ilvm_call(wet_ilvm *vm, uint32_t method_row, const wet_ilv *args, int nargs,
                  wet_ilv *result);

/* The escaping exception's full FX Exception.ToString text (for hosts printing an
 * unhandled exception the CLR way). Returns 0 when there is none. */
int wet_ilvm_exc_text(wet_ilvm *vm, char *out, size_t cap);

/* Free the field/type cache and everything the interpreter allocated. Safe to call twice;
 * a vm used after this rebuilds its cache. */
void wet_ilvm_set_asm_path(wet_ilvm *vm, const char *path);
void wet_ilvm_free(wet_ilvm *vm);

#endif /* WET_ILVM_H */
