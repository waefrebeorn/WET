/* wet_ilvm_internal.h -- PRIVATE header: the wet_ilvm definition and the internal
 * image/culture/generic-binding types the interpreter works with.
 *
 * The public wet_ilvm.h is an opaque handle with a minimal include set (the C API + the
 * wet_ilv value type). This header carries the layout so the public header stays a small
 * contract: no god includes (wet_cil.h / wet_netmeta.h / wb_tagheap.h), no god struct.
 * Included by wet_ilvm.c and by the internal tools that need to reach the VM's fields.
 */
#ifndef WET_ILVM_INTERNAL_H
#define WET_ILVM_INTERNAL_H

#include "wet_ilvm.h"          /* public: wet_ilv, opaque handle, C API prototypes */
#include "wet_cil.h"           /* wet_cil_eh, wet_cil_body */
#include "wet_netmeta.h"
#include "wet_sig.h"
#include "externals/wubuhive/wb_tagheap.h"

#include <stddef.h>
#include <stdint.h>

/* Depth of the generic-binding stacks (type arguments and method arguments alike). Four
 * instantaneous arguments is what a MethodSpec in this corpus carries -- that bounds the
 * ARGS per frame (`t[4]`), not the frame DEPTH. Depth is call nesting through generic
 * instantiations and ECMA-335 sets no limit on it: a three-key `orderby` holds sorter +
 * comparer frames for all three keys at once and needs 9 (measured on gtest-linq-23, where
 * the 9th push was refused silently and `!0` resolved against the caller's frame, naming
 * Foo where int32 belonged). 64 frames covers realistic LINQ/generic nesting; each frame is
 * a few dozen bytes. */
#define WET_ILVM_GENSTACK 64

/* One loaded assembly. The interpreter keeps the CURRENT image's buffer, length and runtime
 * tables in wet_ilvm itself and swaps them at a cross-image call boundary: a call runs to
 * completion before returning, so a frame never observes a different image mid-instruction. */
typedef struct {
    const uint8_t *buf;
    size_t len;
    void *rt;               /* that image's lazily built type/field cache */
    int binder;             /* Microsoft.CSharp: refuses by name, see wet_ilvm_add_image */
} wet_ilvm_image;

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
    char monab[13][20];     /* SABBREVIOUSMONTHNAME1..12 */
    char dow[7][24];        /* SDAYNAME1..7 -> Sunday..Saturday */
    char dowab[7][16];      /* SABBREVDAYNAME1..7 */
} wet_culture;

/* The VM: every field the interpreter and the internal tools touch. Opaque to the public
 * header; defined here so the implementation and the field-reaching tools agree on layout. */
struct wet_ilvm {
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
    int16_t  *pimg;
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
};

/* ---- shared interpreter types (moved out of wet_ilvm.c so every module shares one definition) ---- */
#define STR_MAX 4096   /* runtime string buffers: a result longer than this is refused by name */
#define STACKMAX 256   /* operand slots per frame; entry refuses a body declaring more (was 64 with no guard) */
#define LOCALMAX 128   /* locals/args per frame; entry refuses beyond (was 32 with locals silently truncated) */
#define EHMAX 64
#define FINMAX 64

typedef struct {
    const uint8_t *buf;
    size_t len;
    wet_ilv st[STACKMAX];
    int sp;
    wet_ilv loc[LOCALMAX];      /* LOCALS: indices are the LocalVarSig's, not the arguments' */
    int nloc;
    wet_ilv arg[LOCALMAX];      /* ARGUMENTS: a separate space (II.12.2.2). Sharing one array
                                 * made ldloc.0 alias `this` in every instance method that
                                 * had locals -- which is how a field read came back as a
                                 * non-array inside a grow loop. */
    int nargs;

    /* exception handling */
    wet_cil_eh eh[EHMAX];
    int neh;
    uint8_t eh_done[EHMAX];
    int uw_active;              /* an unwind is in progress */
    int uw_kind;                /* 0 = leave, 1 = throw */
    wet_ilv uw_exc;             /* the exception object (throw) */
    uint32_t uw_target;         /* the leave target */
    uint32_t uw_from;           /* where the handler search starts */
    wet_ilv cur_exc;            /* the exception a catch handler received (rethrow) */
    int has_cur_exc;
    uint32_t row;               /* the MethodDef row this frame runs: a FILTER body needs it, because
                                 * it is entered by a second run_body of the SAME method */
    int16_t img;                /* the image this frame decodes from; a callee road that switches
                                 * vm->cur and forgets the restore (measured: binder delegate
                                 * invoke leaving cur in System.Core, so Main's next call resolved
                                 * its token in the wrong image) is healed at the decode loop top */
    struct { uint32_t resume, region_off, region_len, hoff, hlen; } fin[FINMAX];
    int nfin;
} frame;

/* The object kinds a wobj can carry. WOBJ_VAL is a CLI value (boxed or unboxed), WOBJ_STR a
 * string, WOBJ_DELEGATE a (target, method) pair; the interpreter dispatches on `kind` and
 * keeps the payload in v[]. */
enum { WOBJ_OBJ = 1, WOBJ_ARR, WOBJ_STR, WOBJ_BOX, WOBJ_VAL, WOBJ_DELEGATE, WOBJ_CMP, WOBJ_DICT };
/* A delegate is the (target, method) pair and nothing else: the CLR's Delegate::.ctor is
 * InternalCall, so there is no IL to run and no fields to lay out. `n` holds the MethodDef row,
 * `img` the image it belongs to, and `v[0]` the target -- null for a static method, which is
 * also how the call site knows whether to pass `this`. */

/* One heap object. A wobj is allocated from the VM arena (a wb_tagheap block) with a flexible
 * trailing v[]; `kind` selects the layout, `xb` holds explicit-layout struct bytes. */
typedef struct {
    uint8_t  kind;
    uint8_t  ek;        /* array element kind / boxed value kind */
    uint8_t  pri;       /* for a boxed CLI primitive: which one (0 = not a primitive) */
    uint8_t  rank;      /* array rank; 0 and 1 both mean one dimension */
    uint32_t type_row;  /* runtime TypeDef row (0 for a string) */
    int32_t  n;         /* field slots / array length (TOTAL elements) / character count */
    int32_t *dims;      /* rank > 1: the element count per dimension, malloc'd */
    int16_t  img;       /* which loaded image type_row belongs to */
    uint8_t  esz;       /* array element size in CLR bytes; 0 = not known (see elem_size) */
    int32_t  etok;      /* array element type TOKEN (0 when the element is a generic variable) */
    int16_t  eimg;      /* the image etok belongs to */
    int32_t  stok;      /* ARRAY ONLY: the TypeSpec token the array was CREATED from (0 = none).
                         * A cast to that same row in that same image is an identity; the SHAPE is
                         * never read from it, because another row can name the same array type. */
    int16_t  simg;      /* the image stok belongs to */
    int16_t  gin;       /* 0 = none; else 1 + the index of this object's instantiation */
    int16_t  gin2;      /* METHOD handles only: the declaring TYPE's instantiation when gin
                         * carries the method's own (generic methods reflected from a closed
                         * type need BOTH dimensions -- DeclaringType closes over gin2 while
                         * !!vars stay open; see gin_dim_ok9) */
    uint32_t hid;       /* allocation sequence number: the identity hash. Address-derived
                         * hashes made Hashtable probe order (hence binder rule-cache outcomes)
                         * vary run to run with allocator addresses; the CLR's sync-block ids
                         * are allocation-ordered the same way. */
    void    *aux;       /* WOBJ_DICT: malloc'd wet_ilv entries (key,value pairs; n = pair count) */
    uint8_t *xb;        /* explicit-layout storage: the struct's BYTES, NULL for every normal type */
    uint32_t xn;        /* how many bytes xb holds */
    uint32_t mowner;    /* OPEN constructed type only (pri == 1): the MethodDef row whose !!params
                         * its arguments mention (type_token_of_generic_name stamps the ginbox
                         * method). GetGenericArguments reads it back to answer the declared
                         * parameter instead of substituting through live frames (dtest-044/062
                         * binder inference). 0 = none. */
    int16_t mowner_img;
    wet_ilv  v[1];
} wobj;

/* One generic instantiation's static storage for one type */
typedef struct {
    uint32_t t;                  /* declaring TypeDef row */
    uint64_t key;                /* instantiation key from field_row_any */
    wet_ilv *cells;              /* [nstat[t]] */
} wet_staticblk;

/* Per-method parse cache: run_body re-parsed the method row, body header, EH clauses,
 * signature and locals blob on EVERY call (binder priming makes millions of tiny calls;
 * measured in the dtest-008/collectioninit profiles). Metadata is immutable per image,
 * so each fact is parsed once per (image, row) and copied out. */
typedef struct {
    wet_netmeta_method m; uint8_t have_m;
    wet_cil_body body; uint8_t have_body, body_ok;
    wet_cil_eh *eh; int neh; uint8_t have_eh;
    wet_sig_method *sig; uint8_t have_sig, sig_ok;   /* pointer: inline sig made rt_mc ~800B x 24k methods */
    int nlocals; uint8_t have_loc;
    uint8_t lockind[LOCALMAX];   /* typed local-init kinds from the LocalVarSig (dtest-032: an
                                    untouched REF local must read back as REF null, not I4 0 --
                                    ldind.ref copied the I4 cell and stelem.ref boxed it, so the
                                    binder saw a non-null Int32 where FX sees null) */
} rt_mc;

/* The per-image runtime/field cache built lazily by rt_build (see wet_ilvm.c). */
typedef struct {
    uint32_t ntypes, nfields, nmethods;
    wet_netmeta_type *types;    /* [ntypes]           */
    uint32_t *ext;              /* [ntypes+1] base TypeDef row, 0 when none/external */
    int32_t  *ninst;            /* [ntypes+1] own instance field count */
    int32_t  *nstat;            /* [ntypes+1] own static field count */
    int32_t  *bslot;            /* [ntypes+1] inherited slot base, -1 = not computed */
    int16_t  *fslot;            /* [nfields+1] slot inside its declaring type */
    uint32_t *fdecl;            /* [nfields+1] declaring TypeDef row */
    uint32_t *mtype;            /* [nmethods+1] declaring TypeDef row of a MethodDef: `!T` is
                                 * relative to the type a method is DECLARED in, so resolving it
                                 * against whichever generic frame happens to be on top reads the
                                 * caller's argument. Measured on
                                 * `OrderedEnumerable<string,string>` sorted inside
                                 * `Sel<string,int>`: the sorter allocated its `TKey[]` keys as an
                                 * int[] (esz=4) because the caller's `!1` was int. */
    uint8_t  *fstatic;          /* [nfields+1] 1 = static */
    uint64_t *finst;            /* [nfields+1] which generic instantiation owns a static field's
                                 * cell: 0 = no instantiation has claimed it. The CLI gives each
                                 * instantiation its own static storage, and this model has one
                                 * cell per FieldDef, so the first instantiation claims it and a
                                 * DIFFERENT one refuses instead of sharing state. */
    uint8_t  *fkind;            /* [nfields+1] ILV_* kind of the declared field type, so an
                                 * unassigned field reads as a TYPED zero instead of VOID */
    uint32_t *fsig;
    int8_t   *isval;            /* [ntypes+1] value type (derives from ValueType/Enum) */
    uint8_t  *cinited;          /* [ntypes+1] 1 = .cctor has run */
    uint8_t  *cinit_busy;       /* [ntypes+1] 1 while its .cctor runs (recursion guard) */
    wet_ilv **statics;          /* [ntypes+1] static storage, allocated on first use */
    /* Static storage PER GENERIC INSTANTIATION. The CLI gives `Foo<int>` and `Foo<string>` separate
     * statics -- `Foo<int>.x = 1` must not be visible as `Foo<string>.x` -- and a single cell per
     * FieldDef cannot say that. A block is keyed by (declaring type, instantiation key), where the
     * key is the one field_row_any already computes for a generic instantiation and 0 means "the
     * type itself", whose storage stays in `statics` above. */
    wet_staticblk *sblk;
    int nsblk, capsblk;
    const uint8_t *for_buf;     /* the metadata buffer this runtime was BUILT from. Image slots
                                 * cache a runtime by index, and a runtime built for one image's
                                 * buffer has that image's type and field tables: serving it for a
                                 * different image answered 4 types for a 5.5 MB mscorlib (measured,
                                 * dtest-005) and every field row in it became a refusal. */
    wobj    **heap;             /* everything allocated, freed by wet_ilvm_free */
    int       nheap, capheap;
    /* Page index over heap arrays/strings, for array_in_heap: an open-addressing table of
     * (cell-page -> wobj) pairs. array_holding used to scan every heap object per query, and
     * ldind/stind ask it on EVERY managed-pointer access -- with a 100k-object heap (the binder's
     * symbol preload) that is a quadratic wall the program never climbs (measured: dtest-031
     * sampling in array_in_heap at 175 s). Objects and their cell blocks never move after
     * allocation (flexible array member), so the index stays exact; pg_indexed is the heap
     * watermark already folded in. Key 0 is the empty sentinel: no cell lives in page 0. */
    struct { uintptr_t page; wobj *o; } *pg;
    int pg_cap, pg_cnt, pg_indexed;
    rt_mc    *mc;               /* [nmethods+1] per-method parse cache (see rt_mc) */
} wet_rt;

/* ---- wet_ilvm_core.c: the runtime core -------------------------------------------
 * The method cache, field layout/inherited slots, explicit-layout scalars, the string
 * interning pool and the small runtime helpers they share. wet_ilvm.c keeps the interpreter
 * loop, the BCL type implementations and the reflection surface; it calls these through this
 * header. Functions here are non-static so the module and the interpreter stay one definition
 * each; the two *_reset hooks are what wet_ilvm_free calls to drop per-VM state that owns
 * heap buffers (a cached method table, the intern pool's object pointers).
 */

/* The image/rt accessors below: img_reserve/img_switch/rt_for/img_of_types_ptr live in
 * wet_ilvm_loader.c and are declared here because the layout code switches images to resolve
 * a base in another assembly. open_type_of_token stays in wet_ilvm.c with the image loader --
 * it is mutually recursive with the static type_row_of_typeref and reads wet_ilvm.c-only state
 * (the generic record table, decode_type_arg, the on-demand loader, g_allow_asm_load). */

/* Per-image method cache: methods_of hands out a shared table (or a caller-sized stack copy)
 * and methods_release is a no-op for a cached one. */
int methods_of(wet_ilvm *vm, const wet_netmeta_type *ty, wet_netmeta_method *small,
                wet_netmeta_method **out);
void methods_release(void *p);
void methods_cache_reset(void);

/* Field layout: the declared kind/width of a field signature, explicit-layout scalar access,
 * and the inherited-slot count that places a field in its object. */
int field_kind_of(wet_ilvm *vm, uint32_t sig_idx);
int field_width_of(wet_ilvm *vm, uint32_t sig_idx);
int xb_load(const wobj *o, uint32_t off, int w, uint8_t kind, wet_ilv *out);
int xb_store(wobj *o, uint32_t off, int w, const wet_ilv *v);
int is_explicit_layout(wet_ilvm *vm, uint32_t trow);
int32_t own_slots(wet_ilvm *vm, uint32_t trow);
int32_t base_slots(wet_ilvm *vm, wet_rt *rt, int img, uint32_t t);

/* The lazily built per-image runtime: rt_get builds (and caches) it, rt_fill is rt_build. */
int rt_build(wet_ilvm *vm, wet_rt *rt);
wet_rt *rt_get(wet_ilvm *vm);

/* Type lookup by namespace/name, and the trace switch the layout diagnostics read once. */
int type_row_of_name(wet_ilvm *vm, const char *tns, const char *tnm, uint32_t *row_out,
                     int *img_out, char *why, size_t whycap);
int ts_trace_on(void);

/* String interning: the process-wide literal pool. */
wobj *intern_lookup(const uint16_t *u, int n);
void intern_add(wobj *o);
void intern_pool_reset(void);

/* Runtime helpers the core owns and wet_ilvm.c calls: refusal (the first one wins and is
 * copied), the WET_* switch cache, the ILV scalar accessors, and the image/rt accessors the
 * layout code needs to follow a base into another assembly. */
void fail(wet_ilvm *vm, const char *msg);
int wet_tr(void);
int wet_env_flag(const char *name);
int wet_pdbg(void);
int wet_pil(void);
int ieq7_cached(void);
int64_t as_i(const wet_ilv *v);
double as_d(const wet_ilv *v);
int is_real(const wet_ilv *v);
int img_reserve(wet_ilvm *vm);
int img_switch(wet_ilvm *vm, int idx);
wet_rt *rt_for(wet_ilvm *vm, int img);
int img_of_types_ptr(wet_ilvm *vm, const void *ty);
int open_type_of_token(wet_ilvm *vm, uint32_t tok, uint32_t *row, int *img);

/* ---- wet_ilvm_intr.c: the runtime's own InternalCall members ---------------------------------
 * The array members (Get/Set/Address/Rank/Length/GetLength/Clear), String.FastAllocateString
 * and System.Environment.GetResourceString have no IL anywhere: the BCL calls them natively and
 * this runtime answers them directly. wet_ilvm.c keeps the interpreter loop, the BCL type
 * implementations and the reflection surface; those members live in wet_ilvm_intr.c.
 * The primitives they share stay in wet_ilvm.c, where the interpreter loop uses them. */
int i_arr_get(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out);
int i_arr_set(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out);
int i_arr_clear(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
int i_arr_rank(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out);
int i_arr_getlength(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out);
int i_arr_length(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out);
int i_arr_address(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out);
int i_str_fastalloc(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
int i_env_resstring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
/* the object/array primitives wet_ilvm_intr.c calls (defined in wet_ilvm.c) */
wobj *obj_of(const wet_ilv *v);
int64_t mdarr_index(wet_ilvm *vm, const wobj *a, const wet_ilv *idx, int rank);
wet_ilv addr_of(wet_ilv *cell);
int intrin_raise(wet_ilvm *vm, wet_rt *rt, const char *name);
wobj *obj_new(wet_ilvm *vm, wet_rt *rt, int kind, uint32_t type_row, int32_t n, uint8_t ek);
wet_ilv ref_of(const wobj *o);
wet_ilv mk_str(wet_ilvm *vm, wet_rt *rt, const int64_t *u, int n);
int is_str(const wet_ilv *v);

/* Per-helper call counters (WET_STAT) and the image-generation stamp every pointer-keyed
 * cache validates against; defined in wet_ilvm.c with the interpreter's own counters. */
extern volatile unsigned long wet_g_prof[16];
extern const char *g_rtb_why;
extern unsigned long wet_cache_gen;   /* bumped by every image load; declared here so the loader entry (wet_ilvm_image.c) can invalidate the pointer-keyed caches */

#endif /* WET_ILVM_INTERNAL_H */