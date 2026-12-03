/* wet_ilvm.c -- a minimal CIL interpreter.
 *
 * Executes the opcode subset that arithmetic helpers are written in: constants, arguments,
 * locals, integer and double arithmetic, comparisons, all the branch forms, switch, dup,
 * pop and recursive `call` into methods of the same assembly.
 *
 * Values are int64 or double with an I4 flag, because CIL's int32 operations wrap at 32
 * bits and sign-compare -- keeping everything in int64 would make Math.Abs(INT_MIN) and
 * every `blt` on negative numbers wrong.
 */
#include <math.h>
#include "wet_ilvm.h"

#include "wet_clilayout.h"
#include "wet_sig.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include <string.h>
#include <ctype.h>

#define STACKMAX 64
#define LOCALMAX 32
#define CALLMAX 24

/* ---- exception handling state (ECMA-335 II.25.4.6 + III.3.41) -------------------
 * One unwind in progress per frame: either a `leave` (with a target) or a `throw` (with an
 * object). Each finally handler entered records where the search resumes after its
 * endfinally, so nested finallys chain in the right order. Clauses already considered are
 * marked, which is what makes "continue outward" terminate.
 */
#define EHMAX 16
#define FINMAX 8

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
    struct { uint32_t resume, region_off, region_len; } fin[FINMAX];
    int nfin;
} frame;

/* A static message buffer: one interpreter per process here, and the string is read
 * immediately by the caller. This is what lets a refusal name its own opcode. */
static char g_msg[128];

/* The first refusal wins, and it is COPIED. Storing the caller's pointer looked harmless and
 * was not: `char why[320]` is a stack local in the resolver, and by the time the caller printed
 * the message that frame held a decompressed assembly image -- the run reported
 * "REFUSED: Pf<0x1f>\x8b" instead of the reason. A refusal that cannot outlive its own frame is
 * not a refusal. */
static void fail(wet_ilvm *vm, const char *msg) {
    if (vm->error) return;
    char *b = vm->errbuf;
    size_t cap = sizeof vm->errbuf;
    if (msg >= b && msg < b + cap) { vm->error = msg; return; }
    snprintf(b, cap, "%s", msg ? msg : "");
    vm->error = b;
}

static int i4(int64_t v) { return (int64_t)(int32_t)(uint32_t)v; }

static int is_real(const wet_ilv *v) { return v->kind == ILV_R8; }
static double as_d(const wet_ilv *v) { return (v->kind == ILV_R8) ? v->d : (double)v->i; }
static int64_t as_i(const wet_ilv *v) { return (v->kind == ILV_R8) ? (int64_t)v->d : v->i; }

static void push_i4(frame *f, int64_t v) {
    f->st[f->sp].kind = ILV_I4;
    f->st[f->sp].i = i4(v);
    f->st[f->sp].d = 0;
    f->sp++;
}
static void push_i8(frame *f, int64_t v) {
    f->st[f->sp].kind = ILV_I8;
    f->st[f->sp].i = v;
    f->st[f->sp].d = 0;
    f->sp++;
}
static void push_r8(frame *f, double d) {
    f->st[f->sp].kind = ILV_R8;
    f->st[f->sp].i = 0;
    f->st[f->sp].d = d;
    f->sp++;
}

/* ---- method lookup by row ------------------------------------------------------- */

/* Row to MethodDef. The per-type method buffer is sized from the type's own span: the fixed 256
 * this used to pass meant a type with more methods than that reported "method row not found"
 * for methods it really has, which is a silent lie rather than a limit. */
static int method_by_row(wet_ilvm *vm, uint32_t row, wet_netmeta_method *m) {
    wet_netmeta meta;
    if (!wet_netmeta_parse(vm->buf, vm->len, &meta)) return 0;
    int cap = (int)meta.nrows_typedef + 8;
    wet_netmeta_type *types = (wet_netmeta_type *)malloc((size_t)cap * sizeof *types);
    if (!types) return 0;
    int nt = wet_netmeta_types(vm->buf, vm->len, types, cap);
    int found = 0;
    for (int i = 0; i < nt && !found; i++) {
        if (!types[i].methods_last) continue;
        if (row < types[i].methods_first || row > types[i].methods_last) continue;
        int nm = (int)(types[i].methods_last - types[i].methods_first + 1);
        if (nm <= 0) continue;
        /* the stack buffer covers nearly every type; the heap only for a span larger than it.
         * (A heap allocation per call measured 2x slower on a call-heavy program, which is why
         * the small case stays on the stack.) */
        wet_netmeta_method small[256];
        wet_netmeta_method *ms = small;
        if (nm > (int)(sizeof small / sizeof small[0])) {
            ms = (wet_netmeta_method *)malloc((size_t)nm * sizeof *ms);
            if (!ms) break;
        }
        int got = wet_netmeta_methods(vm->buf, vm->len, &types[i], ms, nm);
        for (int k = 0; k < got; k++)
            if (ms[k].row == row) { *m = ms[k]; found = 1; break; }
        if (ms != small) free(ms);
    }
    free(types);
    return found;
}

/* The methods of a type, all of them. The fixed 256 that every lookup used to pass was not a
 * resource limit, it was a silent edit of the type: System.Convert declares 317 methods, so
 * `ToInt32(string,int)` was never a candidate and the call reported "the method could not be
 * resolved" while the overload sat in the metadata. The stack buffer covers nearly every type and
 * the heap only a span larger than it -- a heap allocation per call measured 2x slower on a
 * call-heavy program, which is why the small case stays on the stack. The caller frees `*out`
 * when it is not `small`. */
static int methods_of(wet_ilvm *vm, const wet_netmeta_type *ty, wet_netmeta_method *small,
                      wet_netmeta_method **out) {
    int span = (int)(ty->methods_last - ty->methods_first) + 8;
    if (span < 256) span = 256;
    *out = small;
    if (span > 256) {
        *out = (wet_netmeta_method *)malloc((size_t)span * sizeof **out);
        if (!*out) return 0;
    }
    return wet_netmeta_methods(vm->buf, vm->len, ty, *out, span);
}

/* ---- runtime: field layout, statics, and a heap ---------------------------------
 *
 * ECMA-335 does not order TypeDef rows (246 of mscorlib's 2,928 base references point
 * FORWARD), so a type's field layout is computed by walking its base chain to the root
 * and summing, not by "the base was already laid out". A malformed cycle is bounded by a
 * depth guard rather than trusted.
 *
 * Instance fields are one wet_ilv slot each. That is deliberate and it is the honest
 * scope of this slice: a struct-typed field cannot be represented, so a type whose layout
 * needs one is refused by name instead of being laid out wrongly.
 */

enum { WOBJ_OBJ = 1, WOBJ_ARR, WOBJ_STR, WOBJ_BOX, WOBJ_VAL, WOBJ_DELEGATE, WOBJ_CMP };
/* A delegate is the (target, method) pair and nothing else: the CLR's Delegate::.ctor is
 * InternalCall, so there is no IL to run and no fields to lay out. `n` holds the MethodDef row,
 * `img` the image it belongs to, and `v[0]` the target -- null for a static method, which is
 * also how the call site knows whether to pass `this`. */

typedef struct {
    uint8_t  kind;
    uint8_t  ek;        /* array element kind / boxed value kind */
    uint8_t  pri;       /* for a boxed CLI primitive: which one (0 = not a primitive) */
    uint8_t  rank;      /* array rank; 0 and 1 both mean one dimension */
    uint32_t type_row;  /* runtime TypeDef row (0 for a string) */
    int32_t  n;         /* field slots / array length (TOTAL elements) / character count */
    int32_t *dims;      /* rank > 1: the element count per dimension, malloc'd */
    uint8_t  img;       /* which loaded image type_row belongs to */
    uint8_t  esz;       /* array element size in CLR bytes; 0 = not known (see elem_size) */
    int32_t  etok;      /* array element type TOKEN (0 when the element is a generic variable) */
    uint8_t  eimg;      /* the image etok belongs to */
    int16_t  gin;       /* 0 = none; else 1 + the index of this object's instantiation */
    wet_ilv  v[1];
} wobj;

/* ---- string interning ---------------------------------------------------------------
 * The CLR keeps one object per distinct string literal, so reference equality on literals holds
 * across methods and across repeated executions of the same ldstr. The pool is process-wide,
 * like the CLR's, rather than per-VM: two VMs in one process share literals there too.
 */
#define INTERNMAX 512
static wobj *g_intern[INTERNMAX];
static int g_nintern;

static wobj *intern_lookup(const uint16_t *u, int n) {
    for (int i = 0; i < g_nintern; i++) {
        wobj *o = g_intern[i];
        if (o->n != n) continue;
        int k = 0;
        while (k < n && (int)o->v[k].i == (int)u[k]) k++;
        if (k == n) return o;
    }
    return NULL;
}

static void intern_add(wobj *o) {
    if (g_nintern < INTERNMAX) g_intern[g_nintern++] = o;
}

typedef struct {                 /* one generic instantiation's static storage for one type */
    uint32_t t;                  /* declaring TypeDef row */
    uint64_t key;                /* instantiation key from field_row_any */
    wet_ilv *cells;              /* [nstat[t]] */
} wet_staticblk;

typedef struct {
    uint32_t ntypes, nfields;
    wet_netmeta_type *types;    /* [ntypes]           */
    uint32_t *ext;              /* [ntypes+1] base TypeDef row, 0 when none/external */
    int32_t  *ninst;            /* [ntypes+1] own instance field count */
    int32_t  *nstat;            /* [ntypes+1] own static field count */
    int32_t  *bslot;            /* [ntypes+1] inherited slot base, -1 = not computed */
    int16_t  *fslot;            /* [nfields+1] slot inside its declaring type */
    uint32_t *fdecl;            /* [nfields+1] declaring TypeDef row */
    uint8_t  *fstatic;          /* [nfields+1] 1 = static */
    uint64_t *finst;            /* [nfields+1] which generic instantiation owns a static field's
                                 * cell: 0 = no instantiation has claimed it. The CLI gives each
                                 * instantiation its own static storage, and this model has one
                                 * cell per FieldDef, so the first instantiation claims it and a
                                 * DIFFERENT one refuses instead of sharing state. */
    uint8_t  *fkind;            /* [nfields+1] ILV_* kind of the declared field type, so an
                                 * unassigned field reads as a TYPED zero instead of VOID */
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
    wobj    **heap;             /* everything allocated, freed by wet_ilvm_free */
    int       nheap, capheap;
} wet_rt;

/* The ILV_* kind a field's declared type occupies on the evaluation stack. A field slot starts
 * zeroed, and a zeroed slot whose kind is ILV_VOID makes `call f()` look like it returned
 * nothing: `static int v; ... return v;` popped an empty stack. The type is in the field's own
 * signature, so read it once here rather than guessing at the point of use. */
static int field_kind_of(wet_ilvm *vm, uint32_t sig_idx) {
    const uint8_t *b = NULL;
    size_t n = 0;
    if (!wet_netmeta_blob(vm->buf, vm->len, sig_idx, &b, &n) || n < 2) return ILV_VOID;
    wet_sig r;
    memset(&r, 0, sizeof r);
    r.p = b;
    r.n = n;
    r.i = 1;                                  /* skip the FIELD (0x06) byte */
    char nm[WET_SIG_NAME_MAX];
    if (!wet_sig_type(&r, nm, sizeof nm, 0)) return ILV_VOID;
    if (!strcmp(nm, "int64") || !strcmp(nm, "uint64")) return ILV_I8;
    if (!strcmp(nm, "float32") || !strcmp(nm, "float64")) return ILV_R8;
    if (!strcmp(nm, "bool") || !strcmp(nm, "char") || !strcmp(nm, "int8") ||
        !strcmp(nm, "uint8") || !strcmp(nm, "int16") || !strcmp(nm, "uint16") ||
        !strcmp(nm, "int32") || !strcmp(nm, "uint32"))
        return ILV_I4;
    if (!strncmp(nm, "valuetype", 9)) return ILV_VOID;   /* a struct's zero, left to its own code */
    return ILV_REF;                                      /* class, string, array, object */
}

static int rt_build(wet_ilvm *vm, wet_rt *rt) {
    wet_netmeta m;
    if (!wet_netmeta_parse(vm->buf, vm->len, &m)) return 0;
    rt->ntypes = m.nrows_typedef;
    rt->nfields = m.nrows_field;
    size_t nt = (size_t)rt->ntypes + 1, nf = (size_t)rt->nfields + 1;
    rt->types = (wet_netmeta_type *)calloc(nt, sizeof *rt->types);
    rt->ext = (uint32_t *)calloc(nt, sizeof *rt->ext);
    rt->ninst = (int32_t *)calloc(nt, sizeof *rt->ninst);
    rt->nstat = (int32_t *)calloc(nt, sizeof *rt->nstat);
    rt->bslot = (int32_t *)malloc(nt * sizeof *rt->bslot);
    rt->fslot = (int16_t *)calloc(nf, sizeof *rt->fslot);
    rt->fdecl = (uint32_t *)calloc(nf, sizeof *rt->fdecl);
    rt->fstatic = (uint8_t *)calloc(nf, sizeof *rt->fstatic);
    rt->fkind = (uint8_t *)calloc(nf, sizeof *rt->fkind);
    rt->finst = (uint64_t *)calloc(nf, sizeof *rt->finst);
    rt->isval = (int8_t *)calloc(nt, sizeof *rt->isval);
    rt->cinited = (uint8_t *)calloc(nt, sizeof *rt->cinited);
    rt->cinit_busy = (uint8_t *)calloc(nt, sizeof *rt->cinit_busy);
    rt->statics = (wet_ilv **)calloc(nt, sizeof *rt->statics);
    if (!rt->types || !rt->ext || !rt->ninst || !rt->nstat || !rt->bslot || !rt->fslot ||
        !rt->fdecl || !rt->fstatic || !rt->fkind || !rt->finst || !rt->isval || !rt->statics ||
        !rt->cinited || !rt->cinit_busy)
        return 0;
    for (size_t i = 0; i < nt; i++) rt->bslot[i] = -1;

    int got = wet_netmeta_types(vm->buf, vm->len, rt->types, (int)rt->ntypes);
    if (got <= 0) return 0;

    for (int i = 0; i < got; i++) {
        uint32_t row = rt->types[i].row;
        /* A base written as a GENERIC INSTANTIATION (`class List<A> : Cons<A, List<A>>`) names a
         * TypeSpec, which the plain reader answers 0 for -- the chain then stops at the first
         * generic type and an overridden ToString above it is never found. The OPEN base is what a
         * name walk needs. */
        rt->ext[row] = wet_netmeta_type_extends(vm->buf, vm->len, row);
        if (!rt->ext[row]) rt->ext[row] = wet_netmeta_type_extends_open(vm->buf, vm->len, row);
        int inst = 0, stat = 0;
        /* read the type's field range in chunks: wet_netmeta_fields starts at fields_first,
         * so advancing a copy of the type walks the range without an extra API */
        uint32_t ffirst = rt->types[i].fields_first, flast = rt->types[i].fields_last;
        while (ffirst && flast >= ffirst) {
            wet_netmeta_type sub = rt->types[i];
            wet_netmeta_field fs[128];
            sub.fields_first = ffirst;
            int n = wet_netmeta_fields(vm->buf, vm->len, &sub, fs, 128);
            if (n <= 0) break;
            for (int k = 0; k < n; k++) {
                int is_static = (fs[k].flags & 0x0010) != 0;
                rt->fkind[fs[k].row] = (uint8_t)field_kind_of(vm, fs[k].sig_idx);
                rt->fdecl[fs[k].row] = row;
                rt->fstatic[fs[k].row] = (uint8_t)is_static;
                rt->fslot[fs[k].row] = (int16_t)(is_static ? stat++ : inst++);
            }
            ffirst += (uint32_t)n;
        }
        rt->ninst[row] = inst;
        rt->nstat[row] = stat;
    }

    /* Value types: anything that extends System.ValueType or System.Enum, whether that base is
     * a TypeDef in this image or a TypeRef into another one. Walking rt->ext alone is wrong:
     * ext records only TypeDef bases, so every struct whose base lives in mscorlib came back
     * "not a value type" -- and then its fields were read as if it were an object. */
    for (uint32_t t = 1; t <= rt->ntypes; t++) {
        const wet_netmeta_type *ty = &rt->types[t - 1];
        if (!strcmp(ty->ns, "System") &&
            (!strcmp(ty->name, "ValueType") || !strcmp(ty->name, "Enum")))
            continue;                            /* the base types are not themselves instances */
        rt->isval[t] = (int8_t)wet_layout_is_value_type(vm->buf, vm->len, t);
    }
    return 1;
}

static wet_rt *rt_get(wet_ilvm *vm) {
    if (vm->rt) return (wet_rt *)vm->rt;
    wet_rt *rt = (wet_rt *)calloc(1, sizeof *rt);
    if (!rt) return NULL;
    if (!rt_build(vm, rt)) {
        free(rt);
        return NULL;
    }
    vm->rt = rt;
    return rt;
}


/* Slots inherited from the base chain, resolved ACROSS IMAGES.
 *
 * A type can extend a type in another assembly: `class MyError : Exception` declares one field in
 * the program image, and the CLR still lays out Exception's own `_message`, `_innerException` and
 * `_stackTrace` (and _Exception's fields above them) BEFORE it. Counting only this image's bases
 * gave that object ONE slot, so mscorlib's own `Exception.Init` -- writing the base fields it owns
 * -- ran off the end ("stfld outside the object's field slots"). The base of a TypeDef is a token,
 * and a TypeRef base is a name, so the chain is walked by name through the loaded images and the
 * base's own instance fields are counted from ITS metadata.
 *
 * The order is base-first: a type's own fields start after every slot its bases use, which is the
 * same rule field_slot applies (base_slots(declaring type) + the field's index inside it). */
static int32_t base_slots(wet_ilvm *vm, wet_rt *rt, int img, uint32_t t);
static int img_switch(wet_ilvm *vm, int idx);
static wet_rt *rt_for(wet_ilvm *vm, int img);
static int type_row_of_name(wet_ilvm *vm, const char *tns, const char *tnm, uint32_t *row_out,
                            int *img_out, char *why, size_t whycap);
static int open_type_of_token(wet_ilvm *vm, uint32_t tok, uint32_t *row, int *img);

static int32_t own_slots(wet_ilvm *vm, uint32_t trow) {
    wet_netmeta_type t;
    if (!wet_netmeta_type_row(vm->buf, vm->len, trow, &t)) return -1;
    uint32_t declared = (t.fields_last >= t.fields_first) ? t.fields_last - t.fields_first + 1 : 0;
    if (declared > 512) {
        fail(vm, "a type with more than 512 fields is more than this runtime lays out");
        return -1;
    }
    /* Not a 512-entry array on the stack: base_slots is RECURSIVE (one level per base in the
     * chain) and wet_netmeta_field carries a name, so the array was ~40 KB of stack per level.
     * That overflowed the stack under load and crashed a program that had already printed every
     * line -- 18 of 20 runs. */
    wet_netmeta_field small[8];
    wet_netmeta_field *flds = small;
    uint32_t cap = (uint32_t)(sizeof small / sizeof small[0]);
    if (declared > cap) {
        flds = (wet_netmeta_field *)malloc((size_t)declared * sizeof *flds);
        if (!flds) return -1;
        cap = declared;
    }
    int nf = wet_netmeta_fields(vm->buf, vm->len, &t, flds, (int)cap);
    int32_t n = 0;
    for (int i = 0; i < nf; i++)
        if (!(flds[i].flags & (0x0010u | 0x0040u))) n++;      /* not static, not literal */
    if (flds != small) free(flds);
    return n;
}

static int32_t base_slots(wet_ilvm *vm, wet_rt *rt, int img, uint32_t t) {
    if (t == 0 || !rt || t > rt->ntypes) return 0;
    if (rt->bslot[t] >= 0) return rt->bslot[t];
    rt->bslot[t] = 0;                       /* break a cycle by publishing a value first */
    /* `rt` belongs to `img`; the metadata read here must be that image's, not whatever image the
     * caller happens to be executing -- `newobj ArgumentException` allocates from the program's IL
     * but the field rows belong to mscorlib. img_switch keeps each image's rt in its own slot, so
     * the switch is not a save/restore the caller has to perform. */
    int save = vm->cur;
    if (img != save && !img_switch(vm, img)) { rt->bslot[t] = 0; return 0; }
    uint32_t tok = wet_netmeta_type_extends_token(vm->buf, vm->len, t);
    int32_t total = 0;
    if (tok) {
        uint32_t brow = 0;
        int bimg = img;
        if ((tok >> 24) == 0x02u) brow = tok & 0x00FFFFFFu;
        else if ((tok >> 24) == 0x01u) {
            char bns[128], bnm[128], why[128];
            if (wet_netmeta_typeref_name(vm->buf, vm->len, tok & 0x00FFFFFFu, bns, sizeof bns, bnm,
                                         sizeof bnm) &&
                type_row_of_name(vm, bns, bnm, &brow, &bimg, why, sizeof why)) {
                if (bimg != img) {
                    wet_rt *brt = rt_for(vm, bimg);
                    if (brt) {
                        int save2 = vm->cur;
                        if (img_switch(vm, bimg)) {
                            int32_t own = own_slots(vm, brow);
                            total = (own > 0 ? own : 0) + base_slots(vm, brt, bimg, brow);
                            img_switch(vm, save2);
                        }
                    }
                    brow = 0;
                }
            } else brow = 0;
        } else if ((tok >> 24) == 0x1Bu) {
            /* A GENERIC base: `class Derived : Base<string>` extends a TypeSpec, not a TypeDef
             * row. Treating it as no base gave every derived object ZERO slots for its base's
             * fields, so `x.a` read the slot of `x.c` and `x.b` read a delegate pointer -- a
             * silent wrong value, which is the one failure this runtime must never produce. */
            uint32_t b2 = 0;
            int i2 = img;
            if (open_type_of_token(vm, tok, &b2, &i2)) {
                if (i2 != img) {
                    wet_rt *brt = rt_for(vm, i2);
                    if (brt) {
                        int save2 = vm->cur;
                        if (img_switch(vm, i2)) {
                            int32_t own = own_slots(vm, b2);
                            total = (own > 0 ? own : 0) + base_slots(vm, brt, i2, b2);
                            img_switch(vm, save2);
                        }
                    }
                } else if (b2 && b2 <= (uint32_t)rt->ntypes) {
                    total = rt->ninst[b2] + base_slots(vm, rt, img, b2);
                }
            }
            brow = 0;
        } else brow = 0;
        if (brow && brow <= rt->ntypes) total = rt->ninst[brow] + base_slots(vm, rt, img, brow);
    }
    rt->bslot[t] = total;
    if (img != save) img_switch(vm, save);
    return total;
}

/* ---- an object remembers the instantiation it was made from -------------------------------
 *
 * `new Lookup<TKey,TElement>(...)` is a TypeSpec, and the arguments of that TypeSpec are what `!0`
 * and `!1` mean inside the object's own methods. The CALL SITE that constructs it knows them; the
 * call sites that later callvirt `GetEnumerator` on it do NOT -- their receiver is an interface --
 * so `!0` had no binding and a generic method called from there could not forward its `!T`:
 *
 *   REFUSED: generic method instantiation forwards !T but the type in flight has no binding for it
 *            (call 'Resize' token 0x0A000170 arg 0 of 1, ntarg=3 ngbind=1)
 *
 * measured through `Lookup`2<!0,!1>::Create` reached from `GroupedEnumerable`3::GetEnumerator`. The
 * instantiation therefore travels WITH THE OBJECT: recorded once when it is built, pushed again
 * whenever a call enters a method of that object and the call site itself says nothing. This is the
 * same rule as `constrained.` reading the cell -- the witness is the receiver, not the call site.
 */
typedef struct {
    uint32_t klass;
    int8_t   kimg;
    int      n;
    uint32_t t[4];
    int8_t   img[4];
} objgen;

enum { OBJGEN_MAX = 1024 };
static objgen g_objgen[OBJGEN_MAX];
static int g_nobjgen = 0;

static int objgen_record(const uint32_t *t, const int8_t *img, int n) {
    if (n <= 0 || n > 4) return 0;
    for (int i = 0; i < g_nobjgen; i++) {
        if (g_objgen[i].n != n) continue;
        int same = 1;
        for (int j = 0; j < n; j++)
            if (g_objgen[i].t[j] != t[j] || g_objgen[i].img[j] != img[j]) { same = 0; break; }
        if (same) return i + 1;
    }
    if (g_nobjgen >= OBJGEN_MAX) return 0;
    objgen *g = &g_objgen[g_nobjgen];
    g->klass = 0;
    g->kimg = 0;
    g->n = n;
    for (int j = 0; j < n; j++) { g->t[j] = t[j]; g->img[j] = img[j]; }
    return ++g_nobjgen;                    /* 1-based: 0 in a wobj means "none" */
}

static int objgen_of(const wobj *o, uint32_t *t, int8_t *img) {
    if (!o || o->gin <= 0 || o->gin > g_nobjgen) return 0;
    const objgen *g = &g_objgen[o->gin - 1];
    for (int j = 0; j < g->n; j++) { t[j] = g->t[j]; img[j] = g->img[j]; }
    return g->n;
}

static wobj *obj_new(wet_ilvm *vm, wet_rt *rt, int kind, uint32_t type_row, int32_t n,
                     uint8_t ek) {
    /* The object's LAST member is a flexible array, so the allocation needs at least one slot --
     * but the LOGICAL length may be zero, and `n` is what Length and ldlen answer. Writing `n`
     * back as 1 made every empty string and every zero-length array report a length of one:
     * `"" .Length` was 1, `new int[0].Length` was 1, and `"" + "0"` was two characters with a
     * NUL in front. Allocation size and length are different questions. */
    int32_t alloc_n = n < 1 ? 1 : n;
    size_t bytes = sizeof(wobj) + ((size_t)alloc_n - 1) * sizeof(wet_ilv);
    wobj *o = (wobj *)calloc(1, bytes);
    if (!o) return NULL;
    o->kind = (uint8_t)kind;
    o->ek = ek;
    o->type_row = type_row;
    o->n = n < 0 ? 0 : n;
    o->img = (uint8_t)(vm ? vm->cur : 0);
    if (rt->nheap == rt->capheap) {
        int cap = rt->capheap ? rt->capheap * 2 : 64;
        wobj **h = (wobj **)realloc(rt->heap, (size_t)cap * sizeof *h);
        if (!h) { free(o); return NULL; }
        rt->heap = h;
        rt->capheap = cap;
    }
    rt->heap[rt->nheap++] = o;
    return o;
}

static uint8_t elem_kind(wet_ilvm *vm, uint32_t token);

/* A compressed unsigned integer (ECMA-335 II.23.2). */
static int rd_cu(const uint8_t *b, size_t n, size_t *o, uint32_t *out) {
    if (*o >= n) return 0;
    uint8_t b0 = b[(*o)++];
    if (b0 & 0x80) {
        if (*o >= n) return 0;
        uint8_t b1 = b[(*o)++];
        if (b0 & 0x40) {
            if (*o >= n) return 0;
            uint8_t b2 = b[(*o)++];
            if (*o >= n) return 0;
            uint8_t b3 = b[(*o)++];
            *out = (uint32_t)(b0 & 0x1F) << 24 | (uint32_t)b1 << 16 | (uint32_t)b2 << 8 | b3;
        } else {
            *out = (uint32_t)(b0 & 0x3F) << 8 | b1;
        }
    } else {
        *out = b0;
    }
    return 1;
}

/* The ELEMENT's width in bytes, from the same code `sig_elem_kind` reads -- and it must READ the
 * code to advance past it, so it takes the same (b, n, o) walk. Kind cannot answer this: 0x02
 * through 0x09 (one to four bytes wide) all answer ILV_I4, which is right for a value and wrong
 * for a byte count. */
static uint8_t elem_size(wet_ilvm *vm, uint32_t token);
static uint8_t sig_elem_bytes(wet_ilvm *vm, const uint8_t *b, size_t n, size_t o) {
    if (o >= n) return 8;                          /* a reference cell */
    switch (b[o]) {
    case 0x02: case 0x04: case 0x05: return 1;     /* bool, i1, u1 */
    case 0x03: case 0x06: case 0x07: return 2;     /* char, i2, u2 */
    case 0x08: case 0x09: case 0x0C: return 4;     /* i4, u4, r4 */
    case 0x0A: case 0x0B: case 0x0D: return 8;     /* i8, u8, r8 */
    case 0x11: case 0x12: {                        /* VALUETYPE / CLASS + a compressed token */
        size_t o2 = o + 1;
        uint32_t r = 0;
        if (!rd_cu(b, n, &o2, &r)) return 8;
        return elem_size(vm, ((uint32_t)b[o] << 24) | r);
    }
    default: return 8;                             /* string, array, object: a reference */
    }
}

/* The element kind of the type at *o in a signature blob, advancing past it. */
static uint8_t sig_elem_kind(wet_ilvm *vm, const uint8_t *b, size_t n, size_t *o) {
    if (*o >= n) return ILV_REF;
    uint8_t c = b[(*o)++];
    switch (c) {
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08: case 0x09:
        return ILV_I4;
    case 0x0A: case 0x0B: return ILV_I8;
    case 0x0C: case 0x0D: return ILV_R8;
    case 0x0E: return ILV_REF;                  /* STRING is a reference */
    case 0x11: case 0x12: {                     /* VALUETYPE / CLASS + compressed token */
        uint32_t r = 0;
        if (!rd_cu(b, n, o, &r)) return ILV_REF;
        return elem_kind(vm, (uint32_t)c << 24 | r);
    }
    default: return ILV_REF;
    }
}

/* If this TypeSpec names an array, its element kind and rank. Returns 0 otherwise, because a
 * TypeSpec can also name a generic instantiation, a pointer, or a byref. */
static int typespec_array_kind(wet_ilvm *vm, uint32_t row, uint8_t *ek, int *rank, uint8_t *esz) {
    const uint8_t *b = NULL;
    size_t n = 0;
    if (!wet_netmeta_typespec_blob(vm->buf, vm->len, row, &b, &n) || n < 2) return 0;
    /* The array form PREFIXES the element type (ECMA-335 II.23.2.12):
     *   SZARRAY := 0x1D Type                          rank 1
     *   ARRAY   := 0x14 Type rank numsizes [size*] numlobounds [lobound*]
     * Reading the element first -- the shape the rest of this code is written in -- turned
     * `int[,]` into "element ARRAY, then I4", which is why the first attempt fell through to
     * the delegate refusal for a program with no delegates in it. */
    if (b[0] == 0x1D) {
        size_t o = 1;
        *ek = sig_elem_kind(vm, b, n, &o);
        if (esz) *esz = sig_elem_bytes(vm, b, n, 1);
        *rank = 1;
        return 1;
    }
    if (b[0] == 0x14) {
        size_t o = 1;
        *ek = sig_elem_kind(vm, b, n, &o);
        if (esz) *esz = sig_elem_bytes(vm, b, n, 1);
        uint32_t r = 0;
        if (!rd_cu(b, n, &o, &r) || r < 1 || r > 8) return 0;
        *rank = (int)r;
        return 1;
    }
    return 0;
}

/* A multi-dimensional array: Rank and GetLength(int) have to answer the shape that newobj was
 * given, so the dimension lengths are kept with the object. `n` stays the TOTAL element count,
 * which is what ldlen and a flattened walk read. `dims` is NULL for a one-dimensional array --
 * there is one representation for both, and the rank-1 case is the existing one unchanged.
 */
static wobj *obj_new_mdarr(wet_ilvm *vm, wet_rt *rt, uint8_t ek, uint8_t esz, int rank,
                          const int32_t *dims, int64_t total) {
    wobj *o = obj_new(vm, rt, WOBJ_ARR, 0, (int32_t)total, ek);
    if (!o) return NULL;
    /* The element width comes from the TypeSpec's element CODE, not from ek: `short[,]` and
     * `int[,]` are both ILV_I4 cells here, and an initializer blob copied at four bytes per
     * element filled {0,1},{2,3} as 0,2,4,6. */
    o->esz = esz;
    if (rank > 1) {
        int32_t *d = (int32_t *)malloc((size_t)rank * sizeof *d);
        if (!d) { fail(vm, "out of memory"); return NULL; }
        for (int i = 0; i < rank; i++) d[i] = dims[i];
        o->dims = d;
    }
    o->rank = (uint8_t)rank;
    for (int64_t i = 0; i < total; i++) {
        o->v[i].kind = (ek == ILV_REF) ? ILV_REF : (wet_ilv_kind)ek;
        o->v[i].i = 0;
        o->v[i].d = 0;
    }
    return o;
}

/* The flattened slot of element (i0, i1, ...) in row-major order, or -1 when any index is out
 * of range. ECMA-335 I.8.9.1: the last dimension varies fastest, and every dimension of an
 * array created by `new T[a,b]` has lower bound 0. */
static int64_t mdarr_index(wet_ilvm *vm, const wobj *a, const wet_ilv *idx, int rank) {
    int32_t dims[8];
    if (rank < 1 || rank > 8) { fail(vm, "array access with a rank this interpreter does not model"); return -1; }
    for (int i = 0; i < rank; i++) {
        dims[i] = (a->rank > 1 && a->dims) ? a->dims[i] : a->n;
    }
    int64_t flat = 0;
    for (int i = 0; i < rank; i++) {
        int64_t k = as_i(&idx[i]);
        if (k < 0 || dims[i] < 0 || k >= dims[i]) return -1;
        flat = flat * dims[i] + k;
    }
    if (flat < 0 || flat >= a->n) return -1;
    return flat;
}

static wet_ilv ref_of(const wobj *o) {
    wet_ilv v;
    v.kind = ILV_REF;
    v.i = (int64_t)(intptr_t)o;
    v.d = 0;
    return v;
}

static wobj *obj_of(const wet_ilv *v) {
    if (v->kind != ILV_REF) return NULL;
    return (wobj *)(intptr_t)v->i;
}

/* A managed pointer (ILV_ADDR) is a pointer to the wet_ilv that holds the value: object
 * fields, array elements, static slots and frame locals are all contiguous wet_ilv storage,
 * so one representation covers every addressable location. A byref to a local stays valid
 * for as long as its frame is: a callee runs while the caller's frame is alive. */
static wet_ilv addr_of(wet_ilv *cell) {
    wet_ilv v;
    v.kind = ILV_ADDR;
    v.i = (int64_t)(intptr_t)cell;
    v.d = 0;
    return v;
}

/* A struct value is a wobj whose slots ARE its fields -- one slot per field, nested structs as
 * nested wobjs -- and a *copy* is what gives it value semantics. Every load and every store
 * copies, so no two locations ever share one struct value; without that, `Pt b = a` would alias
 * and `b.X = 9` would change `a` too.
 *
 * The cost is one allocation per struct read. The alternative is byte offsets and inline
 * structs on the evaluation stack; this is the representation that keeps ILV_ADDR (a pointer to
 * a slot) true for both scalars and struct fields.
 */
static wet_ilv copy_val(wet_ilvm *vm, wet_rt *rt, wet_ilv v) {
    wobj *o = obj_of(&v);
    if (!o || o->kind != WOBJ_VAL) return v;         /* scalar or reference: already a value */
    wobj *n = obj_new(vm, rt, WOBJ_VAL, o->type_row, o->n, o->ek);
    if (!n) return v;
    /* The IMAGE travels with the row. A struct returned from another image carries a row in
     * that image's numbering, and a copy that dropped `img` made the same number mean a type in
     * THIS image -- which is how `constrained. List`1/Enumerator<int>` read type row 3045 as a
     * type of the program's own. */
    n->img = o->img;
    for (int i = 0; i < o->n; i++) n->v[i] = copy_val(vm, rt, o->v[i]);
    return ref_of(n);
}

static wet_ilv *cell_of(const wet_ilv *v) {
    if (v->kind != ILV_ADDR) return NULL;
    return (wet_ilv *)(intptr_t)v->i;
}

/* The `obj` of ldfld/stfld is an object reference OR a managed pointer to a struct -- writing
 * `h.P.X = 50` compiles to ldflda Holder::P followed by stfld Pt::X, whose object argument is
 * that pointer.
 *
 * A struct reached through its address may not have been materialised yet: in the CLI the local
 * *is* the storage, and a zeroed local is a zeroed struct. Here the storage is a wobj, so the
 * first access through the address creates it and writes it back into the cell. That is what
 * makes `Pt p = default(Pt); p.X = 3;` and `ldloca + call Pt::.ctor` work. */
/* Resolve the object operand of ldfld/stfld (or the receiver of ldflda). Three cases, and the
 * difference between the last two is the whole reason this returns `direct`:
 *
 *   reference                     -> the wobj behind it
 *   address of a STRUCT           -> the struct's wobj, materialised into the cell if this is
 *                                    the first touch (a zeroed local is a zeroed struct)
 *   address of a SCALAR field     -> the address designates the field ITSELF (`ref p.Y`), so
 *                                    the caller must read or write through the cell
 *
 * Without that third case `ref int x` became a null reference and Inc(ref p.Y) broke.
 */
static int resolve_obj(wet_ilvm *vm, wet_rt *rt, wet_ilv *v, uint32_t owner, wobj **o,
                       wet_ilv **direct) {
    *o = NULL;
    *direct = NULL;
    if (!v) return 0;
    if (v->kind != ILV_ADDR) { *o = obj_of(v); return *o != NULL; }
    wet_ilv *cell = cell_of(v);
    if (!cell) return 0;
    if (owner && owner <= rt->ntypes && rt->isval[owner]) {
        wobj *z = obj_of(cell);
        if (!z) {
            int32_t n = rt->ninst[owner];
            z = obj_new(vm, rt, WOBJ_VAL, owner, n > 0 ? n : 1, 0);
            if (!z) return 0;
            *cell = ref_of(z);
        }
        *o = z;
        return 1;
    }
    *direct = cell;
    return 1;
}


static int sig_same(const wet_sig_method *a, const wet_sig_method *b);
static void sig_expand_sig(wet_ilvm *vm, int img, wet_sig_method *sg);
static int ret_ok(const char *a, const char *b);
static int img_switch(wet_ilvm *vm, int idx);
/* WET_TRACE read ONCE. getenv scans the environment on every call, and a method entry is the
 * hottest place a trace check can sit: measured at 60% of a call-heavy program's runtime when it
 * was called per entry. */
static int trace_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("WET_TRACE") != NULL;
    return on;
}

static int run(wet_ilvm *vm, uint32_t row, const wet_ilv *args, int nargs, wet_ilv *result);


/* ---- intrinsics -------------------------------------------------------------------
 * Some methods exist in no managed assembly: `[MethodImpl(MethodImplOptions.InternalCall)]` says
 * the runtime implements them in native code, so there is no IL anywhere to interpret. This is
 * the first table of them, and the rule for belonging here is that a fixture probe runs the same
 * call on the CLR and on this interpreter and the two numbers must agree.
 *
 * An intrinsic is only consulted after every loaded image has been searched, so real IL always
 * wins over an entry in this table.
 */

#define STR_MAX 4096

/* Which CLI primitive a box holds. Declared up here (rather than beside fmt_prim) because the
 * string intrinsics ask for it too. */
enum { PRI_NONE = 0, PRI_BOOL, PRI_CHAR, PRI_I1, PRI_U1, PRI_I2, PRI_U2, PRI_I4, PRI_U4,
       PRI_I8, PRI_U8, PRI_R4, PRI_R8 };

/* Defined with the boxed-primitive helpers below; the string intrinsics need it first. */
static int intrin_raise(wet_ilvm *vm, wet_rt *rt, const char *name);
/* Defined with the object intrinsics below; Format needs it for each argument. */
/* A MONITOR HERE CANNOT CONTEND. This runtime runs one thread, so `lock (o) { }` never blocks and
 * Enter/Exit are the identity -- the same thing the CLR does when no other thread holds the lock.
 * The `lockTaken` flag is NOT nothing: `lock` compiles to Enter(o, ref lockTaken) and the C#
 * finally tests that flag, so it is set the way the CLR sets it. TryEnter without a timeout
 * answers true for the same reason.
 */
static int i_mon_void(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    memset(out, 0, sizeof *out);
    return 1;
}

static int i_mon_enter2(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)n;
    wet_ilv *c = cell_of(&a[1]);
    if (c) { c->kind = ILV_I4; c->i = 1; c->d = 0; }
    memset(out, 0, sizeof *out);
    return 1;
}

static int i_mon_enter4(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)n;
    wet_ilv *c = cell_of(&a[3]);
    if (c) { c->kind = ILV_I4; c->i = 1; c->d = 0; }
    memset(out, 0, sizeof *out);
    return 1;
}

static int i_mon_try1(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    out->kind = ILV_I4;
    out->i = 1;
    out->d = 0;
    return 1;
}

static int i_obj_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int i_i32_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int i_i64_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int i_dbl_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int fmt_prim(wet_ilvm *vm, wet_rt *rt, int pri, wet_ilv v, wet_ilv *out);
static int num_format(wet_ilvm *vm, wet_rt *rt, const wet_ilv *vin, const char *spec, int flt,
                      wet_ilv *out);
static int i_datetime_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int i_dec_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int format_any(wet_ilvm *vm, wet_rt *rt, wet_ilv v, const char *spec, wet_ilv *out);
static int num_tostring_fmt_impl(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out,
                                 int flt);
static int i_str_format(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int i_sb_append(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int i_timespan_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int provider_is_invariant(wet_ilvm *vm, const wet_ilv *p);
static int dt_make(wet_ilvm *vm, wet_rt *rt, uint64_t dateData, wet_ilv *out);
static int dt_offset_min(int64_t ticks, int kind);
#define DTO_NOFF 1000000
static int g_dto_off = DTO_NOFF;
static int64_t dt_day_number(int y, int mo, int d);
static uint64_t dt_ticks_of(int y, int mo, int d, int h, int mi, int s2, int frac);
static int dt_try_fail(wet_ilvm *vm, wet_rt *rt, wet_ilv *out, wet_ilv *cellarg);
static void culture_invariant(wet_culture *c);
static int i_timespan_tostring_c(wet_ilvm *vm, wet_rt *rt, wet_ilv recv, const char *fmt,
                                 wet_ilv *out);
static int i_guid_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int i_num_tostring_fmt(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int full_name_of(wet_ilvm *vm, const wobj *o, char *out, size_t cap);
static int type_full_in(wet_ilvm *vm, int img, uint32_t row, char *out, size_t cap);
static const char *elem_full_name(unsigned e);
static int enc_type_name(wet_ilvm *vm, uint32_t tk, int im, char *out, size_t cap);
static int type_token_tostring(wet_ilvm *vm, wet_rt *rt, wobj *tt, wet_ilv *out);
static int dto_tostring_impl(wet_ilvm *vm, wet_rt *rt, wet_ilv recv, const char *spec,
                             wet_ilv *out);

/* UTF-8 (which is how the locale's strings are read) to the code units a string holds. */
static int u8_units(const char *s, int64_t *u, int cap) {
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && n < cap;) {
        unsigned c = *p;
        if (c < 0x80) { u[n++] = c; p++; }
        else if ((c & 0xE0) == 0xC0 && p[1]) { u[n++] = ((c & 0x1F) << 6) | (p[1] & 0x3F); p += 2; }
        else if ((c & 0xF0) == 0xE0 && p[1] && p[2]) {
            u[n++] = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3;
        } else { u[n++] = '?'; p++; }
    }
    return n;
}

static int is_str(const wet_ilv *v) {
    wobj *o = obj_of(v);
    return o && o->kind == WOBJ_STR;
}

static int str_len(const wet_ilv *v) {
    wobj *o = obj_of(v);
    return (o && o->kind == WOBJ_STR) ? o->n : 0;
}

static int u8_units(const char *s, int64_t *u, int cap);

static wet_ilv mk_str(wet_ilvm *vm, wet_rt *rt, const int64_t *u, int n) {
    wet_ilv v;
    memset(&v, 0, sizeof v);
    if (n < 0) n = 0;
    wobj *s = obj_new(vm, rt, WOBJ_STR, 0, n, 0);
    if (!s) return v;
    for (int i = 0; i < n; i++) {
        s->v[i].kind = ILV_I4;
        s->v[i].i = u[i] & 0xFFFF;
        s->v[i].d = 0;
    }
    return ref_of(s);
}

/* A string from a C string -- the format-specifier path needs one and building the int64 array by
 * hand at every call site is how the two get out of step. */
static wet_ilv mk_str_c(wet_ilvm *vm, wet_rt *rt, const char *z) {
    int64_t u[128];
    int k = 0;
    for (; z[k] && k < 128; k++) u[k] = (unsigned char)z[k];
    return mk_str(vm, rt, u, k);
}

/* String.CompareTo: the ORDER a comparer needs, without a culture. .NET's own `String.CompareTo`
 * is culture-sensitive and reaches `Thread.CurrentThread.CurrentCulture` -- a subsystem this
 * runtime does not have (no thread object, no CultureInfo). Ordinal comparison is not a guess at
 * what the culture would say: it is a comparison ECMA and the BCL both define, and for the code
 * units a program sorts it agrees with invariant culture. A program that asks for a culture
 * explicitly still refuses, by name, at the culture API. */
static int i_str_compareto(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (getenv("WET_TRACE")) fprintf(stderr, "[compareto] hit n=%d\n", n);
    if (n < 2 || !is_str(&a[0])) {
        fail(vm, "String.CompareTo called on a null string");
        return 0;
    }
    if (!is_str(&a[1])) {
        fail(vm, "String.CompareTo(object) with an argument that is not a string: this runtime "
                 "compares strings only");
        return 0;
    }
    wobj *x = obj_of(&a[0]), *y = obj_of(&a[1]);
    int k = 0, nx = x->n, ny = y->n, lim = nx < ny ? nx : ny;
    while (k < lim) {
        int64_t ux = x->v[k].i & 0xFFFF, uy = y->v[k].i & 0xFFFF;
        if (ux != uy) { out->kind = ILV_I4; out->i = (ux < uy) ? -1 : 1; out->d = 0; return 1; }
        k++;
    }
    out->kind = ILV_I4;
    out->i = (nx < ny) ? -1 : (nx > ny) ? 1 : 0;
    out->d = 0;
    return 1;
}

static int i_str_length(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)n;
    if (!is_str(&a[0])) {
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[str.length] null: kind=%d n=%d obj=%p\n", (int)a[0].kind, n,
                    (void *)obj_of(&a[0]));
        fail(vm, "NullReferenceException (String.Length on a null string)");
        return 0;
    }
    out->kind = ILV_I4;
    out->i = str_len(&a[0]);
    return 1;
}

/* `s[i]` compiles to `callvirt instance char System.String::get_Chars(int32)`. In range the
 * answer is one code unit; out of range the CLR raises IndexOutOfRangeException, which a C#
 * catch clause can see -- so this RAISES instead of refusing, the difference between a program
 * that recovers and one that stops. */
/* System.String::IsAscii has no IL: it is the runtime's fast path, and String.Compare asks it
 * before deciding how to collate. It is exactly answerable here -- every character below 0x80 --
 * and answering it is not the same as deciding the collation that follows. */
static int i_str_isascii(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "String.IsAscii without a receiver"); return 0; }
    out->kind = ILV_I4;
    out->i = 0;
    out->d = 0;
    if (!is_str(&a[0])) {                    /* null: the framework treats it as ASCII */
        out->i = 1;
        return 1;
    }
    wobj *s = obj_of(&a[0]);
    int okv = 1;
    for (int i = 0; i < s->n; i++)
        if ((int64_t)s->v[i].i >= 0x80) { okv = 0; break; }
    out->i = okv;
    return 1;
}

static int i_str_chars(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    if (!is_str(&a[0])) return intrin_raise(vm, rt, "System.NullReferenceException");
    wobj *s = obj_of(&a[0]);
    int64_t idx = as_i(&a[1]);
    if (idx < 0 || idx >= s->n) return intrin_raise(vm, rt, "System.IndexOutOfRangeException");
    out->kind = ILV_I4;
    out->i = s->v[idx].i;
    return 1;
}

/* ---- String.Format ----------------------------------------------------------------
 * The CLR's Format runs mscorlib's FormatHelper into a StringBuilderCache, and this
 * interpreter cannot lay out a framework object: calling it used to reach StringBuilder's
 * constructor and then loop (see "Creating its objects does not"). The formatting grammar
 * itself is small and pinned down by ECMA-335 and the BCL docs, so it is implemented here:
 *
 *   {{  }}      a literal brace
 *   {n}         argument n's own ToString
 *   {n,width}   REFUSED: alignment is a padding decision that depends on the formatter
 *   {n:spec}    REFUSED: a format specifier is culture- and type-dependent
 *   {n,,} or an index past the arguments  RAISES FormatException, as the CLR does
 *
 * Refusing the two extended forms rather than approximating them is the same rule the
 * culture-dependent case mapping follows: an answer the CLR would disagree with is worse
 * than a refusal that says what is missing.
 */
/* A `{n:spec}` field asks the VALUE to format itself, and which formatter runs is a fact about
 * the value, not about the specifier: the same "F2" means something different to a double, a
 * decimal and a DateTime. This is the dispatch String.Format and StringBuilder.AppendFormat need,
 * and it is the same set of formatters the values' own ToString(spec) intrinsics use. */
static int format_any(wet_ilvm *vm, wet_rt *rt, wet_ilv v, const char *spec, wet_ilv *out) {
    wobj *o = obj_of(&v);
    char fn[256];
    fn[0] = 0;
    if (o && o->type_row) full_name_of(vm, o, fn, sizeof fn);
    /* The TYPE decides which formatter runs -- its name, not the shape of the cell it happens to
     * live in. A boxed Boolean is an I4 cell and a boxed Int32 may carry no primitive marker, so
     * guessing from the cell sent `true` into the integer formatter and a boxed 42 out of it. */
    int numeric = 0, flt = 0;
    if (fn[0]) {
        static const char *nums[] = {"System.Int32", "System.Int64", "System.Byte",
                                     "System.SByte", "System.Int16", "System.UInt16",
                                     "System.UInt32", "System.UInt64", "System.IntPtr",
                                     "System.UIntPtr", "System.Double", "System.Single"};
        for (size_t i = 0; i < sizeof nums / sizeof *nums; i++)
            if (!strcmp(fn, nums[i])) numeric = 1;
        flt = !strcmp(fn, "System.Single");
    } else {
        int pri = (o && o->kind == WOBJ_BOX) ? (int)o->pri : 0;
        if (!pri) {
            if (v.kind == ILV_I4) pri = PRI_I4;
            else if (v.kind == ILV_I8) pri = PRI_I8;
            else if (v.kind == ILV_R8) pri = PRI_R8;
        }
        if (pri == PRI_I4 || pri == PRI_I8 || pri == PRI_R4 || pri == PRI_R8) {
            numeric = 1;
            flt = (pri == PRI_R4);
        }
    }
    /* No specifier is not "the general format": it is the value's own ToString(), which for a
     * number is the same digits but reached through the type rather than the formatter. */
    if (numeric)
        return spec[0] ? num_format(vm, rt, &v, spec, flt, out)
                       : i_obj_tostring(vm, rt, &v, 1, out);
    if (!strcmp(fn, "System.TimeSpan"))
        return i_timespan_tostring_c(vm, rt, v, spec, out);
    if (!strcmp(fn, "System.Guid") || !strcmp(fn, "System.DateTimeOffset")) {
        /* Both take their format string as an ARGUMENT rather than expanding it themselves. */
        int64_t u[24];
        int sl = (int)strlen(spec);
        if (sl > 23) sl = 23;
        for (int i = 0; i < sl; i++) u[i] = (unsigned char)spec[i];
        wet_ilv args[2];
        args[0] = v;
        args[1] = mk_str(vm, rt, u, sl);
        if (!strcmp(fn, "System.Guid")) return i_guid_tostring(vm, rt, args, 2, out);
        return dto_tostring_impl(vm, rt, v, spec, out);
    }
    if (!strcmp(fn, "System.DateTime") || !strcmp(fn, "System.Decimal")) {
        int64_t u[24];
        int sl = (int)strlen(spec);
        if (sl > 23) sl = 23;
        for (int i = 0; i < sl; i++) u[i] = (unsigned char)spec[i];
        wet_ilv args[2];
        args[0] = v;
        args[1] = mk_str(vm, rt, u, sl);
        if (!strcmp(fn, "System.DateTime")) return i_datetime_tostring(vm, rt, args, 2, out);
        return i_dec_tostring(vm, rt, args, 2, out);
    }
    if (!spec[0]) return i_obj_tostring(vm, rt, &v, 1, out);
    fail(vm, "String.Format: a format specifier on a value whose type has no formatter here");
    return 0;
}

/* StringBuilder.AppendFormat is String.Format followed by Append: the same fields, the same
 * alignment, the same formatter choice. Implementing it as anything else would let the two drift.
 */
static int i_sb_appendformat(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "StringBuilder.AppendFormat without a format"); return 0; }
    wet_ilv text;
    memset(&text, 0, sizeof text);
    int rc = i_str_format(vm, rt, a + 1, n - 1, &text);
    if (rc != 1) return rc;
    wet_ilv two[2];
    two[0] = a[0];
    two[1] = text;
    return i_sb_append(vm, rt, two, 2, out);
}

static int i_str_format(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 1 || !is_str(&a[0])) return intrin_raise(vm, rt, "System.ArgumentNullException");
    const wobj *f = obj_of(&a[0]);
    wet_ilv *args = a + 1;
    int nargs = n - 1;
    /* Format(fmt, params object[]) arrives as ONE argument that is an array. */
    if (nargs == 1 && args[0].kind == ILV_REF) {
        wobj *arr = obj_of(&args[0]);
        if (arr && arr->kind == WOBJ_ARR) { args = arr->v; nargs = arr->n; }
    }
    size_t cap = (size_t)f->n + 64, len = 0;
    int64_t *u = (int64_t *)malloc(cap * sizeof *u);
    if (!u) { fail(vm, "out of memory"); return 0; }
    int rc = 1;
    for (int32_t i = 0; i < f->n && rc == 1; i++) {
        int64_t c = f->v[i].i;
        if (c == '{') {
            if (i + 1 < f->n && f->v[i + 1].i == '{') { i++; goto emit; }
            int32_t j = i + 1;
            int64_t idx = 0;
            int digits = 0;
            while (j < f->n && f->v[j].i >= '0' && f->v[j].i <= '9') {
                idx = idx * 10 + (f->v[j].i - '0');
                if (++digits > 6) break;
                j++;
            }
            /* The CLR raises FormatException for a malformed pattern, so a C# catch clause
             * sees it: refusing here would stop a program that handles its own bad input. */
            if (!digits) { rc = intrin_raise(vm, rt, "System.FormatException"); break; }
            /* Alignment: a signed width that pads with spaces AFTER the value has been
             * formatted. Positive is right-aligned, negative is left-aligned, and the width
             * counts the CHARACTERS of the result -- `string.Format("{0,10}|", 42)` is eight
             * spaces then "42", and `"{0,-10}|"` is "42" then eight. */
            int align = 0;
            if (j < f->n && f->v[j].i == ',') {
                j++;
                int negw = 0;
                if (j < f->n && (f->v[j].i == '-' || f->v[j].i == '+')) {
                    negw = (f->v[j].i == '-');
                    j++;
                }
                int wd = 0, wdig = 0;
                while (j < f->n && f->v[j].i >= '0' && f->v[j].i <= '9') {
                    wd = wd * 10 + (int)(f->v[j].i - '0');
                    if (++wdig > 6 || wd > 100000) break;
                    j++;
                }
                if (!wdig) { rc = intrin_raise(vm, rt, "System.FormatException"); break; }
                align = negw ? -wd : wd;
            }
            char fspec[24] = {0};
            int have_spec = 0;
            if (j < f->n && f->v[j].i == ':') {
                j++;
                int sl2 = 0;
                while (j < f->n && f->v[j].i != '}' && sl2 < (int)sizeof fspec - 1)
                    fspec[sl2++] = (char)(f->v[j++].i & 0x7F);
                fspec[sl2] = 0;
                have_spec = 1;
            }
            if (j >= f->n || f->v[j].i != '}') { rc = intrin_raise(vm, rt, "System.FormatException"); break; }
            if (idx >= nargs) { rc = intrin_raise(vm, rt, "System.FormatException"); break; }
            wet_ilv one = args[idx], text;
            int tr;
            /* A null reference reaches here as a zero cell with no object behind it -- possibly an
             * I8 rather than a REF, depending on how the argument array was built. A boxed zero
             * always HAS an object, so "no object and zero" is only ever a null. */
            if (!obj_of(&one) &&
                (one.kind == ILV_REF || one.kind == ILV_ADDR || one.kind == ILV_I8 ||
                 one.kind == ILV_I4) && as_i(&one) == 0) {
                /* A null argument contributes NOTHING to a format string -- the CLR does not
                 * call ToString on it, so "{0}|" with null is "|" and not a NullReferenceException. */
                int64_t none = 0;
                text = mk_str(vm, rt, &none, 0);
                tr = 1;
            } else {
                tr = format_any(vm, rt, one, fspec, &text);
            }
            if (tr != 1) { rc = tr ? tr : 0; break; }
            const wobj *s2 = obj_of(&text);
            if (!s2 || s2->kind != WOBJ_STR) { rc = 0; break; }
            int pad = (align < 0 ? -align : align) - s2->n;
            if (pad < 0) pad = 0;
            if (len + (size_t)s2->n + (size_t)pad + 1 > cap) {
                size_t nc = cap * 2 + (size_t)s2->n + (size_t)pad;
                int64_t *nu = (int64_t *)realloc(u, nc * sizeof *nu);
                if (!nu) { free(u); fail(vm, "out of memory"); return 0; }
                u = nu; cap = nc;
            }
            if (align > 0) for (int k = 0; k < pad; k++) u[len++] = ' ';
            for (int32_t k = 0; k < s2->n; k++) u[len++] = s2->v[k].i & 0xFFFF;
            if (align < 0) for (int k = 0; k < pad; k++) u[len++] = ' ';
            i = j;
            continue;
        }
        if (c == '}') {
            if (i + 1 < f->n && f->v[i + 1].i == '}') { i++; goto emit; }
            rc = intrin_raise(vm, rt, "System.FormatException"); break;
        }
    emit:
        if (len + 2 > cap) {
            size_t nc = cap * 2;
            int64_t *nu = (int64_t *)realloc(u, nc * sizeof *nu);
            if (!nu) { free(u); fail(vm, "out of memory"); return 0; }
            u = nu; cap = nc;
        }
        u[len++] = c;
    }
    if (rc == 1) {
        if (len > STR_MAX) { free(u); fail(vm, "String.Format result longer than the intrinsic buffer"); return 0; }
        *out = mk_str(vm, rt, u, (int)len);
        rc = (*out).kind == ILV_REF && obj_of(out) ? 1 : 0;
    }
    free(u);
    return rc;
}

/* String.Concat(string, string): a new string, because the CLI's strings are immutable and a
 * probe that concatenates and then indexes would see the difference immediately. */
/* C# compiles "a" + b + c + d into the FOUR-argument String.Concat, so the arity has to be
 * handled rather than assumed -- the two-argument intrinsic was the reason a real program
 * stopped at `dispatch: no method with this name and arity`. A null argument contributes
 * nothing, which is what the CLR does. */
/* One Concat argument as the characters it contributes. A string contributes itself; a boxed
 * primitive contributes its ToString, through the same intrinsic every other ToString uses, so
 * "a" + 1 and (1).ToString() cannot drift apart; null contributes nothing, as the CLR's
 * Concat treats null. */
static int concat_part(wet_ilvm *vm, wet_rt *rt, wet_ilv v, const char *pt, wobj **out) {
    *out = NULL;
    if (is_str(&v)) { *out = obj_of(&v); return 1; }
    if (v.kind == ILV_REF && !obj_of(&v)) return 1;          /* null */
    /* A null REFERENCE arrives as `ldnull`, which pushes a zero -- not an ILV_REF with a null
     * pointer. The DECLARED parameter type is what separates `"" + null` (empty) from `"" + 0`
     * ("0"): the first compiles to Concat(string, object), the second to Concat(string, int).
     * Printing "0" for a null object was visible on every `"[" + maybeNull + "]"`. */
    if (!obj_of(&v) && pt && pt[0] &&
        (strstr(pt, "object") || strstr(pt, "class ") || !strcmp(pt, "string") || !strcmp(pt, "pstring")))
        return 1;
    wet_ilv tv;
    memset(&tv, 0, sizeof tv);
    int r = 0;
    switch (v.kind) {
    case ILV_I4: r = i_i32_tostring(vm, rt, &v, 1, &tv); break;
    case ILV_I8: r = i_i64_tostring(vm, rt, &v, 1, &tv); break;
    case ILV_R8: r = i_dbl_tostring(vm, rt, &v, 1, &tv); break;
    case ILV_REF: r = i_obj_tostring(vm, rt, &v, 1, &tv); break;
    default:
        fail(vm, "String.Concat with an argument kind this intrinsic cannot stringify");
        return 0;
    }
    if (r != 1) return r;                                     /* 2: an exception left it */
    if (!is_str(&tv)) { fail(vm, "ToString did not answer a string"); return 0; }
    *out = obj_of(&tv);
    return 1;
}

static int i_str_concat_n(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    /* `string.Concat(new[]{...})` -- the params overload -- arrives as ONE argument that is an
     * array, so the sources are its elements rather than the arguments. */
    wet_ilv *src = a;
    int ns = n;
    int arr_form = 0;
    if (n == 1 && a[0].kind == ILV_REF) {
        wobj *arr = obj_of(&a[0]);
        if (arr && arr->kind == WOBJ_ARR) { src = arr->v; ns = arr->n; arr_form = 1; }
    }
    /* A params-array call names ONE parameter (`object[]`), so indexing cparam by element read
     * past its end and every element lost its declared type: `" [" + <null object> + "]"` printed
     * "0" through Concat(object[]) while the same null through Concat(string, object) printed "".
     * The ELEMENT type is the parameter's type without its brackets. */
    char elem_pt[64];
    elem_pt[0] = 0;
    if (arr_form && vm->ncparam >= 1) {
        const char *p0 = vm->cparam[0];
        size_t l0 = strlen(p0);
        if (l0 > 2 && p0[l0 - 1] == ']' && p0[l0 - 2] == '[' && l0 - 2 < sizeof elem_pt) {
            memcpy(elem_pt, p0, l0 - 2);
            elem_pt[l0 - 2] = 0;
        }
    }
    if (ns > 64) { fail(vm, "String.Concat with more than 64 parts"); return 0; }
    wobj *parts[64];
    int np = 0;
    for (int k = 0; k < ns; k++) {
        wobj *p = NULL;
        const char *pt9 = arr_form ? elem_pt
                                   : ((k < vm->ncparam && vm->cparam[k][0]) ? vm->cparam[k] : "");
        int pr = concat_part(vm, rt, src[k], pt9, &p);
        if (pr != 1) return pr;
        parts[np++] = p;
    }
    int total = 0;
    for (int k = 0; k < np; k++) total += parts[k] ? parts[k]->n : 0;
    if (total > STR_MAX) { fail(vm, "String.Concat result longer than the intrinsic buffer"); return 0; }
    int64_t *u = (int64_t *)malloc((size_t)(total + 1) * sizeof *u);
    if (!u) { fail(vm, "out of memory"); return 0; }
    int at = 0;
    for (int k = 0; k < np; k++) {
        if (!parts[k]) continue;
        for (int32_t i = 0; i < parts[k]->n; i++) u[at++] = parts[k]->v[i].i;
    }
    *out = mk_str(vm, rt, u, total);
    free(u);
    return 1;
}

static int str_eq(const wet_ilv *x, const wet_ilv *y);

/* ---- ordinal string operations ----------------------------------------------------------
 * IndexOf/StartsWith/EndsWith/Contains/CompareTo are all comparisons of UTF-16 code units, so
 * they are implemented directly rather than by running mscorlib's IL, which needs culture data.
 * Trim strips the units the CLR treats as whitespace: anything <= U+0020 or DEL.
 *
 * Case mapping is implemented for ASCII only and REFUSES anything else: `ToUpper` is
 * culture-dependent ('i' uppercases to 'I' in en-US but to 'İ' in tr-TR), so a general
 * implementation would need a locale this interpreter does not have. ASCII-only is the part
 * every locale agrees on.
 */
static int i_str_index_of(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2 || !is_str(&a[0])) { fail(vm, "String.IndexOf without a string receiver"); return 0; }
    const wobj *s = obj_of(&a[0]);
    int32_t found = -1;
    if (is_str(&a[1])) {                       /* IndexOf(string) */
        const wobj *t = obj_of(&a[1]);
        if (t->n == 0) found = 0;
        for (int32_t i = 0; found < 0 && i + t->n <= s->n; i++) {
            int32_t k = 0;
            while (k < t->n && s->v[i + k].i == t->v[k].i) k++;
            if (k == t->n) found = i;
        }
    } else {                                   /* IndexOf(char) */
        int64_t ch = as_i(&a[1]);
        for (int32_t i = 0; i < s->n; i++) if (s->v[i].i == ch) { found = i; break; }
    }
    out->kind = ILV_I4;
    out->i = found;
    out->d = 0;
    return 1;
}

/* PadLeft / PadRight: padding a string with a char to a width needs no culture. The padding char
 * defaults to ' ' and the width is a UTF-16 code-unit count, which is the length this runtime
 * stores. A width no larger than the string returns THE SAME string, as .NET does. */
static int str_pad(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, int right, wet_ilv *out) {
    if (n < 2 || !is_str(&a[0])) { fail(vm, "PadLeft/PadRight without a string receiver"); return 0; }
    const wobj *s = obj_of(&a[0]);
    int64_t width = as_i(&a[1]);
    int64_t pad = (n >= 3) ? as_i(&a[2]) : ' ';
    if (width <= s->n) { *out = a[0]; return 1; }
    if (width > 1000000) { fail(vm, "PadLeft/PadRight to a width this runtime will not allocate"); return 0; }
    int64_t fill = width - s->n;
    int64_t buf[4096];
    int64_t *u = buf;
    if (width > (int64_t)(sizeof buf / sizeof buf[0])) {
        u = (int64_t *)malloc((size_t)width * sizeof *u);
        if (!u) { fail(vm, "out of memory"); return 0; }
    }
    int64_t k = 0;
    if (!right) for (int64_t i = 0; i < fill; i++) u[k++] = pad;
    for (int32_t i = 0; i < s->n; i++) u[k++] = s->v[i].i & 0xFFFF;
    if (right) for (int64_t i = 0; i < fill; i++) u[k++] = pad;
    *out = mk_str(vm, rt, u, (int)k);
    if (u != buf) free(u);
    return 1;
}

static int i_str_padleft(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return str_pad(vm, rt, a, n, 0, out);
}

static int i_str_padright(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return str_pad(vm, rt, a, n, 1, out);
}

/* String.LastIndexOf(char) is an ORDINAL search -- a char compared with a char needs no culture --
 * so it is exact here, the mirror of IndexOf(char). LastIndexOf(string) is culture-sensitive and
 * refuses by name. */
static int i_str_last_index_of(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2 || !is_str(&a[0])) { fail(vm, "String.LastIndexOf without a string receiver"); return 0; }
    if (is_str(&a[1]))
        { fail(vm, "String.LastIndexOf(string) is culture-sensitive (it may ignore or reorder "
                   "characters), and this runtime has no culture"); return 0; }
    const wobj *s = obj_of(&a[0]);
    int64_t ch = as_i(&a[1]);
    int32_t found = -1;
    for (int32_t i = s->n - 1; i >= 0; i--) if (s->v[i].i == ch) { found = i; break; }
    out->kind = ILV_I4;
    out->i = found;
    out->d = 0;
    return 1;
}

static int i_str_starts(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2 || !is_str(&a[0]) || !is_str(&a[1])) { fail(vm, "String.StartsWith needs two strings"); return 0; }
    const wobj *s = obj_of(&a[0]), *t = obj_of(&a[1]);
    int yes = t->n <= s->n;
    for (int32_t i = 0; yes && i < t->n; i++) if (s->v[i].i != t->v[i].i) yes = 0;
    out->kind = ILV_I4; out->i = yes; out->d = 0;
    return 1;
}

static int i_str_ends(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2 || !is_str(&a[0]) || !is_str(&a[1])) { fail(vm, "String.EndsWith needs two strings"); return 0; }
    const wobj *s = obj_of(&a[0]), *t = obj_of(&a[1]);
    int32_t off = s->n - t->n;
    int yes = off >= 0;
    for (int32_t i = 0; yes && i < t->n; i++) if (s->v[off + i].i != t->v[i].i) yes = 0;
    out->kind = ILV_I4; out->i = yes; out->d = 0;
    return 1;
}

/* String.CompareTo(string) -- ORDINAL. The CLR's is culture-aware; for the strings a program
 * compares in practice (same script, same case) the two agree, and the difference is documented
 * rather than hidden. */
static int i_str_compare(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2 || !is_str(&a[0]) || !is_str(&a[1])) { fail(vm, "String.CompareTo needs two strings"); return 0; }
    const wobj *s = obj_of(&a[0]), *t = obj_of(&a[1]);
    int32_t m = s->n < t->n ? s->n : t->n;
    int r = 0;
    for (int32_t i = 0; i < m && !r; i++) {
        if (s->v[i].i < t->v[i].i) r = -1;
        else if (s->v[i].i > t->v[i].i) r = 1;
    }
    if (!r && s->n != t->n) r = s->n < t->n ? -1 : 1;
    out->kind = ILV_I4; out->i = r; out->d = 0;
    return 1;
}

static int i_str_case(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int upper) {
    if (n < 1 || !is_str(&a[0])) { fail(vm, "a case-mapping call without a string receiver"); return 0; }
    const wobj *s = obj_of(&a[0]);
    int64_t *u = (int64_t *)malloc((size_t)(s->n + 1) * sizeof *u);
    if (!u) { fail(vm, "out of memory"); return 0; }
    for (int32_t i = 0; i < s->n; i++) {
        long c = (long)s->v[i].i;
        if (c > 0x7F) {
            free(u);
            fail(vm, "ToUpper/ToLower on a non-ASCII code unit: case mapping is culture-dependent "
                     "and this interpreter will not guess");
            return 0;
        }
        if (upper && c >= 'a' && c <= 'z') c -= 32;
        else if (!upper && c >= 'A' && c <= 'Z') c += 32;
        u[i] = c;
    }
    *out = mk_str(vm, rt, u, s->n);
    free(u);
    return 1;
}
static int i_str_upper(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_str_case(vm, rt, a, n, out, 1);
}
static int i_str_lower(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_str_case(vm, rt, a, n, out, 0);
}

/* Trim/TrimStart/TrimEnd with a char[] argument: the set of code units to strip is the argument
 * (a WOBJ_ARR of ILV_I4 cells). With no argument the set is whitespace, which is what the plain
 * `Trim()` entry already does. The three names differ only in which ends they walk. */
static int trim_chars(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int head, int tail) {
    if (n < 1 || !is_str(&a[0])) { fail(vm, "Trim without a string receiver"); return 0; }
    const wobj *s = obj_of(&a[0]);
    wobj *set = (n >= 2 && a[1].kind == ILV_REF) ? obj_of(&a[1]) : NULL;
    if (set && set->kind != WOBJ_ARR) { fail(vm, "Trim with an argument that is not a char array"); return 0; }
    /* `TrimEnd()` binds to `TrimEnd(params char[])` with an EMPTY array, and an empty set means
     * WHITESPACE, not "nothing" -- treating it as a set that matches nothing returned the string
     * unchanged, so `sb.ToString().TrimEnd()` kept its line break. */
    if (set && set->n == 0) set = NULL;
    int32_t b = 0, e = s->n;
    for (int pass = 0; pass < 2; pass++) {
        int want = pass == 0 ? tail : head;
        if (!want) continue;
        while (e > b) {
            int64_t c = (pass == 0 ? s->v[e - 1].i : s->v[b].i) & 0xFFFF;
            int found = 0;
            if (set) {
                for (int32_t k = 0; k < set->n; k++)
                    if ((set->v[k].i & 0xFFFF) == c) { found = 1; break; }
            } else found = (c <= 0x20 || c == 0x7F);
            if (!found) break;
            if (pass == 0) e--; else b++;
        }
    }
    int32_t len = e - b;
    int64_t small[64];
    int64_t *u = small;
    if (len > 64) u = (int64_t *)malloc((size_t)len * sizeof *u);
    if (!u) { fail(vm, "out of memory"); return 0; }
    for (int32_t k = 0; k < len; k++) u[k] = s->v[b + k].i & 0xFFFF;
    wet_ilv r = mk_str(vm, rt, u, len);
    if (u != small) free(u);
    if (r.kind != ILV_REF) { fail(vm, "out of memory"); return 0; }
    *out = r;
    return 1;
}

static int i_str_trimend(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return trim_chars(vm, rt, a, n, out, 0, 1);
}
static int i_str_trimstart(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return trim_chars(vm, rt, a, n, out, 1, 0);
}
static int i_str_trim_chars(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return trim_chars(vm, rt, a, n, out, 1, 1);
}

static int i_str_trim(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 1 || !is_str(&a[0])) { fail(vm, "String.Trim without a string receiver"); return 0; }
    const wobj *s = obj_of(&a[0]);
    int32_t b = 0, e = s->n;
    while (b < e && (s->v[b].i <= 0x20 || s->v[b].i == 0x7F)) b++;
    while (e > b && (s->v[e - 1].i <= 0x20 || s->v[e - 1].i == 0x7F)) e--;
    int32_t len = e - b;
    int64_t *u = (int64_t *)malloc((size_t)(len + 1) * sizeof *u);
    if (!u) { fail(vm, "out of memory"); return 0; }
    for (int32_t i = 0; i < len; i++) u[i] = s->v[b + i].i;
    *out = mk_str(vm, rt, u, len);
    free(u);
    return 1;
}

/* String.Equals(object) -- the INSTANCE overload, one parameter. The static Equals(a, b) with two
 * parameters is a different MemberRef, which is why the callvirt site could not find this one. */
static int i_str_equals1(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2 || !is_str(&a[0])) { fail(vm, "String.Equals without a string receiver"); return 0; }
    out->kind = ILV_I4;
    out->i = is_str(&a[1]) ? str_eq(&a[0], &a[1]) : 0;
    out->d = 0;
    return 1;
}

/* Contains(string) is IndexOf >= 0, with a bool answer rather than an index. */
static int i_str_contains(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    wet_ilv idx;
    memset(&idx, 0, sizeof idx);
    if (!i_str_index_of(vm, rt, a, n, &idx)) return 0;
    out->kind = ILV_I4;
    out->i = (idx.i >= 0);
    out->d = 0;
    return 1;
}

static int str_eq(const wet_ilv *x, const wet_ilv *y) {
    int nx = is_str(x) ? str_len(x) : 0, ny = is_str(y) ? str_len(y) : 0;
    if (!is_str(x) || !is_str(y)) return !is_str(x) && !is_str(y);
    if (nx != ny) return 0;
    wobj *a = obj_of(x), *b = obj_of(y);
    for (int i = 0; i < nx; i++)
        if (a->v[i].i != b->v[i].i) return 0;
    return 1;
}

/* `String.Equals(string, StringComparison)`: mscorlib's own body switches on the comparison type and
 * hands the ordinal-or-ignore-case case to an internal routine this runtime has no body for, so the
 * call answered FALSE where the CLR answers true -- a wrong value, not a refusal. The comparison
 * type is an enum, i.e. an int, so the same entry serves the (string, StringComparison) and the
 * static (string, string, StringComparison) shapes: the LAST argument says which. */
static int str_eq_ct(wet_ilvm *vm, const wet_ilv *x, const wet_ilv *y, int64_t ct, int *res) {
    /* CurrentCulture 0, CurrentCultureIgnoreCase 1, InvariantCulture 2, InvariantCultureIgnoreCase 3,
     * Ordinal 4, OrdinalIgnoreCase 5. */
    if (res && ct == 0x7FFFFFFF) return 0;
    int ci = (ct == 1 || ct == 3 || ct == 5);
    if (!ci) { *res = str_eq(x, y) ? 1 : 0; return 1; }
    const wobj *p = obj_of(x), *q = obj_of(y);
    if (!p || !q || !is_str(x) || !is_str(y)) { *res = 0; return 1; }
    if (p->n != q->n) { *res = 0; return 1; }
    for (int32_t k = 0; k < p->n; k++) {
        int64_t u = p->v[k].i & 0xFFFF, v = q->v[k].i & 0xFFFF;
        if (u > 0x7F || v > 0x7F) {
            if (u != v) {
                /* Above ASCII, ignore-case needs the culture's tables: rather than answer False
                 * (a wrong value) the call refuses. */
                fail(vm, "Equals with OrdinalIgnoreCase on a non-ASCII code unit: case mapping above "
                         "ASCII is culture-dependent and this runtime does not guess at it");
                return 0;
            }
            continue;
        }
        if (u >= 'A' && u <= 'Z') u += 32;
        if (v >= 'A' && v <= 'Z') v += 32;
        if (u != v) { *res = 0; return 1; }
    }
    *res = 1;
    return 1;
}

static int i_str_equals2(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    /* `"x".Equals("X", StringComparison.X)`: two declared parameters and a receiver, so the comparison
     * type arrives as the THIRD stack value -- and comparing the strings with it ignored is what the
     * call means; ignoring the type answered False for "x" vs "X". */
    if (n >= 3 && a[2].kind == ILV_I4) {
        int res = 0;
        if (!str_eq_ct(vm, &a[0], &a[1], a[2].i, &res)) return 0;
        out->kind = ILV_I4;
        out->i = res;
        return 1;
    }
    out->kind = ILV_I4;
    out->i = str_eq(&a[0], &a[1]) ? 1 : 0;
    return 1;
}

/* The three-argument forms: `string.Equals(a, b, ct)` and `"x".Equals("X", StringComparison.X)`, whose
 * argument order is (receiver, other, ct) for the instance method the compiler emits for the second. */
static int i_str_equals3(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    int64_t ct = 4;
    const wet_ilv *x = &a[0], *y = &a[1];
    if (n >= 3 && a[2].kind == ILV_I4) ct = a[2].i;
    else if (n >= 2 && a[1].kind == ILV_I4) { ct = a[1].i; y = &a[2]; }
    int res = 0;
    if (!str_eq_ct(vm, x, y, ct, &res)) return 0;
    out->kind = ILV_I4;
    out->i = res;
    return 1;
}

/* String.ToString is the string itself, and a string's `callvirt object::ToString()` lands in
 * the string fallback path of callvirt, so both names need an entry. */
static int i_str_self(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)n;
    *out = a[0];
    return 1;
}

static int i_str_nequals2(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (!i_str_equals2(vm, rt, a, n, out)) return 0;
    out->i = out->i ? 0 : 1;
    return 1;
}

static int i_str_get_hash(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)n;
    /* .NET Framework's String.GetHashCode is not specified and changes between versions, so this
     * is a stable FNV-1a over the code units -- a hash, not the runtime's number. It is here so a
     * dictionary-shaped probe can run, and it is NOT claimed to equal the CLR's value. */
    uint32_t h = 2166136261u;
    if (is_str(&a[0])) {
        wobj *s = obj_of(&a[0]);
        for (int i = 0; i < s->n; i++) { h ^= (uint32_t)(s->v[i].i & 0xFFFF); h *= 16777619u; }
    }
    out->kind = ILV_I4;
    out->i = (int32_t)h;
    return 1;
}

static int i_str_substring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    wet_ilvm *v = vm;
    if (!is_str(&a[0])) { fail(v, "NullReferenceException (String.Substring on a null string)"); return 0; }
    wobj *s = obj_of(&a[0]);
    int64_t start = as_i(&a[1]);
    int64_t len = (n > 2) ? as_i(&a[2]) : (int64_t)s->n - start;
    if (start < 0 || len < 0 || start + len > s->n) {
        /* the CLR raises this, and a C# catch clause sees it: refusing here would stop a
         * program that handles the case */
        return intrin_raise(v, rt, "System.ArgumentOutOfRangeException");
    }
    int64_t u[STR_MAX];
    for (int64_t i = 0; i < len && i < STR_MAX; i++) u[i] = s->v[start + i].i;
    *out = mk_str(v, rt, u, (int)len);
    return 1;
}

/* String.Replace(string, string). Ordinal by definition in the BCL -- Replace does not consult
 * a culture -- so this is exact rather than approximate. A null or empty `old` is an exception
 * in the CLR (ArgumentException) and is raised here so a C# catch sees it. */
static int i_str_replace(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 3 || !is_str(&a[0])) { fail(vm, "NullReferenceException (String.Replace on a null string)"); return 0; }
    if (!is_str(&a[1]) || !is_str(&a[2])) {
        fail(vm, "String.Replace with a non-string argument: this intrinsic does not dispatch ToString");
        return 0;
    }
    const wobj *s = obj_of(&a[0]), *o = obj_of(&a[1]), *w = obj_of(&a[2]);
    if (o->n == 0) return intrin_raise(vm, rt, "System.ArgumentException");
    size_t cap = (size_t)s->n + 16, len = 0;
    int64_t *u = (int64_t *)malloc(cap * sizeof *u);
    if (!u) { fail(vm, "out of memory"); return 0; }
    for (int32_t i = 0; i < s->n;) {
        int hit = (o->n <= s->n - i);
        for (int32_t k = 0; hit && k < o->n; k++)
            if (s->v[i + k].i != o->v[k].i) hit = 0;
        if (hit) {
            if (len + (size_t)w->n + 1 > cap) {
                size_t nc = cap * 2 + (size_t)w->n;
                int64_t *nu = (int64_t *)realloc(u, nc * sizeof *nu);
                if (!nu) { free(u); fail(vm, "out of memory"); return 0; }
                u = nu; cap = nc;
            }
            for (int32_t k = 0; k < w->n; k++) u[len++] = w->v[k].i;
            i += o->n;
            continue;
        }
        if (len + 2 > cap) {
            size_t nc = cap * 2;
            int64_t *nu = (int64_t *)realloc(u, nc * sizeof *nu);
            if (!nu) { free(u); fail(vm, "out of memory"); return 0; }
            u = nu; cap = nc;
        }
        u[len++] = s->v[i].i;
        i++;
    }
    int ok = len <= STR_MAX;
    if (ok) *out = mk_str(vm, rt, u, (int)len);
    else fail(vm, "String.Replace result longer than the intrinsic buffer");
    free(u);
    return ok;
}

/* String.Split(char[]): the CLR's default keeps empty entries, which is what a program that
 * writes "a,b,," and counts the parts expects. Returns a new string[] -- the array part of the
 * object model, not a framework type, so it needs no layout from another image. */
static int i_str_split(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2 || !is_str(&a[0])) { fail(vm, "NullReferenceException (String.Split on a null string)"); return 0; }
    const wobj *s = obj_of(&a[0]);
    const wobj *seps = obj_of(&a[1]);
    if (!seps || seps->kind != WOBJ_ARR) {
        fail(vm, "String.Split without a separator array: this intrinsic implements Split(char[]) only");
        return 0;
    }
    /* count the pieces first so the array is sized exactly */
    int32_t parts = 1;
    for (int32_t i = 0; i < s->n; i++)
        for (int32_t k = 0; k < seps->n; k++)
            if (s->v[i].i == seps->v[k].i) { parts++; break; }
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, parts, ILV_REF);
    if (!arr) { fail(vm, "out of memory"); return 0; }
    int32_t start = 0, p = 0;
    for (int32_t i = 0; i <= s->n; i++) {
        int hit = (i == s->n);
        for (int32_t k = 0; !hit && k < seps->n; k++)
            if (s->v[i].i == seps->v[k].i) hit = 1;
        if (!hit) continue;
        int64_t u[STR_MAX];
        int32_t len = i - start;
        if (len > STR_MAX) { fail(vm, "String.Split part longer than the intrinsic buffer"); return 0; }
        for (int32_t k = 0; k < len; k++) u[k] = s->v[start + k].i;
        arr->v[p++] = mk_str(vm, rt, u, len);
        start = i + 1;
    }
    *out = ref_of(arr);
    return 1;
}

/* A List<T> arrives at String.Join(IEnumerable<string>) as an object with its own fields. Rather
 * than materialise an enumerator for it, read the two fields that ARE its contents: `_items` and
 * `_size`. Slot order is declaration order, which is how every object in this runtime is laid out.
 * A type that is not a List<T> answers 0, and the caller refuses by name. */
static int list_items(wet_ilvm *vm, wobj *o, wobj **items, int32_t *count) {
    if (!o || o->kind != WOBJ_OBJ || !o->type_row) return 0;
    int save = vm->cur;
    if ((int)o->img != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, (int)o->img)) return 0;
    }
    wet_netmeta_type t;
    wet_netmeta_field flds[64];
    int nf = 0;
    if (wet_netmeta_type_row(vm->buf, vm->len, o->type_row, &t))
        nf = wet_netmeta_fields(vm->buf, vm->len, &t, flds, 64);
    int it = -1, sz = -1, slot = 0;
    for (int i = 0; i < nf; i++) {
        /* Slot order is the order of the INSTANCE fields: `_defaultCapacity` and `_emptyArray`
         * are static and take no slot in an object. */
        if (flds[i].flags & 0x0010) continue;
        if (!strcmp(flds[i].name, "_items")) it = slot;
        else if (!strcmp(flds[i].name, "_size")) sz = slot;
        slot++;
    }
    if ((int)o->img != save) {
        vm->img[o->img].rt = vm->rt;
        img_switch(vm, save);
    }
    if (it < 0 || sz < 0 || it >= o->n || sz >= o->n) return 0;
    wobj *a = obj_of(&o->v[it]);
    if (!a || a->kind != WOBJ_ARR) return 0;
    int32_t cnt = (int32_t)as_i(&o->v[sz]);
    if (cnt < 0 || cnt > a->n) return 0;
    *items = a;
    *count = cnt;
    return 1;
}

/* String.Join(string, string[]): the separator overload a program actually calls. Join(sep,
 * params object[]) would need each element's ToString, so it is refused by name. */
static int i_str_join(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2 || !is_str(&a[0])) { fail(vm, "NullReferenceException (String.Join on a null separator)"); return 0; }
    const wobj *sep = obj_of(&a[0]);
    wobj *arr = obj_of(&a[1]);
    int32_t cnt = arr && arr->kind == WOBJ_ARR ? arr->n : 0;
    if (!arr || arr->kind != WOBJ_ARR) {
        wobj *items = NULL;
        if (!list_items(vm, arr, &items, &cnt)) {
            char wj[220];
            snprintf(wj, sizeof wj, "String.Join over something that is neither an array nor a "
                                    "List<T> (kind=%d row=%u img=%u n=%d)",
                     arr ? (int)arr->kind : -1, arr ? (unsigned)arr->type_row : 0,
                     arr ? (unsigned)arr->img : 0, arr ? (int)arr->n : 0);
            fail(vm, wj);
            return 0;
        }
        arr = items;
    }
    size_t cap = (size_t)sep->n + 16, len = 0;
    int64_t *u = (int64_t *)malloc(cap * sizeof *u);
    if (!u) { fail(vm, "out of memory"); return 0; }
    int ok = 1;
    for (int32_t i = 0; i < cnt && ok; i++) {
        if (i > 0) {
            if (len + (size_t)sep->n + 1 > cap) {
                size_t nc = cap * 2 + (size_t)sep->n;
                int64_t *nu = (int64_t *)realloc(u, nc * sizeof *nu);
                if (!nu) { free(u); fail(vm, "out of memory"); return 0; }
                u = nu; cap = nc;
            }
            for (int32_t k = 0; k < sep->n; k++) u[len++] = sep->v[k].i;
        }
        if (arr->v[i].kind == ILV_REF && !obj_of(&arr->v[i])) continue;   /* a null element joins as "" */
        const wobj *e = obj_of(&arr->v[i]);
        if (!e) {
            /* Join(string, object[]) on a numeric array: each element's ToString is the type's
             * own default formatting, which fmt_prim already answers exactly. Anything else (an
             * arbitrary object's ToString) still needs a virtual dispatch and is refused. */
            wet_ilv cellv = arr->v[i], text;
            int pri = cellv.kind == ILV_I4 ? PRI_I4 : cellv.kind == ILV_I8 ? PRI_I8
                    : cellv.kind == ILV_R8 ? PRI_R8 : 0;
            if (!pri) {
                free(u);
                fail(vm, "String.Join over an array whose elements are neither strings nor numbers: "
                         "Join(string, object[]) would need each element's virtual ToString");
                return 0;
            }
            if (!fmt_prim(vm, rt, pri, cellv, &text)) { free(u); return 0; }
            e = obj_of(&text);
            if (!e) { free(u); fail(vm, "String.Join: formatting an element produced no string"); return 0; }
        }
        if (len + (size_t)e->n + 1 > cap) {
            size_t nc = cap * 2 + (size_t)e->n;
            int64_t *nu = (int64_t *)realloc(u, nc * sizeof *nu);
            if (!nu) { free(u); fail(vm, "out of memory"); return 0; }
            u = nu; cap = nc;
        }
        for (int32_t k = 0; k < e->n; k++) u[len++] = e->v[k].i;
    }
    if (len > STR_MAX) { free(u); fail(vm, "String.Join result longer than the intrinsic buffer"); return 0; }
    if (ok) *out = mk_str(vm, rt, u, (int)len);
    free(u);
    return ok;
}

/* ---- the runtime's own array members -------------------------------------------------
 * `int32[0...,0...]::Get/Set/.ctor` are InternalCalls on a type with no metadata row, so they
 * are keyed under "<array>". argv[0] is the array (hasthis), then the indices.
 */
static int i_arr_get(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) return intrin_raise(vm, rt, "System.NullReferenceException");
    int rank = nargs - 1;              /* argv[0] is the array; the rest are indices */
    int64_t k = mdarr_index(vm, arr, &a[1], rank);
    if (k < 0) return intrin_raise(vm, rt, "System.IndexOutOfRangeException");
    *out = arr->v[k];
    return 1;
}

static int i_arr_set(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    (void)out;
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) return intrin_raise(vm, rt, "System.NullReferenceException");
    int rank = nargs - 2;              /* argv[0] the array, argv[nargs-1] the value */
    if (rank < 1) { fail(vm, "array Set with no index"); return 0; }
    int64_t k = mdarr_index(vm, arr, &a[1], rank);
    if (k < 0) return intrin_raise(vm, rt, "System.IndexOutOfRangeException");
    arr->v[k] = a[nargs - 1];
    return 1;
}

static int i_arr_copy(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    (void)out;
    /* Array.Copy is InternalCall -- there is no IL anywhere for it -- and mscorlib's List`1
     * needs it the moment a list grows. The two shapes that exist in practice: (src, dst, len)
     * and (src, srcIdx, dst, dstIdx, len). Both copy element SLOTS, which is what an array of
     * this model's values is; a narrowing copy (int[] -> byte[]) is refused by name rather than
     * truncated, which is the one thing Array.Copy does that a slot copy does not. */
    /* Three shapes exist: (src, dst, len) and (src, srcIdx, dst, dstIdx, len) in the public
     * surface, plus mscorlib's own internal `(..., bool reliable)` -- six parameters -- which is
     * the one that actually gets called when a List<T> grows. `reliable` only changes which
     * exception a mismatched copy throws, and a mismatched copy is refused below either way. */
    wobj *src = obj_of(&a[0]);
    wobj *dst = obj_of((nargs == 3) ? &a[1] : &a[2]);
    int64_t si = (nargs == 3) ? 0 : as_i(&a[1]);
    int64_t di = (nargs == 3) ? 0 : as_i(&a[3]);
    int64_t len = as_i(&a[nargs == 3 ? 2 : 4]);
    if (!src || src->kind != WOBJ_ARR || !dst || dst->kind != WOBJ_ARR)
        return intrin_raise(vm, rt, "System.ArgumentException");
    if (si < 0 || di < 0 || len < 0 || si + len > src->n || di + len > dst->n)
        return intrin_raise(vm, rt, "System.ArgumentException");
    if (src->ek != dst->ek && src->ek != ILV_REF && dst->ek != ILV_REF) {
        static char why[200];   /* vm->error keeps the pointer past this frame */
        snprintf(why, sizeof why, "Array.Copy between arrays of different element kinds (%d -> "
                 "%d): a narrowing or widening copy is not a slot copy", (int)src->ek, (int)dst->ek);
        fail(vm, why);
        return 0;
    }
    if (src == dst && di > si) {
        for (int64_t i = len - 1; i >= 0; i--) dst->v[di + i] = copy_val(vm, rt, src->v[si + i]);
    } else {
        for (int64_t i = 0; i < len; i++) dst->v[di + i] = copy_val(vm, rt, src->v[si + i]);
    }
    return 1;
}

static int i_arr_rank(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    (void)rt; (void)nargs;
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "Rank on a non-array"); return 0; }
    out->kind = ILV_I4;
    out->i = (arr->rank > 1) ? arr->rank : 1;
    return 1;
}

static int i_arr_getlength(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    (void)nargs;
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "GetLength on a non-array"); return 0; }
    int64_t d = as_i(&a[1]);
    int rank = (arr->rank > 1) ? arr->rank : 1;
    if (d < 0 || d >= rank) return intrin_raise(vm, rt, "System.IndexOutOfRangeException");
    out->kind = ILV_I4;
    out->i = (arr->dims && rank > 1) ? arr->dims[d] : arr->n;
    return 1;
}

static int i_arr_length(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    (void)rt; (void)nargs;
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "Length on a non-array"); return 0; }
    out->kind = ILV_I4;
    out->i = arr->n;              /* the TOTAL element count, as System.Array.Length is */
    return 1;
}

static int i_arr_address(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    /* `m[1,2] = 7` on a multi-dimensional array compiles to `::Address(i,j)` followed by
     * stind.i4, so the address has to exist. It does: an array element IS a wet_ilv slot, which
     * is exactly what ILV_ADDR points at (see addr_of), so a byref into an array is the same
     * representation as a byref to a field or a local -- no new value kind and no raw bytes. */
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) return intrin_raise(vm, rt, "System.NullReferenceException");
    int rank = nargs - 1;
    int64_t k = mdarr_index(vm, arr, &a[1], rank);
    if (k < 0) return intrin_raise(vm, rt, "System.IndexOutOfRangeException");
    *out = addr_of(&arr->v[k]);
    return 1;
}

/* String.FastAllocateString(int): the BCL's own string allocation, `internal static`, called
 * by mscorlib's IL wherever a string is built (FormatHelper's StringBuilder, Exception's
 * message assembly). It is an InternalCall because only the runtime can make a String object,
 * which is exactly what this is; the characters are zero until the caller writes them, as the
 * CLR leaves them. */
static int i_str_fastalloc(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    int64_t len = as_i(&a[0]);
    if (len < 0) return intrin_raise(vm, rt, "System.OutOfMemoryException");
    if (len > STR_MAX) { fail(vm, "FastAllocateString longer than the intrinsic buffer"); return 0; }
    wobj *s = obj_new(vm, rt, WOBJ_STR, 0, (int32_t)len, 0);
    if (!s) { fail(vm, "out of memory"); return 0; }
    *out = ref_of(s);
    return 1;
}

/* ---- System.Environment.GetResourceString ------------------------------------------
 * The BCL builds default exception messages out of mscorlib's embedded .resources stream
 * ("Specified argument was out of the range of valid values."), so a program that throws
 * `new ArgumentOutOfRangeException("x")` refused at GetResourceFromDefault -- an InternalCall
 * with no IL anywhere. The stream is in the image, so the answer is the image's own text.
 *
 * The key is looked up in every loaded image, because the caller may be mscorlib's IL asking
 * about its own resources. A key that is in no image is refused BY NAME rather than answered
 * with an empty string, and a stream that cannot be read is reported as that, not as "missing".
 */
static int i_env_resstring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    if (!is_str(&a[0])) {
        fail(vm, "Environment.GetResourceString with a non-string key: this intrinsic does not "
                 "dispatch ToString");
        return 0;
    }
    const wobj *s = obj_of(&a[0]);
    char key[512];
    if (s->n < 0 || (size_t)s->n >= sizeof key) {
        fail(vm, "Environment.GetResourceString with a key longer than 511 characters");
        return 0;
    }
    for (int32_t i = 0; i < s->n; i++) key[i] = (char)(s->v[i].i & 0x7F);
    key[s->n] = 0;
    char val[2048];
    int unreadable = 0;
    for (int k = 0; k < vm->nimg; k++) {
        const uint8_t *b = (k == vm->cur) ? vm->buf : vm->img[k].buf;
        size_t bl = (k == vm->cur) ? vm->len : vm->img[k].len;
        if (!b) continue;
        int r = wet_netmeta_resource_string(b, bl, key, val, sizeof val);
        if (r == 1) {
            int len = (int)strlen(val);
            int64_t u[2048];
            for (int i = 0; i < len; i++) u[i] = (unsigned char)val[i];
            *out = mk_str(vm, rt, u, len);
            return 1;
        }
        if (r < 0) unreadable = 1;
    }
    if (unreadable) {
        fail(vm, "Environment.GetResourceString: a loaded image has a resource stream this "
                 "reader cannot parse (not a RuntimeResourceSet, or truncated)");
        return 0;
    }
    char why[512];
    snprintf(why, sizeof why, "Environment.GetResourceString: no resource named '%.200s' in any "
             "loaded image", key);
    fail(vm, why);
    return 0;
}

/* ---- System.Type, as far as a program can observe it without reflection ------------
 * `GetType()` is InternalCall in mscorlib, so `e.GetType().Name` refused and a program that
 * prints what it caught stopped there. What such a program uses is a NAME, so the value this
 * returns is a type token: an object marked with the represented type's row and image, which
 * get_Name, get_FullName, ToString and Equals answer. Every other member of System.Type is
 * refused by name rather than answered with something that is not a Type.
 */
static wobj *type_token(wet_ilv v, uint8_t mark) {
    wobj *o = obj_of(&v);
    return (o && o->kind == WOBJ_BOX && o->ek == mark) ? o : NULL;
}

/* The full name of the type an object carries, read from the metadata of THAT object's image:
 * a framework exception's row means nothing in this image's type table. */
static int full_name_of(wet_ilvm *vm, const wobj *o, char *out, size_t cap) {
    if (!o || !o->type_row) return 0;
    if (o->img == vm->cur)
        return wet_netmeta_token_name(vm->buf, vm->len, (0x02u << 24) | o->type_row, out, cap);
    for (int k = 0; k < vm->nimg; k++)
        if (k == o->img)
            return wet_netmeta_token_name(vm->img[k].buf, vm->img[k].len,
                                          (0x02u << 24) | o->type_row, out, cap);
    return 0;
}

/* The name of an OBJECT's type: the open name, plus the instantiation's arguments when the object
 * recorded them. `Console.WriteLine(new Foo<int>())` and `"x" + new Bar<int>()` both reach
 * Object.ToString, and its answer is the type's ToString -- the CLOSED name. Naming only the open
 * row printed "Foo`1" where the CLR prints "Foo`1[System.Int32]", which is a wrong value: two
 * different instantiations with one name. The arguments are TOKENS, as `objgen_record` stored them
 * from the call site's TypeSpec, so `enc_type_name` names each one. */
static int obj_full_name(wet_ilvm *vm, const wobj *o, char *out, size_t cap) {
    /* type_full_in, not full_name_of: a NESTED type's full name carries its declaring type
     * ("Foo`1+ConcatNode"), and wet_netmeta_token_name answers only the leaf ("ConcatNode"). The
     * nested form is the one the CLR prints and the one the arguments attach to. */
    if (!o || !o->type_row || !type_full_in(vm, (int)o->img, o->type_row, out, cap)) return 0;
    uint32_t t[4];
    int8_t im[4];
    int n = objgen_of(o, t, im);
    if (n <= 0) return 1;
    char args[WET_NET_NAME_MAX * 4];
    args[0] = 0;
    for (int i = 0; i < n && i < 4; i++) {
        char one[WET_NET_NAME_MAX * 2];
        /* An argument this runtime cannot name leaves the OPEN name in place: a shorter name is
         * still true about the type, a guessed one would not be. */
        if (!enc_type_name(vm, t[i], im[i], one, sizeof one)) return 1;
        size_t used = strlen(args);
        snprintf(args + used, sizeof args - used, "%s%s", i ? "," : "", one);
    }
    char both[WET_NET_NAME_MAX * 6];
    snprintf(both, sizeof both, "%s[%s]", out, args);
    snprintf(out, cap, "%s", both);
    return 1;
}

/* A type token: the object `GetType()` answers and `ldtoken` pushes. Its row and image name the
 * type; `Name`/`FullName`/`ToString` read them (see i_type_name). */
static uint32_t decode_type_arg(wet_ilvm *vm, const uint8_t *tb, size_t tn, size_t *o, int8_t *img);

/* A box of a STRUCT holds one slot: the struct itself, as a wet_ilv pointing at a WOBJ_VAL.
 * When a call hands this runtime a BOX where the CLI hands it an unboxed managed pointer (an
 * interface call on a boxed struct does exactly that), the field being read belongs to the
 * struct inside -- so a field access on a one-slot box of a VAL is the same question asked one
 * level down. Reading the box's own slot instead answered `square -1334893392`. */
static wobj *unbox_val(wobj *o) {
    if (o && o->kind == WOBJ_BOX && o->n == 1) {
        wobj *in = obj_of(&o->v[0]);
        if (in && (in->kind == WOBJ_VAL || in->kind == WOBJ_OBJ)) return in;
    }
    return o;
}

static wobj *mk_type_token(wet_ilvm *vm, wet_rt *rt, uint32_t row, int img) {
    wobj *tt = obj_new(vm, rt, WOBJ_BOX, row, 0, 0xFF);   /* ek 0xFF marks a type token */
    if (!tt) return NULL;
    tt->img = (uint8_t)img;
    tt->pri = 0;
    return tt;
}

/* The same token, but for a generic INSTANTIATION: `pri` marks it and each argument takes two
 * slots -- the encoded type (`targ` encoding) and its image -- so `IsAssignableFrom` can compare
 * `IEquatable<TKey>` against `Int32`'s own `IEquatable<int32>` instead of only the open names. */
static wobj *mk_type_token_inst(wet_ilvm *vm, wet_rt *rt, uint32_t row, int img,
                                const uint32_t *args, const int8_t *aimgs, int nargs) {
    wobj *tt = obj_new(vm, rt, WOBJ_BOX, row, (uint8_t)(nargs > 0 ? 2 * nargs : 0), 0xFF);
    if (!tt) return NULL;
    tt->img = (uint8_t)img;
    tt->pri = 1;
    for (int i = 0; i < nargs; i++) {
        wet_ilv tk;
        memset(&tk, 0, sizeof tk);
        tk.kind = ILV_I4;
        tk.i = (int64_t)args[i];
        tk.d = 0;
        tt->v[2 * i] = tk;
        wet_ilv ti;
        memset(&ti, 0, sizeof ti);
        ti.kind = ILV_I4;
        ti.i = (int64_t)aimgs[i];
        ti.d = 0;
        tt->v[2 * i + 1] = ti;
    }
    return tt;
}

/* The (row, image) a TypeRef names. A name that matches more than one type in an image is
 * refused rather than guessed at -- nested types share their own name with their cousins. */
static int type_row_of_name(wet_ilvm *vm, const char *tns, const char *tnm, uint32_t *row_out,
                           int *img_out, char *why, size_t whycap) {
    int hits = 0;
    for (int k = 0; k < vm->nimg; k++) {
        int save = vm->cur;
        if (k != save) {
            vm->img[save].rt = vm->rt;
            if (!img_switch(vm, k)) continue;
        }
        wet_netmeta m;
        if (wet_netmeta_parse(vm->buf, vm->len, &m)) {
            int cap = (int)m.nrows_typedef + 4;
            wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
            int nt = ts ? wet_netmeta_types(vm->buf, vm->len, ts, cap) : 0;
            for (int i = 0; i < nt; i++) {
                if (strcmp(ts[i].name, tnm) || strcmp(ts[i].ns, tns)) continue;
                hits++;
                if (getenv("WET_TRACE"))
                    fprintf(stderr, "[typename] '%s.%s' hit img=%d row=%u flags=0x%08X\n", tns, tnm,
                            k, ts[i].row, ts[i].flags);
                *row_out = ts[i].row;
                *img_out = k;
            }
            free(ts);
        }
        if (k != save) {
            vm->img[k].rt = vm->rt;
            img_switch(vm, save);
        }
    }
    if (hits == 1) return 1;
    if (why && whycap)
        snprintf(why, whycap, hits ? "%s.%s names %d types: the type handle is ambiguous"
                                   : "%s.%s is not defined in any loaded image", tns, tnm, hits);
    return 0;
}

static int type_row_of_typeref(wet_ilvm *vm, uint32_t tr, uint32_t *row_out, int *img_out,
                               char *why, size_t whycap) {
    char tns[WET_NET_NAME_MAX], tnm[WET_NET_NAME_MAX];
    if (!wet_netmeta_typeref_name(vm->buf, vm->len, tr, tns, sizeof tns, tnm, sizeof tnm)) return 0;
    return type_row_of_name(vm, tns, tnm, row_out, img_out, why, whycap);
}

static int type_row_by_fullname(wet_ilvm *vm, const char *full, uint32_t *row, int *img);

static int i_obj_gettype(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wobj *o = obj_of(&a[0]);
    if (!o) { fail(vm, "NullReferenceException (GetType on null)"); return 0; }
    if (!o->type_row && o->kind == WOBJ_BOX && o->pri) {
        /* A boxed primitive deliberately carries no type row -- a row makes Int32.Equals' IL
         * compare types instead of values -- but GetType still has to answer, and the box
         * records which primitive it holds. */
        static const char *pn[] = { NULL, "System.Boolean", "System.Char", "System.SByte",
                                    "System.Byte", "System.Int16", "System.UInt16", "System.Int32",
                                    "System.UInt32", "System.Int64", "System.UInt64",
                                    "System.Single", "System.Double" };
        const char *full = (o->pri < (int)(sizeof pn / sizeof pn[0])) ? pn[o->pri] : NULL;
        uint32_t row2 = 0;
        int img2 = (int)vm->cur;
        if (full && type_row_by_fullname(vm, full, &row2, &img2)) {
            o->type_row = row2;
            o->img = (uint8_t)img2;
        }
    }
    if (!o->type_row && o->kind == WOBJ_STR) {
        uint32_t row3 = 0;
        int img3 = (int)vm->cur;
        if (type_row_by_fullname(vm, "System.String", &row3, &img3)) {
            o->type_row = row3;
            o->img = (uint8_t)img3;
        }
    }
    if (!o->type_row) {
        fail(vm, "GetType on an object with no type row: this interpreter cannot name its type");
        return 0;
    }
    /* An object of a GENERIC INSTANTIATION knows its arguments (they are recorded when it was
     * constructed), and `GetType()` must answer the CLOSED type: `typeof` and the CLR both say
     * `List`1[D]`, and a token that carried only the open row printed `List`1` -- two different
     * types with one name. */
    uint32_t gtk9[4];
    int8_t gimg9[4];
    int gn9 = 0;
    if (o->gin > 0 && o->gin <= g_nobjgen) {           /* bounded: the table holds up to 8 */
        const objgen *g9 = &g_objgen[o->gin - 1];
        gn9 = g9->n > 4 ? 4 : g9->n;
        for (int j9 = 0; j9 < gn9; j9++) { gtk9[j9] = g9->t[j9]; gimg9[j9] = g9->img[j9]; }
    }
    wobj *tt = gn9 > 0 ? mk_type_token_inst(vm, rt, o->type_row, o->img, gtk9, gimg9, gn9)
                       : mk_type_token(vm, rt, o->type_row, o->img);
    if (!tt) { fail(vm, "out of memory"); return 0; }
    *out = ref_of(tt);
    return 1;
}

/* The rest of System.Type's shape questions. `Type.IsValueType` and friends are ordinary IL
 * properties whose bodies call the InternalCalls *Impl methods -- so the missing piece is the
 * native, not the property, and the answer is a fact about the TypeDef row the token carries.
 * The receiver of an *Impl call is the RuntimeType the token was wrapped in, so the row and image
 * are read the same way the named properties read them. */
static int type_marker_row(wet_ilvm *vm, wet_ilv *a, uint32_t *row, wet_rt **rt2, int *save,
                           int *switched) {
    wobj *tt = obj_of(&a[0]);
    if (!tt || tt->ek != 0xFF) return 0;
    *row = tt->type_row;
    *save = vm->cur;
    *switched = ((int)tt->img != *save);
    if (*switched) {
        vm->img[*save].rt = vm->rt;
        if (!img_switch(vm, (int)tt->img)) return 0;
    }
    *rt2 = rt_get(vm);
    return 1;
}

static void type_marker_done(wet_ilvm *vm, int save, int switched) {
    if (!switched) return;
    vm->img[vm->cur].rt = vm->rt;
    img_switch(vm, save);
}

static int prim_of_name(const char *nm);
static int type_row_by_fullname(wet_ilvm *vm, const char *full, uint32_t *row, int *img);

static int i_type_isvaluetype_impl(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "Type.IsValueTypeImpl with no receiver"); return 0; }
    uint32_t row = 0;
    wet_rt *r2 = NULL;
    int save = 0, sw = 0;
    if (!type_marker_row(vm, a, &row, &r2, &save, &sw)) {
        fail(vm, "Type.IsValueTypeImpl on something that is not a type handle");
        return 0;
    }
    int isv = r2 && row && row <= (uint32_t)r2->ntypes && r2->isval[row];
    type_marker_done(vm, save, sw);
    out->kind = ILV_I4;
    out->i = isv ? 1 : 0;
    out->d = 0;
    return 1;
}

static int i_type_isprimitive_impl(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "Type.IsPrimitiveImpl with no receiver"); return 0; }
    uint32_t row = 0;
    wet_rt *r2 = NULL;
    int save = 0, sw = 0;
    if (!type_marker_row(vm, a, &row, &r2, &save, &sw)) {
        fail(vm, "Type.IsPrimitiveImpl on something that is not a type handle");
        return 0;
    }
    char ns[WET_NET_NAME_MAX], nm[WET_NET_NAME_MAX], full[2 * WET_NET_NAME_MAX + 2];
    int prim = 0;
    wet_netmeta_type t;
    if (wet_netmeta_type_row(vm->buf, vm->len, row, &t)) {
        snprintf(full, sizeof full, "%s%s%s", t.ns, t.ns[0] ? "." : "", t.name);
        prim = prim_of_name(full) != 0;
    }
    (void)ns; (void)nm;
    type_marker_done(vm, save, sw);
    out->kind = ILV_I4;
    out->i = prim;
    out->d = 0;
    return 1;
}


static int i_type_isarray_impl(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt;
    wobj *tt = (n >= 1) ? obj_of(&a[0]) : NULL;
    /* pri 2 marks the handle `ldtoken int32[]` made: the marker names the ELEMENT type and says
     * with pri that the type being asked about is the array of it. */
    out->kind = ILV_I4;
    out->i = (tt && tt->ek == 0xFF && tt->pri == 2) ? 1 : 0;
    out->d = 0;
    return 1;
}

/* HasElementType is true for arrays, byrefs and pointers. This runtime makes a handle only for an
 * array (ek 0xFF, pri 2 -- see i_type_isarray_impl); it never makes a byref or a pointer handle, so
 * the array test IS the whole answer here rather than a guess about markers it cannot produce. */
static uint8_t enum_underlying_kind(wet_ilvm *vm, uint32_t trow);
/* The raw ELEMENT TYPE of the enum's `value__` signature (0x06 Int32, 0x08 ... ). The storage
 * helper above answers an ILV_* class, which loses the distinction between Int16 and Int32 -- and
 * GetEnumUnderlyingType has to hand back the exact primitive. */
static uint8_t enum_underlying_et(wet_ilvm *vm, uint32_t trow) {
    wet_netmeta_type t;
    if (!wet_netmeta_type_row(vm->buf, vm->len, trow, &t)) return 0;
    wet_netmeta_field flds[64];
    int nf = wet_netmeta_fields(vm->buf, vm->len, &t, flds, 64);
    for (int i = 0; i < nf; i++) {
        if (strcmp(flds[i].name, "value__")) continue;
        const uint8_t *b = NULL;
        size_t n = 0;
        if (!wet_netmeta_blob(vm->buf, vm->len, flds[i].sig_idx, &b, &n) || n < 2) return 0;
        if (b[0] != 0x06) return 0;          /* FIELD */
        return b[1];                          /* the element type, exactly as written */
    }
    return 0;
}


/* Type.GetEnumUnderlyingType(): the type of the enum's `value__` field, which this runtime already
 * reads to size an enum's storage (enum_underlying_kind). The CLR's answer is a Type, so the
 * element kind is turned back into the boxed primitive's TypeDef and handed out as a handle. */
static int i_type_getenumunderlying(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    wobj *tt = (n >= 1) ? obj_of(&a[0]) : NULL;
    if (!tt || !tt->type_row) {
        fail(vm, "GetEnumUnderlyingType on a receiver that is not a type token");
        return 0;
    }
    static const struct { uint8_t e; const char *full; } prim[] = {
        {0x04, "System.SByte"}, {0x05, "System.Byte"}, {0x06, "System.Int16"},
        {0x07, "System.UInt16"}, {0x08, "System.Int32"}, {0x09, "System.UInt32"},
        {0x0A, "System.Int64"}, {0x0B, "System.UInt64"}, {0x03, "System.Char"},
        {0x02, "System.Boolean"},
    };
    /* The enum's TypeDef lives in the TOKEN's image, not necessarily the running one: dtest-005
     * hands `typeof(T)` a type from its own assembly while mscorlib is current, and reading row 153
     * of the wrong image answered kind 0x00 -- a refusal with the wrong reason. */
    int save_img = (int)vm->cur;
    uint8_t ek = 0;
    if ((int)tt->img != save_img) {
        vm->img[save_img].rt = vm->rt;
        if (img_switch(vm, tt->img)) {
            ek = enum_underlying_et(vm, tt->type_row);
            vm->img[tt->img].rt = vm->rt;
            img_switch(vm, save_img);
        }
    } else {
        ek = enum_underlying_et(vm, tt->type_row);
    }
    const char *full = NULL;
    for (size_t i = 0; i < sizeof prim / sizeof prim[0]; i++)
        if (prim[i].e == ek) full = prim[i].full;
    if (!full) {
        char why[128];
        snprintf(why, sizeof why, "GetEnumUnderlyingType: element kind 0x%02X has no primitive here "
                 "(row=%u img=%d cur=%d)", (unsigned)ek, (unsigned)tt->type_row, (int)tt->img,
                 (int)vm->cur);
        fail(vm, why);
        return 0;
    }
    uint32_t row = 0;
    int img = (int)vm->cur;                 /* the primitive is mscorlib's */
    char why2[160];
    why2[0] = 0;
    if (!type_row_of_name(vm, "System", full + 7, &row, &img, why2, sizeof why2)) {
        fail(vm, why2[0] ? why2 : "GetEnumUnderlyingType: the primitive has no TypeDef here");
        return 0;
    }
    wobj *t = mk_type_token(vm, rt, row, img);
    if (!t) { fail(vm, "out of memory"); return 0; }
    *out = ref_of(t);
    return 1;
}

static int i_type_haselement(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_type_isarray_impl(vm, rt, a, n, out);
}


static int i_type_issealed(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "Type.get_IsSealed with no receiver"); return 0; }
    uint32_t row = 0;
    wet_rt *r2 = NULL;
    int save = 0, sw = 0;
    if (!type_marker_row(vm, a, &row, &r2, &save, &sw)) {
        fail(vm, "Type.get_IsSealed on something that is not a type handle");
        return 0;
    }
    wet_netmeta_type t;
    int sealed = 0;
    if (wet_netmeta_type_row(vm->buf, vm->len, row, &t)) sealed = (t.flags & 0x0100u) != 0;
    type_marker_done(vm, save, sw);
    out->kind = ILV_I4;
    out->i = sealed;
    out->d = 0;
    return 1;
}

static int i_type_isclass(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "Type.get_IsClass with no receiver"); return 0; }
    uint32_t row = 0;
    wet_rt *r2 = NULL;
    int save = 0, sw = 0;
    if (!type_marker_row(vm, a, &row, &r2, &save, &sw)) {
        fail(vm, "Type.get_IsClass on something that is not a type handle");
        return 0;
    }
    wet_netmeta_type t;
    int isv = r2 && row && row <= (uint32_t)r2->ntypes && r2->isval[row];
    int iface = 0;
    if (wet_netmeta_type_row(vm->buf, vm->len, row, &t)) iface = (t.flags & 0x0020u) != 0;
    type_marker_done(vm, save, sw);
    out->kind = ILV_I4;
    out->i = (!isv && !iface) ? 1 : 0;
    out->d = 0;
    return 1;
}

static int i_type_basetype(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "Type.get_BaseType with no receiver"); return 0; }
    uint32_t row = 0;
    wet_rt *r2 = NULL;
    int save = 0, sw = 0;
    if (!type_marker_row(vm, a, &row, &r2, &save, &sw)) {
        fail(vm, "Type.get_BaseType on something that is not a type handle");
        return 0;
    }
    uint32_t etok = wet_netmeta_type_extends_token(vm->buf, vm->len, row);
    int img_here = vm->cur;
    type_marker_done(vm, save, sw);
    if (!etok) {
        memset(out, 0, sizeof *out);              /* object itself has no base */
        return 1;
    }
    uint32_t brow2 = 0;
    int bimg = img_here;
    uint32_t tbl = (etok >> 24) & 0xFF, r3 = etok & 0x00FFFFFFu;
    if (tbl == 0x02) { brow2 = r3; bimg = img_here; }
    else if (tbl == 0x01) {
        int save4 = vm->cur;
        if (img_here != save4) {
            vm->img[save4].rt = vm->rt;
            if (!img_switch(vm, img_here)) {
                fail(vm, "Type.get_BaseType: cannot switch to the image the type lives in");
                return 0;
            }
        }
        char why5[192];
        why5[0] = 0;
        int got = type_row_of_typeref(vm, r3, &brow2, &bimg, why5, sizeof why5);
        if (img_here != save4) { vm->img[img_here].rt = vm->rt; img_switch(vm, save4); }
        if (!got) {
            char w6[256];
            snprintf(w6, sizeof w6, "Type.get_BaseType: the base type reference does not resolve%s%s",
                     why5[0] ? ": " : "", why5);
            fail(vm, w6);
            return 0;
        }
    } else {
        fail(vm, "Type.get_BaseType: the base is not a TypeDef or TypeRef");
        return 0;
    }
    wobj *mk = mk_type_token(vm, rt_get(vm), brow2, (uint8_t)bimg);
    if (!mk) { fail(vm, "out of memory"); return 0; }
    *out = ref_of(mk);
    return 1;
}

/* Type.GetTypeFromHandle(handle): the handle `ldtoken` pushed IS the type token this runtime
 * uses (its ek is 0xFF), so the answer is that token. A handle arrives either as the token itself
 * or wrapped in a one-slot RuntimeTypeHandle struct, depending on how the IL carried it; anything
 * else is refused rather than read as a type. */
/* ---- MethodInfo and ParameterInfo --------------------------------------------------------
 * Both are metadata ROWS and nothing else has to be stored: a method's name, flags and parameter
 * range, and a parameter's name and position, are all in the image. A method token is a WOBJ_BOX
 * with ek 0xFD (a type token is 0xFF) and a parameter token one with ek 0xFC; the row lives in
 * type_row and the image in `img`, exactly as for a type. */
static wobj *mk_row_token(wet_ilvm *vm, wet_rt *rt, uint32_t row, int img, uint8_t ek) {
    wobj *m = obj_new(vm, rt, WOBJ_BOX, row, 0, ek);
    if (m) { m->img = (uint8_t)img; m->pri = 0; }
    return m;
}
/* An ASCII view of a string value, for matching a NAME against metadata. Names in metadata are
 * UTF-8 and an identifier that a program asks for by name is ASCII in every case here. */
static int str_ascii_of(wet_ilv v, char *buf, size_t cap) {
    buf[0] = 0;
    if (!is_str(&v)) return 0;
    wobj *o = obj_of(&v);
    if (!o) return 0;
    size_t k = 0;
    for (int32_t i = 0; i < o->n && k + 1 < cap; i++) {
        int64_t u = o->v[i].i;
        buf[k++] = (u > 0 && u < 0x80) ? (char)u : '?';
    }
    buf[k] = 0;
    return 1;
}
static int method_row_of_token(wet_ilv v, wobj **out) {
    wobj *o = obj_of(&v);
    if (!o || o->kind != WOBJ_BOX || o->ek != 0xFD) return 0;
    *out = o;
    return 1;
}
static int i_type_getmethodimpl(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "GetMethodImpl with fewer than two arguments"); return 0; }
    wobj *tt = type_token(a[0], 0xFF);
    if (!tt) { fail(vm, "GetMethodImpl on a receiver that is not a type handle"); return 0; }
    char want[WET_NET_NAME_MAX * 2];
    if (!str_ascii_of(a[1], want, sizeof want) || !want[0]) {
        fail(vm, "GetMethodImpl without a name: this runtime resolves methods by NAME only, and a "
                 "null name selects by binding flags alone");
        return 0;
    }
    uint32_t bf = 0;
    if (n >= 3) bf = (uint32_t)as_i(&a[2]);
    int allow_nonpub = (bf & 0x20u) != 0;              /* BindingFlags.NonPublic */
    int only_static = (bf & 0x08u) != 0 && !(bf & 0x04u);
    int only_inst = (bf & 0x04u) != 0 && !(bf & 0x08u);
    uint32_t trow = tt->type_row;
    int timg = (int)tt->img;
    wet_rt *trt = rt_for(vm, timg);
    if (!trt || !trow || trow > (uint32_t)trt->ntypes) {
        fail(vm, "GetMethodImpl on a type this runtime does not have in a loaded image");
        return 0;
    }
    wet_netmeta_method ms[64];
    int save = vm->cur, sw = (timg != save);
    if (sw && !img_switch(vm, timg)) { fail(vm, "GetMethodImpl: cannot switch image"); return 0; }
    int nm = wet_netmeta_methods(vm->buf, vm->len, &trt->types[trow - 1], ms, 64);
    int found = -1;
    for (int i = 0; i < nm && found < 0; i++) {
        int is_static = (ms[i].flags & 0x0010u) != 0;
        int is_pub = (ms[i].flags & 0x0007u) == 0x0006u;
        if (!is_pub && !allow_nonpub) continue;
        if (only_static && !is_static) continue;
        if (only_inst && is_static) continue;
        const char *mn = ms[i].name;
        size_t wl = strlen(want);
        if (!strcmp(mn, want)) { found = i; break; }
        /* `GetMethod ("I.Clear")` names an EXPLICIT interface implementation, whose metadata name
         * is the fully qualified one. */
        size_t ml = strlen(mn);
        if (ml > wl && mn[ml - wl - 1] == '.' && !strcmp(mn + ml - wl, want)) found = i;
    }
    if (sw) img_switch(vm, save);
    if (found < 0) {                                  /* not found: a null reference, as the CLR */
        memset(out, 0, sizeof *out);
        out->kind = ILV_I4;
        return 1;
    }
    wobj *m = mk_row_token(vm, rt, ms[found].row, timg, 0xFD);
    if (!m) { fail(vm, "out of memory"); return 0; }
    *out = ref_of(m);
    return 1;
}
static int i_method_getparameters(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wobj *m = NULL;
    if (!method_row_of_token(a[0], &m)) {
        fail(vm, "GetParameters on a receiver that is not a method this runtime produced");
        return 0;
    }
    /* type_row holds a MethodDef row here, NOT a TypeDef row: comparing it against ntypes asked
     * a method row of 5 to be a type of an image that declares 3. `wet_netmeta_method_at` below
     * is the check that matters. */
    wet_rt *mrt = rt_for(vm, (int)m->img);
    if (!mrt || !m->type_row) {
        fail(vm, "GetParameters: the method row is not in a loaded image");
        return 0;
    }
    wet_netmeta_method md;
    int save = vm->cur, sw = ((int)m->img != save);
    if (sw && !img_switch(vm, (int)m->img)) { fail(vm, "GetParameters: cannot switch image"); return 0; }
    int okm = wet_netmeta_method_at(vm->buf, vm->len, m->type_row, &md);
    if (!okm) { if (sw) img_switch(vm, save); fail(vm, "GetParameters: method row missing"); return 0; }
    uint32_t first = md.param_first, last = md.param_last;
    int cnt = 0;
    uint32_t rows[32];
    for (uint32_t r = first; first && r <= last && cnt < 32; r++) {
        char pn[WET_NET_NAME_MAX];
        uint32_t sq = 0;
        if (!wet_netmeta_param_at(vm->buf, vm->len, r, pn, sizeof pn, NULL, &sq)) continue;
        if (sq == 0) continue;                        /* the RETURN parameter has sequence 0 */
        rows[cnt++] = r;
    }
    if (sw) img_switch(vm, save);
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, (uint8_t)(cnt ? cnt : 1), ILV_REF);
    if (!arr) { fail(vm, "out of memory"); return 0; }
    arr->n = (uint32_t)cnt;
    for (int i = 0; i < cnt; i++) {
        wobj *p = mk_row_token(vm, rt, rows[i], (int)m->img, 0xFC);
        if (!p) { fail(vm, "out of memory"); return 0; }
        arr->v[i] = ref_of(p);
    }
    *out = ref_of(arr);
    return 1;
}
static int i_param_name(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wobj *o = obj_of(&a[0]);
    if (!o || o->ek != 0xFC) { fail(vm, "ParameterInfo.get_Name on something that is not a parameter"); return 0; }
    char pn[WET_NET_NAME_MAX];
    pn[0] = 0;
    int save = vm->cur, sw = ((int)o->img != save);
    if (sw && !img_switch(vm, (int)o->img)) { fail(vm, "get_Name: cannot switch image"); return 0; }
    (void)wet_netmeta_param_at(vm->buf, vm->len, o->type_row, pn, sizeof pn, NULL, NULL);
    if (sw) img_switch(vm, save);
    int64_t u[WET_NET_NAME_MAX];
    int len = (int)strlen(pn);
    for (int i = 0; i < len; i++) u[i] = (unsigned char)pn[i];
    *out = mk_str(vm, rt, u, len);
    return 1;
}
static int i_param_position(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)n;
    wobj *o = obj_of(&a[0]);
    if (!o || o->ek != 0xFC) { fail(vm, "ParameterInfo.get_Position on something that is not a parameter"); return 0; }
    uint32_t sq = 0;
    int save = vm->cur, sw = ((int)o->img != save);
    if (sw && !img_switch(vm, (int)o->img)) { fail(vm, "get_Position: cannot switch image"); return 0; }
    (void)wet_netmeta_param_at(vm->buf, vm->len, o->type_row, NULL, 0, NULL, &sq);
    if (sw) img_switch(vm, save);
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = (int64_t)sq - 1;
    return 1;
}
static int i_method_attributes(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)n;
    wobj *m = NULL;
    if (!method_row_of_token(a[0], &m)) {
        fail(vm, "get_Attributes on a receiver that is not a method this runtime produced");
        return 0;
    }
    wet_netmeta_method md;
    int save = vm->cur, sw = ((int)m->img != save);
    if (sw && !img_switch(vm, (int)m->img)) { fail(vm, "get_Attributes: cannot switch image"); return 0; }
    int okm = wet_netmeta_method_at(vm->buf, vm->len, m->type_row, &md);
    if (sw) img_switch(vm, save);
    if (!okm) { fail(vm, "get_Attributes: method row missing"); return 0; }
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = (int64_t)md.flags;
    return 1;
}
static int i_method_name(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wobj *m = NULL;
    if (!method_row_of_token(a[0], &m)) return 0;
    wet_netmeta_method md;
    int save = vm->cur, sw = ((int)m->img != save);
    if (sw && !img_switch(vm, (int)m->img)) return 0;
    int okm = wet_netmeta_method_at(vm->buf, vm->len, m->type_row, &md);
    if (sw) img_switch(vm, save);
    if (!okm) { fail(vm, "MemberInfo.get_Name: method row missing"); return 0; }
    int64_t u[WET_NET_NAME_MAX];
    int len = (int)strlen(md.name);
    for (int i = 0; i < len; i++) u[i] = (unsigned char)md.name[i];
    *out = mk_str(vm, rt, u, len);
    return 1;
}

static int i_type_fromhandle(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "Type.GetTypeFromHandle with no handle"); return 0; }
    wet_ilv v = a[0];
    wet_ilv *cell = cell_of(&v);
    if (cell) v = *cell;
    wobj *o = obj_of(&v);
    if (o && o->kind == WOBJ_VAL && o->n >= 1) {
        wobj *inner = obj_of(&o->v[0]);
        if (inner) o = inner;
    }
    if (!o || o->ek != 0xFF) {
        fail(vm, "Type.GetTypeFromHandle on a value that is not a type handle this runtime made "
                 "from ldtoken");
        return 0;
    }
    *out = ref_of(o);
    return 1;
}

/* A type token's own TypeDef, in ITS image: (row, image) plus whether the type declares generic
 * parameters. Used by the System.Type members, which must answer about the token's type and not
 * about whatever image happens to be current. */
static int token_type_info(wet_ilvm *vm, wobj *tt, uint32_t *row, int *img, int *nparams) {
    if (!tt || tt->ek != 0xFF) return 0;
    *row = tt->type_row;
    *img = (int)tt->img;
    int save = vm->cur;
    if (*img != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, *img)) return 0;
    }
    *nparams = wet_netmeta_type_generic_params(vm->buf, vm->len, *row);
    if (*img != save) {
        vm->img[*img].rt = vm->rt;
        img_switch(vm, save);
    }
    return 1;
}

/* String.InternalUseRandomizedHashing: a RUNTIME POLICY, not a value in any image. This runtime
 * does not randomize string hashing, so the answer is false and `String.GetHashCode` follows its
 * deterministic IL path. No parity claim rests on hash VALUES -- they are implementation-defined
 * by definition -- only on a program not being able to observe a different one between runs. */
static int i_string_randhash(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    out->kind = ILV_I4;
    out->i = 0;
    out->d = 0;
    return 1;
}

/* Array.TrySZSort: the BCL's fast path, an InternalCall. Its contract is "return true only if the
 * runtime actually sorted", and `Array.Sort` falls back to its managed IntrospectiveSort when it
 * returns false. This runtime does not sort, so false is the true answer here -- inventing true
 * would skip the sort, and refusing would stop a program the managed fallback handles. */
static int i_array_tryszsort(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    out->kind = ILV_I4;
    out->i = 0;
    out->d = 0;
    return 1;
}

/* Array.TrySZReverse: the same contract as TrySZSort -- "return true only if the runtime actually
 * reversed". This runtime does not, so false sends `Array.Reverse` down its own managed loop,
 * which is IL this interpreter runs. */
static int i_array_tryszreverse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    out->kind = ILV_I4;
    out->i = 0;
    out->d = 0;
    return 1;
}

/* BinaryCompatibility.get_TargetsAtLeast_Desktop_V4_5: the answer a desktop .NET Framework 4.8
 * runtime gives, and the one this machine's CLR gives -- true. mscorlib stores it in a static that
 * its own initializer fills by asking AppDomain compat switches (Thread.GetFastDomainInternal, an
 * InternalCall with no IL); with the field at its zero default the sort silently took the 4.0
 * legacy path instead. Answering the getter keeps the branch the CLR takes. */
static int i_true(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    out->kind = ILV_I4;
    out->i = 1;
    out->d = 0;
    return 1;
}

/* The full name a type token names, in ITS image, or 0 when this runtime cannot spell it. */
static int token_full_name(wet_ilvm *vm, wobj *tt, char *out, size_t cap) {
    if (!tt || tt->ek != 0xFF) return 0;
    int save = vm->cur;
    if ((int)tt->img != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, (int)tt->img)) return 0;
    }
    int ok = wet_netmeta_token_name(vm->buf, vm->len, (0x02u << 24) | tt->type_row, out, cap);
    if ((int)tt->img != save) {
        vm->img[tt->img].rt = vm->rt;
        img_switch(vm, save);
    }
    return ok;
}

/* Type.get_IsEnum: true exactly when the type derives from System.Enum, which is what the CLR
 * means by it (an enum IS a ValueType whose base is Enum). */
static int i_type_isenum(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "Type.get_IsEnum with no receiver"); return 0; }
    wobj *tt = obj_of(&a[0]);
    if (!tt || tt->ek != 0xFF) {
        fail(vm, "Type.get_IsEnum on something that is not a type handle");
        return 0;
    }
    int save = vm->cur;
    if ((int)tt->img != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, (int)tt->img)) return 0;
    }
    uint32_t etok = wet_netmeta_type_extends_token(vm->buf, vm->len, tt->type_row);
    char nm[WET_NET_NAME_MAX * 2];
    int isenum = etok && wet_netmeta_token_name(vm->buf, vm->len, etok, nm, sizeof nm) &&
                 !strcmp(nm, "System.Enum");
    if ((int)tt->img != save) {
        vm->img[tt->img].rt = vm->rt;
        img_switch(vm, save);
    }
    out->kind = ILV_I4;
    out->i = isenum;
    out->d = 0;
    return 1;
}

/* Type.GetTypeCode: the System.TypeCode constant for the type, as ECMA/`System.TypeCode` numbers
 * them. A type this runtime cannot classify refuses instead of answering Object. */
static int i_type_gettypecode(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "Type.GetTypeCode with no receiver"); return 0; }
    wobj *tt = obj_of(&a[0]);
    char nm[WET_NET_NAME_MAX * 2];
    if (!token_full_name(vm, tt, nm, sizeof nm)) {
        fail(vm, "Type.GetTypeCode on something that is not a type handle this runtime can name");
        return 0;
    }
    static const struct { const char *n; int code; } map[] = {
        {"System.Object", 1},    {"System.DBNull", 2},    {"System.Boolean", 3},
        {"System.Char", 4},      {"System.SByte", 5},     {"System.Byte", 6},
        {"System.Int16", 7},     {"System.UInt16", 8},    {"System.Int32", 9},
        {"System.UInt32", 10},   {"System.Int64", 11},    {"System.UInt64", 12},
        {"System.Single", 13},   {"System.Double", 14},   {"System.Decimal", 15},
        {"System.DateTime", 16}, {"System.String", 18},
    };
    int code = -1;
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        if (!strcmp(map[i].n, nm)) { code = map[i].code; break; }
    }
    /* A type handle carries ek 0xFF too (array handles then add pri 2), so the array test is the
     * one from i_type_isarray_impl -- `ek != 0xFF` excluded every handle and this branch never ran. */
    if (code < 0 && tt && tt->type_row && !(tt->ek == 0xFF && tt->pri == 2)) {
        /* An ENUM's TypeCode is its underlying type's: `enum Bytes : byte` is TypeCode.Byte, not
         * Object. The underlying element comes from the same `value__` signature the storage code
         * reads, and the TypeDef lives in the token's image -- dtest-005 hands over a type from its
         * own assembly while mscorlib is current. */
        int save_img = (int)vm->cur;
        uint8_t et = 0;
        if ((int)tt->img != save_img) {
            vm->img[save_img].rt = vm->rt;
            if (img_switch(vm, tt->img)) {
                et = enum_underlying_et(vm, tt->type_row);
                vm->img[tt->img].rt = vm->rt;
                img_switch(vm, save_img);
            }
        } else {
            et = enum_underlying_et(vm, tt->type_row);
        }
        switch (et) {
        case 0x02: code = 3; break;  case 0x03: code = 4; break;  case 0x04: code = 5; break;
        case 0x05: code = 6; break;  case 0x06: code = 7; break;  case 0x07: code = 8; break;
        case 0x08: code = 9; break;  case 0x09: code = 10; break; case 0x0A: code = 11; break;
        case 0x0B: code = 12; break; default: break;
        }
    }
    if (code < 0) code = 1;                 /* TypeCode.Object: everything else really is Object */
    out->kind = ILV_I4;
    out->i = code;
    out->d = 0;
    return 1;
}

/* Type.MakeGenericType(Type[]): the closed instantiation as a type token, built from the very
 * arguments given. Only an OPEN generic definition can be closed, and an argument this runtime
 * cannot name refuses rather than being dropped. */
static int i_type_makegeneric(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "Type.MakeGenericType without a type argument array"); return 0; }
    wobj *tt = obj_of(&a[0]);
    if (!tt || tt->ek != 0xFF) {
        fail(vm, "Type.MakeGenericType on something that is not a type handle");
        return 0;
    }
    wobj *args = obj_of(&a[1]);
    if (!args || args->kind != WOBJ_ARR) {
        fail(vm, "Type.MakeGenericType without an array of types");
        return 0;
    }
    if ((int)args->n > 4) {
        fail(vm, "Type.MakeGenericType with more than four arguments: this runtime carries at most "
                 "four instantiation arguments");
        return 0;
    }
    uint32_t ta[4];
    int8_t ti[4];
    for (int i = 0; i < (int)args->n; i++) {
        wobj *at = obj_of(&args->v[i]);
        if (!at || at->ek != 0xFF) {
            fail(vm, "Type.MakeGenericType with an element that is not a type handle");
            return 0;
        }
        ta[i] = 0x02000000u | at->type_row;
        ti[i] = (int8_t)at->img;
    }
    wobj *closed = mk_type_token_inst(vm, rt, tt->type_row, (int)tt->img, ta, ti, (int)args->n);
    if (!closed) { fail(vm, "out of memory"); return 0; }
    *out = ref_of(closed);
    return 1;
}

/* Type.get_IsGenericType: true for an OPEN generic definition and for a CLOSED instantiation of
 * one, which is exactly what `pri` marks. */
static int i_type_isgeneric(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "Type.get_IsGenericType with no receiver"); return 0; }
    wobj *tt = obj_of(&a[0]);
    uint32_t row = 0;
    int img = 0, np = 0;
    if (!token_type_info(vm, tt, &row, &img, &np)) {
        fail(vm, "Type.get_IsGenericType on something that is not a type handle");
        return 0;
    }
    out->kind = ILV_I4;
    out->i = (tt->pri || np > 0);
    out->d = 0;
    return 1;
}

/* Type.GetGenericTypeDefinition: the OPEN type a closed instantiation came from. On a type that is
 * not an instantiation this refuses instead of returning the type itself, which the CLR does not. */
static int i_type_getgenericdef(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 1) { fail(vm, "Type.GetGenericTypeDefinition with no receiver"); return 0; }
    wobj *tt = obj_of(&a[0]);
    if (!tt || tt->ek != 0xFF) {
        fail(vm, "Type.GetGenericTypeDefinition on something that is not a type handle");
        return 0;
    }
    if (!tt->pri) {
        fail(vm, "Type.GetGenericTypeDefinition on a type that is not an instantiation");
        return 0;
    }
    wobj *open = mk_type_token(vm, rt, tt->type_row, (int)tt->img);
    if (!open) { fail(vm, "out of memory"); return 0; }
    *out = ref_of(open);
    return 1;
}

/* Type.GetGenericArguments: the instantiation's arguments as Type[] -- the very arguments the call
 * site bound. An open definition has none here, and refuses rather than inventing a Type[] of
 * parameters this runtime cannot name. */
static int i_type_getgenericargs(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 1) { fail(vm, "Type.GetGenericArguments with no receiver"); return 0; }
    wobj *tt = obj_of(&a[0]);
    if (!tt || tt->ek != 0xFF) {
        fail(vm, "Type.GetGenericArguments on something that is not a type handle");
        return 0;
    }
    if (!tt->pri) {
        fail(vm, "Type.GetGenericArguments on an open generic definition: this runtime stores one "
                 "row per open type and has no Type objects for its parameters");
        return 0;
    }
    int na = (int)tt->n / 2;
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, (uint8_t)(na ? na : 1), ILV_REF);
    if (!arr) { fail(vm, "out of memory"); return 0; }
    arr->n = (uint32_t)na;
    for (int i = 0; i < na; i++) {
        uint32_t at = (uint32_t)tt->v[2 * i].i;
        int8_t ai = (int8_t)tt->v[2 * i + 1].i;
        wobj *arg = NULL;
        if ((at >> 24) == 0x02) arg = mk_type_token(vm, rt, at & 0x00FFFFFFu, ai);
        else if ((at >> 24) == 0xFF) arg = mk_type_token(vm, rt, 0, ai);
        if (!arg) { fail(vm, "Type.GetGenericArguments: an argument this runtime cannot name"); return 0; }
        arr->v[i] = ref_of(arg);
    }
    *out = ref_of(arr);
    return 1;
}

/* What a raw metadata type token names, as (open row, image) plus its instantiation arguments:
 * a TypeDef (0x02) or TypeRef (0x01) has none; a TypeSpec (0x1B) must be a GENERICINST, whose
 * arguments are decoded the same way a call site's are. Returns 0 when the token names something
 * this runtime cannot name -- a nested instantiation, an array -- so the caller refuses rather
 * than answers. */
static int iface_target(wet_ilvm *vm, uint32_t tok, uint32_t *row, int *img, uint32_t *args,
                        int8_t *aimgs, int *nargs) {
    *nargs = 0;
    uint32_t kind = tok >> 24, idx = tok & 0x00FFFFFFu;
    char why[512];
    why[0] = 0;
    if (kind == 0x02) {
        *row = idx;
        *img = vm->cur;
        return 1;
    }
    if (kind == 0x01) return type_row_of_typeref(vm, idx, row, img, why, sizeof why);
    if (kind != 0x1B) return 0;
    const uint8_t *tb = NULL;
    size_t tn = 0;
    if (!wet_netmeta_typespec_blob(vm->buf, vm->len, idx, &tb, &tn) || tn < 2) return 0;
    if (tb[0] == 0x11 || tb[0] == 0x12) {
        /* A TypeSpec that is just a class/valuetype handle and carries no arguments: `IList`
         * (the non-generic interface) is written this way in an InterfaceImpl row. */
        size_t o0 = 1;
        uint32_t c0 = 0;
        if (!rd_cu(tb, tn, &o0, &c0)) return 0;
        int k0 = (int)(c0 & 3);
        if (k0 == 0) { *row = c0 >> 2; *img = vm->cur; return 1; }
        if (k0 == 1) return type_row_of_typeref(vm, c0 >> 2, row, img, why, sizeof why);
        return 0;
    }
    if (tb[0] != 0x15) return 0;                      /* not an instantiation */
    size_t o = 1;
    /* The class of a GENERICINST is a FULL type: `0x11 VALUETYPE` or `0x12 CLASS`, and only then
     * the compressed coded token. Reading the token straight after 0x15 took that form byte for
     * the token (0x12 -> tag 2) and refused every `IEquatable`1<!0>` in Int32's interface list. */
    if (o < tn && (tb[o] == 0x11 || tb[o] == 0x12)) o++;
    uint32_t coded = 0;
    if (!rd_cu(tb, tn, &o, &coded)) return 0;
    int ck = (int)(coded & 3);
    uint32_t crow = coded >> 2;
    if (ck == 0) {
        *row = crow;
        *img = vm->cur;
    } else if (ck == 1) {
        if (!type_row_of_typeref(vm, crow, row, img, why, sizeof why)) return 0;
    } else {
        return 0;
    }
    uint32_t argc = 0;
    if (!rd_cu(tb, tn, &o, &argc)) return 0;
    if (argc > 4) return 0;
    for (uint32_t i = 0; i < argc; i++) {
        int8_t ai = 0;
        if (o < tn && (tb[o] == 0x13 || tb[o] == 0x1E)) {
            /* `ICollection`1<!0>`: the interface's argument is the DECLARING type's parameter.
             * It is not "unnameable" -- the walk substitutes the instantiation's own argument for
             * it -- so it is recorded as a variable rather than refused. */
            uint8_t var = tb[o++];
            uint32_t vi = 0;
            if (!rd_cu(tb, tn, &o, &vi)) return 0;
            args[i] = (var == 0x13 ? 0xFE000000u : 0xFD000000u) | (vi & 0x00FFFFFFu);
            aimgs[i] = (int8_t)vm->cur;
            continue;
        }
        args[i] = decode_type_arg(vm, tb, tn, &o, &ai);
        aimgs[i] = ai;
        if (!args[i]) return 0;
    }
    *nargs = (int)argc;
    return 1;
}

/* Does the type token `tt` name exactly (row, img) with these arguments? A token that carries no
 * arguments cannot be compared against a closed instantiation, and says so with -1 instead of
 * quietly answering "no match". */
static int tok_is(wet_ilvm *vm, wobj *tt, uint32_t row, int img, const uint32_t *args,
                  const int8_t *aimgs, int nargs) {
    if (!tt || tt->ek != 0xFF) return 0;
    if (tt->type_row != row || (int)tt->img != img) return 0;
    if (nargs <= 0) return 1;
    if (!tt->pri) return -1;
    if ((int)tt->n != 2 * nargs) return -1;
    for (int i = 0; i < nargs; i++) {
        uint32_t at = (uint32_t)tt->v[2 * i].i;
        int8_t ai = (int8_t)tt->v[2 * i + 1].i;
        if (at != args[i]) return 0;
        if ((at >> 24) == 0x02 && ai != aimgs[i]) return 0;
    }
    (void)vm;
    return 1;
}

/* Walk `from`'s type graph asking whether it is `to`: the type itself, one of its interfaces, or
 * one of its base types' interfaces. Returns 1 yes, 0 no, -1 "cannot tell" (a graph edge this
 * runtime cannot name), so an undecidable answer is never reported as false. */
/* `targs` are the instantiation arguments of the type being walked: an interface written
 * `ICollection`1<!0>` says "ICollection of whatever this type's parameter is", so comparing it
 * against `List<int>` needs `!0` replaced by `int32` before the comparison means anything. */
static void subst_vars(uint32_t *args, int8_t *aimgs, int n, const uint32_t *targs,
                       const int8_t *taimgs, int nt) {
    for (int i = 0; i < n; i++) {
        if ((args[i] >> 24) != 0xFE) continue;          /* not a type variable */
        uint32_t vi = args[i] & 0x00FFFFFFu;
        if ((int)vi >= nt || !targs) continue;
        args[i] = targs[vi];
        aimgs[i] = taimgs ? taimgs[vi] : aimgs[i];
    }
}

static int assignable_walk(wet_ilvm *vm, wobj *to, uint32_t row, int img, int depth,
                           const uint32_t *targs, const int8_t *taimgs, int nt) {
    if (depth > 8) return -1;
    int save = vm->cur;
    if (img != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, img)) return -1;
    }
    int rc = 0;
    uint32_t toks[64];
    int niface = wet_netmeta_interfaces(vm->buf, vm->len, row, toks, 64);
    for (int i = 0; i < niface && rc == 0; i++) {
        uint32_t irow = 0, iargs[4];
        int8_t iaimgs[4];
        int iimg = vm->cur, ina = 0;
        if (!iface_target(vm, toks[i], &irow, &iimg, iargs, iaimgs, &ina)) {
            if (getenv("WET_TRACE"))
                fprintf(stderr, "[assign] cannot name interface token 0x%08X of type row %u (img %d)\n",
                        (unsigned)toks[i], (unsigned)row, img);
            rc = -1;
            break;
        }
        subst_vars(iargs, iaimgs, ina, targs, taimgs, nt);
        rc = tok_is(vm, to, irow, iimg, iargs, iaimgs, ina);
    }
    if (rc == 0) {
        uint32_t etok = wet_netmeta_type_extends_token(vm->buf, vm->len, row);
        if (etok) {
            uint32_t erow = 0, eargs[4];
            int8_t eaimgs[4];
            int eimg = vm->cur, ena = 0;
            if (!iface_target(vm, etok, &erow, &eimg, eargs, eaimgs, &ena)) rc = -1;
            else if (!ena) {
                rc = tok_is(vm, to, erow, eimg, NULL, NULL, 0);
                if (rc == 0) rc = assignable_walk(vm, to, erow, eimg, depth + 1, NULL, NULL, 0);
            } else {
                subst_vars(eargs, eaimgs, ena, targs, taimgs, nt);
                rc = tok_is(vm, to, erow, eimg, eargs, eaimgs, ena);
            }
        }
    }
    if (img != save) {
        vm->img[img].rt = vm->rt;
        img_switch(vm, save);
    }
    return rc;
}

/* C# spec 17.2.3: a single-dimensional array `S[]` IMPLEMENTS `IList<T>` and its base
 * interfaces whenever an implicit reference conversion exists from `S` to `T`. So
 * `typeof(IList<A>).IsAssignableFrom(typeof(B[]))` is TRUE for `class B : A`, while the same
 * question about `IList<string>` is false. The array's type handle records its ELEMENT row and
 * marks itself with pri 2; the interface handle is the ordinary instantiation (pri 1).
 * Returns 1 true, 0 false, -1 "cannot answer". */
static int type_name_of_token(wet_ilvm *vm, uint32_t tok, char *out, size_t cap);
static const char *elem_full_name(unsigned e);
static wobj *mk_type_token(wet_ilvm *vm, wet_rt *rt, uint32_t row, int img);
static int assignable_walk(wet_ilvm *vm, wobj *to, uint32_t row, int img, int depth,
                           const uint32_t *targs, const int8_t *taimgs, int nt);
static int array_assign_to_iface(wet_ilvm *vm, wet_rt *rt, wobj *to, wobj *from) {
    static const char *arr_ifaces[] = {
        "System.Collections.Generic.IList`1",
        "System.Collections.Generic.ICollection`1",
        "System.Collections.Generic.IEnumerable`1",
        "System.Collections.Generic.IReadOnlyList`1",
        "System.Collections.Generic.IReadOnlyCollection`1",
    };
    if (!to || !from || from->pri != 2 || to->pri != 1 || to->n < 2) return -1;
    int save = (int)vm->cur;
    int timg = (int)to->img;
    if (timg != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, timg)) return -1;
    }
    char open[2 * WET_NET_NAME_MAX + 2];
    open[0] = 0;
    int named = type_name_of_token(vm, (0x02u << 24) | to->type_row, open, sizeof open);
    int match = 0;
    for (size_t i = 0; i < sizeof arr_ifaces / sizeof arr_ifaces[0]; i++)
        if (!strcmp(open, arr_ifaces[i])) match = 1;
    if (!named) match = -1;
    if (!match) {
        if (timg != save) { vm->img[timg].rt = vm->rt; img_switch(vm, save); }
        return named ? 0 : -1;
    }
    uint32_t atok = (uint32_t)to->v[0].i;
    int8_t aimg = (int8_t)to->v[1].i;
    uint32_t arow = 0;
    int aim = aimg;
    char why[160];
    why[0] = 0;
    int got = 0;
    if ((atok >> 24) == 0xFFu) {
        const char *fn = elem_full_name(atok & 0xFFu);
        const char *dot = fn ? strrchr(fn, '.') : NULL;
        if (dot) {
            char ns[64];
            snprintf(ns, sizeof ns, "%.*s", (int)(dot - fn), fn);
            got = type_row_of_name(vm, ns, dot + 1, &arow, &aim, why, sizeof why);
        }
    } else if ((atok >> 24) == 0x02u) {
        arow = atok & 0x00FFFFFFu;
        aim = aimg;
        got = 1;
    } else if ((atok >> 24) == 0x01u) {
        got = type_row_of_typeref(vm, atok & 0x00FFFFFFu, &arow, &aim, why, sizeof why);
    }
    if (timg != save) { vm->img[timg].rt = vm->rt; img_switch(vm, save); }
    if (!got || !arow) {
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[assign] an array against '%s': the argument cannot be named (%s)\n",
                    arr_ifaces[0], why);
        return -1;
    }
    wobj *argh = mk_type_token(vm, rt, arow, aim);
    if (!argh) return -1;
    int rc = assignable_walk(vm, argh, from->type_row, (int)from->img, 0, NULL, NULL, 0);
    if (getenv("WET_TRACE"))
        fprintf(stderr, "[assign] %s[] against '%s' -> %d\n", "S", open, rc);
    return rc;
}

/* Type.IsAssignableFrom(Type): `to.IsAssignableFrom(from)`. This is what mscorlib's
 * EqualityComparer.CreateComparer asks -- `typeof(IEquatable<TKey>).IsAssignableFrom(typeof(TKey))`
 * -- and answering it wrongly would pick the wrong comparer, so an edge this runtime cannot name
 * refuses instead of answering false. */
static int i_type_isassignable(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2) { fail(vm, "Type.IsAssignableFrom with fewer than two arguments"); return 0; }
    wobj *to = obj_of(&a[0]), *from = obj_of(&a[1]);
    if (!to || !from) { fail(vm, "Type.IsAssignableFrom with a null type"); return 0; }
    if (to->ek != 0xFF || from->ek != 0xFF) {
        fail(vm, "Type.IsAssignableFrom on something that is not a type handle");
        return 0;
    }
    int rc;
    if (to->type_row == from->type_row && to->img == from->img && !to->pri && !from->pri) {
        rc = 1;
    } else {
        uint32_t fargs[4];
        int8_t faimgs[4];
        int fna = 0;
        if (from->pri) {
            fna = (int)from->n / 2;
            if (fna > 4) fna = 4;
            for (int i = 0; i < fna; i++) {
                fargs[i] = (uint32_t)from->v[2 * i].i;
                faimgs[i] = (int8_t)from->v[2 * i + 1].i;
            }
        }
        rc = assignable_walk(vm, to, from->type_row, (int)from->img, 0, fargs, faimgs, fna);
        if (rc == 0 || rc < 0) {
            int arc = array_assign_to_iface(vm, rt, to, from);
            if (arc >= 0) rc = arc;
        }
    }
    if (rc < 0) {
        fail(vm, "Type.IsAssignableFrom: this type's graph names a type this runtime cannot "
                 "compare (an instantiation argument it cannot name), so the answer is unknown "
                 "rather than false");
        return 0;
    }
    out->kind = ILV_I4;
    out->i = rc;
    out->d = 0;
    return 1;
}

/* Type.op_Equality(Type, Type): two tokens name the same type when they name the same row of the
 * same image. `null == null` is true, null against a token is false. This is the identity test
 * EqualityComparer.CreateComparer runs against `typeof(IByteEquatable)` and friends, so it has to
 * be exact rather than approximate. */
static int i_type_op_eq(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2) { fail(vm, "Type.op_Equality with fewer than two arguments"); return 0; }
    wobj *x = obj_of(&a[0]), *y = obj_of(&a[1]);
    int eq;
    if (!x || !y) {
        eq = (!x && !y);
    } else {
        if (x->ek != 0xFF || y->ek != 0xFF) {
            fail(vm, "Type.op_Equality on something that is not a type handle");
            return 0;
        }
        eq = (x->type_row == y->type_row && x->img == y->img);
    }
    out->kind = ILV_I4;
    out->i = eq;
    out->d = 0;
    return 1;
}

static int i_type_op_ne(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int r = i_type_op_eq(vm, rt, a, n, out);
    if (r != 1) return r;
    out->i = !out->i;
    return 1;
}

static int i_method_name(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);
static int i_type_name(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    wobj *mo0 = obj_of(&a[0]);
    if (mo0 && mo0->kind == WOBJ_BOX && mo0->ek == 0xFD) return i_method_name(vm, rt, a, n, out);
    if (mo0 && mo0->kind == WOBJ_BOX && mo0->ek == 0xFC) return i_param_name(vm, rt, a, n, out);
    (void)n;
    wobj *tt = type_token(a[0], 0xFF);
    if (!tt) { fail(vm, "get_Name on a receiver that is not a type token from GetType"); return 0; }
    char full[WET_NET_NAME_MAX * 2];
    if (!full_name_of(vm, tt, full, sizeof full)) {
        fail(vm, "get_Name: the type's name is not in any loaded image's metadata");
        return 0;
    }
    const char *shortn = full;
    for (const char *p = full; *p; p++)
        if (*p == '.' || *p == '+') shortn = p + 1;
    /* a generic instantiation's name carries the arity: List`1 */
    int len = (int)strlen(shortn);
    int64_t u[WET_NET_NAME_MAX * 2];
    for (int i = 0; i < len; i++) u[i] = (unsigned char)shortn[i];
    *out = mk_str(vm, rt, u, len);
    return 1;
}

static int i_type_fullname(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wobj *tt = type_token(a[0], 0xFF);
    if (!tt) { fail(vm, "get_FullName on a receiver that is not a type token from GetType"); return 0; }
    if (tt->pri == 1) {
        /* The CLR spells an instantiation's full name as
         * "System.Collections.Generic.List`1[[System.Int32, ...]]". This runtime stores one row
         * per OPEN type, so printing that row's name would be a plausible lie. */
        fail(vm, "get_FullName of a generic instantiation: this runtime stores the open type, so "
                 "the assembly-qualified form of the arguments is not available");
        return 0;
    }
    char full[WET_NET_NAME_MAX * 2];
    if (!type_full_in(vm, (int)tt->img, tt->type_row, full, sizeof full)) {
        fail(vm, "get_FullName: the type's name is not in any loaded image's metadata");
        return 0;
    }
    int len = (int)strlen(full);
    int64_t u[WET_NET_NAME_MAX * 2];
    for (int i = 0; i < len; i++) u[i] = (unsigned char)full[i];
    *out = mk_str(vm, rt, u, len);
    return 1;
}

/* System.Object::ToString on a type that does not override it is the type's own name. The name
 * comes from this image's metadata, so an object's own type row is what answers it. */
/* Defined with the dispatch machinery, further down; ToString needs them here because a
 * virtual `object::ToString()` on a class with an override must reach the override. */
static wet_rt *rt_get(wet_ilvm *vm);
static int run_in_image(wet_ilvm *vm, int img, uint32_t row, const wet_ilv *args, int nargs,
                        wet_ilv *result);
static void set_exc_name(wet_ilvm *vm, const char *name);

/* An intrinsic that needs to RAISE rather than refuse: build the exception object, name it, and
 * return 2, which the call site turns into an eh_throw in the CALLER's frame -- the same route a
 * callee that threw out takes. */
static int intrin_raise(wet_ilvm *vm, wet_rt *rt, const char *name) {
    wobj *e = obj_new(vm, rt, WOBJ_OBJ, 0, 0, 0);
    if (!e) { fail(vm, "out of memory while raising an exception"); return 0; }
    /* The exception's type row is a FACT ABOUT THE OBJECT, not something to discover later.
     * Without it `catch (FormatException)` had only the name to match and `e.GetType().Name`
     * refused outright -- an exception this runtime raised was the one object it could not
     * name. The row lives in mscorlib's image, so the image is stamped with it. */
    e->type_row = 0;
    e->img = 255;
    {
        uint32_t erow = 0;
        int eimg = 255;
        if (type_row_by_fullname(vm, name, &erow, &eimg) && erow) {
            e->type_row = erow;
            e->img = (uint8_t)eimg;
        }
    }
    set_exc_name(vm, name);
    vm->exc_value = ref_of(e);
    return 2;
}

/* ---- boxed CLI primitives ---------------------------------------------------------
 * `(object)12345` boxes a System.Int32, whose type lives in mscorlib, so the box carries no
 * TypeDef row in this image and ToString had nothing to name. Neither is there IL to run:
 * Int32::ToString reaches Number.FormatInt32, an InternalCall in .NET Framework. Formatting
 * the value here is the only way to answer without inventing one.
 *
 * Only what is unambiguous is implemented: the integer families and bool/char, all of which
 * print invariant decimal digits. Single and Double are REFUSED by name, because their
 * shortest-round-trip formatting is a substantial algorithm and a "%g" would be a wrong
 * answer dressed as a right one.
 */
/* the boxed-primitive identities; needed by the string intrinsics above, defined here */

static int prim_of_name(const char *nm) {
    static const struct { const char *n; int p; } t[] = {
        {"System.Boolean", PRI_BOOL}, {"System.Char", PRI_CHAR},
        {"System.SByte", PRI_I1}, {"System.Byte", PRI_U1},
        {"System.Int16", PRI_I2}, {"System.UInt16", PRI_U2},
        {"System.Int32", PRI_I4}, {"System.UInt32", PRI_U4},
        {"System.Int64", PRI_I8}, {"System.UInt64", PRI_U8},
        {"System.Single", PRI_R4}, {"System.Double", PRI_R8},
    };
    static const struct { const char *n; int p; } sh[] = {
        /* The spellings a SIGNATURE uses (ECMA-335 II.23.1.16), which are not the reflection names:
         * `Append(int32)` declares its parameter as "int32", and asking only for "System.Int32" made
         * every StringBuilder.Append(int) fall through to the character path and append '*'. */
        {"Boolean", PRI_BOOL}, {"bool", PRI_BOOL},
        {"Char", PRI_CHAR}, {"char", PRI_CHAR},
        {"SByte", PRI_I1}, {"int8", PRI_I1},
        {"Byte", PRI_U1}, {"uint8", PRI_U1},
        {"Int16", PRI_I2}, {"int16", PRI_I2},
        {"UInt16", PRI_U2}, {"uint16", PRI_U2},
        {"Int32", PRI_I4}, {"int32", PRI_I4},
        {"UInt32", PRI_U4}, {"uint32", PRI_U4},
        {"Int64", PRI_I8}, {"int64", PRI_I8},
        {"UInt64", PRI_U8}, {"uint64", PRI_U8},
        {"Single", PRI_R4}, {"float32", PRI_R4},
        {"Double", PRI_R8}, {"float64", PRI_R8},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++)
        if (!strcmp(t[i].n, nm)) return t[i].p;
    const char *shortname = (!strncmp(nm, "System.", 7)) ? nm + 7 : nm;
    for (size_t i = 0; i < sizeof sh / sizeof sh[0]; i++)
        if (!strcmp(sh[i].n, shortname)) return sh[i].p;
    return PRI_NONE;
}

/* The PRI_* of a CLI element type, for the places that know a type only as the element byte a
 * signature or a generic binding carries (0x08 int32 ... 0x0D float64). 0 = not a primitive. */
static int pri_of_elem(uint8_t e) {
    switch (e) {
        case 0x02: return PRI_BOOL;
        case 0x03: return PRI_CHAR;
        case 0x04: return PRI_I1;
        case 0x05: return PRI_U1;
        case 0x06: return PRI_I2;
        case 0x07: return PRI_U2;
        case 0x08: return PRI_I4;
        case 0x09: return PRI_U4;
        case 0x0A: return PRI_I8;
        case 0x0B: return PRI_U8;
        case 0x0C: return PRI_R4;
        case 0x0D: return PRI_R8;
        default: return 0;
    }
}

/* A boxed primitive's own GetHashCode, which the CLR reaches virtually as Int32::GetHashCode ->
 * `return m_value`. Only two families are not the raw number: Int64/UInt64 are low^high, and
 * Single/Double are the bit pattern with zero folded to zero. */
static int prim_hash(int pri, const wet_ilv *v, int32_t *out) {
    int64_t i = as_i(v);
    switch (pri) {
        case PRI_BOOL: *out = i ? 1 : 0; return 1;
        case PRI_CHAR: *out = (int32_t)((uint32_t)i | ((uint32_t)i << 16)); return 1;   /* Char: v | v<<16 */
        case PRI_I1: case PRI_U1: case PRI_I2: case PRI_U2:
        case PRI_I4: case PRI_U4: *out = (int32_t)i; return 1;
        case PRI_I8: case PRI_U8: {
            uint64_t u = (uint64_t)i;
            *out = (int32_t)(u ^ (u >> 32));
            return 1;
        }
        case PRI_R4: {
            float f = (float)as_d(v);
            uint32_t bits = 0;
            memcpy(&bits, &f, sizeof bits);
            *out = (f == 0.0f) ? 0 : (int32_t)bits;
            return 1;
        }
        case PRI_R8: {
            double d = as_d(v);
            uint64_t bits = 0;
            memcpy(&bits, &d, sizeof bits);
            *out = (bits == 0) ? 0 : (int32_t)(bits ^ (bits >> 32));
            return 1;
        }
        default: return 0;
    }
}

/* The same equality the primitive's own Equals(object) applies: same primitive and the same
 * value, where the two floating kinds call NaN equal to itself (as the BCL does) and do not fold
 * -0.0 onto 0.0 for equality even though they fold it for the hash -- the BCL's own asymmetry. */
static int prim_equal(int pri, const wet_ilv *a, const wet_ilv *b) {
    if (pri == PRI_R4) {
        float x = (float)as_d(a), y = (float)as_d(b);
        return x == y || (x != x && y != y);
    }
    if (pri == PRI_R8) {
        double x = as_d(a), y = as_d(b);
        return x == y || (x != x && y != y);
    }
    return as_i(a) == as_i(b);
}

/* The same order the primitive's own CompareTo applies: the numeric one, with the unsigned kinds
 * compared unsigned and NaN ordered below everything (and equal to itself), as Single/Double's
 * CompareTo defines. */
static int prim_cmp(int pri, const wet_ilv *a, const wet_ilv *b, int32_t *out) {
    if (pri == PRI_R4 || pri == PRI_R8) {
        double x = (pri == PRI_R4) ? (double)(float)as_d(a) : as_d(a);
        double y = (pri == PRI_R4) ? (double)(float)as_d(b) : as_d(b);
        if (x < y) { *out = -1; return 1; }
        if (x > y) { *out = 1; return 1; }
        if (x == y) { *out = 0; return 1; }
        int xn = (x != x), yn = (y != y);
        *out = xn ? (yn ? 0 : -1) : 1;
        return 1;
    }
    if (pri == PRI_U1 || pri == PRI_U2 || pri == PRI_U4 || pri == PRI_U8) {
        uint64_t x = (uint64_t)as_i(a), y = (uint64_t)as_i(b);
        if (pri == PRI_U1) { x &= 0xFF; y &= 0xFF; }
        else if (pri == PRI_U2) { x &= 0xFFFF; y &= 0xFFFF; }
        else if (pri == PRI_U4) { x &= 0xFFFFFFFFu; y &= 0xFFFFFFFFu; }
        *out = x < y ? -1 : (x > y ? 1 : 0);
        return 1;
    }
    int64_t x = as_i(a), y = as_i(b);
    *out = x < y ? -1 : (x > y ? 1 : 0);
    return 1;
}

/* Decimal (or True/False, or one code unit) for a boxed primitive. 0 = refused, with the
 * reason in vm->error. */
static int fmt_prim(wet_ilvm *vm, wet_rt *rt, int pri, wet_ilv v, wet_ilv *out) {
    char buf[32];
    int len = 0;
    if (pri == PRI_BOOL) {
        const char *s = as_i(&v) ? "True" : "False";
        int64_t u[5];
        for (int i = 0; s[i]; i++) u[i] = (unsigned char)s[i];
        *out = mk_str(vm, rt, u, (int)strlen(s));
        return 1;
    }
    if (pri == PRI_CHAR) {
        int64_t u = (int64_t)(uint16_t)as_i(&v);
        *out = mk_str(vm, rt, &u, 1);
        return 1;
    }
    if (pri == PRI_R4 || pri == PRI_R8) {
        /* .NET Framework's Double.ToString() is the "G15" format: 15 significant digits,
         * exponent form when the decimal exponent is >= 15 or < -4, mantissa with trailing
         * zeros removed, exponent as E[+-]dd+. printf's %.15G is the same algorithm; the
         * differences are its spelling of the specials (NAN/INF) and its "-0", and those are
         * normalised below. The values were taken from the CLR itself, not from the spec:
         * 0.1 -> "0.1", 1/3 -> "0.333333333333333", 1e20 -> "1E+20", 1e-5 -> "1E-05",
         * double.Epsilon -> "4.94065645841247E-324", -0.0 -> "0" (NOT "-0"). */
        double d = (pri == PRI_R4) ? (double)(float)as_d(&v) : as_d(&v);
        if (d != d) {
            int64_t u[16];
            int nu = u8_units(vm->cul.nansym[0] ? vm->cul.nansym : "NaN", u, 16);
            *out = mk_str(vm, rt, u, nu);
            return 1;
        }
        /* MEASURED: the infinity symbol is CULTURE data -- en-US writes U+221E, InvariantCulture
         * writes the word "Infinity". Hardcoding the character made every invariant provider wrong. */
        if (d > 1.7976931348623157e308) {
            int64_t u[24];
            int nu = u8_units(vm->cul.posinf[0] ? vm->cul.posinf : "\xE2\x88\x9E", u, 24);
            *out = mk_str(vm, rt, u, nu);
            return 1;
        }
        if (d < -1.7976931348623157e308) {
            int64_t u[24];
            int nu = u8_units(vm->cul.neginf[0] ? vm->cul.neginf : "-\xE2\x88\x9E", u, 24);
            *out = mk_str(vm, rt, u, nu);
            return 1;
        }
        if (d == 0.0) { int64_t u = '0'; *out = mk_str(vm, rt, &u, 1); return 1; }
        /* Single.ToString() is G7 -- seven significant digits, the shortest that round-trips a
         * float -- while Double.ToString() is G15. Widening the float to a double and printing 15
         * digits answers "0.100000001490116" where the CLR answers "0.1": the extra digits are
         * the widening, not the value. */
        len = snprintf(buf, sizeof buf, pri == PRI_R4 ? "%.7G" : "%.15G", d);
        if (len <= 0) { fail(vm, "ToString produced no digits"); return 0; }
        int64_t u[40];
        for (int i = 0; i < len && i < 40; i++) u[i] = (unsigned char)buf[i];
        *out = mk_str(vm, rt, u, len);
        return 1;
    }
    if (pri == PRI_U1 || pri == PRI_U2 || pri == PRI_U4 || pri == PRI_U8) {
        unsigned long long u = (unsigned long long)(unsigned long long)as_i(&v);
        if (pri == PRI_U1) u &= 0xFFULL;
        else if (pri == PRI_U2) u &= 0xFFFFULL;
        else if (pri == PRI_U4) u &= 0xFFFFFFFFULL;
        len = snprintf(buf, sizeof buf, "%llu", u);
    } else if (pri == PRI_I1) len = snprintf(buf, sizeof buf, "%d", (int)(int8_t)as_i(&v));
    else if (pri == PRI_I2) len = snprintf(buf, sizeof buf, "%d", (int)(int16_t)as_i(&v));
    else if (pri == PRI_I4) len = snprintf(buf, sizeof buf, "%d", (int)(int32_t)as_i(&v));
    else if (pri == PRI_I8) len = snprintf(buf, sizeof buf, "%lld", (long long)as_i(&v));
    else { fail(vm, "ToString on a boxed value whose primitive type is unknown"); return 0; }
    if (len <= 0) { fail(vm, "ToString produced no digits"); return 0; }
    int64_t u[32];
    for (int i = 0; i < len; i++) u[i] = (unsigned char)buf[i];
    *out = mk_str(vm, rt, u, len);
    return 1;
}

/* ---- numeric format specifiers ---------------------------------------------------
 *
 * `{0:D4}`, `(42).ToString("X2")`, `{0:F2}`: the CLR's standard numeric formats for the letters
 * that are pure functions of the value. D and X are exact on an integer. F, E and G are exact on
 * a double once the ROUNDING RULE is .NET's -- round half away from zero -- because printf rounds
 * half to even and `(2.125).ToString("F2")` is "2.13" there and "2.12" here; the digits are
 * produced from the exact 30-digit decimal expansion and then rounded by that rule.
 *
 * N, P and C are NOT implemented and refuse by name: they insert the culture's group separator,
 * scale by 100, or print the currency symbol, and this runtime has no culture to ask. Answering
 * invariant formatting for them would be right for an invariant process and wrong for the en-US
 * one the differential gate compares against -- for `{0:C2}` that is "$12.50" against "¤12.50".
 */




static void wet_culture_from_host(wet_culture *c);
static int dec_pub_copy(wet_ilvm *vm, wet_rt *rt, wet_ilv src, wet_ilv *out);
static int write_object_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv v);

/* "System.Decimal" -> the row and image of that TypeDef, trying each dot as the namespace
 * boundary (nested types are found the same way). Used where a MemberRef's parent could not give
 * the owner -- an intrinsic constructor reached through a TypeRef in another image. */
static int type_row_by_fullname(wet_ilvm *vm, const char *full, uint32_t *row, int *img) {
    for (const char *p2 = full; *p2; p2++) {
        if (*p2 != '.') continue;
        char ns[WET_NET_NAME_MAX], nm[WET_NET_NAME_MAX];
        size_t nl = (size_t)(p2 - full);
        if (nl == 0 || nl >= sizeof ns) continue;
        memcpy(ns, full, nl);
        ns[nl] = 0;
        snprintf(nm, sizeof nm, "%s", p2 + 1);
        if (type_row_of_name(vm, ns, nm, row, img, NULL, 0)) return 1;
    }
    return 0;
}

static int type_name_of_token(wet_ilvm *vm, uint32_t tok, char *out, size_t cap);

/* The row and image a box/typed token names, wherever that type actually lives. A TypeRef is a
 * row in ITS image's TypeRef table, so `box System.DayOfWeek` from a program image carries a
 * TypeRef that has no row at all in the program -- the definition is mscorlib's. Resolving the
 * name back to a definition row in whichever image owns it is the only way the box can say what
 * it holds; without it a boxed enum printed as "an object with no type row". */
static int enum_is_row(wet_ilvm *vm, uint32_t trow);

static int type_row_any(wet_ilvm *vm, uint32_t token, uint32_t *row, int *img) {
    uint32_t tbl = (token >> 24) & 0xFF;
    if (tbl == 0x02) { *row = token & 0x00FFFFFFu; *img = vm->cur; return 1; }
    char full[2 * WET_NET_NAME_MAX + 2];
    if (!type_name_of_token(vm, token, full, sizeof full)) return 0;
    uint32_t r = 0;
    int im = (int)vm->cur;
    if (!type_row_by_fullname(vm, full, &r, &im)) return 0;
    /* ONLY an enum is stamped onto a box here. A boxed Int32 that suddenly carries a row stops
     * being "a boxed primitive" and starts being "an object whose ToString must be dispatched":
     * `a.Equals(5)` on a Nullable<int> then reached Int32::Equals' IL, compared the box's row
     * against the nullable's, and answered False where a value comparison answers True. An enum
     * needs the row because its NAME lives in that type's metadata and nowhere else. */
    int prim = prim_of_name(full);
    if (prim || !strcmp(full, "System.String") || !strcmp(full, "System.Object")) return 0;
    int ise = 0, save = vm->cur;
    if (im == save) {
        ise = enum_is_row(vm, r);
    } else if (im >= 0 && im < vm->nimg) {
        vm->img[save].rt = vm->rt;
        if (img_switch(vm, im)) {
            ise = enum_is_row(vm, r);
            vm->img[im].rt = vm->rt;
            img_switch(vm, save);
        }
    }
    (void)ise;
    *row = r;
    *img = im;
    return 1;
}

/* ---- System.Decimal ----------------------------------------------------------------
 * A decimal is a 96-bit unsigned coefficient, a scale 0..28, and a sign in bit 31. .NET
 * Framework implements its arithmetic in native code -- op_Addition is IL that calls
 * FCallAddSub, which has no body -- so those calls are intrinsics here. The coefficient is held
 * exactly in unsigned __int128, and a result that will not fit 96 bits at scale 28 is scaled down
 * by powers of ten with ROUND HALF TO EVEN, the CLI's default rounding.
 */
typedef struct { unsigned __int128 mag; int neg, scale; } wetdec;

#define WETDEC_MAX ((((unsigned __int128)1) << 96) - 1)
#define WETDEC_SIGN 0x80000000u
#define WETDEC_SCALE_MAX 28

static unsigned __int128 wetdec_pow10(int k) {
    unsigned __int128 v = 1;
    while (k-- > 0) v *= 10;
    return v;
}

/* The four slots of a Decimal object, in the declaration order of the type's own fields:
 * flags, hi, lo, mid. A `ref decimal` arrives as a managed pointer to the cell holding it. */
static int wetdec_read(wet_ilv v, wetdec *d, wobj **pobj) {
    wobj *o = NULL;
    if (v.kind == ILV_ADDR) {
        wet_ilv *c = cell_of(&v);
        if (c) o = obj_of(c);
    } else {
        o = obj_of(&v);
    }
    if (!o) return 0;
    while (o->kind == WOBJ_BOX && o->n > 0 && o->v[0].kind == ILV_REF) o = obj_of(&o->v[0]);
    if (!o || (o->kind != WOBJ_OBJ && o->kind != WOBJ_VAL) || o->n < 4) return 0;
    uint32_t flags = (uint32_t)o->v[0].i;
    uint32_t hi = (uint32_t)o->v[1].i, lo = (uint32_t)o->v[2].i, mid = (uint32_t)o->v[3].i;
    d->mag = ((unsigned __int128)hi << 64) | ((unsigned __int128)mid << 32) | lo;
    d->neg = (flags & WETDEC_SIGN) ? 1 : 0;
    d->scale = (int)((flags >> 16) & 0xFF);
    if (d->scale > WETDEC_SCALE_MAX) return 0;
    if (d->mag == 0) d->neg = 0;                 /* there is no negative zero */
    if (pobj) *pobj = o;
    return 1;
}

static void wetdec_store(wobj *o, wetdec d) {
    uint32_t flags = (uint32_t)((d.scale & 0xFF) << 16) | (d.neg ? WETDEC_SIGN : 0);
    o->v[0].kind = ILV_I4; o->v[0].i = (int32_t)flags;  o->v[0].d = 0;
    o->v[1].kind = ILV_I4; o->v[1].i = (int32_t)(uint32_t)(d.mag >> 64); o->v[1].d = 0;
    o->v[2].kind = ILV_I4; o->v[2].i = (int32_t)(uint32_t)d.mag;          o->v[2].d = 0;
    o->v[3].kind = ILV_I4; o->v[3].i = (int32_t)(uint32_t)(d.mag >> 32);  o->v[3].d = 0;
}

/* Drop `drop` digits from the coefficient, rounding half to even on the digits that leave.
 * Returns 0 when the value cannot be brought into range (overflow). */
static int wetdec_shrink(wetdec *d, int drop) {
    if (drop <= 0) return 1;
    unsigned __int128 m = d->mag, p = wetdec_pow10(drop);
    unsigned __int128 q = m / p, r = m % p;
    int up = 0;
    if (r) {
        unsigned __int128 half = p / 2;
        if (r > half) up = 1;
        else if (r == half) up = (int)(q & 1);          /* a tie goes to even */
    }
    if (up) q++;
    if (q > WETDEC_MAX) return 0;
    d->mag = q;
    d->scale -= drop;
    if (d->mag == 0) d->neg = 0;
    return 1;
}

/* Bring a result back into range. A negative scale means the value is an integer times a power
 * of ten, which a decimal has no place to keep: it has to be multiplied in, or refused. */
static int wetdec_fit(wetdec *d) {
    while (d->scale < 0) {
        if (d->mag > WETDEC_MAX / 10) return 0;
        d->mag *= 10;
        d->scale++;
    }
    while (d->scale > WETDEC_SCALE_MAX || d->mag > WETDEC_MAX) {
        if (d->scale == 0) return 0;
        int drop = d->scale - WETDEC_SCALE_MAX;
        if (drop < 1) drop = 1;
        /* big enough that dividing once is not enough: keep dropping until it fits */
        unsigned __int128 p = wetdec_pow10(drop);
        if (d->mag > WETDEC_MAX) {
            while (drop < d->scale && d->mag / wetdec_pow10(drop) > WETDEC_MAX) drop++;
        }
        if (drop > d->scale) drop = d->scale;
        if (!wetdec_shrink(d, drop)) return 0;
    }
    return 1;
}

/* |a| * 10^k, refusing an overflow rather than wrapping. */
static int wetdec_scale_up(wetdec *d, int k) {
    while (k-- > 0) {
        if (d->mag > WETDEC_MAX / 10) return 0;
        d->mag *= 10;
        d->scale++;
    }
    return 1;
}

static int wetdec_add(wetdec a, wetdec b, wetdec *r) {
    int scale = a.scale > b.scale ? a.scale : b.scale;
    if (!wetdec_scale_up(&a, scale - a.scale)) return 0;
    if (!wetdec_scale_up(&b, scale - b.scale)) return 0;
    r->scale = scale;
    if (a.neg == b.neg) {
        r->mag = a.mag + b.mag;
        r->neg = a.neg;
        if (r->mag > WETDEC_MAX) {
            /* the sum overflowed: drop a digit, which is what the CLR does before it gives up */
            a.scale = b.scale = scale;
            if (!wetdec_shrink(r, 1) && r->mag > WETDEC_MAX) return 0;
            if (r->mag > WETDEC_MAX) return 0;
        }
    } else if (a.mag >= b.mag) {
        r->mag = a.mag - b.mag;
        r->neg = a.neg;
    } else {
        r->mag = b.mag - a.mag;
        r->neg = b.neg;
    }
    if (r->mag == 0) r->neg = 0;
    return wetdec_fit(r);
}

/* 96x96 -> 192 bits, in 32-bit limbs. */
/* Divide `n` 32-bit limbs by ten in place, answering the digit that left. */
static uint32_t wetdec_div10(uint32_t *L, int n) {
    unsigned __int128 rem = 0;
    for (int i = n - 1; i >= 0; i--) {
        unsigned __int128 cur = (rem << 32) | L[i];
        L[i] = (uint32_t)(cur / 10);
        rem = cur % 10;
    }
    return (uint32_t)rem;
}

static void wetdec_mul96(unsigned __int128 a, unsigned __int128 b, uint32_t *r, int *top) {
    uint32_t A[3], B[3];
    for (int i = 0; i < 3; i++) { A[i] = (uint32_t)(a >> (32 * i)); B[i] = (uint32_t)(b >> (32 * i)); }
    uint64_t acc[6] = { 0, 0, 0, 0, 0, 0 };
    for (int i = 0; i < 3; i++) {
        uint64_t carry = 0;
        for (int j = 0; j < 3; j++) {
            uint64_t t = (uint64_t)A[i] * B[j] + acc[i + j] + carry;
            acc[i + j] = t & 0xFFFFFFFFu;
            carry = t >> 32;
        }
        int k = i + 3;
        while (carry && k < 6) {
            uint64_t t = acc[k] + carry;
            acc[k] = t & 0xFFFFFFFFu;
            carry = t >> 32;
            k++;
        }
    }
    *top = 5;
    for (int i = 0; i < 6; i++) r[i] = (uint32_t)acc[i];
    while (*top > 0 && r[*top] == 0) (*top)--;
}

/* Bring a 6-limb value up to limb 2 and a scale down to 28, dropping digits one at a time so the
 * FIRST dropped digit decides the rounding and a tie goes to even. */
static int wetdec_reduce(uint32_t *L, int *top, int *scale, wetdec *out) {
    int first = -1, sticky = 0;
    while (*top > 2 || *scale > WETDEC_SCALE_MAX) {
        if (*scale == 0) return 0;
        int dg = (int)wetdec_div10(L, 6);
        (*scale)--;
        while (*top > 0 && L[*top] == 0) (*top)--;
        if (first < 0) first = dg;
        else if (dg) sticky = 1;
    }
    out->mag = ((unsigned __int128)L[2] << 64) | ((unsigned __int128)L[1] << 32) | L[0];
    out->scale = *scale;
    int up = 0;
    if (first > 5 || (first == 5 && sticky)) up = 1;
    else if (first == 5 && !sticky) up = (int)(out->mag & 1);
    if (up) {
        if (out->mag >= WETDEC_MAX) return 0;
        out->mag++;
    }
    return 1;
}

static int wetdec_mul(wetdec a, wetdec b, wetdec *r) {
    uint32_t L[6];
    int top = 0;
    wetdec_mul96(a.mag, b.mag, L, &top);
    int scale = a.scale + b.scale;
    wetdec acc;
    if (!wetdec_reduce(L, &top, &scale, &acc)) return 0;
    *r = acc;
    r->neg = a.neg ^ b.neg;
    if (r->mag == 0) r->neg = 0;
    return wetdec_fit(r);
}

/* Long division: 28 digits, then round the last one on what is left over. */
static int wetdec_div(wetdec a, wetdec b, wetdec *r) {
    if (b.mag == 0) return 0;
    unsigned __int128 q = a.mag / b.mag, rem = a.mag % b.mag;
    int scale = a.scale - b.scale;
    while (scale < 0) {
        if (q > WETDEC_MAX / 10) break;
        q *= 10;
        rem *= 10;
        q += rem / b.mag;
        rem %= b.mag;
        scale++;
    }
    while (rem && scale < WETDEC_SCALE_MAX) {
        if (q > WETDEC_MAX / 10) break;
        q *= 10;
        rem *= 10;
        q += rem / b.mag;
        rem %= b.mag;
        scale++;
    }
    if (rem) {
        /* round the last digit on whether twice the remainder reaches the divisor */
        if (rem * 2 >= b.mag) {
            if (q < WETDEC_MAX) q++;
            else return 0;
        }
    }
    r->mag = q;
    r->scale = scale;
    r->neg = a.neg ^ b.neg;
    if (r->mag == 0) r->neg = 0;
    return 1;
}

static int wetdec_cmp(wetdec a, wetdec b) {
    int scale = a.scale > b.scale ? a.scale : b.scale;
    unsigned __int128 am = a.mag, bm = b.mag;
    int ok = scale - a.scale < 39 && scale - b.scale < 39;
    if (ok) {
        am *= wetdec_pow10(scale - a.scale);
        bm *= wetdec_pow10(scale - b.scale);
    }
    int an = a.mag ? a.neg : 0, bn = b.mag ? b.neg : 0;
    if (an != bn) return an ? -1 : 1;
    if (am == bm) return 0;
    int mag = am > bm ? 1 : -1;
    return an ? -mag : mag;
}

/* Core of + and -: `sign` is 0 for add and 0x80 (DECIMAL_NEG) for subtract, exactly as the
 * BCL's own op_Subtraction passes it. */
/* An intrinsic has no frame to raise from, so it sets the exception the way raise_bcl does and
 * answers 2: the call site unwinds with it, and a caller's catch block sees an ordinary exception. */
static int wetdec_raise(wet_ilvm *vm, wet_rt *rt, const char *name, const char *msg) {
    /* The same construction as intrin_raise, INCLUDING the type row: an exception this runtime
     * raised without one could not be caught by type and `e.GetType().Name` on it refused, which
     * is how a Decimal.Parse("$1,234.56", Currency) failure became "GetType on an object with no
     * type row" instead of the FormatException it was. */
    wobj *e = obj_new(vm, rt, WOBJ_OBJ, 0, 0, 0);
    if (!e) { fail(vm, "out of memory while raising an exception"); return 0; }
    e->type_row = 0;
    e->img = 255;
    {
        uint32_t erow = 0;
        int eimg = 255;
        if (type_row_by_fullname(vm, name, &erow, &eimg) && erow) {
            e->type_row = erow;
            e->img = (uint8_t)eimg;
        }
    }
    set_exc_name(vm, name);
    vm->exc_value = ref_of(e);
    snprintf(vm->exc_msg, sizeof vm->exc_msg, "%s", msg);
    return 2;
}

static int i_dec_addsub(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)out;
    wetdec x, y;
    wobj *px = NULL;
    if (n < 3 || !wetdec_read(a[0], &x, &px) || !wetdec_read(a[1], &y, NULL)) {
        fail(vm, "Decimal.FCallAddSub on something that is not a decimal");
        return 0;
    }
    if ((as_i(&a[2]) & 0x80) != 0) y.neg = !y.neg;
    wetdec r;
    if (!wetdec_add(x, y, &r)) {
        return wetdec_raise(vm, rt, "System.OverflowException",
                            "Value was either too large or too small for a Decimal.");
    }
    wetdec_store(px, r);
    return 1;
}

static int i_dec_compare(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    wetdec x, y;
    if (n < 2 || !wetdec_read(a[0], &x, NULL) || !wetdec_read(a[1], &y, NULL)) {
        fail(vm, "Decimal.FCallCompare on something that is not a decimal");
        return 0;
    }
    out->kind = ILV_I4;
    out->i = wetdec_cmp(x, y);
    out->d = 0;
    return 1;
}

static int i_dec_mul(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)out;
    wetdec x, y;
    wobj *px = NULL;
    if (n < 2 || !wetdec_read(a[0], &x, &px) || !wetdec_read(a[1], &y, NULL)) {
        fail(vm, "Decimal.FCallMultiply on something that is not a decimal");
        return 0;
    }
    wetdec r;
    if (!wetdec_mul(x, y, &r)) {
        return wetdec_raise(vm, rt, "System.OverflowException",
                            "Value was either too large or too small for a Decimal.");
    }
    wetdec_store(px, r);
    return 1;
}

static int i_dec_div(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)out;
    wetdec x, y;
    wobj *px = NULL;
    if (n < 2 || !wetdec_read(a[0], &x, &px) || !wetdec_read(a[1], &y, NULL)) {
        fail(vm, "Decimal.FCallDivide on something that is not a decimal");
        return 0;
    }
    if (y.mag == 0) {
        return wetdec_raise(vm, rt, "System.DivideByZeroException", "Attempted to divide by zero.");
    }
    wetdec r;
    if (!wetdec_div(x, y, &r)) {
        return wetdec_raise(vm, rt, "System.OverflowException",
                            "Value was either too large or too small for a Decimal.");
    }
    wetdec_store(px, r);
    return 1;
}

/* Round to `decimals` places. Mode 0 (ToEven) is what Round(d), Round(d, n) and the C format use;
 * mode 1 (AwayFromZero) is the overload that names it. */
static int i_dec_round(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)out;
    wetdec x;
    wobj *px = NULL;
    if (n < 2 || !wetdec_read(a[0], &x, &px)) {
        fail(vm, "Decimal.FCallRound on something that is not a decimal");
        return 0;
    }
    int dec = (int)as_i(&a[1]);
    int mode = n >= 3 ? (int)as_i(&a[2]) : 0;
    if (dec < 0) dec = 0;
    if (dec > WETDEC_SCALE_MAX) dec = WETDEC_SCALE_MAX;
    if (x.scale > dec) {
        int drop = x.scale - dec;
        unsigned __int128 p = wetdec_pow10(drop);
        unsigned __int128 q = x.mag / p, r2 = x.mag % p;
        int up = 0;
        if (r2) {
            unsigned __int128 half = p / 2;
            if (mode == 1) up = (r2 >= half);
            else if (r2 > half) up = 1;
            else if (r2 == half) up = (int)(q & 1);
        }
        if (up) q++;
        x.mag = q;
        x.scale -= drop;
        if (x.mag == 0) x.neg = 0;
    }
    wetdec_store(px, x);
    return 1;
}

static int i_dec_truncate(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)out;
    wetdec x;
    wobj *px = NULL;
    if (n < 1 || !wetdec_read(a[0], &x, &px)) {
        fail(vm, "Decimal.FCallTruncate on something that is not a decimal");
        return 0;
    }
    if (x.scale > 0) {
        x.mag /= wetdec_pow10(x.scale);
        x.scale = 0;
        if (x.mag == 0) x.neg = 0;
    }
    wetdec_store(px, x);
    return 1;
}

static int i_dec_floor(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)out;
    wetdec x;
    wobj *px = NULL;
    if (n < 1 || !wetdec_read(a[0], &x, &px)) {
        fail(vm, "Decimal.FCallFloor on something that is not a decimal");
        return 0;
    }
    if (x.scale > 0) {
        unsigned __int128 p = wetdec_pow10(x.scale);
        unsigned __int128 q = x.mag / p, r2 = x.mag % p;
        if (r2 && x.neg && q < WETDEC_MAX) q++;          /* floor goes away from zero */
        x.mag = q;
        x.scale = 0;
    }
    wetdec_store(px, x);
    return 1;
}

static int i_dec_toint32(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    wetdec x;
    if (n < 1 || !wetdec_read(a[0], &x, NULL)) {
        fail(vm, "Decimal.FCallToInt32 on something that is not a decimal");
        return 0;
    }
    unsigned __int128 m = x.mag / wetdec_pow10(x.scale);
    if (m > (unsigned __int128)0x7FFFFFFF) {
        return wetdec_raise(vm, rt, "System.OverflowException",
                            "Value was either too large or too small for an Int32.");
    }
    out->kind = ILV_I4;
    out->i = x.neg ? -(int64_t)m : (int64_t)m;
    out->d = 0;
    return 1;
}

static int i_dec_todouble(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    wetdec x;
    if (n < 1 || !wetdec_read(a[0], &x, NULL)) {
        fail(vm, "Decimal.ToDouble on something that is not a decimal");
        return 0;
    }
    double v = (double)x.mag;
    for (int i = 0; i < x.scale; i++) v /= 10.0;
    if (x.neg) v = -v;
    out->kind = ILV_R8;
    out->d = v;
    out->i = 0;
    return 1;
}

/* `new decimal(int lo, int mid, int hi, bool isNegative, byte scale)`. */
static int i_dec_ctor(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)out;
    if (n < 6) { fail(vm, "Decimal.ctor with an argument count this runtime does not model"); return 0; }
    wobj *o = NULL;
    if (a[0].kind == ILV_ADDR) {
        wet_ilv *c = cell_of(&a[0]);
        if (c) o = obj_of(c);
    } else {
        o = obj_of(&a[0]);
    }
    if (!o || (o->kind != WOBJ_OBJ && o->kind != WOBJ_VAL) || o->n < 4) {
        fail(vm, "Decimal.ctor on something that is not a decimal");
        return 0;
    }
    wetdec d;
    d.mag = ((unsigned __int128)(uint32_t)as_i(&a[3]) << 64) |
            ((unsigned __int128)(uint32_t)as_i(&a[2]) << 32) |
            (uint32_t)as_i(&a[1]);
    d.neg = as_i(&a[4]) ? 1 : 0;
    d.scale = (int)(as_i(&a[5]) & 0x7F);
    if (d.scale > WETDEC_SCALE_MAX || d.mag > WETDEC_MAX) {
        return wetdec_raise(vm, rt, "System.ArgumentException",
                            "Decimal constructor arguments out of range.");
    }
    if (d.mag == 0) d.neg = 0;
    wetdec_store(o, d);
    return 1;
}

/* Decimal.ToString(): the coefficient with the decimal point `scale` digits from the right and the
 * culture's separator. A format string selects how many digits survive:
 *   null/""/"G"  the value as it stands (the scale is part of the value)
 *   "F<k>"       exactly k decimals, rounded half to even
 *   "N<k>"       the same with the culture's group separator
 *   "C<k>"       the culture's currency symbol, `curdigits` decimals
 */
static int i_dec_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    wetdec x;
    if (n < 1 || !wetdec_read(a[0], &x, NULL)) {
        fail(vm, "Decimal.ToString on something that is not a decimal");
        return 0;
    }
    if (!vm->cul.got) wet_culture_from_host(&vm->cul);
    const char *dsep = vm->cul.dec[0] ? vm->cul.dec : ".";
    char spec = 0;
    int prec = -1, spec_lower = 0;
    if (n >= 2 && is_str(&a[1])) {
        wobj *fs = obj_of(&a[1]);
        if (fs && fs->n > 0) {
            spec = (char)fs->v[0].i;
            spec_lower = (spec >= 'a' && spec <= 'z');
            if (spec >= 'a' && spec <= 'z') spec = (char)(spec - 'a' + 'A');
            /* Every digit of the precision, not just the first: "F10" was read as "F1" and
             * (1m/3m).ToString("F10") printed "0.3". */
            if (fs->n > 1) {
                prec = 0;
                for (int k = 1; k < fs->n && k < 3; k++) {
                    int c = (int)fs->v[k].i - '0';
                    if (c < 0 || c > 9) break;
                    prec = prec * 10 + c;
                }
                if (prec > 99) prec = 99;
            }
        }
    }
    /* "G0" (and a G with no digits) asks for the DEFAULT: the value's own scale, no rounding. */
    if (spec == 'G' && prec <= 0) spec = 0;
    int pct = 0, cur = 0, grouped = 0;
    char body[256];
    int o = 0;
    if (spec == 'P') {
        /* P scales the VALUE by a hundred and appends the percent symbol; it is N-shaped
         * underneath, so the multiplication happens on the coefficient before any rounding. */
        if (prec < 0) prec = 2;
        pct = 1;
        grouped = 1;
        x.mag *= 100;
    } else if (spec == 'C') {
        if (prec < 0) prec = vm->cul.curdigits >= 0 ? vm->cul.curdigits : 2;
        cur = 1;
        grouped = 1;
    } else if (spec == 'F' || spec == 'N') {
        if (prec < 0) prec = vm->cul.curdigits >= 0 ? vm->cul.curdigits : 2;
        if (spec == 'N') grouped = 1;
    } else if (spec == 'E' || spec == 'G') {
        /* scientific / general, below */
    } else if (spec) {
        /* Decimal supports C, E, F, G, N and P. "D" and "X" are INTEGRAL formats: the CLR answers
         * them with a FormatException, and printing the digits anyway was a silent wrong answer. */
        return intrin_raise(vm, rt, "System.FormatException");
    }

    if (spec == 'E' || spec == 'G') {
        /* The digits, most significant first, and the exponent of the leading one. */
        char dg[64];
        int nd = 0;
        unsigned __int128 m2 = x.mag;
        if (m2 == 0) dg[nd++] = '0';
        while (m2) { dg[nd++] = (char)('0' + (int)(m2 % 10)); m2 /= 10; }
        for (int k = 0; k < nd / 2; k++) { char t2 = dg[k]; dg[k] = dg[nd - 1 - k]; dg[nd - 1 - k] = t2; }
        int scale2 = (int)x.scale;                 /* may go NEGATIVE when rounding a big number */
        int e10 = nd - scale2 - 1;
        int sci = 0, keepsig = prec;
        if (spec == 'E') {
            if (prec < 0) prec = 6;
            keepsig = prec + 1;
            sci = 1;
        }
        if (keepsig > 0 && nd > keepsig) {
            int drop = nd - keepsig;
            unsigned __int128 p = wetdec_pow10(drop);
            unsigned __int128 q = x.mag / p, r2 = x.mag % p;
            if (r2 && r2 >= p / 2) q++;
            x.mag = q;
            scale2 -= drop;
            nd = 0;
            m2 = x.mag;
            if (m2 == 0) dg[nd++] = '0';
            while (m2) { dg[nd++] = (char)('0' + (int)(m2 % 10)); m2 /= 10; }
            for (int k = 0; k < nd / 2; k++) { char t2 = dg[k]; dg[k] = dg[nd - 1 - k]; dg[nd - 1 - k] = t2; }
            e10 = nd - scale2 - 1;
        }
        if (spec == 'G' && prec > 0) sci = (e10 < -5 || e10 >= prec);
        if (x.neg) body[o++] = '-';
        if (sci) {
            int frac = (spec == 'E') ? prec : (prec > 0 ? prec - 1 : 0);
            body[o++] = nd > 0 ? dg[0] : '0';
            int last = 0;                           /* last written fraction digit, for G's trimming */
            if (frac > 0) {
                body[o++] = '.';
                int base = o;
                for (int k = 1; k <= frac; k++) body[o++] = (k < nd) ? dg[k] : '0';
                last = o;
                if (spec == 'G') {
                    while (o > base && body[o - 1] == '0') o--;
                    if (o == base) o--;             /* a trimmed-to-nothing fraction keeps no point */
                }
                (void)last;
            }
            body[o++] = spec_lower ? 'e' : 'E';
            int ae = e10 < 0 ? -e10 : e10;
            /* "E" writes a THREE-digit exponent and "G" a two-digit one: measured,
             * (1234.5678m).ToString("E2") is 1.23E+003 and ToString("G2") is 1.2E+03. */
            o += snprintf(body + o, sizeof body - (size_t)o, spec == 'E' ? "%c%03d" : "%c%02d",
                          e10 < 0 ? '-' : '+', ae);
        } else {
            /* plain, trailing zeros trimmed: G SHOWS the value's own scale when it was not asked
             * to round (1.500m.ToString("G") is "1.500"), and trims what the rounding added. */
            int intlen3 = e10 + 1;
            if (intlen3 <= 0) body[o++] = '0';
            else for (int k = 0; k < intlen3; k++) body[o++] = (k < nd) ? dg[k] : '0';
            int fstart = e10 + 1;
            int fcount = scale2 + (fstart > 0 ? 0 : -fstart);
            if (fcount > 0) {
                int b0 = o;
                body[o++] = '.';
                for (int k = 0; k < fcount; k++) {
                    int idx = fstart + k;
                    body[o++] = (idx >= 0 && idx < nd) ? dg[idx] : '0';
                }
                if (spec == 'G') {
                    while (o > b0 + 1 && body[o - 1] == '0') o--;
                    if (o == b0 + 1) o = b0;
                }
            }
        }
    } else {
    if (spec && x.scale > prec) {
        int drop = x.scale - prec;
        unsigned __int128 p = wetdec_pow10(drop);
        unsigned __int128 q = x.mag / p, r2 = x.mag % p;
        if (r2) {
            unsigned __int128 half = p / 2;
            /* Decimal.ToString rounds HALF AWAY FROM ZERO, not half to even: measured,
             * `(0.125m).ToString("F2")` is "0.13" and `(1.005m).ToString("F2")` is "1.01", while
             * the banker's rounding that was here gave "0.12" and "1.00". */
            if (r2 >= half) q++;
        }
        x.mag = q;
        x.scale = prec;
        if (x.mag == 0) x.neg = 0;
    } else if (spec == 'F' || spec == 'N' || spec == 'C' || spec == 'P') {
        while (x.scale < prec) { x.mag *= 10; x.scale++; }
    }
    char digits[40];
    int nd = 0;
    unsigned __int128 m = x.mag;
    if (m == 0) digits[nd++] = '0';
    while (m) { digits[nd++] = (char)('0' + (int)(m % 10)); m /= 10; }
    if (x.neg) body[o++] = '-';
    int intlen2 = nd - x.scale;
    const char *grp = vm->cul.grp[0] ? vm->cul.grp : ",";
    int gl = (int)strlen(grp);
    int gsz = vm->cul.ngroups > 0 ? vm->cul.groups[0] : 3;
    if (gsz <= 0) gsz = 3;
    int dsl = (int)strlen(dsep);
    if (intlen2 <= 0) {
        body[o++] = '0';
        if (x.scale > 0) {
            memcpy(body + o, dsep, (size_t)dsl);
            o += dsl;
            for (int k = -intlen2; k > 0; k--) body[o++] = '0';
            for (int k = nd - 1; k >= 0; k--) body[o++] = digits[k];
        }
    } else {
        for (int k = 0; k < intlen2; k++) {
            body[o++] = digits[nd - 1 - k];
            int left = intlen2 - k - 1;
            if (grouped && left > 0 && left % gsz == 0) {
                memcpy(body + o, grp, (size_t)gl);
                o += gl;
            }
        }
        if (x.scale > 0) {
            memcpy(body + o, dsep, (size_t)dsl);
            o += dsl;
            for (int k = nd - intlen2 - 1; k >= 0; k--) body[o++] = digits[k];
        }
    }
    if (pct) body[o++] = '%';
    body[o] = 0;
    if (cur) {
        /* The currency PATTERNS, not a symbol glued on: CurrencyNegativePattern 0 is "($n)" and
         * this machine's is 0, so a negative amount is parenthesised with the symbol INSIDE --
         * appending "$" after the digits printed 1,234.50$ for ($1,234.50). */
        const char *sym = vm->cul.cur[0] ? vm->cul.cur : "$";
        int np = x.neg ? vm->cul.cnegpat : vm->cul.cpospat;
        const char *dig = x.neg ? body + 1 : body;
        char t2[256];
        switch (np) {
        case 0: snprintf(t2, sizeof t2, "%s%s", sym, dig); if (x.neg) snprintf(t2, sizeof t2, "(%s%s)", sym, dig); break;
        case 1: snprintf(t2, sizeof t2, "%s%s", dig, sym); if (x.neg) snprintf(t2, sizeof t2, "-%s%s", dig, sym); break;
        case 2: snprintf(t2, sizeof t2, "%s %s", sym, dig); if (x.neg) snprintf(t2, sizeof t2, "%s-%s", sym, dig); break;
        case 3: snprintf(t2, sizeof t2, "%s%s", dig, sym); if (x.neg) snprintf(t2, sizeof t2, "%s-%s", dig, sym); break;
        case 4: snprintf(t2, sizeof t2, "%s%s", sym, dig); break;
        case 5: if (x.neg) snprintf(t2, sizeof t2, "(%s %s)", sym, dig); else snprintf(t2, sizeof t2, "%s %s", sym, dig); break;
        case 6: snprintf(t2, sizeof t2, "%s%s", dig, sym); break;
        case 7: if (x.neg) snprintf(t2, sizeof t2, "%s-%s", sym, dig); else snprintf(t2, sizeof t2, "%s%s", sym, dig); break;
        case 8: if (x.neg) snprintf(t2, sizeof t2, "-%s %s", dig, sym); else snprintf(t2, sizeof t2, "%s %s", dig, sym); break;
        case 9: if (x.neg) snprintf(t2, sizeof t2, "-%s %s", sym, dig); else snprintf(t2, sizeof t2, "%s %s", sym, dig); break;
        case 10: if (x.neg) snprintf(t2, sizeof t2, "%s %s-", dig, sym); else snprintf(t2, sizeof t2, "%s %s", dig, sym); break;
        case 11: if (x.neg) snprintf(t2, sizeof t2, "%s %s-", sym, dig); else snprintf(t2, sizeof t2, "%s %s", sym, dig); break;
        case 12: if (x.neg) snprintf(t2, sizeof t2, "%s -%s", sym, dig); else snprintf(t2, sizeof t2, "%s %s", sym, dig); break;
        case 13: if (x.neg) snprintf(t2, sizeof t2, "%s-%s", dig, sym); else snprintf(t2, sizeof t2, "%s%s", dig, sym); break;
        case 14: if (x.neg) snprintf(t2, sizeof t2, "(%s %s)", dig, sym); else snprintf(t2, sizeof t2, "%s %s", dig, sym); break;
        default: if (x.neg) snprintf(t2, sizeof t2, "(%s %s)", sym, dig); else snprintf(t2, sizeof t2, "%s %s", sym, dig); break;
        }
        snprintf(body, sizeof body, "%s", t2);
        o = (int)strlen(body);
    }
    }

    int64_t u[160];
    for (int i = 0; i < o; i++) u[i] = (unsigned char)body[i];
    *out = mk_str(vm, rt, u, o);
    return 1;
}

/* DateTime.IsLeapSecondsSupportedSystem asks the HOST whether the OS has leap-second data
 * enabled -- a registry read in .NET Framework. This runtime's tick model counts the same 100ns
 * ticks the CLR does and has no leap-second table, so the answer is false: leap seconds only ever
 * changed the parsing of a literal ":60" second and the FILETIME conversions, neither of which is
 * a tick this runtime would otherwise get right. */
static int i_datetime_leapseconds(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = 0;
    return 1;
}

/* TimeSpan.Parse is managed parsing wrapped around the ambient culture's TimeSpan patterns.
 * The one pattern that is not a culture's opinion is "c" -- [-][d.]hh:mm:ss[.fffffff] -- and it
 * is what every program that writes a literal time means. That grammar is answered here; the
 * culture-specific forms (a bare "1:30 PM") would need a pattern table this runtime does not
 * have and are refused by the grammar rather than guessed. */
/* TimeSpan.ToString. The constant formats were MEASURED, and two of them are not what the names
 * suggest: "c" is `[-][d.]hh:mm:ss[.fffffff]` with the fraction written only when it is not zero but
 * ALWAYS seven digits when it is ("00:00:00.5000000"), "g" leaves the hours unpadded and joins the
 * days with a colon ("1:2:03:04"), and "G" always writes the fraction ("1:02:03:04.0000000"). */
static void ts_emit(char *buf, int *bl, int64_t ticks, const char *pattern, int sign) {
    int neg = ticks < 0;
    uint64_t t = neg ? (uint64_t)(-(ticks + 1)) + 1 : (uint64_t)ticks;
    int64_t days = (int64_t)(t / 864000000000ULL);
    uint64_t rest = t % 864000000000ULL;
    int hh = (int)(rest / 36000000000ULL);
    int mm = (int)((rest / 600000000ULL) % 60);
    int ss = (int)((rest / 10000000ULL) % 60);
    int frac = (int)(rest % 10000000ULL);
    if (neg && sign) buf[(*bl)++] = '-';
    for (const char *p = pattern; *p;) {
        char c = *p;
        int run = 1;
        while (p[run] == c) run++;
        char d[24];
        int k = 0;
        switch (c) {
        case 'd':
            k = (run > 1) ? snprintf(d, sizeof d, "%0*lld", run, (long long)days)
                          : snprintf(d, sizeof d, "%lld", (long long)days);
            for (int i = 0; i < k; i++) buf[(*bl)++] = d[i];
            p += run;
            continue;
        case 'h':
            k = (run > 1) ? snprintf(d, sizeof d, "%02d", hh) : snprintf(d, sizeof d, "%d", hh);
            for (int i = 0; i < k; i++) buf[(*bl)++] = d[i];
            p += run;
            continue;
        case 'm':
            k = snprintf(d, sizeof d, "%02d", mm);
            for (int i = 0; i < k; i++) buf[(*bl)++] = d[i];
            p += run;
            continue;
        case 's':
            k = snprintf(d, sizeof d, "%02d", ss);
            for (int i = 0; i < k; i++) buf[(*bl)++] = d[i];
            p += run;
            continue;
        case 'f':
            snprintf(d, sizeof d, "%07d", frac);
            for (int i = 0; i < run && i < 7; i++) buf[(*bl)++] = d[i];
            p += run;
            continue;
        case '\\':
            if (p[1]) { buf[(*bl)++] = p[1]; p += 2; } else p++;
            continue;
        case '\'': case '"': {
            char q = c;
            p++;
            while (*p && *p != q) buf[(*bl)++] = *p++;
            if (*p == q) p++;
            continue;
        }
        default:
            buf[(*bl)++] = c;
            p++;
            continue;
        }
    }
}

static int i_timespan_tostring_c(wet_ilvm *vm, wet_rt *rt, wet_ilv recv, const char *fmt_in,
                                wet_ilv *out) {
    /* A struct method can arrive with its receiver as an ADDRESS to the value's cell rather than a
     * reference to an object -- `a.ToString("c")` compiles to a managed pointer, and reading it as
     * an object made a perfectly good TimeSpan "not a TimeSpan". */
    if (recv.kind == ILV_ADDR) {
        wet_ilv *pc = cell_of(&recv);
        if (pc && (pc->kind == ILV_REF || pc->kind == ILV_I8)) recv = *pc;
    }
    wobj *o = obj_of(&recv);
    if (!o || (o->kind != WOBJ_VAL && o->kind != WOBJ_BOX) || o->n < 1) {
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[ts] recv kind=%d obj=%p o_n=%d\n", (int)recv.kind, (void *)o,
                    o ? (int)o->n : -1);
        fail(vm, "TimeSpan.ToString on something that is not a TimeSpan");
        return 0;
    }
    /* A boxed struct is addressed one level down: the box holds a reference to the value, not the
     * value's payload. Reading the box's slot directly printed a plausible-looking garbage
     * TimeSpan for `string.Format("{0,14}", ts)`. */
    if (o->kind == WOBJ_BOX && o->n > 0) {
        wobj *inner = obj_of(&o->v[0]);
        if (inner && inner->kind == WOBJ_VAL && inner->n > 0) o = inner;
    }
    int64_t ticks = as_i(&o->v[0]);
    char fmt[32] = {0};
    if (fmt_in) {
        int sl = (int)strlen(fmt_in);
        if (sl > (int)sizeof fmt - 1) sl = (int)sizeof fmt - 1;
        memcpy(fmt, fmt_in, (size_t)sl);
    }
    char buf[256];
    int bl = 0;
    uint64_t t = ticks < 0 ? (uint64_t)(-(ticks + 1)) + 1 : (uint64_t)ticks;
    int64_t days = (int64_t)(t / 864000000000ULL);
    int frac = (int)(t % 10000000ULL);
    int neg = ticks < 0;
    if (neg) buf[bl++] = '-';
    if (!fmt[0] || !strcmp(fmt, "c") || !strcmp(fmt, "t") || !strcmp(fmt, "T")) {
        /* c: days only when present, joined with '.', fraction only when non-zero */
        if (days) {
            char d[24];
            int k = snprintf(d, sizeof d, "%lld.", (long long)days);
            for (int i = 0; i < k; i++) buf[bl++] = d[i];
        }
        ts_emit(buf, &bl, ticks, "hh:mm:ss", 0);
        if (frac) {
            char d[16];
            snprintf(d, sizeof d, ".%07d", frac);
            for (int i = 0; d[i]; i++) buf[bl++] = d[i];
        }
    } else if (!strcmp(fmt, "g")) {
        if (days) {
            char d[24];
            int k = snprintf(d, sizeof d, "%lld:", (long long)days);
            for (int i = 0; i < k; i++) buf[bl++] = d[i];
        }
        ts_emit(buf, &bl, ticks, "h:mm:ss", 0);
        if (frac) {
            char d[16];
            snprintf(d, sizeof d, ".%07d", frac);
            for (int i = 0; d[i]; i++) buf[bl++] = d[i];
        }
    } else if (!strcmp(fmt, "G")) {
        if (days) {
            char d[24];
            int k = snprintf(d, sizeof d, "%lld:", (long long)days);
            for (int i = 0; i < k; i++) buf[bl++] = d[i];
        }
        ts_emit(buf, &bl, ticks, "hh:mm:ss", 0);
        char d[16];
        snprintf(d, sizeof d, ".%07d", frac);
        for (int i = 0; d[i]; i++) buf[bl++] = d[i];
    } else {
        ts_emit(buf, &bl, ticks, fmt, 0);      /* the sign was written above */
    }
    buf[bl] = 0;
    int64_t u[256];
    for (int i = 0; i < bl; i++) u[i] = (unsigned char)buf[i];
    *out = mk_str(vm, rt, u, bl);
    return 1;
}

static int i_timespan_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    char fmt[32] = {0};
    if (n >= 2 && is_str(&a[1])) {
        const wobj *fs = obj_of(&a[1]);
        int sl = fs->n < (int)sizeof fmt - 1 ? fs->n : (int)sizeof fmt - 1;
        for (int i = 0; i < sl; i++) fmt[i] = (char)(fs->v[i].i & 0x7F);
    }
    return i_timespan_tostring_c(vm, rt, a[0], fmt, out);
}

static int i_timespan_parse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wobj *so = obj_of(&a[0]);
    if (!so || so->kind != WOBJ_STR) {
        fail(vm, "TimeSpan.Parse without a string");
        return 0;
    }
    int len = (int)so->n;
    int i = 0;
    while (i < len && ((char)so->v[i].i == ' ' || (char)so->v[i].i == '\t')) i++;
    int neg = 0;
    if (i < len && ((char)so->v[i].i == '-' || (char)so->v[i].i == '+')) {
        neg = (char)so->v[i].i == '-';
        i++;
    }
    int64_t days = 0, hh = 0, mm = 0, ss = 0, frac = 0;
    int have = 0, bad = 0;
    /* the day part, if a '.' follows the digits */
    {
        int64_t v0 = 0, nd = 0;
        int j = i;
        while (i < len && (char)so->v[i].i >= '0' && (char)so->v[i].i <= '9') {
            v0 = v0 * 10 + ((char)so->v[i].i - '0');
            if (++nd > 8) { bad = 1; }
            i++;
        }
        if (bad) { goto fmt; }
        if (nd > 0 && i < len && (char)so->v[i].i == '.') {
            days = v0;
            i++;
        } else {
            i = j;                                        /* not a day: the field starts over */
        }
    }
    {
        int field[3] = { 0, 0, 0 };
        int64_t val[3] = { 0, 0, 0 };
        int k = 0;
        for (; k < 3; k++) {
            int64_t v1 = 0;
            int nd1 = 0;
            while (i < len && (char)so->v[i].i >= '0' && (char)so->v[i].i <= '9') {
                v1 = v1 * 10 + ((char)so->v[i].i - '0');
                nd1++;
                i++;
            }
            if (!nd1) break;
            val[k] = v1;
            field[k] = 1;
            if (k < 2 && i < len && (char)so->v[i].i == ':') { i++; continue; }
            break;
        }
        if (!field[0]) { bad = 1; goto fmt; }
        hh = val[0];
        if (k >= 1 && field[1]) mm = val[1];
        if (k >= 2 && field[2]) ss = val[2];
        have = 1;
    }
    if (i < len && (char)so->v[i].i == '.') {
        i++;
        int64_t f = 0;
        int nd = 0;
        while (i < len && (char)so->v[i].i >= '0' && (char)so->v[i].i <= '9') {
            if (nd < 7) f = f * 10 + ((char)so->v[i].i - '0');
            nd++;
            i++;
        }
        if (nd == 0) { bad = 1; goto fmt; }
        for (int k = nd; k < 7; k++) f *= 10;
        frac = f;
    }
    while (i < len && ((char)so->v[i].i == ' ' || (char)so->v[i].i == '\t')) i++;
    if (i != len || !have) { bad = 1; goto fmt; }
    {
        int64_t ticks = ((days * 24 + hh) * 60 + mm) * 60 + ss;
        ticks = ticks * 10000000LL + frac;
        if (neg) ticks = -ticks;
        uint32_t row = 0;
        int img = vm->cur;
        if (!type_row_by_fullname(vm, "System.TimeSpan", &row, &img)) {
            fail(vm, "this image has no System.TimeSpan to name");
            return 0;
        }
        wobj *tv = obj_new(vm, rt, WOBJ_VAL, row, 1, 0);
        if (!tv) { fail(vm, "out of memory"); return 0; }
        tv->img = (uint8_t)img;
        tv->v[0].kind = ILV_I8;
        tv->v[0].i = ticks;
        tv->v[0].d = 0;
        memset(out, 0, sizeof *out);
        out->kind = ILV_REF;
        out->i = (int64_t)(intptr_t)tv;
        return 1;
    }
fmt:
    return intrin_raise(vm, rt, "System.FormatException");
}

/* RuntimeHelpers.ProbeForSufficientStack is the stack-overflow guard the async builders call
 * before starting a state machine. A real thread's stack can be walked; this interpreter's call
 * depth is bounded by CALLMAX instead, which it enforces on every call -- so the probe answers
 * true and the guard that matters is the one already in place. */
static int i_probe_stack(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    out->kind = ILV_I4;
    out->i = 1;
    out->d = 0;
    return 1;
}

/* Thread.CurrentThread: this runtime runs IL on one thread, so there is exactly one Thread object
 * and it is created with its real slot count and every slot left zero -- which is the honest
 * state of it: no ExecutionContext, no culture, no principal. Everything that asks the thread a
 * question (IsBackground, ManagedThreadId) is intrinsicked separately; what asks for this object
 * gets a stable identity rather than a fresh one per call. */
static int i_thread_current(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)a; (void)n;
    static wobj *cached = NULL;
    if (cached) { *out = ref_of(cached); return 1; }
    uint32_t trow = 0;
    int timg = (int)vm->cur;
    char why[192];
    why[0] = 0;
    if (!type_row_of_name(vm, "System.Threading", "Thread", &trow, &timg, why, sizeof why)) {
        char w2[256];
        snprintf(w2, sizeof w2, "Thread.CurrentThread: %s%s%s", why[0] ? why : "no System.Threading.Thread",
                 "", "");
        fail(vm, w2);
        return 0;
    }
    wet_rt *trt = rt_for(vm, timg);
    if (!trt) { fail(vm, "Thread.CurrentThread: no metadata runtime for mscorlib"); return 0; }
    int32_t slots = base_slots(vm, trt, timg, trow) + trt->ninst[trow];
    if (slots > 63) slots = 63;
    wobj *th = obj_new(vm, trt, WOBJ_OBJ, trow, slots, 0);
    if (!th) { fail(vm, "out of memory"); return 0; }
    th->img = (uint8_t)timg;
    cached = th;
    *out = ref_of(th);
    return 1;
}

/* SecurityContext.GetImpersonationFlowMode answers which impersonation policy the process was
 * started with. This runtime has no security context, no Windows identity and no impersonation,
 * so the answer that matches its state is "flow nothing": the value that makes
 * ExecutionContext.Capture decide there is nothing to capture. The experiment that established
 * which branch that is: the other value sends Capture down SecurityContext.Capture, which
 * refuses, and this one runs the state machine to completion and to the CLR's own numbers. */
static int i_impersonation_mode(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    out->kind = ILV_I4;
    out->i = 1;
    out->d = 0;
    return 1;
}

/* JitHelpers.UnsafeCast<T>(object) and UnsafeEnumCast<T>(T) exist so the JIT can retype a
 * reference without a check; their IL bodies are a guard that throws InvalidOperationException,
 * because on a real runtime the JIT never emits the call. So the honest answer is the argument
 * itself: this interpreter's references carry their own type, and a "cast the JIT knows is safe"
 * is the same reference. Answering it is what lets the async builders run -- they use it to hand
 * a boxed state machine back as the type parameter it came from. */
static int i_jit_unsafe_cast(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt;
    if (n < 1) { fail(vm, "JitHelpers.UnsafeCast with no argument"); return 0; }
    *out = a[0];
    return 1;
}

/* ---- text encodings ---------------------------------------------------------------
 * An Encoding here is its STATE: a marker object whose pri is the codepage. The three
 * encodings a program can name without a provider -- UTF-8, ASCII, UTF-16LE -- are then
 * answered by the codec below, and everything else refuses by name rather than running
 * mscorlib's encoder chain (EncoderNLS, EncoderFallback, padding) with a wrong sized buffer.
 * This is the same choice Decimal and StringBuilder got: model the state, not the IL. */
enum { WET_ENC_UTF8 = 65001, WET_ENC_ASCII = 20127, WET_ENC_UTF16LE = 1200 };

static int enc_of(wobj *o, int *cp) {
    if (!o || o->kind != WOBJ_OBJ || !o->pri) return 0;
    *cp = o->pri;
    return *cp == WET_ENC_UTF8 || *cp == WET_ENC_ASCII || *cp == WET_ENC_UTF16LE;
}

static int enc_bytes_for(int cp, const wet_ilv *s, int len) {
    int n = 0;
    for (int i = 0; i < len; i++) {
        uint32_t ch = (uint32_t)as_i(&s[i]) & 0xFFFFu;
        if (cp == WET_ENC_ASCII) n += 1;
        else if (cp == WET_ENC_UTF16LE) n += 2;
        else if (ch < 0x80) n += 1;
        else if (ch < 0x800) n += 2;
        else n += 3;
    }
    return n;
}

static int enc_encode(int cp, const wet_ilv *s, int len, unsigned char *out, int cap) {
    int k = 0;
    for (int i = 0; i < len; i++) {
        uint32_t ch = (uint32_t)as_i(&s[i]) & 0xFFFFu;
        if (cp == WET_ENC_ASCII) {
            if (k >= cap) return -1;
            out[k++] = (ch < 0x80) ? (unsigned char)ch : (unsigned char)'?';
        } else if (cp == WET_ENC_UTF16LE) {
            if (k + 1 >= cap) return -1;
            out[k++] = (unsigned char)(ch & 0xFF);
            out[k++] = (unsigned char)(ch >> 8);
        } else if (ch < 0x80) {
            if (k >= cap) return -1;
            out[k++] = (unsigned char)ch;
        } else if (ch < 0x800) {
            if (k + 1 >= cap) return -1;
            out[k++] = (unsigned char)(0xC0 | (ch >> 6));
            out[k++] = (unsigned char)(0x80 | (ch & 0x3F));
        } else {
            if (k + 2 >= cap) return -1;
            out[k++] = (unsigned char)(0xE0 | (ch >> 12));
            out[k++] = (unsigned char)(0x80 | ((ch >> 6) & 0x3F));
            out[k++] = (unsigned char)(0x80 | (ch & 0x3F));
        }
    }
    return k;
}

/* Decoding never fails: a sequence that is not valid becomes U+FFFD, which is what the
 * default (replacement) fallback does -- no exception, and no silent truncation. */
static int enc_decode(int cp, const unsigned char *b, int n, uint32_t *out, int cap) {
    int k = 0, i = 0;
    while (i < n) {
        uint32_t ch = 0xFFFD;
        if (cp == WET_ENC_ASCII) {
            ch = b[i++];
        } else if (cp == WET_ENC_UTF16LE) {
            if (i + 1 >= n) { i = n; }
            else { ch = (uint32_t)b[i] | ((uint32_t)b[i + 1] << 8); i += 2; }
        } else if (b[i] < 0x80) {
            ch = b[i++];
        } else if ((b[i] & 0xE0) == 0xC0 && i + 1 < n && (b[i + 1] & 0xC0) == 0x80) {
            ch = ((uint32_t)(b[i] & 0x1F) << 6) | (uint32_t)(b[i + 1] & 0x3F);
            i += 2;
        } else if ((b[i] & 0xF0) == 0xE0 && i + 2 < n && (b[i + 1] & 0xC0) == 0x80 &&
                   (b[i + 2] & 0xC0) == 0x80) {
            ch = ((uint32_t)(b[i] & 0x0F) << 12) | ((uint32_t)(b[i + 1] & 0x3F) << 6) |
                 (uint32_t)(b[i + 2] & 0x3F);
            i += 3;
        } else {
            i++;
        }
        if (k < cap) out[k++] = ch;
    }
    return k;
}

static wobj *enc_marker(wet_ilvm *vm, wet_rt *rt, int cp) {
    uint32_t erow = 0;
    int eimg = (int)vm->cur;
    char why[160];
    why[0] = 0;
    if (!type_row_of_name(vm, "System.Text", "Encoding", &erow, &eimg, why, sizeof why)) return NULL;
    wet_rt *ert = rt_for(vm, eimg);
    if (!ert) return NULL;
    int32_t slots = base_slots(vm, ert, eimg, erow) + ert->ninst[erow];
    if (slots > 63) slots = 63;
    wobj *o = obj_new(vm, ert, WOBJ_OBJ, erow, slots, 0);
    if (!o) return NULL;
    o->img = (uint8_t)eimg;
    o->pri = (uint8_t)(cp == WET_ENC_UTF8 ? 1 : cp == WET_ENC_ASCII ? 2 : 3);
    return o;
}

static int enc_cp_of_marker(wobj *o) {
    if (!o || o->kind != WOBJ_OBJ) return 0;
    return o->pri == 1 ? WET_ENC_UTF8 : o->pri == 2 ? WET_ENC_ASCII : o->pri == 3 ? WET_ENC_UTF16LE : 0;
}

static int i_enc_get(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    wobj *m = enc_marker(vm, rt, WET_ENC_UTF8);
    if (!m) { fail(vm, "Encoding.UTF8: mscorlib has no System.Text.Encoding"); return 0; }
    *out = ref_of(m);
    return 1;
}

static int i_enc_get_ascii(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    wobj *m = enc_marker(vm, rt, WET_ENC_ASCII);
    if (!m) { fail(vm, "Encoding.ASCII: mscorlib has no System.Text.Encoding"); return 0; }
    *out = ref_of(m);
    return 1;
}

static int i_enc_get_unicode(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    wobj *m = enc_marker(vm, rt, WET_ENC_UTF16LE);
    if (!m) { fail(vm, "Encoding.Unicode: mscorlib has no System.Text.Encoding"); return 0; }
    *out = ref_of(m);
    return 1;
}

static int i_enc_getbytes(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "Encoding.GetBytes with no string argument"); return 0; }
    int cp = enc_cp_of_marker(obj_of(&a[0]));
    if (!cp) { fail(vm, "Encoding.GetBytes on an encoding this runtime does not model"); return 0; }
    wobj *s = obj_of(&a[1]);
    int len = (s && s->kind == WOBJ_STR) ? (int)s->n : 0;
    int cap = len * 3 + 4;
    unsigned char *buf = (unsigned char *)malloc((size_t)cap);
    if (!buf) { fail(vm, "out of memory"); return 0; }
    int got = enc_encode(cp, s ? s->v : NULL, len, buf, cap);
    if (got < 0) { free(buf); fail(vm, "Encoding.GetBytes overflowed its own size estimate"); return 0; }
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, got ? got : 1, ILV_I4);
    if (!arr) { free(buf); fail(vm, "out of memory"); return 0; }
    arr->rank = 1;
    arr->esz = 1;
    arr->n = got;
    for (int i = 0; i < got; i++) arr->v[i] = (wet_ilv){ILV_I4, buf[i], 0};
    free(buf);
    *out = ref_of(arr);
    return 1;
}

static int i_enc_getstring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "Encoding.GetString with no byte array"); return 0; }
    int cp = enc_cp_of_marker(obj_of(&a[0]));
    if (!cp) { fail(vm, "Encoding.GetString on an encoding this runtime does not model"); return 0; }
    wobj *arr = obj_of(&a[1]);
    if (!arr || arr->kind != WOBJ_ARR) {
        memset(out, 0, sizeof *out);
        return 1;                                  /* GetString(null) is "" */
    }
    int len = (int)arr->n;
    unsigned char *buf = (unsigned char *)malloc((size_t)(len ? len : 1));
    uint32_t *chars = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(len ? len : 1));
    if (!buf || !chars) { free(buf); free(chars); fail(vm, "out of memory"); return 0; }
    for (int i = 0; i < len; i++) buf[i] = (unsigned char)(as_i(&arr->v[i]) & 0xFF);
    int nch = enc_decode(cp, buf, len, chars, len ? len : 1);
    int64_t *slots = (int64_t *)malloc(sizeof(int64_t) * (size_t)(nch ? nch : 1));
    if (!slots) { free(buf); free(chars); fail(vm, "out of memory"); return 0; }
    for (int i = 0; i < nch; i++) slots[i] = (int64_t)chars[i];
    wet_ilv str = mk_str(vm, rt, slots, nch);
    free(slots); free(chars); free(buf);
    if (str.kind == ILV_VOID) { fail(vm, "out of memory"); return 0; }
    *out = str;
    return 1;
}

static int i_enc_getbytecount(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2) { fail(vm, "Encoding.GetByteCount with no string argument"); return 0; }
    int cp = enc_cp_of_marker(obj_of(&a[0]));
    if (!cp) { fail(vm, "Encoding.GetByteCount on an encoding this runtime does not model"); return 0; }
    wobj *s = obj_of(&a[1]);
    int len = (s && s->kind == WOBJ_STR) ? (int)s->n : 0;
    out->kind = ILV_I4;
    out->i = enc_bytes_for(cp, s ? s->v : NULL, len);
    out->d = 0;
    return 1;
}

static int i_enc_getcharcount(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2) { fail(vm, "Encoding.GetCharCount with no byte array"); return 0; }
    int cp = enc_cp_of_marker(obj_of(&a[0]));
    if (!cp) { fail(vm, "Encoding.GetCharCount on an encoding this runtime does not model"); return 0; }
    wobj *arr = obj_of(&a[1]);
    int len = (arr && arr->kind == WOBJ_ARR) ? (int)arr->n : 0;
    unsigned char *buf = (unsigned char *)malloc((size_t)(len ? len : 1));
    uint32_t *chars = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(len ? len : 1));
    if (!buf || !chars) { free(buf); free(chars); fail(vm, "out of memory"); return 0; }
    for (int i = 0; i < len; i++) buf[i] = (unsigned char)(as_i(&arr->v[i]) & 0xFF);
    int nch = enc_decode(cp, buf, len, chars, len ? len : 1);
    free(chars); free(buf);
    out->kind = ILV_I4;
    out->i = nch;
    out->d = 0;
    return 1;
}

/* ---- System.String constructors -------------------------------------------------
 * A string's characters are its slots, so `new string(char[])` is not a field-by-field
 * initialisation of the object newobj made -- it IS the string. The intrinsic answers with the
 * finished string and the newobj path takes it (see "an intrinsic ctor may answer with a
 * different object"). The pointer forms refuse by name: a char* here names raw memory whose
 * length is not written anywhere the runtime can read. */
static int i_string_ctor_arr(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "String..ctor with no array"); return 0; }
    wobj *arr = obj_of(&a[1]);
    if (!arr && a[1].kind == ILV_I4 && a[1].i == 0) { *out = mk_str(vm, rt, NULL, 0); return 1; }
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "String..ctor with something that is not a char array"); return 0; }
    int len = (int)arr->n;
    int64_t *sl = (int64_t *)malloc(sizeof(int64_t) * (size_t)(len ? len : 1));
    if (!sl) { fail(vm, "out of memory"); return 0; }
    for (int i = 0; i < len; i++) sl[i] = as_i(&arr->v[i]) & 0xFFFF;
    wet_ilv r = mk_str(vm, rt, sl, len);
    free(sl);
    if (r.kind == ILV_VOID) { fail(vm, "out of memory"); return 0; }
    *out = r;
    return 1;
}

static int i_string_ctor_arr3(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 4) { fail(vm, "String..ctor(char[],int,int) with too few arguments"); return 0; }
    wobj *arr = obj_of(&a[1]);
    int start = (int)as_i(&a[2]), cnt = (int)as_i(&a[3]);
    if (!arr || arr->kind != WOBJ_ARR) {
        if (cnt == 0) { *out = mk_str(vm, rt, NULL, 0); return 1; }
        fail(vm, "String..ctor(char[],int,int) with something that is not a char array");
        return 0;
    }
    if (start < 0 || cnt < 0 || start + cnt > (int)arr->n) {
        fail(vm, "String..ctor(char[],int,int) outside the array: this runtime does not run the "
                 "string's own bounds-check path");
        return 0;
    }
    int64_t *sl = (int64_t *)malloc(sizeof(int64_t) * (size_t)(cnt ? cnt : 1));
    if (!sl) { fail(vm, "out of memory"); return 0; }
    for (int i = 0; i < cnt; i++) sl[i] = as_i(&arr->v[start + i]) & 0xFFFF;
    wet_ilv r = mk_str(vm, rt, sl, cnt);
    free(sl);
    if (r.kind == ILV_VOID) { fail(vm, "out of memory"); return 0; }
    *out = r;
    return 1;
}

static int i_string_ctor_rep(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 3) { fail(vm, "String..ctor(char,int) with too few arguments"); return 0; }
    int ch = (int)(as_i(&a[1]) & 0xFFFF), cnt = (int)as_i(&a[2]);
    if (cnt < 0) { fail(vm, "String..ctor(char,int) with a negative count"); return 0; }
    int64_t *sl = (int64_t *)malloc(sizeof(int64_t) * (size_t)(cnt ? cnt : 1));
    if (!sl) { fail(vm, "out of memory"); return 0; }
    for (int i = 0; i < cnt; i++) sl[i] = ch;
    wet_ilv r = mk_str(vm, rt, sl, cnt);
    free(sl);
    if (r.kind == ILV_VOID) { fail(vm, "out of memory"); return 0; }
    *out = r;
    return 1;
}

/* ---- System.BitConverter ---------------------------------------------------------
 * Its IL writes through `fixed (byte* p = arr)`, which in this representation would write over a
 * slot's kind field instead of four bytes, so the conversions are answered directly: the value
 * goes to little-endian bytes (the host's order, and the only order this runtime runs on) and a
 * read reassembles the same way. The WIDTH is never guessed -- it is the declared parameter type
 * of the call site (`vm->cparam`), because `GetBytes(1)` and `GetBytes(1L)` are the same number
 * in this runtime until the signature says which one was written. */
static wobj *buf_to_bytes(wet_ilvm *vm, wet_rt *rt, const unsigned char *b, int n) {
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, n ? n : 1, ILV_I4);
    if (!arr) return NULL;
    arr->rank = 1;
    arr->esz = 1;
    arr->n = n;
    for (int i = 0; i < n; i++) arr->v[i] = (wet_ilv){ILV_I4, b[i], 0};
    return arr;
}

static int bc_width_of(const char *tn) {
    if (!tn) return 0;
    /* the signature parser spells a primitive both ways: `int32` at a call site and
     * `System.Int32` in a definition, so both are read here rather than one guessed at */
    static const struct { const char *a, *b; int w; } ww[] = {
        {"System.Single", "float32", -4}, {"System.Double", "float64", 8},
        {"System.Int64", "int64", 8}, {"System.UInt64", "uint64", 8},
        {"System.Int16", "int16", 2}, {"System.UInt16", "uint16", 2},
        {"System.Char", "char", 2}, {"System.Boolean", "bool", 1},
        {"System.Byte", "uint8", 1}, {"System.SByte", "int8", 1},
        {"System.Int32", "int32", 4}, {"System.UInt32", "uint32", 4},
    };
    for (size_t i = 0; i < sizeof ww / sizeof ww[0]; i++)
        if (!strcmp(tn, ww[i].a) || !strcmp(tn, ww[i].b)) return ww[i].w;
    return 0;
}

static int i_bc_getbytes(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 1) { fail(vm, "BitConverter.GetBytes with no value"); return 0; }
    int w = bc_width_of(vm->ncparam > 0 ? vm->cparam[0] : NULL);
    unsigned char b[8];
    memset(b, 0, sizeof b);
    if (w == -4) {
        float f = (float)a[0].d;
        uint32_t bits;
        memcpy(&bits, &f, 4);
        for (int i = 0; i < 4; i++) b[i] = (unsigned char)((bits >> (8 * i)) & 0xFF);
        w = 4;
    } else if (w == 0) {
        char why[240];
        snprintf(why, sizeof why,
                 "BitConverter.GetBytes of a type whose width this runtime cannot name "
                 "(ncparam=%d cparam0='%s' kind=%d)", vm->ncparam,
                 vm->ncparam > 0 ? vm->cparam[0] : "", (int)a[0].kind);
        fail(vm, why);
        return 0;
    } else if (a[0].kind == ILV_R8) {
        double d = a[0].d;
        uint64_t bits;
        memcpy(&bits, &d, 8);
        for (int i = 0; i < w; i++) b[i] = (unsigned char)((bits >> (8 * i)) & 0xFF);
    } else {
        int64_t v = as_i(&a[0]);
        for (int i = 0; i < w; i++) b[i] = (unsigned char)((v >> (8 * i)) & 0xFF);
    }
    wobj *arr = buf_to_bytes(vm, rt, b, w);
    if (!arr) { fail(vm, "out of memory"); return 0; }
    *out = ref_of(arr);
    return 1;
}

static int bc_read(const wet_ilv *arg, int start, unsigned char *b, int n) {
    wobj *arr = obj_of(arg);
    if (!arr || arr->kind != WOBJ_ARR) return 0;
    if (start < 0 || start + n > (int)arr->n) return 0;
    for (int i = 0; i < n; i++) b[i] = (unsigned char)(as_i(&arr->v[start + i]) & 0xFF);
    return 1;
}

static int bc_to_bits(wet_ilvm *vm, wet_ilv *a, int n, int width, uint64_t *u) {
    if (n < 2) { fail(vm, "BitConverter.To* with too few arguments"); return 0; }
    unsigned char b[8];
    memset(b, 0, sizeof b);
    if (!bc_read(&a[0], (int)as_i(&a[1]), b, width)) {
        char why[200];
        snprintf(why, sizeof why,
                 "BitConverter.To*: %d byte(s) at offset %d are outside the array", width,
                 (int)as_i(&a[1]));
        fail(vm, why);
        return 0;
    }
    *u = 0;
    for (int i = 0; i < width; i++) *u |= (uint64_t)b[i] << (8 * i);
    return 1;
}

static int bc_i4(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    uint64_t u;
    if (!bc_to_bits(vm, a, n, 4, &u)) return 0;
    out->kind = ILV_I4;
    out->i = (int64_t)(int32_t)(uint32_t)u;
    out->d = 0;
    return 1;
}

static int bc_u4(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    uint64_t u;
    if (!bc_to_bits(vm, a, n, 4, &u)) return 0;
    out->kind = ILV_I4;
    out->i = (int64_t)(uint32_t)u;
    out->d = 0;
    return 1;
}

static int bc_i2(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    uint64_t u;
    if (!bc_to_bits(vm, a, n, 2, &u)) return 0;
    out->kind = ILV_I4;
    out->i = (int64_t)(int16_t)(uint16_t)u;
    out->d = 0;
    return 1;
}

static int bc_u2(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    uint64_t u;
    if (!bc_to_bits(vm, a, n, 2, &u)) return 0;
    out->kind = ILV_I4;
    out->i = (int64_t)(uint16_t)u;
    out->d = 0;
    return 1;
}

static int bc_i8(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    uint64_t u;
    if (!bc_to_bits(vm, a, n, 8, &u)) return 0;
    out->kind = ILV_I8;
    out->i = (int64_t)u;
    out->d = 0;
    return 1;
}

static int bc_r4(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    uint64_t u;
    if (!bc_to_bits(vm, a, n, 4, &u)) return 0;
    uint32_t f = (uint32_t)u;
    float fv;
    memcpy(&fv, &f, 4);
    out->kind = ILV_R8;
    out->i = 0;
    out->d = (double)fv;
    return 1;
}

static int bc_r8(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    uint64_t u;
    if (!bc_to_bits(vm, a, n, 8, &u)) return 0;
    double dv;
    memcpy(&dv, &u, 8);
    out->kind = ILV_R8;
    out->i = 0;
    out->d = dv;
    return 1;
}

/* ---- Base64 ---------------------------------------------------------------------
 * Convert.ToBase64String sits in a Convert family with nineteen `ToString`/`ToInt32` overloads,
 * where a choice by name and arity is not a choice -- so the single-argument overloads that a
 * program can name without ambiguity are answered here, and the rest still refuse by name. The
 * alphabet is the standard one; no line breaks, because the 1-argument overload takes
 * Base64FormattingOptions.None. */
static const char b64a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int i_conv_tobase64(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 1) { fail(vm, "Convert.ToBase64String with no array"); return 0; }
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) {
        fail(vm, "Convert.ToBase64String with something that is not a byte array");
        return 0;
    }
    int len = (int)arr->n;
    int olen = ((len + 2) / 3) * 4;
    int64_t *sl = (int64_t *)malloc(sizeof(int64_t) * (size_t)(olen ? olen : 1));
    if (!sl) { fail(vm, "out of memory"); return 0; }
    int k = 0;
    for (int i = 0; i < len; i += 3) {
        uint32_t b0 = (uint32_t)(as_i(&arr->v[i]) & 0xFF);
        uint32_t b1 = (i + 1 < len) ? (uint32_t)(as_i(&arr->v[i + 1]) & 0xFF) : 0;
        uint32_t b2 = (i + 2 < len) ? (uint32_t)(as_i(&arr->v[i + 2]) & 0xFF) : 0;
        uint32_t trip = (b0 << 16) | (b1 << 8) | b2;
        sl[k++] = (unsigned char)b64a[(trip >> 18) & 0x3F];
        sl[k++] = (unsigned char)b64a[(trip >> 12) & 0x3F];
        sl[k++] = (i + 1 < len) ? (unsigned char)b64a[(trip >> 6) & 0x3F] : '=';
        sl[k++] = (i + 2 < len) ? (unsigned char)b64a[trip & 0x3F] : '=';
    }
    wet_ilv r = mk_str(vm, rt, sl, k);
    free(sl);
    if (r.kind == ILV_VOID) { fail(vm, "out of memory"); return 0; }
    *out = r;
    return 1;
}

static int b64val(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int i_conv_frombase64(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 1) { fail(vm, "Convert.FromBase64String with no string"); return 0; }
    wobj *str = obj_of(&a[0]);
    if (!str || str->kind != WOBJ_STR) {
        fail(vm, "Convert.FromBase64String with something that is not a string");
        return 0;
    }
    int len = (int)str->n;
    unsigned char *buf = (unsigned char *)malloc((size_t)(len + 1));
    if (!buf) { fail(vm, "out of memory"); return 0; }
    int k = 0, acc = 0, bits = 0;
    for (int i = 0; i < len; i++) {
        int ch = (int)(as_i(&str->v[i]) & 0xFF);
        if (ch == '=') break;
        int v = b64val(ch);
        if (v < 0) {
            if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') continue;
            free(buf);
            fail(vm, "Convert.FromBase64String: a character outside the base64 alphabet");
            return 0;
        }
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            buf[k++] = (unsigned char)((acc >> bits) & 0xFF);
        }
    }
    wobj *arr = buf_to_bytes(vm, rt, buf, k);
    free(buf);
    if (!arr) { fail(vm, "out of memory"); return 0; }
    *out = ref_of(arr);
    return 1;
}

/* ---- Convert.ToString(value, toBase) / Convert.ToInt32(text, fromBase) -----------
 * Two-argument Convert members share an arity with the format-provider overloads
 * (`ToString(object, IFormatProvider)` and `ToInt32(string, NumberStyles)`), so the choice cannot
 * be made by name and count. It is made by the DECLARED SECOND PARAMETER (`vm->cparam[1]`): an
 * integral type means a radix and is answered; anything else is refused by the type it actually
 * asked for, never answered as if it had asked for a radix. */
static int is_int_name(const char *tn) {
    if (!tn) return 0;
    return !strcmp(tn, "int32") || !strcmp(tn, "uint32") || !strcmp(tn, "int64") ||
           !strcmp(tn, "uint64") || !strcmp(tn, "int16") || !strcmp(tn, "uint16") ||
           !strcmp(tn, "int8") || !strcmp(tn, "uint8") || !strcmp(tn, "System.Int32") ||
           !strcmp(tn, "System.Int64");
}

static int i_conv_tostring_radix(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "Convert.ToString with too few arguments"); return 0; }
    const char *p1 = vm->ncparam > 1 ? vm->cparam[1] : NULL;
    if (!is_int_name(p1)) {
        char why[200];
        snprintf(why, sizeof why,
                 "Convert.ToString(%s, %s): only the radix overload is modelled here, and the "
                 "second argument is not an integral type",
                 vm->ncparam > 0 ? vm->cparam[0] : "?", p1 ? p1 : "?");
        fail(vm, why);
        return 0;
    }
    int64_t v = as_i(&a[0]);
    int radix = (int)as_i(&a[1]);
    if (radix != 2 && radix != 8 && radix != 10 && radix != 16) {
        char why[96];
        snprintf(why, sizeof why, "Convert.ToString with radix %d (2, 8, 10, 16)", radix);
        fail(vm, why);
        return 0;
    }
    const char *digits = "0123456789abcdefghijklmnopqrstuvwxyz";
    /* Outside base 10 the value is read as UNSIGNED, which is the BCL's own rule: -1 in base 16 is
     * "ffffffff" for an Int32 and "ffffffffffffffff" for an Int64, not "-1". The declared type of
     * the first argument says which width the complement is taken in. */
    const char *p0 = vm->ncparam > 0 ? vm->cparam[0] : NULL;
    int wide = p0 && (!strcmp(p0, "int64") || !strcmp(p0, "uint64") || !strcmp(p0, "System.Int64") ||
                      !strcmp(p0, "System.UInt64"));
    int neg = 0;
    uint64_t mag;
    if (radix == 10 || v >= 0) {
        neg = v < 0 && radix == 10;
        mag = neg ? (uint64_t)(-(v + 1)) + 1 : (uint64_t)v;
    } else {
        mag = wide ? (uint64_t)v : (uint64_t)(uint32_t)(int32_t)v;
    }
    char tmp[80];
    int tl = 0;
    do {
        tmp[tl++] = digits[mag % (unsigned)radix];
        mag /= (unsigned)radix;
    } while (mag && tl < (int)sizeof tmp - 1);
    if (neg) tmp[tl++] = '-';
    int64_t u[96];
    for (int i = 0; i < tl; i++) u[i] = (unsigned char)tmp[tl - 1 - i];
    *out = mk_str(vm, rt, u, tl);
    return out->kind != ILV_VOID;
}

static int i_conv_parse_radix(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1) { fail(vm, "Convert.ToInt with too few arguments"); return 0; }
    const char *p1 = vm->ncparam > 1 ? vm->cparam[1] : NULL;
    if (n >= 2 && !is_int_name(p1)) {
        char why[200];
        snprintf(why, sizeof why,
                 "Convert.ToInt32(%s, %s): only the radix overload is modelled here, and the "
                 "second argument is not an integral type",
                 vm->ncparam > 0 ? vm->cparam[0] : "?", p1 ? p1 : "?");
        fail(vm, why);
        return 0;
    }
    wobj *str = obj_of(&a[0]);
    if (!str || str->kind != WOBJ_STR) {
        fail(vm, "Convert.ToInt32 of something that is not a string");
        return 0;
    }
    int radix = n >= 2 ? (int)as_i(&a[1]) : 10;
    if (radix != 2 && radix != 8 && radix != 10 && radix != 16) {
        char why[96];
        snprintf(why, sizeof why, "Convert.ToInt32 with radix %d (2, 8, 10, 16)", radix);
        fail(vm, why);
        return 0;
    }
    int len = (int)str->n, i = 0, neg = 0;
    while (i < len) {
        int c = (int)(as_i(&str->v[i]) & 0xFF);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { i++; continue; }
        break;
    }
    if (i < len) {
        int c = (int)(as_i(&str->v[i]) & 0xFF);
        if (c == '-') { neg = 1; i++; }
        else if (c == '+') i++;
    }
    if (radix == 16 && i + 1 < len && (as_i(&str->v[i]) & 0xFF) == '0' &&
        ((as_i(&str->v[i + 1]) & 0xFF) == 'x' || (as_i(&str->v[i + 1]) & 0xFF) == 'X'))
        i += 2;
    uint64_t acc = 0;
    int any = 0;
    for (; i < len; i++) {
        int c = (int)(as_i(&str->v[i]) & 0xFF);
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
        else break;
        if (d >= radix) break;
        acc = acc * (unsigned)radix + (unsigned)d;
        any = 1;
    }
    if (!any) {
        fail(vm, "Convert.ToInt32 of a string with no digits in its radix");
        return 0;
    }
    out->kind = ILV_I4;
    out->i = neg ? -(int64_t)acc : (int64_t)acc;
    out->d = 0;
    return 1;
}

/* AppDomain.nGetAppXFlags (Environment carries the same native) answers whether this process
 * carries a Windows Store package
 * identity, and mscorlib consults it while resolving the default culture -- so a plain `int.Parse`
 * with an explicit NumberStyles reaches it. This runtime IS a desktop process with no package
 * identity and no WinRT activation, which is the zero flag set; the CLR returns the same on an
 * ordinary desktop run of the same program, and the differential gate is what keeps that claim
 * honest rather than this comment. */
static int i_appx_flags(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    out->kind = ILV_I4;
    out->i = 0;
    out->d = 0;
    return 1;
}

/* Environment.WinRTSupported is an InternalCall whose answer is a PLATFORM FACT, not a
 * computation: on Windows the CLR says true, and that true is what steers mscorlib's own IL down
 * the Win32 paths (Console's initialization among them). This host is Windows, so it says true for
 * the same reason -- and a runtime that answered false here would be describing a different
 * machine. */
static int i_winrt_supported(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    out->kind = ILV_I4;
    out->i = 1;
    out->d = 0;
    return 1;
}

/* ParseNumbers.IntToString is the BCL's own integer formatting primitive -- an InternalCall that
 * mscorlib's IL reaches directly, which is why an intrinsic on Int32.ToString never saw it.
 * TimeSpanFormat.IntToString is the immediate caller: `ParseNumbers.IntToString(n, 10, digits,
 * '0', 0)`, and that is where "01:30:00" gets its zero padding. Radix, width and the pad
 * character are all part of the contract; flags bit 0 pads on the RIGHT instead of the left. */
static int i_parsenumbers_inttostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 5) { fail(vm, "ParseNumbers.IntToString without its five arguments"); return 0; }
    int64_t v = as_i(&a[0]);
    int radix = (int)as_i(&a[1]);
    int width = (int)as_i(&a[2]);
    int pad = (int)(unsigned char)as_i(&a[3]);
    int flags = (int)as_i(&a[4]);
    if (radix < 2 || radix > 36) {
        char why[96];
        snprintf(why, sizeof why, "ParseNumbers.IntToString with radix %d (2..36)", radix);
        fail(vm, why);
        return 0;
    }
    const char *digits = "0123456789abcdefghijklmnopqrstuvwxyz";
    int neg = v < 0;
    uint64_t mag = neg ? (uint64_t)(-(v + 1)) + 1 : (uint64_t)v;
    char tmp[80];
    int tl = 0;
    do {
        tmp[tl++] = digits[mag % (unsigned)radix];
        mag /= (unsigned)radix;
    } while (mag && tl < (int)sizeof tmp - 1);
    if (neg) tmp[tl++] = '-';
    for (int i = 0; i < tl / 2; i++) { char c = tmp[i]; tmp[i] = tmp[tl - 1 - i]; tmp[tl - 1 - i] = c; }
    int total = width > tl ? width : tl;
    int64_t u[160];
    int bl = 0;
    int leftjust = (flags & 1) != 0;
    if (!leftjust) for (int i = tl; i < total && bl < 150; i++) u[bl++] = pad;
    for (int i = 0; i < tl && bl < 150; i++) u[bl++] = (unsigned char)tmp[i];
    if (leftjust) for (int i = tl; i < total && bl < 150; i++) u[bl++] = pad;
    *out = mk_str(vm, rt, u, bl);
    return 1;
}

/* ---- System.DateTime --------------------------------------------------------------
 * A DateTime is one instance field, `dateData`: 62 bits of ticks (100ns since 0001-01-01) and two
 * bits of kind. Its arithmetic is managed IL and runs here as IL; what could not run is the
 * FORMATTING, because DateTimeFormat reads the ambient culture through Thread.CurrentThread and
 * then a calendar through InternalCalls. Formatting is a host service, like Console, so it is
 * answered here -- from the tick count, with the civil calendar written out rather than borrowed.
 */
#define DT_TICKS_PER_DAY 864000000000LL

static int dt_read(wet_ilvm *vm, wet_ilv v, uint64_t *dateData) {
    wobj *o = NULL;
    if (v.kind == ILV_ADDR) {
        wet_ilv *c = cell_of(&v);
        if (c) o = obj_of(c);
    } else {
        o = obj_of(&v);
    }
    if (!o) return 0;
    while (o->kind == WOBJ_BOX && o->n > 0 && o->v[0].kind == ILV_REF) o = obj_of(&o->v[0]);
    if (!o || (o->kind != WOBJ_OBJ && o->kind != WOBJ_VAL) || o->n < 1) return 0;
    wet_ilv f = o->v[0];
    if (f.kind == ILV_I8) { *dateData = (uint64_t)f.i; return 1; }
    if (f.kind == ILV_I4) { *dateData = (uint64_t)(uint32_t)f.i; return 1; }
    *dateData = (uint64_t)f.i;
    return 1;
}

/* The civil calendar, from the tick count up. Hinnant's days-to-civil, with day 0 being
 * 0001-01-01 -- 306 days after 0000-03-01, which is where the 400-year cycle starts. */
static void dt_split(uint64_t dateData, int *y, int *mo, int *d, int *h, int *mi, int *s2,
                     int *tick, int *dow) {
    int64_t ticks = (int64_t)(dateData & 0x3FFFFFFFFFFFFFFFULL);
    int64_t days = ticks / DT_TICKS_PER_DAY;
    int64_t rem = ticks % DT_TICKS_PER_DAY;
    *h = (int)(rem / 36000000000LL);
    rem %= 36000000000LL;
    *mi = (int)(rem / 600000000LL);
    rem %= 600000000LL;
    *s2 = (int)(rem / 10000000LL);
    *tick = (int)(rem % 10000000LL);
    int64_t z = days + 306;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *mo = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yy + (*mo <= 2 ? 1 : 0));
    *dow = (int)((days + 1) % 7);                    /* 0001-01-01 was a Monday, and CLR Monday=1 */
}

/* This machine's UTC offset, in minutes, for an instant -- read from the CRT's own view of the
 * local zone so a daylight-saving boundary is the host's answer and not a remembered number. A
 * DateTime already marked Utc has none. */
static int dt_offset_min(int64_t ticks, int kind) {
    if (kind == 1) return 0;
    time_t t = (time_t)((ticks - 621355968000000000LL) / 10000000LL);
    struct tm g;
    struct tm *gp = gmtime(&t);
    if (!gp) return 0;
    g = *gp;
    g.tm_isdst = -1;
    time_t lt = mktime(&g);
    if (lt == (time_t)-1) return 0;
    /* mktime reads the UTC fields as LOCAL time, so for a zone five hours behind UTC it returns
     * t + 5h and the offset the caller wants is the NEGATIVE of that difference. */
    return (int)((double)(t - lt) / 60.0);
}

/* The standard one-letter formats ARE the culture's patterns, so they are read from the culture --
 * the same place the number separators come from -- instead of being remembered per letter. The
 * five that are culture-INVARIANT ("s", "u", "o", "R") are constants by specification. */
static const char *dt_std_pattern(wet_ilvm *vm, char c, char *tmp, size_t cap) {
    wet_culture *k = &vm->cul;
    if (!k->got) wet_culture_from_host(k);
    switch (c) {
    case 'd': return k->dshort;
    case 'D': return k->dlong;
    case 't': return k->tshort;
    case 'T': return k->tlong;
    case 'f': snprintf(tmp, cap, "%s %s", k->dlong, k->tshort); return tmp;
    case 'F': snprintf(tmp, cap, "%s %s", k->dlong, k->tlong); return tmp;
    case 'g': snprintf(tmp, cap, "%s %s", k->dshort, k->tshort); return tmp;
    case 'G': snprintf(tmp, cap, "%s %s", k->dshort, k->tlong); return tmp;
    case 'M': case 'm': return k->monthday;
    case 'Y': case 'y': return k->yearmonth;
    case 's': return "yyyy'-'MM'-'dd'T'HH':'mm':'ss";
    case 'u': return "yyyy'-'MM'-'dd HH':'mm':'ss'Z'";
    case 'R': case 'r': return "ddd, dd MMM yyyy HH':'mm':'ss 'GMT'";
    case 'o': case 'O': return "yyyy'-'MM'-'dd'T'HH':'mm':'ss'.'fffffffK";
    default: return NULL;
    }
}

/* ---- Guid ---------------------------------------------------------------------------------
 * mscorlib's Guid is sixteen bytes read as int, short, short, then eight loose bytes, and the
 * grouping is NOT the byte order: "D" prints the first field as a 32-bit number in HOST order and
 * the last eight bytes in the order they are stored, while ToByteArray reverses the three leading
 * fields to little-endian. Measured, not assumed:
 *
 *   ToString()     0f8fad5b-d9cb-469f-a165-70867728950e
 *   ToString("N")  0f8fad5bd9cb469fa16570867728950e
 *   ToString("X")  {0x0f8fad5b,0xd9cb,0x469f,{0xa1,...,0x0e}}
 *   ToByteArray()  5b ad 8f 0f | cb d9 | 9f 46 | a1 ...
 *   Parse          takes D, N, B, P and X forms; a short hex run is a FormatException
 */
static int guid_val(wet_ilvm *vm, wet_rt *rt, uint32_t a, uint32_t bc, uint32_t de, uint32_t hj,
                    wet_ilv *out) {
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_by_fullname(vm, "System.Guid", &row, &img)) {
        fail(vm, "Guid: this image has no System.Guid to name");
        return 0;
    }
    wet_rt *r2 = rt;
    if (img != vm->cur) { wet_rt *rr = rt_for(vm, img); if (rr) r2 = rr; }
    /* ELEVEN slots -- one per metadata field (_a, _b, _c, then the eight loose bytes), because
     * that is what initobj makes for a struct: `Guid.Empty` read as a four-slot value arrived
     * empty, and ldfld of _e would have read the wrong field. */
    wobj *o = obj_new(vm, r2, WOBJ_VAL, row, 11, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    o->n = 11;
    o->v[0].kind = ILV_I4; o->v[0].i = (int32_t)a;      /* _a */
    o->v[1].kind = ILV_I4; o->v[1].i = (int32_t)(int16_t)((bc >> 16) & 0xFFFF);   /* _b */
    o->v[2].kind = ILV_I4; o->v[2].i = (int32_t)(int16_t)(bc & 0xFFFF);           /* _c */
    o->v[3].kind = ILV_I4; o->v[3].i = (de >> 24) & 0xFF;   /* _d */
    o->v[4].kind = ILV_I4; o->v[4].i = (de >> 16) & 0xFF;   /* _e */
    o->v[5].kind = ILV_I4; o->v[5].i = (de >> 8) & 0xFF;    /* _f */
    o->v[6].kind = ILV_I4; o->v[6].i = de & 0xFF;           /* _g */
    o->v[7].kind = ILV_I4; o->v[7].i = (hj >> 24) & 0xFF;   /* _h */
    o->v[8].kind = ILV_I4; o->v[8].i = (hj >> 16) & 0xFF;   /* _i */
    o->v[9].kind = ILV_I4; o->v[9].i = (hj >> 8) & 0xFF;    /* _j */
    o->v[10].kind = ILV_I4; o->v[10].i = hj & 0xFF;         /* _k */
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

static int guid_read(wet_ilv v, uint32_t *a, uint32_t *bc, uint32_t *de, uint32_t *hj) {
    if (v.kind == ILV_ADDR) { wet_ilv *c = cell_of(&v); if (c) v = *c; }
    wobj *o = obj_of(&v);
    if (o && o->kind == WOBJ_BOX) { v = o->v[0]; o = obj_of(&v); }
    if (!o || o->kind != WOBJ_VAL) return 0;
    if (o->n >= 11) {
        *a = (uint32_t)o->v[0].i;
        *bc = ((uint32_t)(o->v[1].i & 0xFFFF) << 16) | ((uint32_t)o->v[2].i & 0xFFFF);
        *de = ((uint32_t)(o->v[3].i & 0xFF) << 24) | ((uint32_t)(o->v[4].i & 0xFF) << 16) |
              ((uint32_t)(o->v[5].i & 0xFF) << 8) | ((uint32_t)o->v[6].i & 0xFF);
        *hj = ((uint32_t)(o->v[7].i & 0xFF) << 24) | ((uint32_t)(o->v[8].i & 0xFF) << 16) |
              ((uint32_t)(o->v[9].i & 0xFF) << 8) | ((uint32_t)o->v[10].i & 0xFF);
        return 1;
    }
    if (o->n >= 4) {                                  /* a four-slot value from an older path */
        *a = (uint32_t)o->v[0].i;
        *bc = (uint32_t)o->v[1].i;
        *de = (uint32_t)o->v[2].i;
        *hj = (uint32_t)o->v[3].i;
        return 1;
    }
    return 0;
}

static int guid_hex(char *buf, uint32_t a, uint32_t bc, uint32_t de, uint32_t hj, char fmt) {
    int n = 0;
    if (fmt == 'X') {
        n += sprintf(buf + n, "{0x%08x,0x%04x,0x%04x,{0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x}}",
                     a, (bc >> 16) & 0xFFFF, bc & 0xFFFF,
                     (de >> 24) & 0xFF, (de >> 16) & 0xFF, (de >> 8) & 0xFF, de & 0xFF,
                     (hj >> 24) & 0xFF, (hj >> 16) & 0xFF, (hj >> 8) & 0xFF, hj & 0xFF);
        return n;
    }
    if (fmt == 'B') n += sprintf(buf + n, "{");
    if (fmt == 'P') n += sprintf(buf + n, "(");
    n += sprintf(buf + n, "%08x", a);
    if (fmt == 'D' || fmt == 'B' || fmt == 'P') n += sprintf(buf + n, "-");
    n += sprintf(buf + n, "%04x", (bc >> 16) & 0xFFFF);
    if (fmt == 'D' || fmt == 'B' || fmt == 'P') n += sprintf(buf + n, "-");
    n += sprintf(buf + n, "%04x", bc & 0xFFFF);
    if (fmt == 'D' || fmt == 'B' || fmt == 'P') n += sprintf(buf + n, "-");
    n += sprintf(buf + n, "%02x%02x", (de >> 24) & 0xFF, (de >> 16) & 0xFF);
    if (fmt == 'D' || fmt == 'B' || fmt == 'P') n += sprintf(buf + n, "-");
    n += sprintf(buf + n, "%02x%02x%02x%02x%02x%02x", (de >> 8) & 0xFF, de & 0xFF,
                 (hj >> 24) & 0xFF, (hj >> 16) & 0xFF, (hj >> 8) & 0xFF, hj & 0xFF);
    if (fmt == 'B') n += sprintf(buf + n, "}");
    if (fmt == 'P') n += sprintf(buf + n, ")");
    return n;
}

static int i_guid_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    uint32_t g0, g1, g2, g3;
    if (!guid_read(a[0], &g0, &g1, &g2, &g3)) {
        fail(vm, "Guid.ToString on something that is not a Guid");
        return 0;
    }
    char fmt = 'D';
    if (n >= 2 && is_str(&a[1])) {
        wobj *so = obj_of(&a[1]);
        if (so && so->n >= 1) fmt = (char)(so->v[0].i & 0xFF);
        if (so && so->n > 1) return intrin_raise(vm, rt, "System.FormatException");
    }
    if (!strchr("DNBPX", fmt)) return intrin_raise(vm, rt, "System.FormatException");
    char buf[96];
    int len = guid_hex(buf, g0, g1, g2, g3, fmt);
    int64_t u[96];
    for (int i = 0; i < len; i++) u[i] = (unsigned char)buf[i];
    *out = mk_str(vm, rt, u, len);
    return 1;
}

static int i_guid_tobytes(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    uint32_t g0, g1, g2, g3;
    if (!guid_read(a[0], &g0, &g1, &g2, &g3)) {
        fail(vm, "Guid.ToByteArray on something that is not a Guid");
        return 0;
    }
    /* The three leading fields come out LITTLE-endian; the last eight bytes stay as stored. */
    uint8_t b[16];
    b[0] = (uint8_t)g0; b[1] = (uint8_t)(g0 >> 8); b[2] = (uint8_t)(g0 >> 16); b[3] = (uint8_t)(g0 >> 24);
    b[4] = (uint8_t)(g1 >> 16); b[5] = (uint8_t)(g1 >> 24);   /* _b, little-endian */
    b[6] = (uint8_t)g1; b[7] = (uint8_t)(g1 >> 8);            /* _c, little-endian */
    b[8] = (uint8_t)(g2 >> 24); b[9] = (uint8_t)(g2 >> 16);
    b[10] = (uint8_t)(g2 >> 8); b[11] = (uint8_t)g2;
    b[12] = (uint8_t)(g3 >> 24); b[13] = (uint8_t)(g3 >> 16);
    b[14] = (uint8_t)(g3 >> 8); b[15] = (uint8_t)g3;
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, 16, ILV_I4);
    if (!arr) { fail(vm, "out of memory"); return 0; }
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)arr;
    for (int i = 0; i < 16; i++) { arr->v[i].kind = ILV_I4; arr->v[i].i = b[i]; }
    return 1;
}

static int guid_from_text(const char *t, int len, uint32_t *a, uint32_t *bc, uint32_t *de,
                          uint32_t *hj) {
    char h[32];
    int nh = 0;
    int i = 0;
    if (len >= 2 && (t[0] == '{' || t[0] == '(')) { i = 1; len--; }
    if (len >= 1 && (t[i + len - 1] == '}' || t[i + len - 1] == ')')) len--;
    /* the X form: {0x...,0x...,0x...,{0xa1,...}} */
    if (len >= 4 && t[i] == '0' && (t[i + 1] == 'x' || t[i + 1] == 'X')) {
        uint32_t v[3] = {0, 0, 0};
        uint8_t bb[8];
        int nb = 0;
        const char *q = t + i;
        const char *end = t + i + len;
        for (int k = 0; k < 3; k++) {
            if (q + 2 > end || q[0] != '0' || (q[1] != 'x' && q[1] != 'X')) return 0;
            q += 2;
            uint32_t x = 0;
            int nd = 0;
            while (q < end && nd < 8 && isxdigit((unsigned char)*q)) {
                char c = *q++;
                x = x * 16 + (uint32_t)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
                nd++;
            }
            if (!nd) return 0;
            v[k] = x;
            while (q < end && (*q == ',' || *q == ' ')) q++;
        }
        if (q < end && *q == '{') q++;
        while (nb < 8 && q < end) {
            if (*q == '0' && q + 1 < end && (q[1] == 'x' || q[1] == 'X')) {
                q += 2;
                uint32_t x = 0;
                int nd = 0;
                while (q < end && nd < 2 && isxdigit((unsigned char)*q)) {
                    char c = *q++;
                    x = x * 16 + (uint32_t)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
                    nd++;
                }
                if (!nd) return 0;
                bb[nb++] = (uint8_t)x;
            } else if (*q == ',' || *q == ' ' || *q == '}') q++;
            else return 0;
        }
        if (nb != 8) return 0;
        *a = v[0];
        *bc = (v[1] << 16) | (v[2] & 0xFFFF);
        *de = ((uint32_t)bb[0] << 24) | ((uint32_t)bb[1] << 16) | ((uint32_t)bb[2] << 8) | bb[3];
        *hj = ((uint32_t)bb[4] << 24) | ((uint32_t)bb[5] << 16) | ((uint32_t)bb[6] << 8) | bb[7];
        return 1;
    }
    for (int k = 0; k < len; k++) {
        char c = t[i + k];
        if (c == '-' || c == ' ') continue;
        if (!isxdigit((unsigned char)c) || nh >= 32) return 0;
        h[nh++] = c;
    }
    if (nh != 32) return 0;
    uint32_t v[16];
    for (int k = 0; k < 16; k++) {
        char c1 = h[2 * k], c2 = h[2 * k + 1];
        v[k] = (uint32_t)((c1 <= '9' ? c1 - '0' : (c1 | 32) - 'a' + 10) * 16 +
                          (c2 <= '9' ? c2 - '0' : (c2 | 32) - 'a' + 10));
    }
    *a = (v[0] << 24) | (v[1] << 16) | (v[2] << 8) | v[3];
    *bc = ((v[4] << 8) | v[5]) << 16 | ((v[6] << 8) | v[7]);
    *de = (v[8] << 24) | (v[9] << 16) | (v[10] << 8) | v[11];
    *hj = (v[12] << 24) | (v[13] << 16) | (v[14] << 8) | v[15];
    return 1;
}

static int i_guid_ctor(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int nargs = n - 1;
    wet_ilv *dst = (a[0].kind == ILV_ADDR) ? cell_of(&a[0]) : NULL;
    uint32_t g0 = 0, g1 = 0, g2 = 0, g3 = 0;
    memset(out, 0, sizeof *out);
    if (nargs == 1 && is_str(&a[1])) {
        wobj *so = obj_of(&a[1]);
        char t[128];
        int tl = so && so->n < 127 ? so->n : 127;
        for (int i = 0; i < tl; i++) t[i] = (char)(so->v[i].i & 0xFF);
        t[tl] = 0;
        if (!guid_from_text(t, tl, &g0, &g1, &g2, &g3))
            return intrin_raise(vm, rt, "System.FormatException");
    } else if (nargs == 1) {
        /* (byte[16]) -- the array is already in ToByteArray order */
        wobj *arr = obj_of(&a[1]);
        if (!arr || arr->kind != WOBJ_ARR || arr->n < 16) {
            fail(vm, "Guid(byte[]) without sixteen bytes");
            return 0;
        }
        uint8_t b[16];
        for (int i = 0; i < 16; i++) b[i] = (uint8_t)arr->v[i].i;
        g0 = b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
        g1 = (((uint32_t)b[5] << 8 | b[4]) << 16) | ((uint32_t)b[7] << 8 | b[6]);
        g2 = ((uint32_t)b[8] << 24) | ((uint32_t)b[9] << 16) | ((uint32_t)b[10] << 8) | b[11];
        g3 = ((uint32_t)b[12] << 24) | ((uint32_t)b[13] << 16) | ((uint32_t)b[14] << 8) | b[15];
    } else if (nargs == 11) {
        g0 = (uint32_t)as_i(&a[1]);
        g1 = ((uint32_t)(as_i(&a[2]) & 0xFFFF) << 16) | ((uint32_t)as_i(&a[3]) & 0xFFFF);
        g2 = ((uint32_t)(as_i(&a[4]) & 0xFF) << 24) | ((uint32_t)(as_i(&a[5]) & 0xFF) << 16) |
             ((uint32_t)(as_i(&a[6]) & 0xFF) << 8) | ((uint32_t)as_i(&a[7]) & 0xFF);
        g3 = ((uint32_t)(as_i(&a[8]) & 0xFF) << 24) | ((uint32_t)(as_i(&a[9]) & 0xFF) << 16) |
             ((uint32_t)(as_i(&a[10]) & 0xFF) << 8) | ((uint32_t)as_i(&a[11]) & 0xFF);
    } else {
        fail(vm, "Guid with an argument list this runtime does not know");
        return 0;
    }
    wet_ilv v;
    if (!guid_val(vm, rt, g0, g1, g2, g3, &v)) return 0;
    if (dst) *dst = v;
    *out = v;
    return 1;
}

static int i_guid_empty(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    return guid_val(vm, rt, 0, 0, 0, 0, out);
}

static int i_guid_equals(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    uint32_t p0, p1, p2, p3, q0, q1, q2, q3;
    (void)rt;
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    if (n < 2 || !guid_read(a[0], &p0, &p1, &p2, &p3) || !guid_read(a[1], &q0, &q1, &q2, &q3))
        return 1;
    out->i = p0 == q0 && p1 == q1 && p2 == q2 && p3 == q3;
    return 1;
}

static int i_guid_nequals(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int rc = i_guid_equals(vm, rt, a, n, out);
    if (rc) out->i = !out->i;
    return rc;
}

static int i_guid_compare(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    uint32_t p0, p1, p2, p3, q0, q1, q2, q3;
    (void)rt;
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    if (n < 2 || !guid_read(a[0], &p0, &p1, &p2, &p3) || !guid_read(a[1], &q0, &q1, &q2, &q3))
        return 1;
    /* field by field, and the 32-bit and 16-bit fields compare as UNSIGNED */
    int r = 0;
    if (p0 != q0) r = p0 < q0 ? -1 : 1;
    else if ((p1 >> 16) != (q1 >> 16)) r = (p1 >> 16) < (q1 >> 16) ? -1 : 1;
    else if ((p1 & 0xFFFF) != (q1 & 0xFFFF)) r = (p1 & 0xFFFF) < (q1 & 0xFFFF) ? -1 : 1;
    else if (p2 != q2) r = p2 < q2 ? -1 : 1;
    else if (p3 != q3) r = p3 < q3 ? -1 : 1;
    out->i = r;
    return 1;
}

static int i_guid_hash(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    uint32_t p0, p1, p2, p3;
    (void)rt;
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    if (n < 1 || !guid_read(a[0], &p0, &p1, &p2, &p3)) return 1;
    out->i = (int32_t)(p0 ^ p1 ^ p2 ^ p3);
    return 1;
}

/* TryParseExact is the same grammar with the SHAPE pinned: "N" wants 32 bare hex digits, "D" the
 * dashed form, "B"/"P" the bracketed ones, "X" the 0x list. The out parameter is the LAST
 * argument -- TryParse's is a[1], but TryParseExact's format argument pushes it to a[2], and
 * writing a[1] left the real cell untouched. */
static int guid_shape_ok(const char *t, int len, char fmt) {
    if (fmt == 0) return 1;
    int hex = 0, dash = 0, brace = 0, paren = 0, ox = 0;
    for (int i = 0; i < len; i++) {
        if (t[i] == '-') dash++;
        else if (t[i] == '{' || t[i] == '}') brace = 1;
        else if (t[i] == '(' || t[i] == ')') paren = 1;
        else if (t[i] == 'x' || t[i] == 'X') ox = 1;
        else if (isxdigit((unsigned char)t[i])) hex++;
    }
    switch (fmt) {
    case 'N': return hex == 32 && !dash && !brace && !paren && !ox;
    case 'D': return hex == 32 && dash == 4 && !brace && !paren && !ox;
    case 'B': return hex == 32 && dash == 4 && brace && !paren && !ox;
    case 'P': return hex == 32 && dash == 4 && paren && !brace && !ox;
    case 'X': return ox && hex == 32;
    default: return 0;
    }
}

static int i_guid_parse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int want) {
    memset(out, 0, sizeof *out);
    wet_ilv *cell = want ? NULL : (n >= 2 ? cell_of(&a[n - 1]) : NULL);
    uint32_t g0 = 0, g1 = 0, g2 = 0, g3 = 0;
    int ok = 0;
    char fmt = 0;
    if (n >= 3 && is_str(&a[1])) {
        wobj *fo = obj_of(&a[1]);
        if (fo && fo->n >= 1) fmt = (char)(fo->v[0].i & 0xFF);
    }
    if (n >= 1 && is_str(&a[0])) {
        wobj *so = obj_of(&a[0]);
        char t[128];
        int tl = so && so->n < 127 ? so->n : 127;
        for (int i = 0; i < tl; i++) t[i] = (char)(so->v[i].i & 0xFF);
        t[tl] = 0;
        ok = guid_from_text(t, tl, &g0, &g1, &g2, &g3) && guid_shape_ok(t, tl, fmt);
    }
    if (!ok && want == 0) {
        /* a failed TryParse leaves the DEFAULT Guid: sixteen zero bytes */
        if (cell) { wet_ilv v; if (!guid_val(vm, rt, 0, 0, 0, 0, &v)) return 0; *cell = v; }
        out->kind = ILV_I4;
        out->i = 0;
        return 1;
    }
    if (!ok) return intrin_raise(vm, rt, "System.FormatException");
    wet_ilv v;
    if (!guid_val(vm, rt, g0, g1, g2, g3, &v)) return 0;
    if (want) { *out = v; return 1; }
    if (cell) *cell = v;
    out->kind = ILV_I4;
    out->i = 1;
    return 1;
}

static int i_guid_parse_pub(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_guid_parse(vm, rt, a, n, out, 1);
}

static int i_guid_tryparse_pub(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_guid_parse(vm, rt, a, n, out, 0);
}

static int i_guid_new(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    static int seeded = 0;
    (void)a; (void)n;
    if (!seeded) { srand((unsigned)time(NULL)); seeded = 1; }
    uint32_t g0 = ((uint32_t)rand() << 16) ^ (uint32_t)rand();
    uint32_t g1 = (((uint32_t)rand() & 0xFFFF) << 16) | ((uint32_t)rand() & 0xFFF) | 0x4000;
    uint32_t g2 = ((uint32_t)rand() << 16) ^ (uint32_t)rand();
    uint32_t g3 = ((uint32_t)rand() << 16) ^ (uint32_t)rand();
    return guid_val(vm, rt, g0, g1, g2, g3, out);
}

/* ---- DateTimeOffset ---------------------------------------------------------------------
 * A DateTimeOffset is a CLOCK TIME and an offset from UTC, and its two fields are exactly those
 * (measured by reflection: m_dateTime, then m_offsetMinutes). Four consequences, all measured:
 *
 *   - the default ToString is the culture's general pattern PLUS the offset,
 *     "12/1/2026 1:45:30 PM -05:00", while "G" alone carries no offset;
 *   - "O" writes the offset, never a "Z" -- a UTC value is "+00:00";
 *   - comparison is on UTC ticks, so two values at different offsets are equal exactly when they
 *     name the same instant;
 *   - arithmetic moves the CLOCK and leaves the offset alone: AddHours across a DST boundary keeps
 *     -05:00, where the same DateTime would silently re-zone.
 */
static int dto_val(wet_ilvm *vm, wet_rt *rt, int64_t clock, int offmin, wet_ilv *out) {
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_by_fullname(vm, "System.DateTimeOffset", &row, &img)) {
        fail(vm, "DateTimeOffset: this image has no System.DateTimeOffset to name");
        return 0;
    }
    wet_rt *r2 = rt;
    if (img != vm->cur) { wet_rt *rr = rt_for(vm, img); if (rr) r2 = rr; }
    wobj *o = obj_new(vm, r2, WOBJ_VAL, row, 2, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    o->n = 2;
    o->v[0].kind = ILV_I8;
    o->v[0].i = clock;                            /* m_dateTime, Kind=Unspecified */
    o->v[0].d = 0;
    o->v[1].kind = ILV_I4;
    o->v[1].i = offmin;                           /* m_offsetMinutes */
    o->v[1].d = 0;
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

static int ts_val(wet_ilvm *vm, wet_rt *rt, int64_t ticks, wet_ilv *out) {
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_by_fullname(vm, "System.TimeSpan", &row, &img)) {
        fail(vm, "TimeSpan: this image has no System.TimeSpan to name");
        return 0;
    }
    wet_rt *r2 = rt;
    if (img != vm->cur) { wet_rt *rr = rt_for(vm, img); if (rr) r2 = rr; }
    wobj *o = obj_new(vm, r2, WOBJ_VAL, row, 1, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    o->n = 1;
    o->v[0].kind = ILV_I8;
    o->v[0].i = ticks;
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

static int ts_ticks_of(wet_ilvm *vm, wet_ilv v, int64_t *ticks) {
    if (v.kind == ILV_ADDR) { wet_ilv *c = cell_of(&v); if (c) v = *c; }
    wobj *o = obj_of(&v);
    if (o && o->kind == WOBJ_BOX) { v = o->v[0]; o = obj_of(&v); }
    if (!o || o->kind != WOBJ_VAL || o->n < 1) return 0;
    *ticks = o->v[0].i;
    (void)vm;
    return 1;
}

static int dto_read(wet_ilvm *vm, wet_ilv v, int64_t *clock, int *off) {
    if (v.kind == ILV_ADDR) { wet_ilv *c = cell_of(&v); if (c) v = *c; }
    wobj *o = obj_of(&v);
    if (o && o->kind == WOBJ_BOX) { v = o->v[0]; o = obj_of(&v); }
    if (!o || o->kind != WOBJ_VAL || o->n < 2) return 0;
    *clock = o->v[0].i;
    *off = (int)o->v[1].i;
    (void)vm;
    return 1;
}

/* A DateTime arrives as a struct, a boxed struct, a managed pointer to one, or a bare I8 with the
 * kind in the top two bits -- all four shapes occur in compiled code. */
static int dt_read_val(wet_ilv v, int64_t *ticks, int *kind) {
    if (v.kind == ILV_ADDR) { wet_ilv *c = cell_of(&v); if (c) v = *c; }
    wobj *o = obj_of(&v);
    if (o && o->kind == WOBJ_BOX) { v = o->v[0]; o = obj_of(&v); }
    uint64_t raw;
    if (o && o->kind == WOBJ_VAL && o->n >= 1) raw = (uint64_t)o->v[0].i;
    else if (v.kind == ILV_I8) raw = (uint64_t)v.i;
    else return 0;
    *kind = (int)(raw >> 62);
    *ticks = (int64_t)(raw & 0x3FFFFFFFFFFFFFFFULL);
    return 1;
}

static int64_t dto_utc(int64_t clock, int off) {
    return clock - (int64_t)off * 600000000LL;
}

static int dto_off_ok(int off) {
    return off >= -840 && off <= 840;
}

/* yyyy-MM-ddTHH:mm:ss.fffffff + the offset, never a Z. */
static int dto_parts(int64_t clock, int *y, int *mo, int *d, int *h, int *mi, int *s2, int *f,
                     int *dow) {
    dt_split((uint64_t)clock, y, mo, d, h, mi, s2, f, dow);
    return 1;
}

static int dto_iso(int64_t clock, int off, char *buf, size_t cap) {
    int y, mo, d, h, mi, s2, f, dow;
    dto_parts(clock, &y, &mo, &d, &h, &mi, &s2, &f, &dow);
    int oh = off / 60, om = off % 60;
    char sg = oh < 0 ? '-' : '+';
    if (om < 0) om = -om;
    if (oh < 0) oh = -oh;
    return snprintf(buf, cap, "%04d-%02d-%02dT%02d:%02d:%02d.%07d%c%02d:%02d",
                    y, mo, d, h, mi, s2, f, sg, oh, om);
}

static int dto_tostring_impl(wet_ilvm *vm, wet_rt *rt, wet_ilv recv, const char *spec,
                             wet_ilv *out) {
    int64_t clock;
    int off;
    if (!dto_read(vm, recv, &clock, &off)) {
        fail(vm, "DateTimeOffset.ToString on something that is not a DateTimeOffset");
        return 0;
    }
    int dflt = (!spec || !*spec);
    if (dflt) {
        /* the general pattern, a space, then the offset */
        wet_ilv dv;
        if (!dt_make(vm, rt, (uint64_t)clock | (2ULL << 62), &dv)) return 0;
        wet_ilv aa[2];
        aa[0] = dv;
        int64_t gu[1] = { 'G' };
        aa[1] = mk_str(vm, rt, gu, 1);
        g_dto_off = off;
        int rc = i_datetime_tostring(vm, rt, aa, 2, out);
        g_dto_off = DTO_NOFF;
        if (!rc) return 0;
        char z[16];
        int oh = off / 60, om = off % 60;
        char sg = oh < 0 ? '-' : '+';
        if (om < 0) om = -om;
        if (oh < 0) oh = -oh;
        snprintf(z, sizeof z, " %c%02d:%02d", sg, oh, om);
        wobj *so = obj_of(out);
        int sl = so ? so->n : 0;
        int64_t u[128];
        int nu = 0;
        for (int i = 0; i < sl && nu < 120; i++) u[nu++] = so->v[i].i;
        for (int i = 0; z[i] && nu < 127; i++) u[nu++] = (unsigned char)z[i];
        *out = mk_str(vm, rt, u, nu);
        return 1;
    }
    const char *use = spec;
    if (!strcmp(spec, "O") || !strcmp(spec, "o")) {
        char b[64];
        dto_iso(clock, off, b, sizeof b);
        int64_t u[64];
        int nu = 0;
        for (const char *q = b; *q; q++) u[nu++] = (unsigned char)*q;
        *out = mk_str(vm, rt, u, nu);
        return 1;
    }
    if (!strcmp(spec, "R") || !strcmp(spec, "r") || !strcmp(spec, "u")) {
        /* RFC1123 is UTC: the value is converted, then formatted as a DateTime would be. */
        int64_t utc = dto_utc(clock, off);
        wet_ilv dv;
        if (!dt_make(vm, rt, (uint64_t)utc | (1ULL << 62), &dv)) return 0;
        wet_ilv aa[2];
        aa[0] = dv;
        int64_t su[1] = { (int64_t)spec[0] };
        aa[1] = mk_str(vm, rt, su, 1);
        g_dto_off = DTO_NOFF;
        return i_datetime_tostring(vm, rt, aa, 2, out);
    }
    wet_ilv dv;
    if (!dt_make(vm, rt, (uint64_t)clock | (2ULL << 62), &dv)) return 0;
    wet_ilv aa[2];
    aa[0] = dv;
    int64_t su[8];
    int nu = 0;
    for (const char *q = use; *q && nu < 7; q++) su[nu++] = (unsigned char)*q;
    aa[1] = mk_str(vm, rt, su, nu);
    g_dto_off = off;
    int rc = i_datetime_tostring(vm, rt, aa, 2, out);
    g_dto_off = DTO_NOFF;
    return rc;
}

static int i_dto_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    char spec[32];
    spec[0] = 0;
    if (n >= 2 && is_str(&a[1])) {
        wobj *so = obj_of(&a[1]);
        int k = so && so->n > 0 ? so->n : 0;
        if (k > 30) k = 30;
        for (int i = 0; i < k; i++) spec[i] = (char)(so->v[i].i & 0xFF);
        spec[k] = 0;
    }
    return dto_tostring_impl(vm, rt, a[0], spec, out);
}

/* The constructors are told apart by the KINDS of their arguments, not by their count: both
 * (long ticks, TimeSpan) and (DateTime, TimeSpan) take two. */
static int i_dto_ctor(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    /* A struct constructor ARRIVES WITH ITS RECEIVER: a[0] is the managed pointer to the struct
     * being built and the arguments start at a[1], so the count is one more than the signature's.
     * The value is written THROUGH the receiver, which is where the compiler expects it. */
    int64_t clock = 0;
    int off = 0;
    memset(out, 0, sizeof *out);
    int nargs = n - 1;
    wet_ilv *dst = (a[0].kind == ILV_ADDR) ? cell_of(&a[0]) : NULL;
    if (nargs == 1) {
        /* (DateTime) -- an Unspecified or Local time takes the LOCAL offset, a Utc one takes 0 */
        int64_t raw = 0;
        int kind = 0;
        if (!dt_read_val(a[1], &raw, &kind)) {
            fail(vm, "DateTimeOffset(DateTime) without a DateTime");
            return 0;
        }
        clock = raw;
        off = (kind == 1) ? 0 : dt_offset_min(raw, 0);
    } else if (nargs == 2) {
        int64_t tenths = 0;
        if (a[1].kind == ILV_I8 || (a[1].kind == ILV_REF && obj_of(&a[1]) && obj_of(&a[1])->kind == WOBJ_BOX)) {
            /* (long ticks, TimeSpan offset) -- ticks, not a DateTime */
            int64_t raw = 0;
            int kind = 0;
            if (!dt_read_val(a[1], &raw, &kind)) { fail(vm, "DateTimeOffset(long, TimeSpan)"); return 0; }
            clock = raw;
        } else {
            int64_t raw = 0;
            int kind = 0;
            if (!dt_read_val(a[1], &raw, &kind)) {
                fail(vm, "DateTimeOffset(DateTime, TimeSpan) without a DateTime");
                return 0;
            }
            clock = raw;
        }
        if (!ts_ticks_of(vm, a[2], &tenths)) {
            fail(vm, "DateTimeOffset(..., TimeSpan) without a TimeSpan");
            return 0;
        }
        if (tenths % 600000000LL) return intrin_raise(vm, rt, "System.ArgumentException");
        off = (int)(tenths / 600000000LL);
        if (!dto_off_ok(off)) return intrin_raise(vm, rt, "System.ArgumentException");
    } else if (nargs == 7 || nargs == 8) {
        int64_t tenths = 0;
        if (!ts_ticks_of(vm, a[nargs], &tenths)) {
            fail(vm, "DateTimeOffset(...) without a TimeSpan offset");
            return 0;
        }
        if (tenths % 600000000LL) return intrin_raise(vm, rt, "System.ArgumentException");
        off = (int)(tenths / 600000000LL);
        if (!dto_off_ok(off)) return intrin_raise(vm, rt, "System.ArgumentException");
        int ms = (nargs == 8) ? (int)as_i(&a[7]) : 0;
        clock = (int64_t)dt_ticks_of((int)as_i(&a[1]), (int)as_i(&a[2]), (int)as_i(&a[3]),
                                     (int)as_i(&a[4]), (int)as_i(&a[5]), (int)as_i(&a[6]),
                                     ms * 10000);
    } else {
        fail(vm, "DateTimeOffset with an argument list this runtime does not know");
        return 0;
    }
    wet_ilv v;
    if (!dto_val(vm, rt, clock, off, &v)) return 0;
    if (dst) *dst = v;
    *out = v;
    return 1;
}

/* Every scalar property, in one place: they all read the same two fields. */
enum { DTO_TICKS, DTO_UTC_TICKS, DTO_YEAR, DTO_MONTH, DTO_DAY, DTO_HOUR, DTO_MINUTE, DTO_SECOND,
       DTO_MILLI, DTO_DOW, DTO_DOY, DTO_OFFSET, DTO_DATETIME, DTO_UTCDT, DTO_LOCALDT };

static int dto_get(wet_ilvm *vm, wet_rt *rt, const wet_ilv *a, int n, wet_ilv *out, int which) {
    int64_t clock;
    int off;
    memset(out, 0, sizeof *out);
    if (n < 1 || !dto_read(vm, a[0], &clock, &off)) {
        fail(vm, "a DateTimeOffset property on something that is not a DateTimeOffset");
        return 0;
    }
    switch (which) {
    case DTO_OFFSET: return ts_val(vm, rt, (int64_t)off * 600000000LL, out);
    case DTO_DATETIME: return dt_make(vm, rt, (uint64_t)clock, out);
    case DTO_UTCDT: return dt_make(vm, rt, (uint64_t)dto_utc(clock, off) | (1ULL << 62), out);
    case DTO_LOCALDT: {
        int64_t utc = dto_utc(clock, off);
        int loff = dt_offset_min(utc, 0);
        return dt_make(vm, rt, (uint64_t)(utc + (int64_t)loff * 600000000LL) | (2ULL << 62), out);
    }
    default: break;
    }
    int64_t v = 0;
    if (which == DTO_TICKS) v = clock;
    else if (which == DTO_UTC_TICKS) v = dto_utc(clock, off);
    else {
        int y, mo, d, h, mi, s2, f, dow;
        dto_parts(clock, &y, &mo, &d, &h, &mi, &s2, &f, &dow);
        int64_t days = clock / DT_TICKS_PER_DAY;
        switch (which) {
        case DTO_YEAR: v = y; break;
        case DTO_MONTH: v = mo; break;
        case DTO_DAY: v = d; break;
        case DTO_DOW: v = dow; break;
        case DTO_DOY: v = (int)(days - dt_day_number(y, 1, 1)) + 1; break;
        case DTO_HOUR: v = h; break;
        case DTO_MINUTE: v = mi; break;
        case DTO_SECOND: v = s2; break;
        case DTO_MILLI: v = f / 10000; break;
        default: break;
        }
    }
    if (which == DTO_TICKS || which == DTO_UTC_TICKS) {
        out->kind = ILV_I8;                        /* Ticks is Int64: narrowing it to I4 truncated */
        out->i = v;
        return 1;
    }
    out->kind = ILV_I4;
    out->i = (int32_t)v;
    return 1;
}

#define DTO_GET(fn, w) static int fn(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) \
    { return dto_get(vm, rt, a, n, out, w); }
DTO_GET(i_dto_ticks, DTO_TICKS)
DTO_GET(i_dto_utcticks, DTO_UTC_TICKS)
DTO_GET(i_dto_year, DTO_YEAR)
DTO_GET(i_dto_month, DTO_MONTH)
DTO_GET(i_dto_day, DTO_DAY)
DTO_GET(i_dto_hour, DTO_HOUR)
DTO_GET(i_dto_minute, DTO_MINUTE)
DTO_GET(i_dto_second, DTO_SECOND)
DTO_GET(i_dto_milli, DTO_MILLI)
DTO_GET(i_dto_dow, DTO_DOW)
DTO_GET(i_dto_doy, DTO_DOY)
DTO_GET(i_dto_offset, DTO_OFFSET)
DTO_GET(i_dto_datetime, DTO_DATETIME)
DTO_GET(i_dto_utcdatetime, DTO_UTCDT)
DTO_GET(i_dto_localdatetime, DTO_LOCALDT)
#undef DTO_GET

/* Arithmetic moves the CLOCK: the offset is a property of where the value was read, not of what it
 * is, so it survives every Add. */
enum { DTO_ADD_TICKS, DTO_ADD_MS, DTO_ADD_S, DTO_ADD_MIN, DTO_ADD_H, DTO_ADD_D, DTO_ADD_MO,
       DTO_ADD_Y, DTO_ADD_SPAN };

static int dto_add(wet_ilvm *vm, wet_rt *rt, const wet_ilv *a, int n, wet_ilv *out, int which) {
    int64_t clock;
    int off;
    if (n < 2 || !dto_read(vm, a[0], &clock, &off)) {
        fail(vm, "DateTimeOffset arithmetic on something that is not a DateTimeOffset");
        return 0;
    }
    if (which == DTO_ADD_SPAN) {
        int64_t t = 0;
        if (!ts_ticks_of(vm, *&a[1], &t)) { fail(vm, "Add without a TimeSpan"); return 0; }
        return dto_val(vm, rt, clock + t, off, out);
    }
    int64_t k = as_i(&a[1]);
    int64_t add = 0;
    switch (which) {
    case DTO_ADD_TICKS: add = k; break;
    case DTO_ADD_MS: add = k * 10000LL; break;
    case DTO_ADD_S: add = k * 10000000LL; break;
    case DTO_ADD_MIN: add = k * 600000000LL; break;
    case DTO_ADD_H: add = k * 36000000000LL; break;
    case DTO_ADD_D: add = k * DT_TICKS_PER_DAY; break;
    default: {
        /* months and years move the CALENDAR, so the day has to be clamped */
        int y, mo, d, h, mi, s2, f, dow;
        dto_parts(clock, &y, &mo, &d, &h, &mi, &s2, &f, &dow);
        int64_t rem = (int64_t)h * 36000000000LL + (int64_t)mi * 600000000LL +
                      (int64_t)s2 * 10000000LL + f;
        int total = y * 12 + (mo - 1) + (int)((which == DTO_ADD_Y) ? k * 12 : k);
        int ny = total / 12, nm = total % 12 + 1;
        if (nm <= 0) { nm += 12; ny--; }
        int nd = d;
        int dim = (nm == 2) ? ((ny % 4 == 0 && (ny % 100 != 0 || ny % 400 == 0)) ? 29 : 28)
                            : ((nm == 4 || nm == 6 || nm == 9 || nm == 11) ? 30 : 31);
        if (nd > dim) nd = dim;
        return dto_val(vm, rt, (int64_t)dt_ticks_of(ny, nm, nd, 0, 0, 0, 0) + rem, off, out);
    }
    }
    return dto_val(vm, rt, clock + add, off, out);
}

#define DTO_ADDW(fn, w) static int fn(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) \
    { return dto_add(vm, rt, a, n, out, w); }
DTO_ADDW(i_dto_addticks, DTO_ADD_TICKS)
DTO_ADDW(i_dto_addms, DTO_ADD_MS)
DTO_ADDW(i_dto_adds, DTO_ADD_S)
DTO_ADDW(i_dto_addmi, DTO_ADD_MIN)
DTO_ADDW(i_dto_addh, DTO_ADD_H)
DTO_ADDW(i_dto_addd, DTO_ADD_D)
DTO_ADDW(i_dto_addmo, DTO_ADD_MO)
DTO_ADDW(i_dto_addy, DTO_ADD_Y)
DTO_ADDW(i_dto_addspan, DTO_ADD_SPAN)
#undef DTO_ADDW

/* ToOffset keeps the INSTANT and changes the clock: that is the one operation where the offset
 * moves the value with it. */
static int i_dto_tooffset(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int64_t clock, t = 0;
    int off;
    if (n < 2 || !dto_read(vm, a[0], &clock, &off) || !ts_ticks_of(vm, *&a[1], &t)) {
        fail(vm, "DateTimeOffset.ToOffset without a value and a TimeSpan");
        return 0;
    }
    if (t % 600000000LL) return intrin_raise(vm, rt, "System.ArgumentException");
    int noff = (int)(t / 600000000LL);
    if (!dto_off_ok(noff)) return intrin_raise(vm, rt, "System.ArgumentException");
    int64_t utc = dto_utc(clock, off);
    return dto_val(vm, rt, utc + (int64_t)noff * 600000000LL, noff, out);
}

static int i_dto_touniversal(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int64_t clock;
    int off;
    if (n < 1 || !dto_read(vm, a[0], &clock, &off)) {
        fail(vm, "DateTimeOffset.ToUniversalTime without a value");
        return 0;
    }
    return dto_val(vm, rt, dto_utc(clock, off), 0, out);
}

static int i_dto_tolocal(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int64_t clock;
    int off;
    if (n < 1 || !dto_read(vm, a[0], &clock, &off)) {
        fail(vm, "DateTimeOffset.ToLocalTime without a value");
        return 0;
    }
    int64_t utc = dto_utc(clock, off);
    int loff = dt_offset_min(utc, 0);
    return dto_val(vm, rt, utc + (int64_t)loff * 600000000LL, loff, out);
}

/* Comparison is on the INSTANT, not the fields. */
static int i_dto_compareto(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int64_t c1 = 0, c2 = 0;
    int o1 = 0, o2 = 0;
    (void)rt;
    memset(out, 0, sizeof *out);
    if (n < 2 || !dto_read(vm, a[0], &c1, &o1) || !dto_read(vm, a[1], &c2, &o2)) {
        fail(vm, "DateTimeOffset.CompareTo against something that is not a DateTimeOffset");
        return 0;
    }
    int64_t u1 = dto_utc(c1, o1), u2 = dto_utc(c2, o2);
    out->kind = ILV_I4;
    out->i = u1 < u2 ? -1 : (u1 > u2 ? 1 : 0);
    return 1;
}

static int i_dto_equals(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int64_t c1 = 0, c2 = 0;
    int o1 = 0, o2 = 0;
    (void)rt;
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    if (n < 2 || !dto_read(vm, a[0], &c1, &o1) || !dto_read(vm, a[1], &c2, &o2)) return 1;
    out->i = dto_utc(c1, o1) == dto_utc(c2, o2);
    return 1;
}

static int i_dto_not_equal(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int rc = i_dto_equals(vm, rt, a, n, out);
    if (rc) out->i = !out->i;
    return rc;
}

static int i_dto_lt(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int rc = i_dto_compareto(vm, rt, a, n, out);
    if (rc) out->i = out->i < 0;
    return rc;
}

static int i_dto_gt(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int rc = i_dto_compareto(vm, rt, a, n, out);
    if (rc) out->i = out->i > 0;
    return rc;
}

static int i_dto_gethash(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int64_t clock;
    int off;
    (void)rt;
    memset(out, 0, sizeof *out);
    if (n < 1 || !dto_read(vm, a[0], &clock, &off)) return 1;
    int64_t utc = dto_utc(clock, off);
    out->kind = ILV_I4;
    out->i = (int32_t)(utc ^ (utc >> 32));
    return 1;
}

/* Subtract answers a TimeSpan between the two INSTANTS. */
static int i_dto_subtract(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    int64_t c1 = 0, c2 = 0;
    int o1 = 0, o2 = 0;
    if (n < 2 || !dto_read(vm, a[0], &c1, &o1) || !dto_read(vm, a[1], &c2, &o2)) {
        fail(vm, "DateTimeOffset subtraction without two DateTimeOffsets");
        return 0;
    }
    return ts_val(vm, rt, dto_utc(c1, o1) - dto_utc(c2, o2), out);
}

static int i_dto_now(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    time_t now = time(NULL);
    struct tm g = *gmtime(&now);
    struct tm l = g;
    l.tm_isdst = -1;
    time_t lt = mktime(&l);
    int off = lt == (time_t)-1 ? 0 : (int)((double)(now - lt) / 60.0);
    int64_t clock = (int64_t)dt_ticks_of(l.tm_year + 1900, l.tm_mon + 1, l.tm_mday, l.tm_hour,
                                         l.tm_min, l.tm_sec, 0);
    return dto_val(vm, rt, clock, off, out);
}

static int i_dto_utcnow(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    time_t now = time(NULL);
    struct tm g = *gmtime(&now);
    int64_t clock = (int64_t)dt_ticks_of(g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour,
                                         g.tm_min, g.tm_sec, 0);
    return dto_val(vm, rt, clock, 0, out);
}

static int i_dto_min(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    return dto_val(vm, rt, 0, 0, out);
}

static int i_dto_max(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    return dto_val(vm, rt, 3155378975999999999LL, 0, out);
}

/* ---- DateTime.Parse ----------------------------------------------------------------
 * Parsing is the inverse of the pattern, so it is written as a pattern MATCHER and Parse is a list
 * of the shapes the CLR's own flexible parser accepts -- the list being measured, not remembered
 * (a bare "2026" is a FormatException, "2026-12" is the first of December, "1:45 PM" is TODAY at
 * that time). A Z or an offset in the text does NOT make the result Utc: DateTime.Parse adjusts the
 * value to local time and leaves Kind=Local, which is why "2026-12-01T13:45:30Z" parses to 08:45. */
static int64_t dt_day_number(int y, int mo, int d) {
    int yy = y - (mo <= 2 ? 1 : 0);
    int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
    int64_t yoe = yy - era * 400;
    int64_t doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 306;              /* days since 0001-01-01, dt_split's inverse */
}

static uint64_t dt_ticks_of(int y, int mo, int d, int h, int mi, int s2, int frac) {
    int64_t days = dt_day_number(y, mo, d);
    return (uint64_t)(days * DT_TICKS_PER_DAY + (int64_t)h * 36000000000LL +
                      (int64_t)mi * 600000000LL + (int64_t)s2 * 10000000LL + (int64_t)frac);
}

typedef struct {
    int y, mo, d, h, mi, s, frac;
    int have_date, have_time, utc, have_off, off_min, pm, ampm;
} dt_fields;

static int dt_digits(const char **tp, int maxd, int *out) {
    const char *t = *tp;
    int v = 0, k = 0;
    while (t[k] >= '0' && t[k] <= '9' && k < maxd) { v = v * 10 + (t[k] - '0'); k++; }
    if (!k) return 0;
    *tp = t + k;
    *out = v;
    return 1;
}

static int dt_ci_prefix(const char **tp, const char *w) {
    size_t l = strlen(w);
    for (size_t i = 0; i < l; i++) {
        char a = (*tp)[i], b = w[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (!a || a != b) return 0;
    }
    *tp += l;
    return 1;
}

static int dt_month_name(wet_ilvm *vm, const char **tp, int abbr, int *mo) {
    wet_culture *k = &vm->cul;
    for (int i = 1; i <= 12; i++) {
        const char *w = abbr ? (k->monab[i][0] ? k->monab[i] : k->mon[i]) : k->mon[i];
        const char *save = *tp;
        if (dt_ci_prefix(tp, w)) { *mo = i; return 1; }
        *tp = save;
    }
    return 0;
}

static int dt_day_name(wet_ilvm *vm, const char **tp, int abbr) {
    wet_culture *k = &vm->cul;
    for (int i = 0; i < 7; i++) {
        const char *w = abbr ? (k->dowab[i][0] ? k->dowab[i] : k->dow[i]) : k->dow[i];
        const char *save = *tp;
        if (dt_ci_prefix(tp, w)) return 1;
        *tp = save;
    }
    return 0;
}

/* One pattern against one string. Returns 1 only when the WHOLE string is consumed -- a parser that
 * stops early is the classic way to turn "2026-12-01junk" into a date. */
static int dt_match(wet_ilvm *vm, const char *t, const char *pat, dt_fields *f) {
    wet_culture *k = &vm->cul;
    memset(f, 0, sizeof *f);
    switch (k->am[0]) { default: break; }
    while (*pat) {
        char c = *pat;
        if (c == '\'' || c == '"') {
            char q = c;
            pat++;
            while (*pat && *pat != q) {
                if (*pat != *t) return 0;
                pat++; t++;
            }
            if (*pat == q) pat++;
            continue;
        }
        if (c == '\\' && pat[1]) {
            if (*t != pat[1]) return 0;
            pat += 2; t++;
            continue;
        }
        if (c == ' ') {                            /* any run of white in the text */
            int seen = 0;
            while (*t == ' ' || *t == '\t') { t++; seen = 1; }
            while (*pat == ' ') pat++;
            (void)seen;
            continue;
        }
        int run = 1;
        while (pat[run] == c) run++;
        switch (c) {
        case 'y': {
            int v;
            if (run >= 4) { if (!dt_digits(&t, 4, &v) || v < 1) return 0; f->y = v; }
            else if (run == 2) { if (!dt_digits(&t, 2, &v)) return 0; f->y = v < 30 ? 2000 + v : 1900 + v; }
            else { if (!dt_digits(&t, 4, &v)) return 0; f->y = v < 100 ? (v < 30 ? 2000 + v : 1900 + v) : v; }
            f->have_date = 1;
            break;
        }
        case 'M': {
            int v;
            if (run >= 4) { if (!dt_month_name(vm, &t, 0, &f->mo)) return 0; }
            else if (run == 3) { if (!dt_month_name(vm, &t, 1, &f->mo)) return 0; }
            else { if (!dt_digits(&t, 2, &v) || v < 1 || v > 12) return 0; f->mo = v; }
            f->have_date = 1;
            break;
        }
        case 'd': {
            int v;
            if (run >= 3) { if (!dt_day_name(vm, &t, run == 3)) return 0; }
            else { if (!dt_digits(&t, 2, &v) || v < 1 || v > 31) return 0; f->d = v; f->have_date = 1; }
            break;
        }
        case 'H': {
            int v;
            if (!dt_digits(&t, 2, &v) || v > 23) return 0;
            f->h = v; f->have_time = 1;
            break;
        }
        case 'h': {
            int v;
            if (!dt_digits(&t, 2, &v) || v < 1 || v > 12) return 0;
            f->h = v; f->have_time = 1; f->ampm = 1;
            break;
        }
        case 'm': {
            int v;
            if (!dt_digits(&t, 2, &v) || v > 59) return 0;
            f->mi = v; f->have_time = 1;
            break;
        }
        case 's': {
            int v;
            if (!dt_digits(&t, 2, &v) || v > 59) return 0;
            f->s = v; f->have_time = 1;
            break;
        }
        case 'f': case 'F': {
            int n = run > 7 ? 7 : run, v = 0, got = 0;
            while (got < n && t[got] >= '0' && t[got] <= '9') { v = v * 10 + (t[got] - '0'); got++; }
            if (c == 'f' && !got) return 0;
            for (int i = got; i < 7; i++) v *= 10;
            f->frac = v;
            t += got;
            break;
        }
        case 't': {
            const char *save = t;
            if (dt_ci_prefix(&t, k->am[0] ? k->am : "AM")) { f->pm = 0; f->ampm = 1; }
            else {
                t = save;
                if (dt_ci_prefix(&t, k->pm[0] ? k->pm : "PM")) { f->pm = 1; f->ampm = 1; }
                else return 0;
            }
            break;
        }
        case 'K': case 'z': {
            if (*t == 'Z' || *t == 'z') { f->utc = 1; t++; break; }
            if (*t == '+' || *t == '-') {
                int sign = (*t == '-') ? -1 : 1;
                t++;
                int oh = 0, om = 0;
                if (!dt_digits(&t, 2, &oh)) return 0;
                if (*t == ':') { t++; if (!dt_digits(&t, 2, &om)) return 0; }
                f->have_off = 1;
                f->off_min = sign * (oh * 60 + om);
                break;
            }
            if (c == 'K') break;                   /* K may be absent */
            return 0;
        }
        default: {
            if (*t != c) return 0;
            t++;
            break;
        }
        }
        pat += run;
    }
    while (*t == ' ' || *t == '\t') t++;
    return *t == 0;
}

/* The shapes DateTime.Parse accepts, in the order it prefers them. Measured: a bare year is NOT one
 * of them, a year and a month is (day 1), and a time by itself is today. */
static const char *DT_PARSE_SHAPES[] = {
    /* The separators are written UNQUOTED here on purpose: in a .NET format, ',' and '-' and ' '
     * outside quotes are already literals, and quoting them ("ddd','") is what the CLR itself
     * rejects -- an empty-quoted run. */
    "yyyy-MM-ddTHH:mm:ss.FFFFFFFK",
    "yyyy-MM-ddTHH:mm:ssK",
    "yyyy-MM-dd HH:mm:ss.FFFFFFF",
    "yyyy-MM-dd HH:mm:ss",
    "yyyy-MM-dd HH:mm",
    "yyyy-MM-dd",
    "yyyy-MM",
    "yyyy/MM/dd HH:mm:ss",
    "yyyy/MM/dd",
    "yyyy.MM.dd",
    "M/d/yyyy h:mm:ss tt",
    "M/d/yyyy h:mm tt",
    "M/d/yyyy H:mm:ss",
    "M/d/yyyy",
    "M-d-yyyy h:mm tt",
    "M-d-yyyy",
    "MMMM d, yyyy h:mm:ss tt",
    "MMMM d, yyyy h:mm tt",
    "MMMM d, yyyy",
    "MMMM d",
    "MMMM yyyy",
    "ddd, dd MMM yyyy HH:mm:ss 'GMT'",
    "ddd, dd MMM yyyy HH:mm:ss",
    "h:mm:ss tt",
    "h:mm tt",
    "H:mm:ss",
    NULL
};

static int dt_parse_text(wet_ilvm *vm, const char *text, dt_fields *f) {
    const char *t = text;
    while (*t == ' ' || *t == '\t') t++;
    for (int i = 0; DT_PARSE_SHAPES[i]; i++)
        if (dt_match(vm, t, DT_PARSE_SHAPES[i], f)) {
            /* RFC1123 spells its zone as the LITERAL "GMT", which the pattern cannot flag as a
             * conversion; the suffix is what says the digits are UTC. */
            size_t L = strlen(t);
            while (L && (t[L - 1] == ' ' || t[L - 1] == '\t')) L--;
            if ((L >= 3 && !strncmp(t + L - 3, "GMT", 3)) ||
                (L >= 3 && !strncmp(t + L - 3, "UTC", 3)) ||
                (L >= 2 && !strncmp(t + L - 2, "UT", 2)))
                f->utc = 1;
            return 1;
        }
    if (getenv("WET_TRACE")) fprintf(stderr, "[dtparse] no shape matched [%s]\n", t);
    return 0;
}

/* The date and time the text named, with the CLR's kind rule: a Z or an offset is adjusted to LOCAL
 * time and the result is Kind=Local (unchanged only when the value is already the local one). */
static int dt_assemble(wet_ilvm *vm, dt_fields *f, uint64_t *dateData) {
    int64_t ticks;
    if (f->have_time && f->ampm) {
        if (f->pm && f->h < 12) f->h += 12;
        if (!f->pm && f->h == 12) f->h = 0;
    }
    if (f->have_date) {
        if (!f->y) return 0;
        if (!f->mo) f->mo = 1;
        if (!f->d) f->d = 1;
        if (f->y < 1 || f->y > 9999 || f->mo < 1 || f->mo > 12 || f->d < 1 || f->d > 31) return 0;
        ticks = (int64_t)dt_ticks_of(f->y, f->mo, f->d, f->h, f->mi, f->s, f->frac);
    } else {
        /* a time by itself is TODAY at that time */
        time_t now = time(NULL);
        struct tm g = *gmtime(&now);
        struct tm l = g;
        l.tm_isdst = -1;
        time_t lt = mktime(&l);
        int off = lt == (time_t)-1 ? 0 : (int)((double)(now - lt) / 60.0);
        time_t today = now - (time_t)off * 60;
        struct tm d0 = *gmtime(&today);
        ticks = (int64_t)dt_ticks_of(d0.tm_year + 1900, d0.tm_mon + 1, d0.tm_mday, f->h, f->mi,
                                     f->s, f->frac);
        *dateData = (uint64_t)ticks | (2ULL << 62);
        return 1;
    }
    int kind = 0;
    if (f->utc || f->have_off) {
        int64_t utc = ticks - (int64_t)(f->have_off ? f->off_min : 0) * 600000000LL;
        int loff = dt_offset_min(utc, 0);
        ticks = utc + (int64_t)loff * 600000000LL;
        kind = 2;                                   /* Kind.Local, after the adjustment */
    }
    *dateData = (uint64_t)ticks | ((uint64_t)kind << 62);
    return 1;
}

/* TryParse answers false and writes the DEFAULT DateTime (0001-01-01, Unspecified) -- measured: a
 * failed DateTime.TryParse leaves 0001-01-01 in the out argument, not the old value. */
static int dt_try_fail(wet_ilvm *vm, wet_rt *rt, wet_ilv *out, wet_ilv *cellarg) {
    if (cellarg) {
        wet_ilv *cell = cell_of(cellarg);
        /* the DEFAULT DateTime is a value with zero ticks, not a null reference: a later
         * ToString on it must print 0001-01-01, and writing a null made it refuse instead. */
        if (cell && !dt_make(vm, rt, 0, cell)) return 0;
    }
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = 0;
    out->d = 0;
    (void)vm;
    return 1;
}

static int dt_try_ok(wet_ilvm *vm, wet_rt *rt, uint64_t dd, wet_ilv *out, wet_ilv *cellarg) {
    if (cellarg) {
        wet_ilv *cell = cell_of(cellarg);
        if (!cell) { fail(vm, "DateTime.TryParse: the out argument is not a managed pointer"); return 0; }
        if (!dt_make(vm, rt, dd, cell)) return 0;
    }
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = 1;
    out->d = 0;
    return 1;
}

/* ParseExact: one pattern, matched whole. A format ARRAY is not a pattern and refuses by name. */
static int dt_parseexact_impl(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int want) {
    if (n < 2 || !is_str(&a[0]) || !is_str(&a[1])) {
        fail(vm, "DateTime.ParseExact without a string and a format");
        return 0;
    }
    wobj *so = obj_of(&a[0]), *fo = obj_of(&a[1]);
    if (!so) { if (!want) return dt_try_fail(vm, rt, out, &a[n - 1]); return intrin_raise(vm, rt, "System.ArgumentNullException"); }
    if (!fo) { fail(vm, "DateTime.ParseExact with a null format"); return 0; }
    char text[256], pat[128];
    int tl = so->n < (int)sizeof text - 1 ? so->n : (int)sizeof text - 1;
    for (int i = 0; i < tl; i++) text[i] = (char)(so->v[i].i & 0xFF);
    text[tl] = 0;
    int pl = fo->n < (int)sizeof pat - 1 ? fo->n : (int)sizeof pat - 1;
    for (int i = 0; i < pl; i++) pat[i] = (char)(fo->v[i].i & 0x7F);
    pat[pl] = 0;
    wet_culture saved = vm->cul;
    int prov = -1;
    for (int i = 2; i < n - (want ? 0 : 1); i++) {
        if (a[i].kind == ILV_I4) continue;
        prov = i;
        break;
    }
    if (prov >= 0 && provider_is_invariant(vm, &a[prov])) culture_invariant(&vm->cul);
    if (!vm->cul.got) wet_culture_from_host(&vm->cul);
    dt_fields f;
    memset(&f, 0, sizeof f);
    uint64_t dd = 0;
    /* A pattern that names neither a date nor a time ("dd", "MMM") is not a date: the CLR refuses
     * it, and refusing is the honest answer rather than inventing year 1 from nothing. */
    int ok = dt_match(vm, text, pat, &f) && (f.have_date || f.have_time) && dt_assemble(vm, &f, &dd);
    vm->cul = saved;
    if (!ok) {
        if (!want) return dt_try_fail(vm, rt, out, &a[n - 1]);
        return intrin_raise(vm, rt, "System.FormatException");
    }
    if (want) return dt_make(vm, rt, dd, out);
    return dt_try_ok(vm, rt, dd, out, &a[n - 1]);
}

/* DateTimeOffset.Parse: the same shapes, plus a suffix that says WHERE the value was read. NO
 * suffix means the LOCAL offset (measured: "2026-12-01 13:45:30" is -05:00 here), a "Z" is +00:00,
 * and an explicit offset is kept as written -- the instant is never converted. */
static int i_dto_parse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int want) {
    if (n < 1 || !is_str(&a[0])) { fail(vm, "DateTimeOffset.Parse without a string"); return 0; }
    wobj *so = obj_of(&a[0]);
    if (!so) {
        if (!want) {
            wet_ilv *cell = cell_of(&a[n - 1]);
            if (cell) {
                wet_ilv v;
                if (!dto_val(vm, rt, 0, 0, &v)) return 0;
                *cell = v;
            }
            memset(out, 0, sizeof *out);
            out->kind = ILV_I4;
            return 1;
        }
        return intrin_raise(vm, rt, "System.ArgumentNullException");
    }
    char text[256];
    int tl = so->n < (int)sizeof text - 1 ? so->n : (int)sizeof text - 1;
    for (int i = 0; i < tl; i++) text[i] = (char)(so->v[i].i & 0xFF);
    text[tl] = 0;
    int last = want ? n : n - 1;
    wet_culture saved = vm->cul;
    int swapped = 0;
    for (int k = 1; k < last; k++) {
        if (a[k].kind == ILV_I4) continue;
        if (provider_is_invariant(vm, &a[k])) { culture_invariant(&vm->cul); swapped = 1; }
        break;
    }
    if (!vm->cul.got) wet_culture_from_host(&vm->cul);
    /* strip a trailing zone marker before the shapes see it */
    int have_off = 0, off = 0;
    int L = (int)strlen(text);
    while (L > 0 && (text[L - 1] == ' ' || text[L - 1] == '\t')) text[--L] = 0;
    if (L > 0 && (text[L - 1] == 'Z' || text[L - 1] == 'z')) {
        have_off = 1;
        off = 0;
        text[--L] = 0;
    } else if (L >= 6) {
        char *q = text + L - 6;
        if ((q[0] == '+' || q[0] == '-') && q[3] == ':' &&
            q[1] >= '0' && q[1] <= '9' && q[2] >= '0' && q[2] <= '9' &&
            q[4] >= '0' && q[4] <= '9' && q[5] >= '0' && q[5] <= '9') {
            int oh = (q[1] - '0') * 10 + (q[2] - '0');
            int om = (q[4] - '0') * 10 + (q[5] - '0');
            off = (q[0] == '-' ? -1 : 1) * (oh * 60 + om);
            have_off = 1;
            text[L - 6] = 0;
        }
    }
    dt_fields f;
    memset(&f, 0, sizeof f);
    uint64_t dd = 0;
    const char *t = text;
    while (*t == ' ' || *t == '\t') t++;
    int ok = 0;
    for (int i = 0; DT_PARSE_SHAPES[i] && !ok; i++)
        if (dt_match(vm, t, DT_PARSE_SHAPES[i], &f)) ok = 1;
    if (ok) {
        f.utc = 0;                                     /* the offset is OURS, not a conversion */
        f.have_off = 0;
        ok = dt_assemble(vm, &f, &dd);
    }
    vm->cul = saved;
    (void)swapped;
    if (!ok) {
        if (!want) {
            wet_ilv *cell = cell_of(&a[n - 1]);
            if (cell) {
                wet_ilv v;
                if (!dto_val(vm, rt, 0, 0, &v)) return 0;
                *cell = v;
            }
            memset(out, 0, sizeof *out);
            out->kind = ILV_I4;
            return 1;
        }
        return intrin_raise(vm, rt, "System.FormatException");
    }
    int64_t clock = (int64_t)(dd & 0x3FFFFFFFFFFFFFFFULL);
    if (!have_off) off = dt_offset_min(clock, 0);
    wet_ilv v;
    if (!dto_val(vm, rt, clock, off, &v)) return 0;
    if (want) { *out = v; return 1; }
    wet_ilv *cell = cell_of(&a[n - 1]);
    if (!cell) { fail(vm, "DateTimeOffset.TryParse: the out argument is not a managed pointer"); return 0; }
    *cell = v;
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = 1;
    return 1;
}

static int i_dto_parse_pub(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_dto_parse(vm, rt, a, n, out, 1);
}

static int i_dto_tryparse_pub(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_dto_parse(vm, rt, a, n, out, 0);
}

static int dt_parse_impl(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int want) {
    if (n < 1 || !is_str(&a[0])) { fail(vm, "DateTime.Parse without a string"); return 0; }
    wobj *so = obj_of(&a[0]);
    if (!so) { if (!want) return dt_try_fail(vm, rt, out, n < 2 ? NULL : &a[n - 1]); return intrin_raise(vm, rt, "System.ArgumentNullException"); }
    char text[256];
    int tl = so->n < (int)sizeof text - 1 ? so->n : (int)sizeof text - 1;
    for (int i = 0; i < tl; i++) text[i] = (char)(so->v[i].i & 0xFF);
    text[tl] = 0;
    wet_culture saved = vm->cul;
    int prov = -1;
    for (int i = 1; i < n; i++) {
        if (a[i].kind == ILV_I4) continue;           /* DateTimeStyles */
        prov = i;
        break;
    }
    if (prov >= 0 && provider_is_invariant(vm, &a[prov])) culture_invariant(&vm->cul);
    if (!vm->cul.got) wet_culture_from_host(&vm->cul);
    dt_fields f;
    memset(&f, 0, sizeof f);
    uint64_t dd = 0;
    int ok = dt_parse_text(vm, text, &f) && dt_assemble(vm, &f, &dd);
    vm->cul = saved;
    if (!ok) {
        if (!want) return dt_try_fail(vm, rt, out, n < 2 ? NULL : &a[n - 1]);
        return intrin_raise(vm, rt, "System.FormatException");
    }
    if (want) return dt_make(vm, rt, dd, out);
    return dt_try_ok(vm, rt, dd, out, n < 2 ? NULL : &a[n - 1]);
}

/* A DateTime VALUE, made the way the runtime makes one: a System.DateTime row, one field, the
 * dateData with its kind bits. Used by the conversions, which return a value and cannot borrow the
 * caller's. */
static int dt_make(wet_ilvm *vm, wet_rt *rt, uint64_t dateData, wet_ilv *out) {
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_by_fullname(vm, "System.DateTime", &row, &img)) {
        fail(vm, "DateTime: this image has no System.DateTime to name");
        return 0;
    }
    wet_rt *r2 = rt;
    if (img != vm->cur) {
        wet_rt *rr = rt_for(vm, img);
        if (rr) r2 = rr;
    }
    wobj *o = obj_new(vm, r2, WOBJ_VAL, row, 1, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    o->n = 1;
    o->v[0].kind = ILV_I8;
    o->v[0].i = (int64_t)dateData;
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

/* ToUniversalTime and ToLocalTime are the host's zone, so they are answered here rather than by
 * mscorlib's cached TimeZoneInfo -- whose first act is ReliableEnter, an InternalCall this runtime
 * has no reason to grow. A value already in the target kind is returned unchanged, which is what
 * makes ToUniversalTime idempotent. */
static int i_datetime_parse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return dt_parse_impl(vm, rt, a, n, out, 1);
}

static int i_datetime_tryparse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return dt_parse_impl(vm, rt, a, n, out, 0);
}

static int i_datetime_parseexact(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return dt_parseexact_impl(vm, rt, a, n, out, 1);
}

static int i_datetime_tryparseexact(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return dt_parseexact_impl(vm, rt, a, n, out, 0);
}

static int i_datetime_touniversaltime(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    uint64_t dd;
    if (!dt_read(vm, a[0], &dd)) { fail(vm, "DateTime.ToUniversalTime on a non-DateTime"); return 0; }
    int kind = (int)((dd >> 62) & 3);
    int64_t ticks = (int64_t)(dd & 0x3FFFFFFFFFFFFFFFULL);
    if (kind != 1) ticks -= (int64_t)dt_offset_min(ticks, kind) * 600000000LL;
    return dt_make(vm, rt, (uint64_t)ticks | (1ULL << 62), out);
}

static int i_datetime_tolocaltime(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    uint64_t dd;
    if (!dt_read(vm, a[0], &dd)) { fail(vm, "DateTime.ToLocalTime on a non-DateTime"); return 0; }
    int kind = (int)((dd >> 62) & 3);
    int64_t ticks = (int64_t)(dd & 0x3FFFFFFFFFFFFFFFULL);
    if (kind == 1) ticks += (int64_t)dt_offset_min(ticks, 1) * 600000000LL;
    return dt_make(vm, rt, (uint64_t)ticks | (2ULL << 62), out);
}

/* The custom format, which is what a program with a fixed string actually asks for. Every letter is
 * the culture's answer where the culture has one (month and day names, the date and time
 * separators) and the value's answer where it does not. */
static int i_datetime_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    uint64_t dd;
    if (n < 1 || !dt_read(vm, a[0], &dd)) {
        fail(vm, "DateTime.ToString on something that is not a DateTime");
        return 0;
    }
    /* A provider picks the culture -- the same decision as in String.Format, and the one place a
     * DateTime's standard letters can come from somewhere other than the host. */
    wet_culture saved_cul = vm->cul;
    int inv = (n >= 3) && provider_is_invariant(vm, &a[2]);
    if (inv) culture_invariant(&vm->cul);
    wet_culture *k = &vm->cul;
    if (!k->got) wet_culture_from_host(k);
    int kind = (int)((dd >> 62) & 3);
    int64_t ticks = (int64_t)(dd & 0x3FFFFFFFFFFFFFFFULL);
    char spec[128], buf[512], ptmp[160];
    int bl = 0;
    const char *fmt = NULL;
    int to_utc = 0;
    if (n >= 2 && is_str(&a[1])) {
        wobj *fs = obj_of(&a[1]);
        size_t fl = fs ? (size_t)fs->n : 0;
        for (size_t i = 0; i < fl && i < sizeof spec - 1; i++) spec[i] = (char)fs->v[i].i;
        spec[fl < sizeof spec - 1 ? fl : sizeof spec - 1] = 0;
        if (fl == 0) fmt = NULL;
        else if (fl == 1) {
            char c = spec[0];
            /* "R" and "u" are NOT conversions: they write the value's own digits and append the
             * marker, which is why an unspecified 13:45 prints "13:45:30 GMT" and not 18:45. Only
             * "U" converts the local value to UTC before formatting. */
            if (c == 'U') {                                        /* the full form, in UTC */
                to_utc = 1;
                fmt = dt_std_pattern(vm, 'F', ptmp, sizeof ptmp);
            } else {
                fmt = dt_std_pattern(vm, c, ptmp, sizeof ptmp);
            }
            if (!fmt) {
                char why[128];
                snprintf(why, sizeof why,
                         "DateTime.ToString(\"%c\"): no standard pattern for that letter in this "
                         "runtime", c);
                vm->cul = saved_cul;
                fail(vm, why);
                return 0;
            }
        } else {
            fmt = spec;
        }
    }
    if (to_utc && kind != 1) ticks -= (int64_t)dt_offset_min(ticks, kind) * 600000000LL;
    if (!fmt) fmt = dt_std_pattern(vm, 'G', ptmp, sizeof ptmp);
    int y, mo, d, h, mi, s2, tick, dow;
    dt_split((uint64_t)ticks, &y, &mo, &d, &h, &mi, &s2, &tick, &dow);
    const char *src = fmt;
    while (*src && bl < (int)sizeof buf - 12) {
        char ch = *src;
        if (ch == '\\' && src[1]) { buf[bl++] = src[1]; src += 2; continue; }
        if (ch == '%' && src[1]) { src++; continue; }
        if (ch == '\'' || ch == '"') {
            char q = ch;
            src++;
            while (*src && *src != q && bl < (int)sizeof buf - 2) buf[bl++] = *src++;
            if (*src == q) src++;
            continue;
        }
        int run = 1;
        while (src[run] == ch) run++;
        switch (ch) {
        case 'y':
            if (run >= 4) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%04d", y);
            else if (run == 2) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%02d", y % 100);
            else bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%d", y);
            break;
        case 'M':
            if (run >= 4) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%s", k->mon[mo]);
            else if (run == 3) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%s", k->monab[mo]);
            else if (run == 2) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%02d", mo);
            else bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%d", mo);
            break;
        case 'd':
            if (run >= 4) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%s", k->dow[dow]);
            else if (run == 3) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%s", k->dowab[dow]);
            else if (run == 2) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%02d", d);
            else bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%d", d);
            break;
        case 'H': bl += snprintf(buf + bl, sizeof buf - (size_t)bl, run >= 2 ? "%02d" : "%d", h); break;
        case 'h': {
            int h12 = h % 12;
            if (h12 == 0) h12 = 12;
            bl += snprintf(buf + bl, sizeof buf - (size_t)bl, run >= 2 ? "%02d" : "%d", h12);
            break;
        }
        case 'm': bl += snprintf(buf + bl, sizeof buf - (size_t)bl, run >= 2 ? "%02d" : "%d", mi); break;
        case 's': bl += snprintf(buf + bl, sizeof buf - (size_t)bl, run >= 2 ? "%02d" : "%d", s2); break;
        case 't':
            if (run >= 2) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%s", h < 12 ? k->am : k->pm);
            else bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%c",
                                h < 12 ? (k->am[0] ? k->am[0] : 'A') : (k->pm[0] ? k->pm[0] : 'P'));
            break;
        case 'f': case 'F': {
            int nd = run > 7 ? 7 : run;
            char fd[8];
            snprintf(fd, sizeof fd, "%07d", tick);
            fd[nd] = 0;
            int keep = nd;
            if (ch == 'F') while (keep > 0 && fd[keep - 1] == '0') keep--;
            for (int i = 0; i < keep; i++) buf[bl++] = fd[i];
            break;
        }
        case 'z': {
            /* A DateTimeOffset formats ITS OWN offset, not the zone's: the override is set while
             * one is being printed. */
            int off = (g_dto_off != DTO_NOFF) ? g_dto_off : dt_offset_min(ticks, kind);
            int oh = off / 60, om = off % 60;
            if (om < 0) om = -om;
            char sign = oh < 0 ? '-' : '+';
            if (oh < 0) oh = -oh;
            if (run == 1) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%c%d", sign, oh);
            else if (run == 2) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%c%02d", sign, oh);
            else bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%c%02d:%02d", sign, oh, om);
            break;
        }
        case 'K': {
            /* Kind: "Z" for Utc, the offset for Local, nothing for Unspecified -- which is why
             * the round-trip format of an unspecified value has no suffix at all. */
            if (g_dto_off != DTO_NOFF) {
                int off = g_dto_off;
                int oh = off / 60, om = off % 60;
                if (om < 0) om = -om;
                char sign = oh < 0 ? '-' : '+';
                if (oh < 0) oh = -oh;
                bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%c%02d:%02d", sign, oh, om);
            }
            else if (kind == 1) buf[bl++] = 'Z';
            else if (kind == 2) {
                int off = dt_offset_min(ticks, kind);
                int oh = off / 60, om = off % 60;
                if (om < 0) om = -om;
                char sign = oh < 0 ? '-' : '+';
                if (oh < 0) oh = -oh;
                bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%c%02d:%02d", sign, oh, om);
            }
            break;
        }
        case '/':
            for (int i = 0; i < run; i++) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%s", k->dsep);
            break;
        case ':':
            for (int i = 0; i < run; i++) bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%s", k->tsep);
            break;
        default:
            for (int i = 0; i < run; i++) buf[bl++] = ch;
            break;
        }
        src += run;
    }
    buf[bl] = 0;
    vm->cul = saved_cul;
    int64_t u[512];
    for (int i = 0; i < bl; i++) u[i] = (unsigned char)buf[i];
    *out = mk_str(vm, rt, u, bl);
    return 1;
}

/* CultureInfo.InvariantCulture. A real CultureInfo is built by nativeInitCultureData, an
 * InternalCall, so this runtime has exactly one CultureInfo: the invariant one, marked by an empty
 * name in slot 0. Any other culture refuses at the API, by name. */
/* ---- CompareInfo ---------------------------------------------------------------------------
 * `String.Compare(a, b)` does not compare: it asks the current culture for its CompareInfo and calls
 * `Compare` on THAT. This runtime's CultureInfo is a host object with no `m_compareInfo` field, so
 * mscorlib's getter refused at field slot 1 -- and every culture-aware string API would have
 * refused behind it. The comparison itself already exists (the same ordinal walk
 * `String.CompareTo(string)` uses), so the two halves are modelled where they belong: a CompareInfo
 * object that carries nothing, and `Compare` on it. */
static int ord_units(const wobj *x, int32_t ix, const wobj *y, int32_t iy, int32_t *res) {
    int32_t nx = x->n, ny = y->n;
    if (ix < 0 || iy < 0) return 0;
    if (ix > nx || iy > ny) return 0;
    int32_t lx = nx - ix, ly = ny - iy;
    int32_t lim = lx < ly ? lx : ly;
    for (int32_t k = 0; k < lim; k++) {
        int64_t ux = x->v[ix + k].i & 0xFFFF, uy = y->v[iy + k].i & 0xFFFF;
        if (ux != uy) { *res = ux < uy ? -1 : 1; return 1; }
    }
    *res = lx < ly ? -1 : (lx > ly ? 1 : 0);
    return 1;
}

static int i_ci_compareinfo(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_by_fullname(vm, "System.Globalization.CompareInfo", &row, &img)) {
        fail(vm, "this image has no System.Globalization.CompareInfo to name");
        return 0;
    }
    wet_rt *r2 = (img != vm->cur) ? rt_for(vm, img) : rt;
    if (!r2) r2 = rt;
    wobj *o = obj_new(vm, r2, WOBJ_OBJ, row, 1, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

/* CompareInfo.Compare(string,string[,CompareOptions]) and
 * CompareInfo.Compare(string,int,string,int[,CompareOptions]). The options are accepted and the
 * comparison stays ordinal: this runtime's only culture is the one the numbers and dates already
 * answer from, and an ordinal walk is what `String.CompareTo(string)` has always used here. */
static int i_cmpinfo_compare(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 3 || !is_str(&a[1])) { fail(vm, "CompareInfo.Compare on a null string"); return 0; }
    int32_t ix = 0, iy = 0;
    int si = 2;
    if (n >= 5 && a[2].kind == ILV_I4) { ix = (int32_t)a[2].i; iy = (int32_t)a[4].i; si = 3; }
    if (!is_str(&a[si])) { fail(vm, "CompareInfo.Compare on a null string"); return 0; }
    wobj *x = obj_of(&a[1]), *y = obj_of(&a[si]);
    int32_t res = 0;
    if (!ord_units(x, ix, y, iy, &res)) { fail(vm, "CompareInfo.Compare with an index outside the string"); return 0; }
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = res;
    return 1;
}

/* TextInfo is the object a culture hands out for case mapping: `char.ToUpper(c)` runs
 * `CurrentCulture.TextInfo.ToUpper(c)` in mscorlib's own IL, and the host CultureInfo this runtime
 * builds has no `m_textInfo` field for the getter to read (slot 2). The mapping itself is already
 * here -- `i_str_case`, ASCII only and refusing anything else -- so the culture's two properties
 * answer with a synthetic TextInfo and the case methods delegate to it. Character overloads answer
 * through the same ASCII rule, REFUSING a code unit above 0x7F rather than guessing: case mapping
 * above ASCII is culture-dependent, and a wrong answer is the one failure this runtime forbids. */
static int ci_host_obj(wet_ilvm *vm, wet_rt *rt, const char *full, wet_ilv *out) {
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_by_fullname(vm, full, &row, &img)) {
        char w[220];
        snprintf(w, sizeof w, "this image has no %s to name", full);
        fail(vm, w);
        return 0;
    }
    wet_rt *r2 = (img != vm->cur) ? rt_for(vm, img) : rt;
    if (!r2) r2 = rt;
    wobj *o = obj_new(vm, r2, WOBJ_OBJ, row, 1, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

static int i_ci_textinfo(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    return ci_host_obj(vm, rt, "System.Globalization.TextInfo", out);
}

static int i_ti_case(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int up) {
    if (n < 2) { fail(vm, "TextInfo.ToUpper/ToLower without an argument"); return 0; }
    if (a[1].kind == ILV_I4) {                       /* TextInfo.ToUpper(char) */
        int64_t c = a[1].i & 0xFFFF;
        if (c > 0x7F) {
            fail(vm, "case mapping of a non-ASCII character: it is culture-dependent and this "
                     "runtime does not guess at it");
            return 0;
        }
        if (up && c >= 'a' && c <= 'z') c -= 32;
        else if (!up && c >= 'A' && c <= 'Z') c += 32;
        memset(out, 0, sizeof *out);
        out->kind = ILV_I4;
        out->i = c;
        return 1;
    }
    wet_ilv one[1] = { a[1] };                        /* TextInfo.ToUpper(string) */
    return up ? i_str_upper(vm, rt, one, 1, out) : i_str_lower(vm, rt, one, 1, out);
}

static int i_ti_upper(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_ti_case(vm, rt, a, n, out, 1);
}
static int i_ti_lower(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_ti_case(vm, rt, a, n, out, 0);
}

/* ---- Math -----------------------------------------------------------------------------------
 * Every `System.Math` arithmetic method is InternalCall: there is no IL to interpret, so each one is
 * a host service or a refusal. The kind of the ARGUMENT decides the overload -- `Abs(int)` and
 * `Abs(double)` are the same name and arity -- and the result keeps that kind, which is what makes
 * `(int)Math.Pow(2,10)` an int32 and `Math.Sqrt(16)` a double. `Round` is half-to-EVEN (the CLR's
 * default MidpointRounding), not half-away-from-zero: `Math.Round(2.5)` is 2 and `Math.Round(3.5)`
 * is 4. */
/* Boolean.Parse: mscorlib's own body trims and then compares against "TrueString"/"FalseString"
 * with TrimWhiteSpaceHelper, which this runtime does not model, so `bool.Parse("true")` threw a
 * FormatException where the CLR answers true. The grammar is exactly: leading/trailing whitespace
 * ignored, then TrueString or FalseString, case-insensitively, and nothing else. */
static int i_bool_parse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 1 || !is_str(&a[0])) { fail(vm, "Boolean.Parse without a string"); return 0; }
    const wobj *sobj = obj_of(&a[0]);
    int32_t b = 0, e = sobj->n;
    while (b < e && (sobj->v[b].i & 0xFFFF) <= 0x20) b++;
    while (e > b && (sobj->v[e - 1].i & 0xFFFF) <= 0x20) e--;
    int64_t w[8];
    int32_t len = e - b;
    if (len > 8) { fail(vm, "FormatException (Boolean.Parse of a string that is not True or False)"); return 0; }
    for (int32_t k = 0; k < len; k++) {
        int64_t c = sobj->v[b + k].i & 0xFFFF;
        if (c >= 'A' && c <= 'Z') c += 32;
        w[k] = c;
    }
    w[len] = 0;
    int val;
    if (len == 4 && w[0] == 't' && w[1] == 'r' && w[2] == 'u' && w[3] == 'e') val = 1;
    else if (len == 5 && w[0] == 'f' && w[1] == 'a' && w[2] == 'l' && w[3] == 's' && w[4] == 'e') val = 0;
    else { fail(vm, "FormatException (Boolean.Parse of a string that is not True or False)"); return 0; }
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = val;
    return 1;
}

static int i_math_abs(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt;
    if (n < 1) { fail(vm, "Math.Abs without an argument"); return 0; }
    memset(out, 0, sizeof *out);
    if (a[0].kind == ILV_I4) { int32_t v = (int32_t)a[0].i; out->kind = ILV_I4; out->i = v < 0 ? -(int64_t)v : v; }
    else if (a[0].kind == ILV_I8) { int64_t v = a[0].i; out->kind = ILV_I8; out->i = v < 0 ? -v : v; }
    else { double d = as_d(&a[0]); out->kind = ILV_R8; out->d = fabs(d); }
    return 1;
}

static int i_math_minmax(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int wantmax) {
    (void)vm; (void)rt;
    if (n < 2) { fail(vm, "Math.Min/Max without two arguments"); return 0; }
    memset(out, 0, sizeof *out);
    if (a[0].kind == ILV_I4 && a[1].kind == ILV_I4) {
        int64_t x = (int32_t)a[0].i, y = (int32_t)a[1].i;
        out->kind = ILV_I4;
        out->i = wantmax ? (x > y ? x : y) : (x < y ? x : y);
        return 1;
    }
    if (a[0].kind == ILV_I8 && a[1].kind == ILV_I8) {
        int64_t x = a[0].i, y = a[1].i;
        out->kind = ILV_I8;
        out->i = wantmax ? (x > y ? x : y) : (x < y ? x : y);
        return 1;
    }
    double x = as_d(&a[0]), y = as_d(&a[1]);
    out->kind = ILV_R8;
    out->d = wantmax ? (x > y ? x : y) : (x < y ? x : y);
    return 1;
}

static int i_math_min(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_math_minmax(vm, rt, a, n, out, 0);
}
static int i_math_max(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_math_minmax(vm, rt, a, n, out, 1);
}

static int i_math_unary(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, char which) {
    (void)vm; (void)rt;
    if (n < 1) { fail(vm, "Math function without an argument"); return 0; }
    double d = as_d(&a[0]);
    memset(out, 0, sizeof *out);
    out->kind = ILV_R8;
    switch (which) {
        case 's': out->d = sqrt(d); break;
        case 'f': out->d = floor(d); break;
        case 'c': out->d = ceil(d); break;
        case 't': out->d = trunc(d); break;
        default: break;
    }
    return 1;
}
static int i_math_sqrt(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_math_unary(vm, rt, a, n, out, 's');
}
static int i_math_floor(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_math_unary(vm, rt, a, n, out, 'f');
}
static int i_math_ceiling(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_math_unary(vm, rt, a, n, out, 'c');
}
static int i_math_truncate(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_math_unary(vm, rt, a, n, out, 't');
}

static int i_math_pow(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt;
    if (n < 2) { fail(vm, "Math.Pow without two arguments"); return 0; }
    memset(out, 0, sizeof *out);
    out->kind = ILV_R8;
    out->d = pow(as_d(&a[0]), as_d(&a[1]));
    return 1;
}

/* Round(x) and Round(x, digits): half to EVEN, which is what rint() does in the default rounding
 * mode -- printf's %.0f would give half away from zero and disagree with the CLR on 2.5. */
static int i_math_round(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt;
    if (n < 1) { fail(vm, "Math.Round without an argument"); return 0; }
    double d = as_d(&a[0]);
    int digits = (n >= 2) ? (int)as_i(&a[1]) : 0;
    memset(out, 0, sizeof *out);
    out->kind = ILV_R8;
    if (digits <= 0) { out->d = rint(d); return 1; }
    if (digits > 15) { out->d = d; return 1; }
    double sc = pow(10.0, digits);
    out->d = rint(d * sc) / sc;
    return 1;
}

static int i_math_sign(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt;
    if (n < 1) { fail(vm, "Math.Sign without an argument"); return 0; }
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    if (a[0].kind == ILV_I4 || a[0].kind == ILV_I8) out->i = a[0].i > 0 ? 1 : (a[0].i < 0 ? -1 : 0);
    else { double d = as_d(&a[0]); out->i = d > 0 ? 1 : (d < 0 ? -1 : 0); }
    return 1;
}

static int i_culture_invariant(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_by_fullname(vm, "System.Globalization.CultureInfo", &row, &img)) {
        fail(vm, "this image has no System.Globalization.CultureInfo to name");
        return 0;
    }
    wet_rt *r2 = rt;
    if (img != vm->cur) {
        wet_rt *rr = rt_for(vm, img);
        if (rr) r2 = rr;
    }
    wobj *o = obj_new(vm, r2, WOBJ_OBJ, row, 1, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    int64_t empty = 0;
    o->n = 1;
    o->v[0] = mk_str(vm, rt, &empty, 0);
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

/* ---- the culture's numbers as PROPERTIES ------------------------------------------------
 * `CultureInfo.InvariantCulture.NumberFormat.PositiveInfinitySymbol` is not formatting: it is two
 * property reads into mscorlib, and the invariant CultureInfo this runtime holds has no NumberFormat
 * field for mscorlib's getter to read (it refused at field slot 4). The values are all here already
 * -- the same GetLocaleInfoEx source the formatters use -- so the properties answer from the table
 * instead of from mscorlib's object graph. A NumberFormatInfo object carries its culture in slot 0
 * (empty = invariant), which is the same discriminator the providers use. */
enum { NF_DECSEP, NF_GRPSEP, NF_NEGSIGN, NF_POSSIGN, NF_PCT, NF_CUR, NF_CURDEC, NF_CURGRP,
       NF_CURDIGITS, NF_CURPOSPAT, NF_CURNEGPAT, NF_POSINF, NF_NEGINF, NF_NAN, NF_DECDIGITS,
       NF_NEGPAT };

static int mk_str_u8(wet_ilvm *vm, wet_rt *rt, const char *s, wet_ilv *out) {
    int64_t u[64];
    int n = u8_units(s, u, 64);
    *out = mk_str(vm, rt, u, n);
    return out->kind != 0 || n == 0;
}

static int culture_of_recv(wet_ilvm *vm, const wet_ilv *recv, wet_culture *c) {
    wobj *o = obj_of(recv);
    int inv = 1;
    if (o && o->n > 0) {
        wobj *nm = obj_of(&o->v[0]);
        if (nm && nm->n > 0) inv = 0;
    }
    if (inv) { culture_invariant(c); return 1; }
    *c = vm->cul;
    if (!c->got) wet_culture_from_host(c);
    return 1;
}

static int nf_apply(wet_ilvm *vm, wet_rt *rt, const wet_ilv *a, int n, wet_ilv *out, int which) {
    wet_culture c;
    memset(out, 0, sizeof *out);
    if (n < 1) { fail(vm, "a NumberFormatInfo property with no receiver"); return 0; }
    culture_of_recv(vm, &a[0], &c);
    switch (which) {
    case NF_DECSEP: return mk_str_u8(vm, rt, c.dec[0] ? c.dec : ".", out);
    case NF_GRPSEP: return mk_str_u8(vm, rt, c.grp[0] ? c.grp : ",", out);
    case NF_NEGSIGN: return mk_str_u8(vm, rt, c.negsign[0] ? c.negsign : "-", out);
    case NF_POSSIGN: return mk_str_u8(vm, rt, c.posign[0] ? c.posign : "+", out);
    case NF_PCT: return mk_str_u8(vm, rt, c.pct[0] ? c.pct : "%", out);
    case NF_CUR: return mk_str_u8(vm, rt, c.cur[0] ? c.cur : "$", out);
    case NF_CURDEC: return mk_str_u8(vm, rt, c.curdec[0] ? c.curdec : c.dec, out);
    case NF_CURGRP: return mk_str_u8(vm, rt, c.curgrp[0] ? c.curgrp : c.grp, out);
    case NF_POSINF: return mk_str_u8(vm, rt, c.posinf[0] ? c.posinf : "\xE2\x88\x9E", out);
    case NF_NEGINF: return mk_str_u8(vm, rt, c.neginf[0] ? c.neginf : "-\xE2\x88\x9E", out);
    case NF_NAN: return mk_str_u8(vm, rt, c.nansym[0] ? c.nansym : "NaN", out);
    default: break;
    }
    int v = 0;
    switch (which) {
    case NF_CURDIGITS: v = c.curdigits >= 0 ? c.curdigits : 2; break;
    case NF_DECDIGITS: v = 2; break;
    case NF_CURPOSPAT: v = c.cpospat; break;
    case NF_CURNEGPAT: v = c.cnegpat; break;
    case NF_NEGPAT: v = c.negpat; break;
    default: break;
    }
    out->kind = ILV_I4;
    out->i = v;
    return 1;
}

#define NF_WRAP(fn, w) static int fn(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) \
    { return nf_apply(vm, rt, a, n, out, w); }
NF_WRAP(i_nf_decsep, NF_DECSEP)
NF_WRAP(i_nf_grpsep, NF_GRPSEP)
NF_WRAP(i_nf_negsign, NF_NEGSIGN)
NF_WRAP(i_nf_possign, NF_POSSIGN)
NF_WRAP(i_nf_pct, NF_PCT)
NF_WRAP(i_nf_cur, NF_CUR)
NF_WRAP(i_nf_curdec, NF_CURDEC)
NF_WRAP(i_nf_curgrp, NF_CURGRP)
NF_WRAP(i_nf_curdigits, NF_CURDIGITS)
NF_WRAP(i_nf_curpospat, NF_CURPOSPAT)
NF_WRAP(i_nf_curnnegpat, NF_CURNEGPAT)
NF_WRAP(i_nf_posinf, NF_POSINF)
NF_WRAP(i_nf_neginf, NF_NEGINF)
NF_WRAP(i_nf_nan, NF_NAN)
NF_WRAP(i_nf_decdigits, NF_DECDIGITS)
NF_WRAP(i_nf_negpat, NF_NEGPAT)
#undef NF_WRAP

static void host_locale_name(char *out, size_t cap);

/* CultureInfo.CurrentCulture: mscorlib's getter lazy-initialises through nativeInitCultureData,
 * which has no IL -- so the ambient culture is made here, from the same locale this runtime already
 * reads. The NAME is what marks it as the host culture rather than the invariant one. */
static int i_ci_currentculture(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_by_fullname(vm, "System.Globalization.CultureInfo", &row, &img)) {
        fail(vm, "this image has no System.Globalization.CultureInfo to name");
        return 0;
    }
    wet_rt *r2 = rt;
    if (img != vm->cur) { wet_rt *rr = rt_for(vm, img); if (rr) r2 = rr; }
    wobj *o = obj_new(vm, r2, WOBJ_OBJ, row, 1, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    o->n = 1;
    char nm[64];
    nm[0] = 0;
    host_locale_name(nm, sizeof nm);
    if (!nm[0]) snprintf(nm, sizeof nm, "en-US");
    mk_str_u8(vm, rt, nm, &o->v[0]);
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

/* CultureInfo.get_Name: the name in slot 0, which is "" for the invariant culture. */
static int i_ci_name(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    memset(out, 0, sizeof *out);
    if (n < 1) { fail(vm, "CultureInfo.Name with no receiver"); return 0; }
    wobj *o = obj_of(&a[0]);
    if (o && o->n > 0 && obj_of(&o->v[0])) { *out = o->v[0]; return 1; }
    int64_t empty = 0;
    *out = mk_str(vm, rt, &empty, 0);
    return 1;
}

/* CultureInfo.get_NumberFormat: an object that carries the culture, for the properties above. */
static int i_ci_numberformat(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_by_fullname(vm, "System.Globalization.NumberFormatInfo", &row, &img)) {
        fail(vm, "this image has no System.Globalization.NumberFormatInfo to name");
        return 0;
    }
    wet_rt *r2 = rt;
    if (img != vm->cur) { wet_rt *rr = rt_for(vm, img); if (rr) r2 = rr; }
    wobj *o = obj_new(vm, r2, WOBJ_OBJ, row, 1, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    o->n = 1;
    int64_t empty = 0;
    /* slot 0 is the culture's NAME: empty means invariant, which is how every provider test here
     * already discriminates, so the property getters read the same bit the formatters do. */
    if (n >= 1) {
        wobj *ci = obj_of(&a[0]);
        if (ci && ci->n > 0 && obj_of(&ci->v[0])) o->v[0] = ci->v[0];
        else o->v[0] = mk_str(vm, rt, &empty, 0);
    } else o->v[0] = mk_str(vm, rt, &empty, 0);
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

/* A fresh decimal value whose type row is the real System.Decimal, so a later box, cast or
 * ToString can name it. A value built with row 0 would print as "no type row". */
static int dec_make(wet_ilvm *vm, wet_rt *rt, wetdec d, wet_ilv *out) {
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_by_fullname(vm, "System.Decimal", &row, &img)) {
        fail(vm, "Decimal: this image has no System.Decimal to name");
        return 0;
    }
    wet_rt *r2 = rt;
    if (img != vm->cur) {
        wet_rt *rr = rt_for(vm, img);
        if (!rr) { fail(vm, "Decimal: no metadata runtime for mscorlib"); return 0; }
        r2 = rr;
    }
    wobj *o = obj_new(vm, r2, WOBJ_VAL, row, 4, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    wetdec_store(o, d);
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

/* NumberStyles, which is what decides whether an exponent, a group separator or a sign is even
 * legal input. Parse without styles uses NumberStyles.Number -- NO exponent -- which is why
 * decimal.Parse("1.5e3") is a FormatException in the CLR. */
#define NS_LEADWHITE 0x001
#define NS_TRAILWHITE 0x002
#define NS_LEADSIGN 0x004
#define NS_TRAILSIGN 0x008
#define NS_PARENS 0x010
#define NS_DECPOINT 0x020
#define NS_THOUSANDS 0x040
#define NS_EXPONENT 0x080
#define NS_NUMBER 0x06F

/* The separators a format provider implies. A CultureInfo names a culture this runtime would have
 * to model, so anything but null and the invariant culture refuses by name rather than pretending
 * the host's separators are the caller's. */
static int dec_separators(wet_ilvm *vm, wet_ilv prov, char *dsep, size_t dcap, char *gsep, size_t gcap) {
    if (prov.kind == ILV_REF && !obj_of(&prov)) {
        snprintf(dsep, dcap, "%s", vm->cul.dec[0] ? vm->cul.dec : ".");
        snprintf(gsep, gcap, "%s", vm->cul.grp[0] ? vm->cul.grp : ",");
        return 1;
    }
    wobj *o = obj_of(&prov);
    if (!o) {
        snprintf(dsep, dcap, "%s", vm->cul.dec[0] ? vm->cul.dec : ".");
        snprintf(gsep, gcap, "%s", vm->cul.grp[0] ? vm->cul.grp : ",");
        return 1;
    }
    /* The only CultureInfo this runtime can hold is the invariant one (see i_culture_invariant);
     * its separators are '.' and ','. */
    {
        char fq[2 * WET_NET_NAME_MAX + 2];
        if (full_name_of(vm, o, fq, sizeof fq) &&
            !strcmp(fq, "System.Globalization.CultureInfo")) {
            snprintf(dsep, dcap, ".");
            snprintf(gsep, gcap, ",");
            return 1;
        }
    }
    for (int i = 0; i < o->n; i++) {
        wobj *n = obj_of(&o->v[i]);
        if (!n || n->kind != WOBJ_STR) continue;
        if (n->n == 0) {
            snprintf(dsep, dcap, ".");
            snprintf(gsep, gcap, ",");
            return 1;
        }
        fail(vm, "Decimal.Parse with a CultureInfo other than the invariant one: this runtime has "
                 "the host's culture and no CultureInfo model to compare it with");
        return 0;
    }
    fail(vm, "Decimal.Parse with a format provider this runtime cannot read");
    return 0;
}

/* Decimal.Parse / TryParse. `want` is 1 for Parse and 0 for TryParse: TryParse answers false
 * instead of raising, and writes the out argument on success. */
static int dec_parse_impl(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int want) {
    if (n < 1 || !is_str(&a[0])) { fail(vm, "Decimal.Parse without a string"); return 0; }
    wobj *s2 = obj_of(&a[0]);
    if (!s2) { fail(vm, "Decimal.Parse of null"); return 0; }
    unsigned styles = NS_NUMBER;
    wet_ilv prov;
    memset(&prov, 0, sizeof prov);
    if (n == 3) {
        styles = (unsigned)as_i(&a[1]);
        prov = a[2];
    } else if (n == 2) {
        /* Parse(string, NumberStyles) and Parse(string, IFormatProvider) are both arity 2, and
         * TryParse(string, out decimal) is too: the argument's KIND is what tells them apart. */
        if (!want) styles = NS_NUMBER;                       /* TryParse: the out decimal */
        else if (a[1].kind == ILV_I4) styles = (unsigned)as_i(&a[1]);
        else prov = a[1];
    }
    if (!vm->cul.got) wet_culture_from_host(&vm->cul);
    char dsep[8], gsep[8];
    if (!dec_separators(vm, prov, dsep, sizeof dsep, gsep, sizeof gsep)) return 0;
    size_t dl = strlen(dsep), gl2 = strlen(gsep);
    unsigned __int128 mag = 0;
    int neg = 0, scale = 0, afterpoint = 0, expn = 0, esign = 1, anydigit = 0, seen_exp = 0;
    int seen_cur = 0;
    /* HexNumber is an INTEGRAL style: the CLR answers Decimal.Parse with it by ArgumentException,
     * not by parsing hex digits into a decimal. */
    if (styles & 0x200u)
        return wetdec_raise(vm, rt, "System.ArgumentException",
                            "Decimal.Parse with NumberStyles.HexNumber.");
    size_t i = 0;
    size_t N = (size_t)s2->n;
#define DECCH(k) ((int)s2->v[(k)].i)
    if (styles & NS_LEADWHITE)
        while (i < N && (DECCH(i) == ' ' || DECCH(i) == '\t' || DECCH(i) == '\n' || DECCH(i) == '\r')) i++;
    if (i < N && DECCH(i) == '(' && (styles & NS_PARENS)) { neg = 1; i++; }
    if (i < N && (DECCH(i) == '-' || DECCH(i) == '+')) {
        if (DECCH(i) == '-') {
            if (!(styles & NS_LEADSIGN) && !(styles & NS_TRAILSIGN)) goto bad;
            neg = 1;
        } else if (!(styles & NS_LEADSIGN) && !(styles & NS_TRAILSIGN)) goto bad;
        i++;
    }
    for (; i < N; i++) {
        int ch = DECCH(i);
        if (ch >= '0' && ch <= '9') {
            if (mag > (WETDEC_MAX - (unsigned)(ch - '0')) / 10) {
                if (!want) goto bad;
                return wetdec_raise(vm, rt, "System.OverflowException",
                                    "Value was either too large or too small for a Decimal.");
            }
            mag = mag * 10 + (unsigned)(ch - '0');
            if (afterpoint) scale++;
            anydigit = 1;
        } else if (dl && ch == (int)(unsigned char)dsep[0] && !afterpoint) {
            if (!(styles & NS_DECPOINT)) goto bad;
            int same = 1;
            for (size_t k = 1; k < dl; k++)
                if (i + k >= N || DECCH(i + k) != (int)(unsigned char)dsep[k]) same = 0;
            if (!same) goto bad;
            i += dl - 1;
            afterpoint = 1;
        } else if (gl2 && ch == (int)(unsigned char)gsep[0] && (styles & NS_THOUSANDS)) {
            int same = 1;
            for (size_t k = 1; k < gl2; k++)
                if (i + k >= N || DECCH(i + k) != (int)(unsigned char)gsep[k]) same = 0;
            if (!same) goto bad;
            i += gl2 - 1;
        } else if ((ch == 'e' || ch == 'E') && (styles & NS_EXPONENT) && !seen_exp) {
            seen_exp = 1;
            i++;
            if (i < N && DECCH(i) == '-') { esign = -1; i++; }
            else if (i < N && DECCH(i) == '+') i++;
            if (i >= N || DECCH(i) < '0' || DECCH(i) > '9') goto bad;
            for (; i < N && DECCH(i) >= '0' && DECCH(i) <= '9'; i++)
                expn = expn * 10 + (DECCH(i) - '0');
            i--;
        } else if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            if (!(styles & NS_TRAILWHITE)) goto bad;
        } else if ((styles & 0x100u) && !seen_cur && vm->cul.cur[0] &&
                   ch == (int)(unsigned char)vm->cul.cur[0]) {
            /* AllowCurrencySymbol: the ambient culture's symbol, before or after the digits. It is
             * a SEPARATOR to be skipped, not a character that makes the text unparseable -- "$1,234.56"
             * under NumberStyles.Currency is 1234.56 in the CLR. */
            size_t cl = strlen(vm->cul.cur);
            int same = 1;
            for (size_t k = 1; k < cl; k++)
                if (i + k >= N || DECCH(i + k) != (int)(unsigned char)vm->cul.cur[k]) same = 0;
            if (!same) goto bad;
            i += cl - 1;
            seen_cur = 1;
        } else if ((ch == '-' || ch == '+') && (styles & NS_TRAILSIGN)) {
            if (ch == '-') neg = !neg;
        } else if (ch == ')' && (styles & NS_PARENS)) {
            break;
        } else {
            goto bad;
        }
    }
#undef DECCH
    if (!anydigit) goto bad;
    if (expn) {
        int e2 = expn * esign;
        while (e2 > 0) { scale--; e2--; }

        while (e2 < 0) {
            if (scale > 0) scale--;
            else if (mag % 10 == 0) mag /= 10;
            else {
                /* a digit leaves the coefficient: it is a rounding of the input, which the CLR
                 * answers by refusing the value as not representable at this scale */
                goto bad;
            }
            e2++;
        }
    }
    {
        wetdec d;
        d.mag = mag;
        d.scale = scale;
        d.neg = neg;
        if (d.mag == 0) d.neg = 0;
        if (!wetdec_fit(&d)) {
            if (!want) goto bad;
            return wetdec_raise(vm, rt, "System.OverflowException",
                                "Value was either too large or too small for a Decimal.");
        }
        if (want) return dec_make(vm, rt, d, out);
        /* TryParse: write through the out argument and answer true */
        wet_ilv cellv;
        if (n < 2) { fail(vm, "Decimal.TryParse without an out argument"); return 0; }
        wet_ilv *cell = cell_of(&a[1]);
        if (!cell) { fail(vm, "Decimal.TryParse: the out argument is not a managed pointer"); return 0; }
        if (!dec_make(vm, rt, d, &cellv)) return 0;
        *cell = cellv;
        memset(out, 0, sizeof *out);
        out->kind = ILV_I4;
        out->i = 1;
        return 1;
    }
bad:
    if (want) return wetdec_raise(vm, rt, "System.FormatException",
                                  "Input string was not in a correct format.");
    /* A failed TryParse leaves the DEFAULT decimal (0) in the out argument, not an empty cell: a
     * later ToString on it must print "0", and an unwritten cell refused as "not a decimal". */
    if (n >= 2) {
        wet_ilv *cell = cell_of(&a[n == 3 ? 2 : 1]);
        if (cell) {
            wetdec zero;
            zero.mag = 0;
            zero.scale = 0;
            zero.neg = 0;
            if (!dec_make(vm, rt, zero, cell)) return 0;
        }
    }
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = 0;
    return 1;
}

static int i_dec_parse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return dec_parse_impl(vm, rt, a, n, out, 1);
}

static int i_dec_tryparse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return dec_parse_impl(vm, rt, a, n, out, 0);
}

/* Decimal.GetBits: { lo, mid, hi, flags } as an int[4]. */
static int i_dec_getbits(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wetdec x;
    if (!wetdec_read(a[0], &x, NULL)) { fail(vm, "Decimal.GetBits on something that is not a decimal"); return 0; }
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, 4, 0);
    if (!arr) { fail(vm, "out of memory"); return 0; }
    uint32_t lo = (uint32_t)x.mag, mid = (uint32_t)(x.mag >> 32), hi = (uint32_t)(x.mag >> 64);
    uint32_t flags = (uint32_t)((x.scale & 0xFF) << 16) | (x.neg ? WETDEC_SIGN : 0);
    uint32_t vals[4] = { lo, mid, hi, flags };
    for (int i = 0; i < 4; i++) {
        arr->v[i].kind = ILV_I4;
        arr->v[i].i = (int32_t)vals[i];
        arr->v[i].d = 0;
    }
    arr->n = 4;
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)arr;
    return 1;
}

static int i_dec_remainder(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wetdec x, y, r;
    if (!wetdec_read(a[0], &x, NULL) || !wetdec_read(a[1], &y, NULL)) {
        fail(vm, "Decimal.Remainder on something that is not a decimal");
        return 0;
    }
    if (y.mag == 0) {
        return wetdec_raise(vm, rt, "System.DivideByZeroException", "Attempted to divide by zero.");
    }
    int scale = x.scale > y.scale ? x.scale : y.scale;
    if (!wetdec_scale_up(&x, scale - x.scale) || !wetdec_scale_up(&y, scale - y.scale)) {
        return wetdec_raise(vm, rt, "System.OverflowException",
                            "Value was either too large or too small for a Decimal.");
    }
    r.mag = x.mag % y.mag;
    r.scale = scale;
    r.neg = x.neg;
    if (r.mag == 0) r.neg = 0;
    if (!wetdec_fit(&r)) {
        return wetdec_raise(vm, rt, "System.OverflowException",
                            "Value was either too large or too small for a Decimal.");
    }
    wet_ilv cp;
    if (!dec_pub_copy(vm, rt, a[0], &cp)) return 0;
    wetdec_store(obj_of(&cp), r);
    *out = cp;
    return 1;
}

/* The public methods (Round, Truncate, Divide, ...) are IL in mscorlib that forwards to the
 * FCall helpers, but their signatures are spelled with placeholders only the defining image can
 * expand, so `Round(decimal,int)` cannot be told from a sibling overload by text. Answering them
 * by name is the same decision as answering FCallRound, made one step earlier; the receiver is
 * copied first so a by-value argument is never modified in the caller's frame. */
static int dec_pub_copy(wet_ilvm *vm, wet_rt *rt, wet_ilv src, wet_ilv *out) {
    wet_ilv cp = copy_val(vm, rt, src);
    if (!obj_of(&cp)) { fail(vm, "Decimal: the receiver is not a value this runtime can copy"); return 0; }
    *out = cp;
    return 1;
}

static int i_dec_p_round(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    wet_ilv cp, argv[3], rv;
    if (!dec_pub_copy(vm, rt, a[0], &cp)) return 0;
    argv[0] = cp; argv[1] = a[1]; argv[2] = n > 2 ? a[2] : a[1];
    memset(&rv, 0, sizeof rv);
    int r = i_dec_round(vm, rt, argv, n > 2 ? 3 : 2, &rv);
    *out = cp;
    return r;
}

static int i_dec_p_trunc(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wet_ilv cp, argv[1], rv;
    if (!dec_pub_copy(vm, rt, a[0], &cp)) return 0;
    argv[0] = cp;
    memset(&rv, 0, sizeof rv);
    int r = i_dec_truncate(vm, rt, argv, 1, &rv);
    *out = cp;
    return r;
}

static int i_dec_p_floor(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wet_ilv cp, argv[1], rv;
    if (!dec_pub_copy(vm, rt, a[0], &cp)) return 0;
    argv[0] = cp;
    memset(&rv, 0, sizeof rv);
    int r = i_dec_floor(vm, rt, argv, 1, &rv);
    *out = cp;
    return r;
}

static int i_dec_p_toint32(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_dec_toint32(vm, rt, a, n, out);
}

static int i_dec_p_todouble(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_dec_todouble(vm, rt, a, n, out);
}

static int dec_pub_binop(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, wet_ilv *out,
                         int (*fn)(wet_ilvm *, wet_rt *, wet_ilv *, int, wet_ilv *), int sign) {
    wet_ilv cp, argv[3], rv;
    if (!dec_pub_copy(vm, rt, a[0], &cp)) return 0;
    argv[0] = cp;
    argv[1] = a[1];
    memset(&argv[2], 0, sizeof argv[2]);
    argv[2].kind = ILV_I4;
    argv[2].i = sign ? 0x80 : 0;
    memset(&rv, 0, sizeof rv);
    int r = fn(vm, rt, argv, 3, &rv);
    *out = cp;
    return r;
}

static int i_dec_p_add(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    return dec_pub_binop(vm, rt, a, out, i_dec_addsub, 0);
}

static int i_dec_p_sub(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    return dec_pub_binop(vm, rt, a, out, i_dec_addsub, 1);
}

static int i_dec_p_mul(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    return dec_pub_binop(vm, rt, a, out, i_dec_mul, 0);
}

static int i_dec_p_div(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    return dec_pub_binop(vm, rt, a, out, i_dec_div, 0);
}

static int i_dec_p_neg(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wet_ilv cp;
    wetdec x;
    if (!dec_pub_copy(vm, rt, a[0], &cp)) return 0;
    if (!wetdec_read(cp, &x, NULL)) { fail(vm, "Decimal.Negate on something that is not a decimal"); return 0; }
    if (x.mag) x.neg = !x.neg;
    wetdec_store(obj_of(&cp), x);
    *out = cp;
    return 1;
}

static int i_dec_p_equals(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)n;
    wetdec x, y;
    if (!wetdec_read(a[0], &x, NULL) || !wetdec_read(a[1], &y, NULL)) {
        fail(vm, "Decimal.Equals on something that is not a decimal");
        return 0;
    }
    out->kind = ILV_I4;
    out->i = wetdec_cmp(x, y) == 0;
    out->d = 0;
    return 1;
}

static int i_dec_gethashcode(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt; (void)n;
    wetdec x;
    if (!wetdec_read(a[0], &x, NULL)) { fail(vm, "Decimal.GetHashCode on something that is not a decimal"); return 0; }
    wetdec y = x;
    while (y.scale > 0 && y.mag % 10 == 0) { y.mag /= 10; y.scale--; }
    out->kind = ILV_I4;
    out->i = (int32_t)((uint64_t)(y.mag ^ (y.mag >> 32)) & 0x7FFFFFFF) ^ (y.neg ? 0x40000000 : 0);
    if (x.mag == 0) out->i = 0;
    out->d = 0;
    return 1;
}

/* ---- the ambient culture -------------------------------------------------------------
 * N, P and C are not functions of the value: they insert the culture's group separator, its
 * percent or currency symbol, and the decimal digit count and SIGN PLACEMENT the culture names by
 * an index. Every one of those is a locale value, and the CLR reads them from the same Windows
 * calls this does (GetLocaleInfoEx with LOCALE_INEGNUMBER, LOCALE_IPOSITIVEPERCENT,
 * LOCALE_INEGATIVEPERCENT, LOCALE_ICURRENCY, LOCALE_INEGCURR and the S* strings). So this is not
 * an approximation of the CLR's culture -- it is the same source. With no locale (a kernel build
 * on a target without one) the struct stays empty and the three formats keep refusing.
 */
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef LOCALE_IPOSITIVEPERCENT
#define LOCALE_IPOSITIVEPERCENT 0x00000075   /* the CLR reads this even though the SDK omits it */
#endif
#ifndef LOCALE_INEGATIVEPERCENT
#define LOCALE_INEGATIVEPERCENT 0x00000074
#endif

static void loc_str(unsigned lctype, char *out, size_t cap) {
    wchar_t w[64];
    out[0] = 0;
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, lctype, w, 64) > 0) {
        int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap - 1, NULL, NULL);
        if (n > 0) out[n - 1] = 0;
    }
}

static int loc_int(unsigned lctype, int dflt) {
    wchar_t w[32];
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, lctype, w, 32) <= 0) return dflt;
    return _wtoi(w);
}

/* "3;0" or "3;2;0": the sizes of the digit groups, largest place first, terminated by 0. */
static void loc_groups(unsigned lctype, int *out, int *n) {
    char t[64];
    loc_str(lctype, t, sizeof t);
    *n = 0;
    for (char *q = t; *q && *n < 8;) {
        int v = atoi(q);
        if (v <= 0) break;
        out[(*n)++] = v;
        while (*q && *q != ';') q++;
        if (*q == ';') q++;
    }
    if (*n == 0) { out[0] = 3; *n = 1; }
}

static void host_locale_name(char *out, size_t cap) {
    out[0] = 0;
    wchar_t w[64];
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SNAME, w, 64) > 0) {
        int k = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap - 1, NULL, NULL);
        if (k > 0) out[k - 1] = 0;
    }
}

static void wet_culture_from_host(wet_culture *c) {
    memset(c, 0, sizeof *c);
    loc_str(LOCALE_SDECIMAL, c->dec, sizeof c->dec);
    loc_str(LOCALE_STHOUSAND, c->grp, sizeof c->grp);
    loc_str(LOCALE_SNEGATIVESIGN, c->negsign, sizeof c->negsign);
    loc_str(LOCALE_SPOSITIVESIGN, c->posign, sizeof c->posign);
    loc_str(LOCALE_SPERCENT, c->pct, sizeof c->pct);
    loc_str(LOCALE_SCURRENCY, c->cur, sizeof c->cur);
    loc_str(LOCALE_SPOSINFINITY, c->posinf, sizeof c->posinf);
    loc_str(LOCALE_SNEGINFINITY, c->neginf, sizeof c->neginf);
    loc_str(LOCALE_SNAN, c->nansym, sizeof c->nansym);
    loc_str(LOCALE_SMONDECIMALSEP, c->curdec, sizeof c->curdec);
    loc_str(LOCALE_SMONTHOUSANDSEP, c->curgrp, sizeof c->curgrp);
    loc_groups(LOCALE_SGROUPING, c->groups, &c->ngroups);
    loc_groups(LOCALE_SMONGROUPING, c->curgroups, &c->ncurgroups);
    c->negpat = loc_int(LOCALE_INEGNUMBER, 1);
    c->ppospat = loc_int(LOCALE_IPOSITIVEPERCENT, 1);
    c->pnegpat = loc_int(LOCALE_INEGATIVEPERCENT, 1);
    c->cpospat = loc_int(LOCALE_ICURRENCY, 0);
    c->cnegpat = loc_int(LOCALE_INEGCURR, 0);
    c->curdigits = loc_int(LOCALE_ICURRDIGITS, 2);
    /* The date side. Every one of these is a pattern the CLR would also read from the culture;
     * LOCALE_SABBREVDAYNAME1 is Monday on Windows and .NET's DayNames[0] is Sunday, which is why
     * the load wraps with i % 7. */
    loc_str(LOCALE_SSHORTDATE, c->dshort, sizeof c->dshort);
    loc_str(LOCALE_SLONGDATE, c->dlong, sizeof c->dlong);
    loc_str(LOCALE_STIMEFORMAT, c->tlong, sizeof c->tlong);
    loc_str(LOCALE_S1159, c->am, sizeof c->am);
    loc_str(LOCALE_S2359, c->pm, sizeof c->pm);
    loc_str(LOCALE_SDATE, c->dsep, sizeof c->dsep);
    loc_str(LOCALE_STIME, c->tsep, sizeof c->tsep);
#ifdef LOCALE_SSHORTTIME
    loc_str(LOCALE_SSHORTTIME, c->tshort, sizeof c->tshort);
#endif
#ifdef LOCALE_SMONTHDAY
    loc_str(LOCALE_SMONTHDAY, c->monthday, sizeof c->monthday);
#endif
#ifdef LOCALE_SYEARMONTH
    loc_str(LOCALE_SYEARMONTH, c->yearmonth, sizeof c->yearmonth);
#endif
    for (int i = 1; i <= 12; i++) {
        loc_str((unsigned)(LOCALE_SMONTHNAME1 + (i - 1)), c->mon[i], sizeof c->mon[i]);
        loc_str((unsigned)(LOCALE_SABBREVMONTHNAME1 + (i - 1)), c->monab[i], sizeof c->monab[i]);
    }
    for (int i = 1; i <= 7; i++) {
        int k = i % 7;                          /* Windows Monday=1 .. Sunday=7; .NET Sunday=0 */
        loc_str((unsigned)(LOCALE_SDAYNAME1 + (i - 1)), c->dow[k], sizeof c->dow[k]);
        loc_str((unsigned)(LOCALE_SABBREVDAYNAME1 + (i - 1)), c->dowab[k], sizeof c->dowab[k]);
    }
    if (!c->dshort[0]) snprintf(c->dshort, sizeof c->dshort, "M/d/yyyy");
    if (!c->dlong[0]) snprintf(c->dlong, sizeof c->dlong, "dddd, MMMM d, yyyy");
    if (!c->tlong[0]) snprintf(c->tlong, sizeof c->tlong, "h:mm:ss tt");
    if (!c->tshort[0]) snprintf(c->tshort, sizeof c->tshort, "h:mm tt");
    if (!c->monthday[0]) snprintf(c->monthday, sizeof c->monthday, "MMMM d");
    if (!c->yearmonth[0]) snprintf(c->yearmonth, sizeof c->yearmonth, "MMMM yyyy");
    if (!c->am[0]) snprintf(c->am, sizeof c->am, "AM");
    if (!c->pm[0]) snprintf(c->pm, sizeof c->pm, "PM");
    if (!c->dsep[0]) snprintf(c->dsep, sizeof c->dsep, "/");
    if (!c->tsep[0]) snprintf(c->tsep, sizeof c->tsep, ":");
    if (!c->dec[0]) { snprintf(c->dec, sizeof c->dec, "."); }
    if (!c->curdec[0]) snprintf(c->curdec, sizeof c->curdec, "%s", c->dec);
    if (!c->grp[0]) c->grp[0] = 0;
    if (!c->curgrp[0]) snprintf(c->curgrp, sizeof c->curgrp, "%s", c->grp);
    if (!c->pct[0]) snprintf(c->pct, sizeof c->pct, "%%");
    c->got = 1;
}
#else
static void wet_culture_from_host(wet_culture *c) { memset(c, 0, sizeof *c); }
#endif

/* Insert group separators into the integer part. .NET's rule: the first (least significant) group
 * has `groups[0]` digits and every group after it has `groups[last]` -- which is why an Indian
 * "3;2" gives 12,34,567 and an en-US "3" gives 12,345,678. */
static int group_digits(const char *in, int intlen, const int *groups, int ng, const char *sep,
                        char *out, size_t cap) {
    if (ng <= 0 || groups[0] <= 0 || !sep || !sep[0]) {
        if ((size_t)intlen + 1 > cap) return 0;
        memcpy(out, in, (size_t)intlen);
        out[intlen] = 0;
        return 1;
    }
    int last = groups[ng - 1];
    size_t o = 0;
    int placed = 0, gi = 0, limit = groups[0];
    size_t sl = strlen(sep);
    for (int i = intlen - 1; i >= 0; i--) {
        if (placed == limit) {
            if (o + sl + 2 > cap) return 0;
            memcpy(out + o, sep, sl);
            o += sl;
            placed = 0;
            gi++;
            limit = gi < ng ? groups[gi] : last;
        }
        if (o + 2 > cap) return 0;
        out[o++] = in[i];
        placed++;
    }
    out[o] = 0;
    for (size_t a = 0, b = o ? o - 1 : 0; a < b; a++, b--) {
        char t = out[a];
        out[a] = out[b];
        out[b] = t;
    }
    return 1;
}

/* The culture's templates, written the way the CLR's NumberFormatInfo documents them: 'n' is the
 * number, '$' the currency symbol, '%' the percent symbol, '-' the culture's negative sign. */
static const char *const tmpl_neg_num[5] = { "(n)", "-n", "- n", "n-", "n -" };
static const char *const tmpl_pct_pos[4] = { "n %", "n%", "%n", "% n" };
static const char *const tmpl_pct_neg[12] = { "-n %", "-n%", "-%n", "%n-", "% -n", "-% n",
                                              "n-%", "n%-", "n %-", "-n %", "-% n", "% n-" };
static const char *const tmpl_cur_pos[4] = { "$n", "n$", "$ n", "n $" };
static const char *const tmpl_cur_neg[16] = {
    "($n)", "-$n", "$-n", "$n-", "(n$)", "-n$", "n-$", "n$-",
    "-n $", "-$ n", "n $-", "$ n-", "$ -n", "n- $", "($ n)", "(n $)"
};

static int fill_template(const wet_culture *c, const char *tmpl, const char *num, char *out,
                         size_t cap) {
    size_t o = 0;
    for (const char *t = tmpl; *t; t++) {
        const char *ins = NULL;
        char one[2] = { *t, 0 };
        if (*t == 'n') ins = num;
        else if (*t == '$') ins = c->cur;
        else if (*t == '%') ins = c->pct;
        else if (*t == '-') ins = c->negsign[0] ? c->negsign : "-";
        else ins = one;
        size_t l = strlen(ins);
        if (o + l + 1 > cap) return 0;
        memcpy(out + o, ins, l);
        o += l;
    }
    out[o] = 0;
    return 1;
}

/* The F digits of |value| arrive here as "1234.56" with '.' as the separator, and leave as the
 * culture's own answer: grouped, with its decimal separator, and wrapped in the sign or symbol
 * placement the culture names by index. */
static int fmt_culture(wet_ilvm *vm, wet_rt *rt, char deco, const char *num, int nl, int neg,
                       wet_ilv *out) {
    const wet_culture *c = &vm->cul;
    int dot = -1;
    for (int i = 0; i < nl; i++) if (num[i] == '.') { dot = i; break; }
    int il = dot < 0 ? nl : dot;
    const char *fr = dot < 0 ? "" : num + dot + 1;

    /* Wide enough for the widest number .NET prints: double.MaxValue under "P2" is 312 digits
     * plus a separator every three of them. */
    char grouped[1024];
    const int *gs = deco == 'C' ? c->curgroups : c->groups;
    int gn = deco == 'C' ? c->ncurgroups : c->ngroups;
    const char *sep = deco == 'C' ? c->curgrp : c->grp;
    if (!group_digits(num, il, gs, gn, sep, grouped, sizeof grouped)) {
        fail(vm, "a formatted number longer than this runtime's buffer");
        return 0;
    }
    char number[1024];
    /* A precision of 0 leaves no decimal separator at all -- "N0" of 1234.5 is "1,235", not
     * "1,235.". */
    {
        const char *dsep = deco == 'C' ? c->curdec : c->dec;
        int w = *fr ? snprintf(number, sizeof number, "%s%s%s", grouped, dsep, fr)
                    : snprintf(number, sizeof number, "%s", grouped);
        if (w < 0 || w >= (int)sizeof number) {
            fail(vm, "a formatted number longer than this runtime's buffer");
            return 0;
        }
    }
    char body[768];
    int ok;
    if (deco == 'N')
        ok = neg ? fill_template(c, tmpl_neg_num[c->negpat >= 0 && c->negpat < 5 ? c->negpat : 1],
                                 number, body, sizeof body)
                 : (snprintf(body, sizeof body, "%s", number), 1);
    else if (deco == 'P')
        ok = neg ? fill_template(c, tmpl_pct_neg[c->pnegpat >= 0 && c->pnegpat < 12 ? c->pnegpat : 1],
                                 number, body, sizeof body)
                 : fill_template(c, tmpl_pct_pos[c->ppospat >= 0 && c->ppospat < 4 ? c->ppospat : 1],
                                 number, body, sizeof body);
    else
        ok = neg ? fill_template(c, tmpl_cur_neg[c->cnegpat >= 0 && c->cnegpat < 16 ? c->cnegpat : 0],
                                 number, body, sizeof body)
                 : fill_template(c, tmpl_cur_pos[c->cpospat >= 0 && c->cpospat < 4 ? c->cpospat : 0],
                                 number, body, sizeof body);
    if (!ok) { fail(vm, "a formatted number longer than this runtime's buffer"); return 0; }
    int64_t u[768];
    int bl = (int)strlen(body);
    for (int i = 0; i < bl; i++) u[i] = (unsigned char)body[i];
    *out = mk_str(vm, rt, u, bl);
    return 1;
}

/* The decimal digits of |d| to 30 significant digits, and its decimal exponent. */
/* The digits a width KEEPS: .NET's Formatter builds its digit string with
 * DoubleToNumber(value, 15) and SingleToNumber(value, 7) -- fifteen (or seven) significant
 * digits, rounded -- and only THEN applies F/E/G rounding. Reading the binary value's own
 * expansion instead made `(1.005).ToString("F2")` "1.00": the double IS 1.00499999999999989,
 * so rounding it at the third digit goes down, while .NET rounds the 15-digit spelling
 * "1.00500000000000" and gets "1.01". 2.675 -> "2.68" and (1.0/3).ToString("F20") ->
 * "0.33333333333333300000" are the same fact. */
static void dbl_digits(double d, int sig, char *dig, int *nd, int *e10) {
    char t[64];
    /* fabs, not `d < 0 ? -d : d`: NEGATIVE ZERO is not less than zero, so the ternary handed the
     * sign straight to printf and the digit string became "-000...", which is where "-..0" came
     * from for `(-0.0).ToString("F2")`. */
    double ad = (d < 0) ? -d : d;
    if (ad == 0) ad = 0;                      /* negative zero is not less than zero */
    snprintf(t, sizeof t, "%.*e", sig - 1, ad);
    int k = 0;
    dig[k++] = t[0];
    for (int i = 2; t[i] && t[i] != 'e' && k < 48; i++) dig[k++] = t[i];
    dig[k] = 0;
    *nd = k;
    const char *e = strchr(t, 'e');
    *e10 = e ? atoi(e + 1) : 0;
}

/* Round a digit string to `sig` significant digits, half away from zero. */
static void round_sig(char *dig, int *nd, int *e10, int sig) {
    if (sig >= *nd) return;
    if (sig <= 0) {
        /* Nothing significant survives: the value either rounds to zero or carries into the place
         * just ABOVE the rounding position, which is 10^(e10 - sig + 1). Leaving the exponent
         * alone here made "F3" of 0.0005 print "1.000" -- one unit where a thousandth belongs. */
        int up = (sig == 0 && dig[0] >= '5');
        dig[0] = up ? '1' : '0';
        *nd = 1;
        if (up) *e10 = *e10 - sig + 1;
        return;
    }
    int carry = (dig[sig] >= '5');
    int i = sig - 1;
    while (carry && i >= 0) {
        if (dig[i] == '9') { dig[i] = '0'; i--; }
        else { dig[i]++; carry = 0; }
    }
    if (carry) {                            /* 999... rounded up to 1000... */
        for (int k = sig; k > 0; k--) dig[k] = dig[k - 1];
        dig[0] = '1';
        (*e10)++;
        sig++;
    }
    dig[sig] = 0;
    *nd = sig;
}

/* A CUSTOM numeric format string -- "0.00", "#,##0.0", "00.0", "0" -- is a picture of the number:
 * `0` is a place a digit must appear, `#` a place it may, `.` marks the fraction, a ',' between
 * integer places turns grouping on, and everything outside those is literal. It is not a
 * precision and it is not a standard specifier, which is why "F2" and "0.00" are different code
 * paths that must still round the same way: the 15-digit spelling, half away from zero. */
static int fmt_custom(wet_ilvm *vm, wet_rt *rt, wet_ilv v, const char *spec, int flt, wet_ilv *out) {
    if (!vm->cul.got) wet_culture_from_host(&vm->cul);
    const char *p = spec;
    char pre[64], suf[64];
    int npre = 0, nsuf = 0;
    while (*p && *p != '0' && *p != '#') { if (npre < 63) pre[npre++] = *p; p++; }
    int intzeros = 0, inthash = 0, fraczeros = 0, frachash = 0;
    int grouping = 0, gsize = 0, after_comma = 0, seen_point = 0, pct = 0;
    while (*p == '0' || *p == '#' || *p == ',' || *p == '.' || *p == '%') {
        char c = *p++;
        if (c == '%') { pct++; continue; }
        if (c == ',') {
            if (!seen_point) { grouping = 1; gsize = 0; after_comma = 1; }
            continue;
        }
        if (c == '.') { seen_point = 1; continue; }
        if (!seen_point) {
            if (c == '0') intzeros++; else inthash++;
            if (after_comma) gsize++;
        } else {
            if (c == '0') fraczeros++; else frachash++;
        }
    }
    while (*p) { if (nsuf < 63) suf[nsuf++] = *p; p++; }
    if (!grouping) gsize = 0;
    if (grouping && gsize == 0) gsize = 3;
    int p_dec = fraczeros + frachash;

    /* The digits, from the value: an integer supplies its own exactly, a double the 15 (or 7)
     * that .NET's conversion keeps. */
    char dig[64];
    int nd = 0, e10 = 0, neg = 0;
    if (v.kind == ILV_I4 || v.kind == ILV_I8) {
        int64_t x = as_i(&v);
        neg = x < 0;
        uint64_t m = neg ? (uint64_t)(-(x + 1)) + 1 : (uint64_t)x;
        char t[24];
        int k = 0;
        if (!m) t[k++] = '0';
        while (m) { t[k++] = (char)('0' + (int)(m % 10)); m /= 10; }
        for (int i = 0; i < k; i++) dig[i] = t[k - 1 - i];
        nd = k;
        e10 = k - 1;
    } else {
        double d = as_d(&v);
        neg = (d < 0);
        char t[64];
        double ad = neg ? -d : d;
        if (ad == 0) ad = 0;
        snprintf(t, sizeof t, "%.*e", (flt ? 7 : 15) - 1, ad);
        int k = 0;
        dig[k++] = t[0];
        for (int i = 2; t[i] && t[i] != 'e' && k < 48; i++) dig[k++] = t[i];
        nd = k;
        const char *e = strchr(t, 'e');
        e10 = e ? atoi(e + 1) : 0;
    }
    if (pct) e10 += 2;
    if (e10 + p_dec + 1 < nd) round_sig(dig, &nd, &e10, e10 + p_dec + 1);
    int whole = e10 + 1;                     /* digits before the point */
    if (whole < 0) whole = 0;
    char buf[512];
    int bl = 0;
    if (neg) buf[bl++] = '-';
    for (int i = 0; i < npre; i++) buf[bl++] = pre[i];
    int minint = intzeros;
    int digits_int = whole < nd ? whole : nd;
    if (digits_int < minint) digits_int = minint;
    int rr = digits_int - 1;                 /* position of the leading written digit */
    for (int pos = rr; pos >= 0; pos--) {
        int idx = e10 - pos;
        char c = (idx >= 0 && idx < nd) ? dig[idx] : '0';
        if (whole == 0 && pos == 0) c = '0';  /* "0.5" with "0.0" still writes its leading zero */
        buf[bl++] = c;
        int left = pos;
        if (gsize > 0 && left > 0 && left % gsize == 0) {
            const char *g = vm->cul.grp[0] ? vm->cul.grp : ",";
            for (int k = 0; g[k]; k++) buf[bl++] = g[k];
        }
    }
    if (p_dec > 0) {
        const char *dp = vm->cul.dec[0] ? vm->cul.dec : ".";
        for (int k = 0; dp[k]; k++) buf[bl++] = dp[k];
        int frac_start = bl;
        for (int pos = -1; pos >= -p_dec; pos--) {
            int idx = e10 - pos;
            buf[bl++] = (idx >= 0 && idx < nd) ? dig[idx] : '0';
        }
        /* a '#' in the fraction is optional: trailing zeros it covers are not written */
        int keep = bl;
        int opt_from = frac_start + fraczeros;
        while (keep > opt_from && buf[keep - 1] == '0') keep--;
        if (keep == frac_start && fraczeros == 0) {
            bl = frac_start;
            if (vm->cul.dec[0]) bl -= (int)strlen(vm->cul.dec);
        } else bl = keep;
    }
    for (int i = 0; i < nsuf; i++) buf[bl++] = suf[i];
    for (int i = 0; i < pct; i++) buf[bl++] = '%';
    buf[bl] = 0;
    int64_t u[512];
    for (int i = 0; i < bl; i++) u[i] = (unsigned char)buf[i];
    *out = mk_str(vm, rt, u, bl);
    return 1;
}

/* Format `v` (an integer or a double) with a standard numeric format specifier. */
static int num_format(wet_ilvm *vm, wet_rt *rt, const wet_ilv *vin, const char *spec, int flt,
                      wet_ilv *out) {
    wet_ilv v = *vin;
    /* `(42).ToString("X2")` compiles to ldloca + callvirt, so the receiver is a MANAGED POINTER to
     * the value, not a copy of it. Reading through it is what the instance method would do. */
    if (v.kind == ILV_ADDR) {
        wet_ilv *pc = cell_of(&v);
        if (!pc) { fail(vm, "a numeric format on an address that points at no cell"); return 0; }
        v = *pc;
    }
    wobj *bx = obj_of(&v);
    if (bx && bx->kind == WOBJ_BOX) v = bx->v[0];
    int isint = (v.kind == ILV_I4 || v.kind == ILV_I8);
    int isdbl = (v.kind == ILV_R8);
    if (isdbl) {
        double dx = (flt ? (double)(float)v.d : v.d);
        if (dx != dx || dx == 1.0 / 0.0 || dx == -1.0 / 0.0) {
            /* The specials are CULTURE data, and the two cultures disagree -- en-US writes U+221E,
             * InvariantCulture writes the word "Infinity". A specifier does not change that: NaN
             * and infinity print the same under F2, N2 and C. (The old buffer here was declared
             * with two elements and written at index 2 for NaN: an overflow on every NaN format.) */
            const char *sym = (dx != dx) ? (vm->cul.nansym[0] ? vm->cul.nansym : "NaN")
                            : (dx > 0 ? (vm->cul.posinf[0] ? vm->cul.posinf : "\xE2\x88\x9E")
                                      : (vm->cul.neginf[0] ? vm->cul.neginf : "-\xE2\x88\x9E"));
            int64_t u[24];
            int nu = u8_units(sym, u, 24);
            *out = mk_str(vm, rt, u, nu);
            return 1;
        }
    }
    if (!isint && !isdbl && bx && bx->kind == WOBJ_BOX && bx->pri) {
        /* a box remembers its primitive even when its value cell was never materialised */
        switch (bx->pri) {
        case PRI_I4: v.kind = ILV_I4; isint = 1; break;
        case PRI_I8: v.kind = ILV_I8; isint = 1; break;
        case PRI_R8: case PRI_R4: v.kind = ILV_R8; isdbl = 1; break;
        default: break;
        }
        if (isdbl) v.d = bx->v[0].d;
        if (isint) v.i = bx->v[0].i;
    }
    if (!isint && !isdbl) {
        fail(vm, "a numeric format specifier on a value that is not a number");
        return 0;
    }
    /* A picture of the number is not a standard specifier: a standard one STARTS with a letter
     * ("F2", "N0") and a picture does not ("0.00", "#,##0.0", "$#,##0"). Scanning anywhere in the
     * specifier for a placeholder read the 0 in "F0" as a picture. */
    if (spec[0] && !((spec[0] >= 'A' && spec[0] <= 'Z') || (spec[0] >= 'a' && spec[0] <= 'z')))
        return fmt_custom(vm, rt, v, spec, flt, out);
    char letter = spec[0];
    int prec = -1;
    if (spec[0] && spec[1]) {
        if (spec[1] < '0' || spec[1] > '9') {
            fail(vm, "a numeric format specifier this interpreter does not implement");
            return 0;
        }
        prec = atoi(spec + 1);
        if (prec > 99) prec = 99;
    }
    char L = (letter >= 'a' && letter <= 'z') ? (char)(letter - 32) : letter;
    /* "x" is "X" with LOWERCASE digits, and nothing else about it changes: `255.ToString("x4")` is
     * "00ff", not "00FF". Folding the case above alone made the two specifiers identical, which is a
     * wrong value with no refusal. */
    int lowhex = (letter == 'x');
    /* 512 was not enough for the widest thing .NET will print: `double.MaxValue.ToString("P2")`
     * is three hundred and twelve digits with group separators between them and a percent sign. */
    char buf[1024];
    int bl = 0;
    /* N, P and C are the culture's formats. The host supplies the culture from the OS locale --
     * the same calls the CLR reads -- so these are answered from the same source rather than
     * guessed. With no culture at all they still refuse: an invariant answer would be right for
     * an invariant process and wrong for the en-US one the differential gate compares against. */
    char deco = 0;
    int pct = 0;
    if (L == 'N' || L == 'P' || L == 'C') {
        if (!vm->cul.got) wet_culture_from_host(&vm->cul);
        if (!vm->cul.got) {
            fail(vm, "String.Format: a culture-dependent format on a runtime with no host locale");
            return 0;
        }
        deco = L;
        if (L == 'P') {
            /* P scales the DIGITS, not the value. .NET's FormatPercent adds two to the decimal
             * scale and formats as F, which is why 0.257 prints "25.70%" and why
             * double.MaxValue still prints all three hundred digits: multiplying the double by
             * 100 overflows to infinity and left the buffer holding an "i.f0". */
            pct = 1;
            isint = 0;
            isdbl = 1;
        }
        if (prec < 0) prec = (L == 'C') ? vm->cul.curdigits : 2;
        L = 'F';
        letter = 'F';
    }
    if (L == 'D' || L == 'X') {
        if (!isint) {
            fail(vm, "the D and X formats are for integers, and this value is not one");
            return 0;
        }
        int64_t x = as_i(&v);
        /* X is a BIT pattern: (-1L).ToString("X") is "FFFFFFFFFFFFFFFF" and (-1).ToString("X")
         * is "FFFFFFFF", so a 64-bit value is read unsigned at its own width and never signed. */
        int is64 = (v.kind == ILV_I8);
        int neg = (L == 'D') && (x < 0);
        uint64_t mag = (L == 'X') ? (is64 ? (uint64_t)x : (uint64_t)(x & 0xFFFFFFFF))
                                  : (neg ? (uint64_t)(-(x + 1)) + 1 : (uint64_t)x);
        if (L == 'D') {
            char d[32];
            int dl = 0;
            if (mag == 0) d[dl++] = '0';
            while (mag) { d[dl++] = (char)('0' + (int)(mag % 10)); mag /= 10; }
            int width = prec > 0 ? prec : dl;
            if (neg) buf[bl++] = '-';
            for (int k = width - 1; k >= 0; k--) buf[bl++] = (k < dl) ? d[k] : '0';
        } else {
            char d[32];
            int dl = 0;
            while (mag) {
                int r = (int)(mag & 0xF);
                d[dl++] = (char)(r < 10 ? '0' + r : (lowhex ? 'a' : 'A') + r - 10);
                mag >>= 4;
            }
            if (!dl) d[dl++] = '0';
            int width = prec > 0 ? prec : dl;
            for (int k = width - 1; k >= 0; k--) buf[bl++] = (k < dl) ? d[k] : '0';
        }
        buf[bl] = 0;
        goto emit;
    }
    /* F, E, G need a double. An integer converts exactly below 2^53. */
    double d;
    if (isdbl) d = as_d(&v);
    else {
        int64_t x = as_i(&v);
        if (x > 9007199254740992LL || x < -9007199254740992LL) {
            fail(vm, "the F, E and G formats on an integer this large would lose its digits");
            return 0;
        }
        d = (double)x;
    }
    if (d != d) { const int64_t u[3] = { 'N', 'a', 'N' }; *out = mk_str(vm, rt, u, 3); return 1; }
    int neg = (d < 0);
    char dig[64];
    int nd = 0, e10 = 0;
    /* G asks for as many digits as it will print, up to 17 (or 9 for a Single); every other
     * format is built from the 15 (or 7) digits .NET's own conversion keeps. */
    /* G builds its digits at the FULL width (17 for a double, 9 for a Single) and then rounds to
     * the requested precision -- measured: `(1.0/7).ToString("G16")` is "0.1428571428571429",
     * which is the 17-digit "0.14285714285714285" rounded once at the sixteenth place, and not
     * the sixteen-digit rounding "...428" that a 16-digit conversion produces. */
    int gsig = (L == 'G') ? (flt ? 9 : 17) : (flt ? 7 : 15);
    dbl_digits(d, gsig, dig, &nd, &e10);
    if (pct) e10 += 2;
    if (L == 'F') {
        int p = prec < 0 ? 2 : prec;
        int sig = e10 + p + 1;                      /* keep every digit down to 10^-p */
        if (sig < 60) round_sig(dig, &nd, &e10, sig);
        /* Rebuild from the exponent down to 10^-p, filling missing digits with zeros. */
        int start = e10;
        if (start < 0) { buf[bl++] = '0'; }
        else for (int pos = start; pos >= 0; pos--) {
            int idx = e10 - pos;
            buf[bl++] = (idx >= 0 && idx < nd) ? dig[idx] : '0';
        }
        if (p > 0) {
            buf[bl++] = '.';
            for (int pos = -1; pos >= -p; pos--) {
                int idx = e10 - pos;
                buf[bl++] = (idx >= 0 && idx < nd) ? dig[idx] : '0';
            }
        }
        buf[bl] = 0;
        if (deco) {
            if (!fmt_culture(vm, rt, deco, buf, bl, neg, out)) return 0;
            return 1;
        }
        /* A value that rounds away entirely still keeps its minus sign in .NET only when it is
         * not zero afterwards, so "-0.00" cannot appear from a negative input that rounds to 0. */
        goto sign;
    }
    if (L == 'E') {
        int p = prec < 0 ? 6 : prec;
        round_sig(dig, &nd, &e10, p + 1);
        buf[bl++] = dig[0];
        if (p > 0) {
            buf[bl++] = '.';
            for (int k = 1; k <= p; k++) buf[bl++] = (k < nd) ? dig[k] : '0';
        }
        int ex = e10;
        /* The exponent letter follows the SPECIFIER's case: "E3" gives "1.000E-007" and "e3"
         * gives "1.000e-007", measured -- the letter is not a constant. */
        bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%c%c%03d",
                       (spec[0] >= 'a' && spec[0] <= 'z') ? 'e' : 'E', ex < 0 ? '-' : '+',
                       ex < 0 ? -ex : ex);
        buf[bl] = 0;
        goto sign;
    }
    if (L == 'G') {
        /* "G0" is not a precision of zero: it asks for the DEFAULT, which is 15 significant
         * digits for a double and 7 for a Single. Reading it as 1 printed "1E+03" for 1234.5678. */
        int p = prec < 0 ? (flt ? 7 : 15) : prec;
        if (p < 1) p = flt ? 7 : 15;
        round_sig(dig, &nd, &e10, p);
        if (e10 < -4 || e10 >= p) {
            int last = nd - 1;
            while (last > 0 && dig[last] == '0') last--;
            buf[bl++] = dig[0];
            if (last > 0) {
                buf[bl++] = '.';
                for (int k = 1; k <= last; k++) buf[bl++] = dig[k];
            }
            int ex = e10;
            bl += snprintf(buf + bl, sizeof buf - (size_t)bl, "%c%c%02d",
                           (spec[0] >= 'a' && spec[0] <= 'z') ? 'e' : 'E', ex < 0 ? '-' : '+',
                           ex < 0 ? -ex : ex);
            buf[bl] = 0;
        } else {
            int decimals = p - 1 - e10;
            if (decimals < 0) decimals = 0;
            int start = e10;
            if (start < 0) { buf[bl++] = '0'; }
            else for (int pos = start; pos >= 0; pos--) {
                int idx = e10 - pos;
                buf[bl++] = (idx >= 0 && idx < nd) ? dig[idx] : '0';
            }
            if (decimals > 0) {
                int end = nd - 1;
                while (end > e10 && dig[end] == '0') end--;
                int noted = 0;
                for (int pos = -1; pos >= -decimals; pos--) {
                    int idx = e10 - pos;
                    char c = (idx >= 0 && idx < nd) ? dig[idx] : '0';
                    if (!noted) { buf[bl++] = '.'; noted = 1; }
                    buf[bl++] = c;
                }
                /* strip trailing zeros the rounding produced */
                while (bl > 0 && buf[bl - 1] == '0' && noted) {
                    bl--;
                    if (bl > 0 && buf[bl - 1] == '.') { bl--; break; }
                }
                (void)end;
            }
            buf[bl] = 0;
        }
        goto sign;
    }
    if (L == 'R') {
        /* "R" is TWO candidates, not a search: the type's G format (15 digits for a double, 7 for
         * a Single), and if that spelling does not read back as the same value, the full form (17
         * and 9). Measured, not assumed: `(1.0/3).ToString("R")` is "0.33333333333333331" -- 17
         * digits -- even though a 16-digit spelling also round-trips here, because the CLR never
         * tries 16; and `1.5f` is "1.5" while `3.14159265f` is "3.14159274". */
        if (flt) {
            float x = (float)(isdbl ? as_d(&v) : (double)as_i(&v));
            char one[64];
            snprintf(one, sizeof one, "%.7G", (double)x);
            float back = strtof(one, NULL);
            if (!(back == x || (x != x && back != back)))
                snprintf(one, sizeof one, "%.9G", (double)x);
            if (x == 0) snprintf(one, sizeof one, "0");
            snprintf(buf, sizeof buf, "%s", one);
        } else {
            double x = isdbl ? as_d(&v) : (double)as_i(&v);
            char one[64];
            snprintf(one, sizeof one, "%.15G", x);
            double back = strtod(one, NULL);
            if (!(back == x || (x != x && back != back)))
                snprintf(one, sizeof one, "%.17G", x);
            /* .NET prints NEGATIVE ZERO as "0" (measured for both widths), even though the value
             * keeps its sign bit for arithmetic. */
            if (x == 0) snprintf(one, sizeof one, "0");
            snprintf(buf, sizeof buf, "%s", one);
        }
        bl = (int)strlen(buf);
        goto sign;
    }
    fail(vm, "a numeric format specifier this interpreter does not implement");
    return 0;
sign:
    /* A branch that formats a SIGNED value itself ("R" hands the number to %G, which writes its
     * own minus) must not get a second one: "-2.25" printed as "--2.25" for exactly that reason. */
    if (neg && buf[0] != '-' && !(bl > 0 && buf[0] == '0' && strspn(buf, "0.") == (size_t)bl)) {
        memmove(buf + 1, buf, (size_t)bl + 1);
        buf[0] = '-';
        bl++;
    }
emit:
    {
        int64_t u[512];
        for (int i = 0; i < bl; i++) u[i] = (unsigned char)buf[i];
        *out = mk_str(vm, rt, u, bl);
    }
    return 1;
}

/* Int32.Parse / Double.Parse: mscorlib's own IL asks NumberFormatInfo.CurrentInfo, which reads
 * Thread.CurrentThread.CurrentCulture -- a culture object this runtime has none of. The PARSE
 * rules that matter are NumberStyles.Integer (leading/trailing white, a leading sign, digits) for
 * the integers and NumberStyles.Float for a double (also a decimal point and an exponent). The one
 * piece refused is the group separator: `AllowThousands` means `,` in en-US and `.` in de-DE, so a
 * string that contains one cannot be parsed without a culture, and is refused by name instead of
 * assumed to be en-US. */
static int trim_span(const char *s, int len, int *b, int *e) {
    int i = 0, j = len;
    while (i < j && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\v' || s[i] == '\f' ||
                     s[i] == '\r')) i++;
    while (j > i && (s[j - 1] == ' ' || s[j - 1] == '\t' || s[j - 1] == '\n' || s[j - 1] == '\v' ||
                     s[j - 1] == '\f' || s[j - 1] == '\r')) j--;
    *b = i;
    *e = j;
    return j > i;
}

/* 1 = parsed, 0 = not a number (FormatException), 2 = out of range (OverflowException). */
static int parse_int64(const char *s, int len, int64_t *out) {
    int b, e;
    if (!trim_span(s, len, &b, &e)) return 0;
    int neg = 0, i = b;
    if (s[i] == '+' || s[i] == '-') { neg = (s[i] == '-'); i++; }
    if (i >= e) return 0;
    int64_t acc = 0;
    int over = 0;
    for (; i < e; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        int d = s[i] - '0';
        if (acc > (INT64_MAX - d) / 10) { over = 1; break; }
        acc = acc * 10 + d;
    }
    if (over) return 2;
    if (neg) {
        if (acc > 0 && acc - 1 > INT64_MAX) return 2;
        *out = -acc;
    } else *out = acc;
    return 1;
}

static int parse_dbl(const char *s, int len, double *out) {
    int b, e;
    if (!trim_span(s, len, &b, &e)) return 0;
    for (int i = b; i < e; i++)
        if (s[i] == ',') {
            return 3;                                  /* a group separator: culture, refused */
        }
    char tmp[128];
    int n = e - b;
    if (n <= 0 || n > (int)sizeof tmp - 1) return 0;
    memcpy(tmp, s + b, (size_t)n);
    tmp[n] = 0;
    /* MEASURED, not assumed: `double.Parse("Infinity")` throws FormatException in .NET Framework
     * -- only "NaN" is a symbolic token, and it is matched case-insensitively, which is why
     * strtod's own inf/nan spellings are NOT accepted here. A literal that overflows the type is
     * an OverflowException, not an infinity, so an infinite strtod result is reported as code 2. */
    if (!strcasecmp(tmp, "NaN")) { *out = 0.0 / 0.0; return 1; }
    /* strtod also accepts "inf", "infinity" and C99 hex floats, none of which .NET's parser
     * accepts -- so the grammar is checked before it is asked: a float literal has digits, at
     * most one point, an optional exponent and at most one sign. */
    for (int i = 0; i < n; i++) {
        char c = tmp[i];
        if ((c >= '0' && c <= '9') || c == '.' || c == '+' || c == '-') continue;
        if ((c == 'e' || c == 'E') && i > 0 && i + 1 < n) continue;
        return 0;
    }
    char *end = NULL;
    double d = strtod(tmp, &end);
    if (!end || end != tmp + n) return 0;
    if (d == 1.0 / 0.0 || d == -1.0 / 0.0) return 2;      /* a finite literal that overflowed */
    *out = d;
    return 1;
}

/* The string an intrinsic was handed, as ASCII, or NULL when it is not a string. */
static int parse_arg_str(wet_ilvm *vm, const wet_ilv *v, char *tmp, size_t cap, int *len) {
    const wobj *so = obj_of(v);
    if (!so || so->kind != WOBJ_STR) return 0;
    int n = so->n;
    if (n < 0) n = 0;
    if ((size_t)n > cap - 1) n = (int)cap - 1;
    for (int i = 0; i < n; i++) tmp[i] = (char)(so->v[i].i & 0x7F);
    tmp[n] = 0;
    *len = n;
    return 1;
}

static int i_i32_parse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    char tmp[512];
    int len = 0;
    if (n < 1) { fail(vm, "Int32.Parse without a string"); return 0; }
    if (!parse_arg_str(vm, &a[0], tmp, sizeof tmp, &len)) {
        if (!obj_of(&a[0]) && as_i(&a[0]) == 0) return intrin_raise(vm, rt, "System.ArgumentNullException");
        fail(vm, "Int32.Parse of a value that is not a string");
        return 0;
    }
    int64_t x = 0;
    switch (parse_int64(tmp, len, &x)) {
    case 3: fail(vm, "Int32.Parse of a string with a group separator: which character is the "
                     "separator is the culture's, and this runtime has none"); return 0;
    case 2: return intrin_raise(vm, rt, "System.OverflowException");
    case 0: return intrin_raise(vm, rt, "System.FormatException");
    default: break;
    }
    if (x > INT32_MAX || x < INT32_MIN) return intrin_raise(vm, rt, "System.OverflowException");
    out->kind = ILV_I4;
    out->i = x;
    out->d = 0;
    return 1;
}

/* NumberStyles is a flags enum and this runtime has exactly one culture, so a style either says
 * something the invariant culture can answer or it says something only a culture can:
 *   AllowLeadingWhite 0x1  AllowTrailingWhite 0x2  AllowLeadingSign 0x4  AllowTrailingSign 0x8
 *   AllowParentheses 0x10  AllowDecimalPoint 0x20 AllowThousands 0x40    AllowExponent 0x80
 *   AllowCurrencySymbol 0x100  AllowHexSpecifier 0x200
 * Integer = 0x7, HexNumber = 0x203. The four culture-shaped ones (thousands, decimal point,
 * exponent, currency) are REFUSED BY NAME rather than answered with the invariant guess: the
 * separator, the decimal character and the symbol belong to the culture, and this runtime has none
 * other than the invariant one, which is not what the caller asked for. */
#define NS_WHITE_L 0x1
#define NS_WHITE_T 0x2
#define NS_SIGN_L 0x4
#define NS_SIGN_T 0x8
#define NS_PAREN 0x10
#define NS_POINT 0x20
#define NS_THOUS 0x40
#define NS_EXP 0x80
#define NS_CUR 0x100
#define NS_HEX 0x200

/* The integer parse under a NumberStyles mask, with the rules MEASURED against the CLR rather
 * than assumed. What the CLR actually does, and what this does:
 *   - group separators are NOT position-checked: "12,34" is 1234 and "1234," is 1234. One
 *     BEFORE the first digit is a format error (",123").
 *   - a decimal point is allowed, but every fractional digit must be ZERO: "12.00" is 12 while
 *     "12.5" and ".5" are OVERFLOW errors, not format errors.
 *   - an exponent is applied by scaling and overflows like any other value: "1e+2" is 100,
 *     "1e10" overflows an Int32, "1e-3" overflows too (a negative exponent cannot stay whole).
 * Flags that are not allowed make their character a format error, which is why "1,234.00" under
 * NumberStyles.Float (no AllowThousands) is a format error and under Number is not.
 * Returns 1 with *mag/*neg set, or 0 with *why = 0 format, 2 overflow, 3 culture-shaped. */
static int parse_style_num(const char *t, int len, int style, int radix, uint64_t *mag,
                           int *neg, int *why) {
    *why = 0;
    *neg = 0;
    /* AllowCurrencySymbol names the currency symbol OF THE AMBIENT CULTURE, and this was measured:
     * `int.Parse("¤1,234", NumberStyles.Currency)` throws FormatException on this machine because
     * the machine's culture wants "$", while the invariant symbol is only what InvariantInfo says.
     * This runtime has one culture and no ambient symbol to look for, so a currency-shaped parse is
     * answered only for the parts that need no symbol -- white, sign and PARENTHESES, which is what
     * `(1,234)` under NumberStyles.Currency asks for. A symbol in the text is a format error here
     * (and would be accepted by a CLR whose culture is not invariant): a named divergence, not a
     * silent guess. */
    int cur_ok = (style & NS_CUR) != 0;
    int i = 0, j = len;
#define PS_WHITE(c) ((c) == ' ' || (c) == '\t' || (c) == '\r' || (c) == '\n')
    if (style & NS_WHITE_L)
        while (i < j && PS_WHITE(t[i])) i++;
    if (style & NS_WHITE_L)
        while (i < j && PS_WHITE(t[i])) i++;
    if ((style & NS_PAREN || cur_ok) && i < j && t[i] == '(') {
        int close = j;
        while (close > i && PS_WHITE(t[close - 1])) close--;
        if (close > i + 1 && t[close - 1] == ')') { *neg = 1; i++; j = close - 1; }
    }
    if (style & NS_SIGN_L && i < j && (t[i] == '-' || t[i] == '+')) { *neg = t[i] == '-'; i++; }
    uint64_t acc = 0;
    long exp10 = 0;
    int neg_exp = 0;
    int seen_digit = 0, seen_point = 0, seen_exp = 0, exp_digits = 0;
    for (; i < j; i++) {
        int c = (unsigned char)t[i];
        if (c >= '0' && c <= '9') {
            int d = c - '0';
            if (d >= radix) { *why = 0; return 0; }
            if (seen_point && !seen_exp) {
                /* The fraction is not part of the integer: "12.00" is 12, and any NONZERO
                 * fractional digit makes the value non-integral, which the CLR reports as an
                 * overflow rather than a format error. */
                if (d != 0) { *why = 2; return 0; }
                seen_digit = 1;
                continue;
            }
            if (seen_exp) {
                exp10 = exp10 * 10 + d;
                exp_digits++;
                if (exp10 > 40) { *why = 2; return 0; }
            } else {
                uint64_t before = acc;
                acc = acc * (unsigned)radix + (unsigned)d;
                if (acc < before) { *why = 2; return 0; }
            }
            seen_digit = 1;
            continue;
        }
        if (c >= 'a' && c <= 'f' && radix == 16) {
            int d = c - 'a' + 10;
            if (d >= radix) { *why = 0; return 0; }
            acc = acc * 16u + (unsigned)d;
            seen_digit = 1;
            continue;
        }
        if (c >= 'A' && c <= 'F' && radix == 16) {
            int d = c - 'A' + 10;
            if (d >= radix) { *why = 0; return 0; }
            acc = acc * 16u + (unsigned)d;
            seen_digit = 1;
            continue;
        }
        if (c == ',' && (style & NS_THOUS)) {
            if (!seen_digit) { *why = 0; return 0; }        /* ",123" is a format error */
            continue;                                       /* position is not checked */
        }
        if (c == '.' && (style & NS_POINT) && !seen_point && !seen_exp) {
            /* A LEADING point is allowed -- ".5" parses as 0.5 and only then turns out not to be
             * whole, which the CLR reports as an overflow. A point with no digits anywhere is a
             * format error, and that is caught by the seen_digit check at the end. */
            seen_point = 1;
            continue;
        }
        if ((c == 'e' || c == 'E') && (style & NS_EXP) && !seen_exp && seen_digit) {
            seen_exp = 1;
            if (i + 1 < j && (t[i + 1] == '+' || t[i + 1] == '-')) {
                neg_exp = t[i + 1] == '-';
                i++;
            }
            continue;
        }
        if (PS_WHITE(c) && (style & NS_WHITE_T)) {
            /* trailing white is only trailing: everything after it must be white too, or an
             * optional currency symbol and then white ("12 x" is a format error, not 12) */
            for (int k = i; k < j; k++) {
                if (!PS_WHITE((unsigned char)t[k])) { *why = 0; return 0; }
            }
            break;
        }
        *why = 0;
        return 0;
    }
    if (!seen_digit) { *why = 0; return 0; }
    if (seen_exp && !exp_digits) { *why = 0; return 0; }      /* "1e" is a format error */
    if (seen_exp && neg_exp && exp10 != 0) { *why = 2; return 0; }   /* cannot stay whole */
    if (seen_exp && !neg_exp)
        for (long e = 0; e < exp10; e++) {
            if (acc > UINT64_MAX / 10) { *why = 2; return 0; }
            acc *= 10;
        }
    *mag = acc;
    return 1;
#undef PS_WHITE
}

static int i_i32_parse_style(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    char tmp[512];
    int len = 0;
    if (n < 2) { fail(vm, "Int32.Parse without its style"); return 0; }
    if (!parse_arg_str(vm, &a[0], tmp, sizeof tmp, &len)) {
        if (!obj_of(&a[0]) && as_i(&a[0]) == 0) { out->kind = ILV_VOID; return intrin_raise(vm, rt, "System.ArgumentNullException"); }
        fail(vm, "Int32.Parse of a value that is not a string");
        return 0;
    }
    int style = (int)as_i(&a[1]);
    int hex = (style & NS_HEX) != 0;
    uint64_t mag = 0;
    int neg = 0, why = 0;
    if (!parse_style_num(tmp, len, style, hex ? 16 : 10, &mag, &neg, &why)) {
        if (why == 3) {
            fail(vm, "Int32.Parse with NumberStyles.AllowThousands/AllowDecimalPoint/AllowExponent/"
                     "AllowCurrencySymbol: those are the culture's characters, and this runtime "
                     "has only the invariant culture");
            return 0;
        }
        out->kind = ILV_VOID;
        if (why == 2) return intrin_raise(vm, rt, "System.OverflowException");
        return intrin_raise(vm, rt, "System.FormatException");
    }
    int64_t x;
    if (hex) {
        /* HexNumber reads the digits as UNSIGNED, so "ffffffff" is -1 and not an overflow */
        if (mag > 0xFFFFFFFFu) { out->kind = ILV_VOID; return intrin_raise(vm, rt, "System.OverflowException"); }
        x = (int64_t)(int32_t)(uint32_t)mag;
    } else {
        x = neg ? -(int64_t)mag : (int64_t)mag;
        if (x > INT32_MAX || x < INT32_MIN) { out->kind = ILV_VOID; return intrin_raise(vm, rt, "System.OverflowException"); }
    }
    out->kind = ILV_I4;
    out->i = x;
    out->d = 0;
    return 1;
}

static int i_i64_parse_style(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    char tmp[512];
    int len = 0;
    if (n < 2) { fail(vm, "Int64.Parse without its style"); return 0; }
    if (!parse_arg_str(vm, &a[0], tmp, sizeof tmp, &len)) {
        if (!obj_of(&a[0]) && as_i(&a[0]) == 0) { out->kind = ILV_VOID; return intrin_raise(vm, rt, "System.ArgumentNullException"); }
        fail(vm, "Int64.Parse of a value that is not a string");
        return 0;
    }
    int style = (int)as_i(&a[1]);
    int hex = (style & NS_HEX) != 0;
    uint64_t mag = 0;
    int neg = 0, why = 0;
    if (!parse_style_num(tmp, len, style, hex ? 16 : 10, &mag, &neg, &why)) {
        if (why == 3) {
            fail(vm, "Int64.Parse with a culture-shaped NumberStyles flag (thousands, decimal "
                     "point, exponent or currency): this runtime has only the invariant culture");
            return 0;
        }
        out->kind = ILV_VOID;
        if (why == 2) return intrin_raise(vm, rt, "System.OverflowException");
        return intrin_raise(vm, rt, "System.FormatException");
    }
    int64_t x = hex ? (int64_t)mag : (neg ? -(int64_t)mag : (int64_t)mag);
    if (!hex && neg && mag > (uint64_t)INT64_MAX + 1) { out->kind = ILV_VOID; return intrin_raise(vm, rt, "System.OverflowException"); }
    out->kind = ILV_I8;
    out->i = x;
    out->d = 0;
    return 1;
}

static int i_i64_parse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    char tmp[512];
    int len = 0;
    if (n < 1) { fail(vm, "Int64.Parse without a string"); return 0; }
    if (!parse_arg_str(vm, &a[0], tmp, sizeof tmp, &len)) {
        if (!obj_of(&a[0]) && as_i(&a[0]) == 0) return intrin_raise(vm, rt, "System.ArgumentNullException");
        fail(vm, "Int64.Parse of a value that is not a string");
        return 0;
    }
    int64_t x = 0;
    switch (parse_int64(tmp, len, &x)) {
    case 2: return intrin_raise(vm, rt, "System.OverflowException");
    case 0: return intrin_raise(vm, rt, "System.FormatException");
    default: break;
    }
    out->kind = ILV_I8;
    out->i = x;
    out->d = 0;
    return 1;
}

/* ---- Double.Parse with styles ---------------------------------------------------------
 * The grammar is not "whatever strtod takes": MEASURED against the CLR, `double.Parse("Infinity")`
 * and `double.Parse("inf")` are FormatExceptions (only the culture's NaNSymbol, "NaN", is a
 * symbolic token -- and it is matched CASE-SENSITIVELY: "nan" and "NAN" both fail), a literal that
 * overflows the type is an OverflowException rather than an infinity, and NumberStyles.HexNumber is
 * an ArgumentException because hex is an INTEGRAL style. Everything below is one of those facts. */
static int units_eq_u8(const wobj *so, int at, int end, const char *u8, int *used) {
    int64_t u[24];
    int nu = u8_units(u8, u, 24);
    if (!nu || at + nu > end) return 0;
    for (int k = 0; k < nu; k++)
        if (so->v[at + k].i != u[k]) return 0;
    if (used) *used = nu;
    return 1;
}

static int u_iswhite(int64_t c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

/* 0 = FormatException, 1 = ok, 2 = overflow, 3 = ArgumentException (hex style). */
static int parse_dbl_style(wet_ilvm *vm, const wobj *so, unsigned styles, double *out) {
    wet_culture *c = &vm->cul;
    int n = so->n;
    if (n < 0) n = 0;
    if (styles & 0x200u) return 3;
    int i = 0, e = n, L2 = 0;
    if (styles & 1u) while (i < n && u_iswhite(so->v[i].i)) i++;
    if (styles & 2u) while (e > i && u_iswhite(so->v[e - 1].i)) e--;
    if (i >= e) return 0;
    /* the special values are symbolic regardless of the style flags (measured with None) */
    if (units_eq_u8(so, i, e, c->nansym[0] ? c->nansym : "NaN", &L2) && i + L2 == e) {
        *out = 0.0 / 0.0;
        return 1;
    }
    int neg = 0, curseen = 0;
    const char *cur = c->cur[0] ? c->cur : "$";
    if ((styles & 0x100u) && units_eq_u8(so, i, e, cur, &L2)) {
        i += L2;
        curseen = 1;
        while (i < e && u_iswhite(so->v[i].i)) i++;
    }
    if ((styles & 0x10u) && i < e && so->v[i].i == '(') {
        neg = 1;
        i++;
        while (i < e && u_iswhite(so->v[i].i)) i++;
    }
    if ((styles & 4u) && i < e && (so->v[i].i == '-' || so->v[i].i == '+')) {
        if (so->v[i].i == '-') neg ^= 1;
        i++;
        while (i < e && u_iswhite(so->v[i].i)) i++;
    }
    if ((styles & 0x100u) && !curseen && units_eq_u8(so, i, e, cur, &L2)) {
        i += L2;
        curseen = 1;
        while (i < e && u_iswhite(so->v[i].i)) i++;
    }
    char lit[128];
    int L = 0, ndig = 0, afterpoint = 0, seenexp = 0;
    while (i < e) {
        int64_t ch = so->v[i].i;
        if (ch >= '0' && ch <= '9') {
            if (L < (int)sizeof lit - 2) lit[L++] = (char)ch;
            ndig++;
            i++;
            continue;
        }
        if ((styles & 0x20u) && !afterpoint && !seenexp &&
            units_eq_u8(so, i, e, c->dec[0] ? c->dec : ".", &L2)) {
            lit[L++] = '.';
            afterpoint = 1;
            i += L2;
            continue;
        }
        if ((styles & 0x40u) && ndig && !seenexp &&
            units_eq_u8(so, i, e, c->grp[0] ? c->grp : ",", &L2)) {
            i += L2;                                   /* a separator to skip, not a digit */
            continue;
        }
        if ((styles & 0x80u) && ndig && !seenexp && (ch == 'e' || ch == 'E')) {
            int j = i + 1;
            if (j < e && (so->v[j].i == '-' || so->v[j].i == '+')) j++;
            if (j < e && so->v[j].i >= '0' && so->v[j].i <= '9') {
                lit[L++] = 'e';
                i++;
                if (i < e && (so->v[i].i == '-' || so->v[i].i == '+')) lit[L++] = (char)so->v[i++].i;
                seenexp = 1;
                continue;
            }
        }
        break;
    }
    if (!ndig) return 0;
    if ((styles & 8u) && i < e && (so->v[i].i == '-' || so->v[i].i == '+')) {
        if (so->v[i].i == '-') neg ^= 1;
        i++;
        while (i < e && u_iswhite(so->v[i].i)) i++;
    }
    if ((styles & 0x10u) && i < e && so->v[i].i == ')') i++;
    if ((styles & 0x100u) && units_eq_u8(so, i, e, cur, &L2)) i += L2;
    while (i < e && u_iswhite(so->v[i].i)) i++;
    if (i != e) return 0;                              /* "1e", "1 2", "0x10" land here */
    lit[L] = 0;
    char *endp = NULL;
    double d = strtod(lit, &endp);
    if (!endp || endp != lit + L) return 0;
    if (d == 1.0 / 0.0 || d == -1.0 / 0.0) return 2;   /* a finite literal past the type's range */
    *out = neg ? -d : d;
    return 1;
}

/* Which argument is the culture, and which is the style set. They are told apart by KIND, the same
 * way Decimal's parse does: an I4 is a NumberStyles, anything else is a provider. */
static int dbl_common(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int want,
                      int single) {
    unsigned styles = 0xE7u;                           /* Float | AllowThousands, the default */
    int last = want ? n : n - 1;
    if (n < 1) { fail(vm, single ? "Single.Parse without a string" : "Double.Parse without a string"); return 0; }
    wobj *so = obj_of(&a[0]);
    if (!so || so->kind != WOBJ_STR) {
        if (!so && as_i(&a[0]) == 0) {
            memset(out, 0, sizeof *out);
            if (want) return intrin_raise(vm, rt, "System.ArgumentNullException");
            if (n >= 2) {
                wet_ilv *cell = cell_of(&a[n - 1]);
                if (cell) { cell->kind = ILV_R8; cell->i = 0; cell->d = 0; }
            }
            out->kind = ILV_I4;
            return 1;
        }
        fail(vm, single ? "Single.Parse of a value that is not a string"
                        : "Double.Parse of a value that is not a string");
        return 0;
    }
    int prov = -1;
    for (int k = 1; k < last; k++) {
        if (a[k].kind == ILV_I4) styles = (unsigned)as_i(&a[k]);
        else if (prov < 0) prov = k;
    }
    wet_culture saved = vm->cul;
    int swapped = 0;
    if (prov >= 0 && provider_is_invariant(vm, &a[prov])) { culture_invariant(&vm->cul); swapped = 1; }
    if (!vm->cul.got) wet_culture_from_host(&vm->cul);
    double d = 0;
    int r2 = parse_dbl_style(vm, so, styles, &d);
    if (swapped) vm->cul = saved;
    else if (!saved.got) vm->cul = saved;
    if (r2 == 0 || r2 == 3) {
        memset(out, 0, sizeof *out);
        if (!want) {
            if (n >= 2) {
                wet_ilv *cell = cell_of(&a[n - 1]);
                if (cell) { cell->kind = ILV_R8; cell->i = 0; cell->d = 0; }
            }
            out->kind = ILV_I4;
            return 1;
        }
        return intrin_raise(vm, rt, r2 == 3 ? "System.ArgumentException" : "System.FormatException");
    }
    if (r2 == 2 && want) return intrin_raise(vm, rt, "System.OverflowException");
    if (single) {
        if (d == d && (d > 3.40282346638528859e38 || d < -3.40282346638528859e38)) {
            memset(out, 0, sizeof *out);
            if (!want) {
                if (n >= 2) {
                    wet_ilv *cell = cell_of(&a[n - 1]);
                    if (cell) { cell->kind = ILV_R8; cell->i = 0; cell->d = 0; }
                }
                out->kind = ILV_I4;
                return 1;
            }
            return intrin_raise(vm, rt, "System.OverflowException");
        }
        d = (double)(float)d;
    }
    if (want) {
        memset(out, 0, sizeof *out);
        out->kind = ILV_R8;
        out->d = d;
        return 1;
    }
    if (n >= 2) {
        wet_ilv *cell = cell_of(&a[n - 1]);
        if (!cell) { fail(vm, "TryParse: the out argument is not a managed pointer"); return 0; }
        cell->kind = ILV_R8;
        cell->i = 0;
        cell->d = d;
    }
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = 1;
    return 1;
}

static int i_dbl_parse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return dbl_common(vm, rt, a, n, out, 1, 0);
}

static int i_flt_parse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return dbl_common(vm, rt, a, n, out, 1, 1);
}

static int i_dbl_tryparse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return dbl_common(vm, rt, a, n, out, 0, 0);
}

static int i_flt_tryparse(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return dbl_common(vm, rt, a, n, out, 0, 1);
}

/* ---- multicast delegates ----------------------------------------------------------
 * `a += handler` compiles to `Delegate.Combine(a, handler)`, an InternalCall in mscorlib with no
 * IL to run, and an event's invocation list is exactly that. A single delegate is the
 * WOBJ_DELEGATE (target, method, image); a MULTICAST one is an array of them, marked in `ek`, so
 * Combine and Remove are list operations and Invoke walks the list -- the last delegate's value is
 * the result, as in the CLR. */
#define DELEGATE_LIST_EK 0xFDu

static int dl_is_list(const wobj *o) {
    return o && o->kind == WOBJ_ARR && o->ek == DELEGATE_LIST_EK;
}

/* Is this type a delegate -- does its base chain reach System.MulticastDelegate? A delegate's
 * `.ctor(object, native int)` is supplied by the runtime and has no IL, so `new G(b.F)` on a
 * delegate DECLARED IN THE PROGRAM (`delegate string G();`) refused with ".ctor has no body" while
 * one over a framework delegate type (`Func<int,int>`) worked: the delegate construction path was
 * reached only when the ctor was external. */
/* The method a delegate built with `ldvirtftn` actually calls: the MOST DERIVED override for the
 * target's runtime type, not the row the delegate was created from. `G g = new G(b.F);` with b
 * holding a D must print D; before this, it printed B -- a silent wrong value, which is the one
 * failure this project does not allow.
 *
 * The walk takes a method with the same NAME and the same SIGNATURE BLOB that is an OVERRIDE
 * (ReuseSlot: MethodAttributes.NewSlot 0x0100 clear). A `new` method with the same name is a
 * different slot and is skipped, which is the one case where name+signature alone would lie.
 * Only VIRTUAL methods are looked up: `ldftn` already named the exact method. */
static uint32_t virt_row_for_type(wet_ilvm *vm, int dimg, uint32_t row, uint32_t trow,
                                  int timg, int *out_img) {
    const uint8_t *b = (dimg == vm->cur) ? vm->buf : (dimg >= 0 && dimg < vm->nimg) ? vm->img[dimg].buf : NULL;
    size_t l = (dimg == vm->cur) ? vm->len : (dimg >= 0 && dimg < vm->nimg) ? vm->img[dimg].len : 0;
    if (!b) return row;
    wet_netmeta_method m;
    if (!wet_netmeta_method_at(b, l, row, &m)) return row;
    if (!(m.flags & 0x0040u)) return row;                 /* not virtual: the row IS the method */
    if (!trow) return row;                                /* a static method has no receiver */
    const uint8_t *sb = NULL;
    size_t sl = 0;
    if (!wet_netmeta_blob(b, l, m.sig_idx, &sb, &sl)) return row;
    for (int depth = 0; depth < 16 && trow; depth++) {
        const uint8_t *tb = (timg == vm->cur) ? vm->buf : (timg >= 0 && timg < vm->nimg) ? vm->img[timg].buf : NULL;
        size_t tl = (timg == vm->cur) ? vm->len : (timg >= 0 && timg < vm->nimg) ? vm->img[timg].len : 0;
        if (!tb) break;
        wet_netmeta_type ty;
        if (!wet_netmeta_type_at(tb, tl, trow, &ty)) break;
        wet_netmeta_method ms[256];
        int nm = wet_netmeta_methods(tb, tl, &ty, ms, 256);
        for (int k = 0; k < nm; k++) {
            if (strcmp(ms[k].name, m.name)) continue;
            if (ms[k].flags & 0x0100u) continue;          /* `new`: a different slot */
            const uint8_t *sb2 = NULL;
            size_t sl2 = 0;
            if (!wet_netmeta_blob(tb, tl, ms[k].sig_idx, &sb2, &sl2)) continue;
            if (sl2 != sl || memcmp(sb2, sb, sl)) continue;
            if (out_img) *out_img = timg;
            return ms[k].row;
        }
        uint32_t ext = wet_netmeta_type_extends_token(tb, tl, trow);
        if ((ext >> 24) != 0x02u) break;                  /* base is in another image */
        trow = ext & 0x00FFFFFFu;
    }
    return row;
}

/* The same question for a receiver known only by its type row (an interface call resolved by
 * mapping does not carry the object into the resolver). */
static uint32_t delegate_virtual_row(wet_ilvm *vm, int dimg, uint32_t row, wobj *target,
                                     int *out_img) {
    if (!target || !target->type_row) return row;
    return virt_row_for_type(vm, dimg, row, target->type_row, (int)target->img, out_img);
}

static int type_is_delegate(wet_ilvm *vm, uint32_t row, int img) {
    for (int depth = 0; depth < 8 && row; depth++) {
        const uint8_t *b = (img == vm->cur) ? vm->buf : (img >= 0 && img < vm->nimg) ? vm->img[img].buf : NULL;
        size_t l = (img == vm->cur) ? vm->len : (img >= 0 && img < vm->nimg) ? vm->img[img].len : 0;
        if (!b) return 0;
        uint32_t ext = wet_netmeta_type_extends_token(b, l, row);
        if (!ext) return 0;
        char nm[WET_NET_NAME_MAX];
        if (!wet_netmeta_token_name(b, l, ext, nm, sizeof nm)) return 0;
        if (!strcmp(nm, "System.MulticastDelegate") || !strcmp(nm, "System.Delegate")) return 1;
        if ((ext >> 24) != 0x02u) return 0;      /* the base is in another image and is not a delegate */
        row = ext & 0x00FFFFFFu;                 /* walk up: a delegate may extend another delegate type */
    }
    return 0;
}

static int dl_is_delegate(const wet_ilv *v) {
    wobj *o = obj_of(v);
    return o && o->kind == WOBJ_DELEGATE;
}

/* The delegates in `dv`, flattened: a single delegate is one entry, a list is its elements. */
static int dl_flatten(wet_ilv dv, wet_ilv **out, int *n) {
    wobj *o = obj_of(&dv);
    int total = dl_is_list(o) ? o->n : (o && o->kind == WOBJ_DELEGATE ? 1 : 0);
    wet_ilv *buf = total > 0 ? (wet_ilv *)malloc((size_t)total * sizeof *buf) : NULL;
    if (total > 0 && !buf) return 0;
    int k = 0;
    if (dl_is_list(o)) {
        for (int i = 0; i < o->n; i++) buf[k++] = o->v[i];
    } else if (o && o->kind == WOBJ_DELEGATE) {
        buf[k++] = dv;
    }
    *out = buf;
    *n = k;
    return 1;
}

/* Two delegates are the same when they carry the same method in the same image over the same
 * target -- Delegate.Equals' rule, which is what an event's `-=` relies on. */
static int dl_same(const wet_ilv *a, const wet_ilv *b) {
    wobj *x = obj_of(a), *y = obj_of(b);
    if (!x || !y || x->kind != WOBJ_DELEGATE || y->kind != WOBJ_DELEGATE) return 0;
    /* ek 2 is the ldftn/ldvirtftn binding (a resolution hint), not part of the identity: the same
     * row reached both ways is the same method, and Delegate.Equals compares the method the
     * delegate will run. Only the intrinsic marker (ek 1) makes two delegates different kinds. */
    if (x->n != y->n || x->img != y->img || (x->ek == 1) != (y->ek == 1)) return 0;
    wobj *xt = obj_of(&x->v[0]), *yt = obj_of(&y->v[0]);
    return xt == yt;
}

/* `==` on two delegates is Delegate.op_Equality, NOT a reference compare: two constructions from
 * the same target and the same method are equal even though they are two objects, and two
 * multicast lists are equal when their elements are, pairwise and in order. A null delegate is
 * equal only to a null delegate. test-644 asserts `_value == M` after `_value = M`; a reference
 * compare answers false and the program stops at `return 2`. */
static int dl_equal(const wet_ilv *a, const wet_ilv *b) {
    wobj *x = obj_of(a), *y = obj_of(b);
    if (!x || !y) return !x && !y;
    if (x == y) return 1;
    wet_ilv *ax = NULL, *ay = NULL;
    int nx = 0, ny = 0;
    if (!dl_flatten(*a, &ax, &nx)) return 0;
    if (!dl_flatten(*b, &ay, &ny)) { free(ax); return 0; }
    int same = (nx == ny);
    for (int i = 0; same && i < nx; i++) same = dl_same(&ax[i], &ay[i]);
    free(ax); free(ay);
    return same;
}

static int i_del_equals(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 2) { fail(vm, "Delegate.op_Equality without two arguments"); return 0; }
    memset(out, 0, sizeof *out);
    out->kind = ILV_I4;
    out->i = dl_equal(&a[0], &a[1]);
    return 1;
}

static int i_del_nequals(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (!i_del_equals(vm, rt, a, n, out)) return 0;
    out->i = !out->i;
    return 1;
}

/* `ArraySortHelper<T>.CreateArraySortHelper`: the CLR builds the closed helper through
 * RuntimeTypeHandle.Instantiate -- reflection-based generic instantiation, which this runtime does
 * not model because it does not need it: a generic instance here IS the open type's row, and the
 * type arguments travel with the call. So the helper is made directly, and mscorlib's own
 * IntrospectiveSort (the IL this object's methods run) does the sorting. */
/* An instance of an OPEN generic row. The CLR closes the generic through reflection
 * (`RuntimeTypeHandle.Instantiate`, `CreateInstanceForAnotherGenericParameter`); this runtime
 * does not need the closure: an instance of `GenericEqualityComparer`1` here IS a row, and the
 * type argument travels with every call made on it. */
static int make_instance_of_row(wet_ilvm *vm, wet_rt *rt, uint32_t row, int img, wet_ilv *out) {
    wet_rt *rtx = rt;
    int save = vm->cur;
    if (img != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, img)) { fail(vm, "cannot switch image"); return 0; }
        rtx = rt_get(vm);
    }
    wobj *o = obj_new(vm, rtx, WOBJ_OBJ, row, base_slots(vm, rtx, img, row), 0);
    if (img != save) { vm->img[img].rt = vm->rt; img_switch(vm, save); }
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->img = (uint8_t)img;
    *out = ref_of(o);
    return 1;
}

static int i_create_sort_helper(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a; (void)n;
    uint32_t row = 0;
    int img = vm->cur;
    if (!type_row_of_name(vm, "System.Collections.Generic", "GenericArraySortHelper`1", &row, &img,
                          NULL, 0)) {
        fail(vm, "ArraySortHelper<T>.CreateArraySortHelper: mscorlib has no "
                 "GenericArraySortHelper`1 to build");
        return 0;
    }
    return make_instance_of_row(vm, rt, row, img, out);
}

/* `RuntimeType.CreateInstanceForAnotherGenericParameter(RuntimeType t, RuntimeType arg)`: the
 * CLR's way of saying `new t<arg>()` while the generic definition is only known at run time.
 * The FIRST argument names the open definition, so its row is the instance's type. */
static int i_create_for_generic_param(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "CreateInstanceForAnotherGenericParameter without two arguments"); return 0; }
    wobj *tt = obj_of(&a[0]);
    if (!tt || tt->ek != 0xFF || !tt->type_row) {
        fail(vm, "CreateInstanceForAnotherGenericParameter on something that is not a type");
        return 0;
    }
    return make_instance_of_row(vm, rt, tt->type_row, (int)tt->img, out);
}


/* ---- StringBuilder ---------------------------------------------------------------
 * mscorlib's StringBuilder moves characters with `fixed (char* p = s)` and
 * `String.wstrcpy`, i.e. raw pointer arithmetic over a layout this runtime does not share: a
 * string here is a wobj whose slots are its chars, not a length-prefixed block of UTF-16. So the
 * type is modelled by its STATE instead of by its IL -- slot 0 is a char array, slot 1 is the
 * length -- and every method that touches that state is an intrinsic. Methods that do not
 * (`Append(int)`, `Append(bool)`, `AppendLine`) run the BCL's own IL and come back through
 * `Append(string)`, which lands here.
 */
static int sb_state(wet_ilvm *vm, wet_rt *rt, wobj *sb, wobj **arr, int32_t *len) {
    if (!sb || sb->kind != WOBJ_OBJ || sb->n < 2) return 0;
    wobj *a = obj_of(&sb->v[0]);
    if (!a || a->kind != WOBJ_ARR) {
        int cap = 16;
        wobj *na = obj_new(vm, rt, WOBJ_ARR, 0, cap, ILV_I4);
        if (!na) return 0;
        for (int i = 0; i < cap; i++) {
            na->v[i].kind = ILV_I4;
            na->v[i].i = 0;
            na->v[i].d = 0;
        }
        sb->v[0] = ref_of(na);
        sb->v[1] = (wet_ilv){ILV_I4, 0, 0};
        a = na;
    }
    *arr = a;
    *len = (int32_t)as_i(&sb->v[1]);
    return 1;
}

/* Room for `need` chars, growing by doubling. The array is private to the builder, so a new one
 * with the old contents is the same answer the BCL gives -- only Capacity, which is >= Length,
 * is observable. */
static int sb_reserve(wet_ilvm *vm, wet_rt *rt, wobj *sb, int32_t need) {
    wobj *arr = NULL;
    int32_t len = 0;
    if (!sb_state(vm, rt, sb, &arr, &len)) return 0;
    if (need <= arr->n) return 1;
    int32_t cap = arr->n > 0 ? arr->n : 16;
    while (cap < need) cap *= 2;
    wobj *na = obj_new(vm, rt, WOBJ_ARR, 0, cap, ILV_I4);
    if (!na) { fail(vm, "out of memory growing a StringBuilder"); return 0; }
    for (int32_t i = 0; i < cap; i++) {
        na->v[i].kind = ILV_I4;
        na->v[i].i = i < len ? arr->v[i].i : 0;
        na->v[i].d = 0;
    }
    sb->v[0] = ref_of(na);
    sb->v[1] = (wet_ilv){ILV_I4, len, 0};
    return 1;
}

static int sb_append_chars(wet_ilvm *vm, wet_rt *rt, wobj *sb, const int64_t *u, int32_t n) {
    wobj *arr = NULL;
    int32_t len = 0;
    if (!sb_state(vm, rt, sb, &arr, &len)) return 0;
    if (n <= 0) return 1;
    if (!sb_reserve(vm, rt, sb, len + n)) return 0;
    if (!sb_state(vm, rt, sb, &arr, &len)) return 0;
    for (int32_t i = 0; i < n; i++) {
        arr->v[len + i].kind = ILV_I4;
        arr->v[len + i].i = u[i] & 0xFFFF;
        arr->v[len + i].d = 0;
    }
    sb->v[1] = (wet_ilv){ILV_I4, len + n, 0};
    return 1;
}

static int sb_append_str(wet_ilvm *vm, wet_rt *rt, wobj *sb, wobj *s) {
    if (!s || s->kind != WOBJ_STR) return sb_append_chars(vm, rt, sb, NULL, 0);
    int64_t u[1024];
    int32_t done = 0;
    while (done < s->n) {
        int32_t chunk = s->n - done;
        if (chunk > 1024) chunk = 1024;
        for (int32_t i = 0; i < chunk; i++) u[i] = s->v[done + i].i;
        if (!sb_append_chars(vm, rt, sb, u, chunk)) return 0;
        done += chunk;
    }
    return 1;
}

static int i_sb_ctor(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)out;
    wobj *sb = n >= 1 ? obj_of(&a[0]) : NULL;
    if (!sb || sb->kind != WOBJ_OBJ) { fail(vm, "StringBuilder.ctor on something that is not an object"); return 0; }
    int32_t cap = 16;
    if (n >= 2) {
        if (a[1].kind == ILV_REF && is_str(&a[1])) cap = 16;          /* (string value) */
        else {
            int64_t v = as_i(&a[1]);
            if (v > 0 && v < (1 << 24)) cap = (int32_t)v;             /* (int capacity) */
        }
    }
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, cap, ILV_I4);
    if (!arr) { fail(vm, "out of memory"); return 0; }
    for (int32_t i = 0; i < cap; i++) { arr->v[i].kind = ILV_I4; arr->v[i].i = 0; arr->v[i].d = 0; }
    sb->v[0] = ref_of(arr);
    sb->v[1] = (wet_ilv){ILV_I4, 0, 0};
    if (n >= 2 && is_str(&a[1])) {
        wobj *s = obj_of(&a[1]);
        if (s && s->kind == WOBJ_STR && !sb_append_str(vm, rt, sb, s)) return 0;
    } else if (n >= 2 && a[1].kind == ILV_REF) {
        wobj *arr2 = obj_of(&a[1]);
        if (arr2 && arr2->kind == WOBJ_ARR) {
            int64_t u[1024];
            for (int32_t i = 0; i < arr2->n && i < 1024; i++) u[i] = as_i(&arr2->v[i]);
            if (!sb_append_chars(vm, rt, sb, u, arr2->n < 1024 ? arr2->n : 1024)) return 0;
        }
    }
    return 1;
}

/* Append: one intrinsic covers every single-argument overload, because the ARGUMENT says which
 * one was called -- a string, a char array, or a scalar character. */
static int i_sb_append(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 1) { fail(vm, "StringBuilder.Append with no receiver"); return 0; }
    wobj *sb = obj_of(&a[0]);
    *out = a[0];
    if (n == 1) return 1;
    wet_ilv v = a[1];
    int reps = n >= 3 ? (int)as_i(&a[2]) : 1;
    if (v.kind == ILV_REF) {
        wobj *o = obj_of(&v);
        if (o && o->kind == WOBJ_STR) {
            for (int r = 0; r < reps; r++)
                if (!sb_append_str(vm, rt, sb, o)) return 0;
            return 1;
        }
        if (o && o->kind == WOBJ_ARR) {
            int64_t u[1024];
            int32_t total = o->n < 1024 ? o->n : 1024;
            for (int32_t i = 0; i < total; i++) u[i] = as_i(&o->v[i]);
            for (int r = 0; r < reps; r++)
                if (!sb_append_chars(vm, rt, sb, u, total)) return 0;
            return 1;
        }
        if (!o) return 1;                                    /* null appends nothing */
        fail(vm, "StringBuilder.Append of a reference this runtime cannot lay out as characters");
        return 0;
    }
    /* A non-reference argument is not necessarily a CHARACTER: `Append(42)` appends "42", not the
     * code unit 42 ('*'). Treating every scalar as a char made `sb.Append(42)` put '*' in the
     * builder -- a wrong value with no refusal, and the same bug would have hit every Append(int),
     * Append(long) and Append(bool). The declared parameter type says which it is. */
    {
        const char *pt = vm->cparam[0];
        int pri = pt[0] ? prim_of_name(pt) : 0;
        if (pri == PRI_CHAR || !pri) {
            int64_t ch = as_i(&v) & 0xFFFF;
            for (int r = 0; r < reps; r++)
                if (!sb_append_chars(vm, rt, sb, &ch, 1)) return 0;
            return 1;
        }
        wet_ilv text;
        if (!fmt_prim(vm, rt, pri, v, &text)) return 0;
        if (!is_str(&text)) { fail(vm, "StringBuilder.Append of a value that did not format"); return 0; }
        for (int r = 0; r < reps; r++)
            if (!sb_append_str(vm, rt, sb, obj_of(&text))) return 0;
        return 1;
    }
}

static int i_sb_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wobj *sb = obj_of(&a[0]);
    wobj *arr = NULL;
    int32_t len = 0;
    if (!sb || !sb_state(vm, rt, sb, &arr, &len)) { fail(vm, "StringBuilder.ToString on something that is not a builder"); return 0; }
    int64_t u[1024];
    if (len <= 1024) {
        for (int32_t i = 0; i < len; i++) u[i] = arr->v[i].i;
        *out = mk_str(vm, rt, u, len);
        return 1;
    }
    /* longer than the scratch: build the string in place */
    wobj *s = obj_new(vm, rt, WOBJ_STR, 0, len, 0);
    if (!s) { fail(vm, "out of memory"); return 0; }
    for (int32_t i = 0; i < len; i++) {
        s->v[i].kind = ILV_I4;
        s->v[i].i = arr->v[i].i & 0xFFFF;
        s->v[i].d = 0;
    }
    *out = ref_of(s);
    return 1;
}

static int i_sb_length(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    wobj *sb = obj_of(&a[0]);
    wobj *arr = NULL;
    int32_t len = 0;
    if (!sb || !sb_state(vm, rt, sb, &arr, &len)) { fail(vm, "StringBuilder.Length on something that is not a builder"); return 0; }
    if (n >= 2) {
        int64_t want = as_i(&a[1]);
        if (want < 0 || want > (int64_t)arr->n) {
            fail(vm, "StringBuilder.set_Length outside the builder's capacity");
            return 0;
        }
        for (int32_t i = len; i < (int32_t)want; i++) arr->v[i].i = 0;
        sb->v[1] = (wet_ilv){ILV_I4, (int32_t)want, 0};
        *out = a[0];
        return 1;
    }
    out->kind = ILV_I4;
    out->i = len;
    out->d = 0;
    return 1;
}

static int i_sb_capacity(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    wobj *sb = obj_of(&a[0]);
    wobj *arr = NULL;
    int32_t len = 0;
    if (!sb || !sb_state(vm, rt, sb, &arr, &len)) { fail(vm, "StringBuilder.Capacity on something that is not a builder"); return 0; }
    if (n >= 2) {
        int64_t want = as_i(&a[1]);
        if (want < len) { fail(vm, "StringBuilder.set_Capacity below the current length"); return 0; }
        if (!sb_reserve(vm, rt, sb, (int32_t)want)) return 0;
        *out = a[0];
        return 1;
    }
    out->kind = ILV_I4;
    out->i = arr->n;
    out->d = 0;
    return 1;
}

static int i_sb_insert(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 3) { fail(vm, "StringBuilder.Insert without an index and a value"); return 0; }
    wobj *sb = obj_of(&a[0]);
    wobj *arr = NULL;
    int32_t len = 0;
    if (!sb || !sb_state(vm, rt, sb, &arr, &len)) { fail(vm, "StringBuilder.Insert on something that is not a builder"); return 0; }
    int32_t at = (int32_t)as_i(&a[1]);
    if (at < 0 || at > len) { fail(vm, "StringBuilder.Insert at an index outside the builder"); return 0; }
    wobj *s = obj_of(&a[2]);
    int32_t m = (s && s->kind == WOBJ_STR) ? s->n : 0;
    if (!m) { *out = a[0]; return 1; }
    if (!sb_reserve(vm, rt, sb, len + m)) return 0;
    if (!sb_state(vm, rt, sb, &arr, &len)) return 0;
    for (int32_t i = len - 1; i >= at; i--) arr->v[i + m] = arr->v[i];
    for (int32_t i = 0; i < m; i++) {
        arr->v[at + i].kind = ILV_I4;
        arr->v[at + i].i = s->v[i].i & 0xFFFF;
        arr->v[at + i].d = 0;
    }
    sb->v[1] = (wet_ilv){ILV_I4, len + m, 0};
    *out = a[0];
    return 1;
}

static int i_sb_remove(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 3) { fail(vm, "StringBuilder.Remove without a start and a length"); return 0; }
    wobj *sb = obj_of(&a[0]);
    wobj *arr = NULL;
    int32_t len = 0;
    if (!sb || !sb_state(vm, rt, sb, &arr, &len)) { fail(vm, "StringBuilder.Remove on something that is not a builder"); return 0; }
    int32_t at = (int32_t)as_i(&a[1]), cnt = (int32_t)as_i(&a[2]);
    if (at < 0 || cnt < 0 || at > len || len - at < cnt) {
        fail(vm, "StringBuilder.Remove outside the builder's contents");
        return 0;
    }
    for (int32_t i = at; i + cnt < len; i++) arr->v[i] = arr->v[i + cnt];
    sb->v[1] = (wet_ilv){ILV_I4, len - cnt, 0};
    *out = a[0];
    return 1;
}

/* Replace(string, string): every non-overlapping occurrence, left to right, and the scan resumes
 * AFTER what was just written -- the BCL's order, which decides `"aa".Replace("a","aa")`. */
static int i_sb_replace(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 3) { fail(vm, "StringBuilder.Replace without an old and a new value"); return 0; }
    wobj *sb = obj_of(&a[0]);
    wobj *old = obj_of(&a[1]), *nw = obj_of(&a[2]);
    if (!old || old->kind != WOBJ_STR || !nw || nw->kind != WOBJ_STR) {
        fail(vm, "StringBuilder.Replace of something that is not a string");
        return 0;
    }
    wobj *arr = NULL;
    int32_t len = 0;
    if (!sb_state(vm, rt, sb, &arr, &len)) return 0;
    int32_t m = old->n, k = nw->n;
    int64_t u[4096];
    int32_t o = 0;
    for (int32_t i = 0; i < len;) {
        int hit = (m > 0 && i + m <= len);
        for (int32_t j = 0; hit && j < m; j++)
            if ((arr->v[i + j].i & 0xFFFF) != (old->v[j].i & 0xFFFF)) hit = 0;
        if (hit) {
            for (int32_t j = 0; j < k && o < 4096; j++) u[o++] = nw->v[j].i & 0xFFFF;
            i += m;
        } else {
            if (o < 4096) u[o++] = arr->v[i].i & 0xFFFF;
            i++;
        }
    }
    if (o > 4096) { fail(vm, "StringBuilder.Replace would need a scratch buffer this runtime does not have"); return 0; }
    if (!sb_reserve(vm, rt, sb, o)) return 0;
    if (!sb_state(vm, rt, sb, &arr, &len)) return 0;
    for (int32_t i = 0; i < o; i++) {
        arr->v[i].kind = ILV_I4;
        arr->v[i].i = u[i];
        arr->v[i].d = 0;
    }
    sb->v[1] = (wet_ilv){ILV_I4, o, 0};
    *out = a[0];
    return 1;
}

static int i_sb_clear(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wobj *sb = obj_of(&a[0]);
    wobj *arr = NULL;
    int32_t len = 0;
    if (!sb || !sb_state(vm, rt, sb, &arr, &len)) { fail(vm, "StringBuilder.Clear on something that is not a builder"); return 0; }
    sb->v[1] = (wet_ilv){ILV_I4, 0, 0};
    *out = a[0];
    return 1;
}

/* `Interlocked.CompareExchange<T>(ref T loc, T value, T comparand)`: a compare-and-swap on a
 * location the caller hands over as a managed pointer. This runtime runs ONE thread, so the
 * operation is exactly the read-compare-write the CLR's lock makes atomic -- the answer is the
 * value the location held, and the store happens only when that value was the comparand. */
static int i_interlocked_cas(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n < 3) { fail(vm, "Interlocked.CompareExchange without three arguments"); return 0; }
    wet_ilv *loc = cell_of(&a[0]);
    if (!loc) {
        fail(vm, "Interlocked.CompareExchange on something that is not a location");
        return 0;
    }
    wet_ilv old = *loc;
    /* A location that has never been written is a zeroed cell, and a zeroed cell has kind 0 --
     * which the caller reads as `void` and then pushes NOTHING, so the next stloc ran off the
     * stack. A null REFERENCE is what the CLR returns here. */
    if (!old.kind) { memset(&old, 0, sizeof old); old.kind = ILV_REF; }
    wobj *oo = obj_of(&old), *co = obj_of(&a[2]);
    int same = (oo && co) ? (oo == co) : (as_i(&old) == as_i(&a[2]));
    if (same) *loc = a[1];
    *out = old;
    return 1;
}

static int i_del_combine(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "Delegate.Combine without two arguments"); return 0; }
    wet_ilv *xa = NULL, *xb = NULL;
    int na = 0, nb = 0;
    if (!dl_flatten(a[0], &xa, &na) || !dl_flatten(a[1], &xb, &nb)) {
        free(xa); free(xb);
        fail(vm, "out of memory");
        return 0;
    }
    int total = na + nb;
    if (total == 0) {
        free(xa); free(xb);
        memset(out, 0, sizeof *out);
        out->kind = ILV_REF;
        return 1;
    }
    if (total == 1) {
        *out = na ? xa[0] : xb[0];
        free(xa); free(xb);
        return 1;
    }
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, total, DELEGATE_LIST_EK);
    if (!arr) { free(xa); free(xb); fail(vm, "out of memory"); return 0; }
    for (int i = 0; i < na; i++) arr->v[i] = xa[i];
    for (int i = 0; i < nb; i++) arr->v[na + i] = xb[i];
    free(xa); free(xb);
    *out = ref_of(arr);
    return 1;
}

static int i_del_remove(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "Delegate.Remove without two arguments"); return 0; }
    wet_ilv *xa = NULL, *xb = NULL;
    int na = 0, nb = 0;
    if (!dl_flatten(a[0], &xa, &na) || !dl_flatten(a[1], &xb, &nb)) {
        free(xa); free(xb);
        fail(vm, "out of memory");
        return 0;
    }
    /* Remove the LAST occurrence of each delegate of `b`, which is what a removal from an
     * invocation list means (the tail of a list is the most recently added handler). */
    char *gone = (char *)calloc((size_t)(na > 0 ? na : 1), 1);
    if (!gone) { free(xa); free(xb); fail(vm, "out of memory"); return 0; }
    for (int i = 0; i < nb; i++) {
        for (int k = na - 1; k >= 0; k--) {
            if (gone[k] || !dl_same(&xa[k], &xb[i])) continue;
            gone[k] = 1;
            break;
        }
    }
    int kept = 0;
    for (int k = 0; k < na; k++) if (!gone[k]) kept++;
    if (kept == 0) {
        free(gone); free(xa); free(xb);
        memset(out, 0, sizeof *out);
        out->kind = ILV_REF;
        return 1;
    }
    if (kept == 1) {
        for (int k = 0; k < na; k++) if (!gone[k]) { *out = xa[k]; break; }
        free(gone); free(xa); free(xb);
        return 1;
    }
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, kept, DELEGATE_LIST_EK);
    if (!arr) { free(gone); free(xa); free(xb); fail(vm, "out of memory"); return 0; }
    int w = 0;
    for (int k = 0; k < na; k++) if (!gone[k]) arr->v[w++] = xa[k];
    free(gone); free(xa); free(xb);
    *out = ref_of(arr);
    return 1;
}

/* `(42).ToString("X2")`: Int32's own IL goes through Number.FormatInt32 and a NumberFormatInfo,
 * a culture object this runtime does not have. The specifier itself is answered here instead. */
/* A provider is not a decoration: `x.ToString("F2", CultureInfo.InvariantCulture)` on a machine
 * whose culture is not invariant means the INVARIANT separators, and this runtime can answer that
 * exactly because InvariantCulture is the one CultureInfo it models (an empty name in slot 0).
 * Anything else -- a culture object with a name, a provider that is not a CultureInfo -- is not a
 * culture this runtime has, so it keeps the host's: a named divergence, not a silent guess. */
static int provider_is_invariant(wet_ilvm *vm, const wet_ilv *p) {
    (void)vm;
    wobj *o = obj_of(p);
    if (!o || o->kind != WOBJ_OBJ || !o->type_row) return 0;
    char fn[256];
    fn[0] = 0;
    if (!full_name_of(vm, o, fn, sizeof fn)) return 0;
    if (strcmp(fn, "System.Globalization.CultureInfo")) return 0;
    const wobj *nm = o->n > 0 ? obj_of(&o->v[0]) : NULL;
    return nm && nm->kind == WOBJ_STR && nm->n == 0;
}

static void culture_invariant(wet_culture *c) {
    memset(c, 0, sizeof *c);
    c->got = 1;
    snprintf(c->dec, sizeof c->dec, ".");
    snprintf(c->grp, sizeof c->grp, ",");
    snprintf(c->negsign, sizeof c->negsign, "-");
    snprintf(c->posign, sizeof c->posign, "+");
    snprintf(c->pct, sizeof c->pct, "%%");
    snprintf(c->cur, sizeof c->cur, "\xA4");
    snprintf(c->curdec, sizeof c->curdec, ".");
    snprintf(c->curgrp, sizeof c->curgrp, ",");
    c->groups[0] = 3;
    c->ngroups = 1;
    c->curgroups[0] = 3;
    c->ncurgroups = 1;
    c->negpat = 1;          /* -n */
    c->ppospat = 0;         /* n % */
    c->pnegpat = 0;         /* -n % */
    c->cpospat = 0;         /* $n */
    c->cnegpat = 0;         /* ($n) */
    c->curdigits = 2;
    /* InvariantCulture spells infinity with the WORD, where en-US spells it U+221E -- measured:
     * double.PositiveInfinity.ToString("F2", InvariantCulture) is "Infinity", not the symbol. */
    snprintf(c->posinf, sizeof c->posinf, "Infinity");
    snprintf(c->neginf, sizeof c->neginf, "-Infinity");
    snprintf(c->nansym, sizeof c->nansym, "NaN");
    /* ...and the date side, which is InvariantCulture's own patterns and its ENGLISH names --
     * "MM/dd/yyyy", not the host's "M/d/yyyy", and "HH:mm", not "h:mm tt". */
    snprintf(c->dshort, sizeof c->dshort, "MM/dd/yyyy");
    snprintf(c->dlong, sizeof c->dlong, "dddd, dd MMMM yyyy");
    snprintf(c->tshort, sizeof c->tshort, "HH:mm");
    snprintf(c->tlong, sizeof c->tlong, "HH:mm:ss");
    snprintf(c->monthday, sizeof c->monthday, "MMMM dd");
    snprintf(c->yearmonth, sizeof c->yearmonth, "yyyy MMMM");
    snprintf(c->am, sizeof c->am, "AM");
    snprintf(c->pm, sizeof c->pm, "PM");
    snprintf(c->dsep, sizeof c->dsep, "/");
    snprintf(c->tsep, sizeof c->tsep, ":");
    static const char *imon[13] = {"", "January", "February", "March", "April", "May", "June",
                                   "July", "August", "September", "October", "November", "December"};
    static const char *iab[13] = {"", "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug",
                                  "Sep", "Oct", "Nov", "Dec"};
    for (int i = 1; i <= 12; i++) {
        snprintf(c->mon[i], sizeof c->mon[i], "%s", imon[i]);
        snprintf(c->monab[i], sizeof c->monab[i], "%s", iab[i]);
    }
    static const char *idow[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday",
                                  "Friday", "Saturday"};
    static const char *idowab[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    for (int i = 0; i < 7; i++) {
        snprintf(c->dow[i], sizeof c->dow[i], "%s", idow[i]);
        snprintf(c->dowab[i], sizeof c->dowab[i], "%s", idowab[i]);
    }
}

/* ToString(format, provider): the provider picks the culture, the formatter is the same one. */
static int i_num_tostring_fmt2(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out,
                               int flt) {
    if (n < 3 || !is_str(&a[1])) return i_num_tostring_fmt(vm, rt, a, n, out);
    wet_culture saved = vm->cul;
    int inv = provider_is_invariant(vm, &a[2]);
    if (inv) culture_invariant(&vm->cul);
    if (!vm->cul.got) wet_culture_from_host(&vm->cul);
    int rc = num_tostring_fmt_impl(vm, rt, a, n, out, flt);
    vm->cul = saved;
    return rc;
}

/* IFormattable.ToString(format, provider) called DIRECTLY -- `((IFormattable)x).ToString("F2",
 * provider)` -- is the interface's own method, not the value's, so no per-type intrinsic covers it
 * and the call fell into mscorlib's dispatch. It is the same three decisions as a format field:
 * the value picks the formatter, the provider picks the culture. */
static int i_iformattable_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 3) { fail(vm, "IFormattable.ToString without a format and a provider"); return 0; }
    char spec[24] = {0};
    int sl = str_len(&a[1]);
    const wobj *fs = obj_of(&a[1]);
    if (fs && fs->kind == WOBJ_STR) {
        if (sl > (int)sizeof spec - 1) sl = (int)sizeof spec - 1;
        for (int i = 0; i < sl; i++) spec[i] = (char)(fs->v[i].i & 0x7F);
    }
    wet_culture saved = vm->cul;
    if (provider_is_invariant(vm, &a[2])) culture_invariant(&vm->cul);
    int rc = format_any(vm, rt, a[0], spec, out);
    vm->cul = saved;
    return rc;
}

static int i_num_tostring_fmt2_d(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_num_tostring_fmt2(vm, rt, a, n, out, 0);
}

static int i_num_tostring_fmt2_f(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_num_tostring_fmt2(vm, rt, a, n, out, 1);
}

static int num_tostring_fmt_impl(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out,
                                 int flt) {
    if (n < 2) { fail(vm, "ToString(format) without a format"); return 0; }
    char fspec[24] = {0};
    int sl = str_len(&a[1]);
    if (sl > (int)sizeof fspec - 1) { fail(vm, "a format specifier longer than this runtime reads"); return 0; }
    const wobj *fs = obj_of(&a[1]);
    if (!fs || fs->kind != WOBJ_STR) { fail(vm, "ToString with a format that is not a string"); return 0; }
    for (int i = 0; i < sl; i++) fspec[i] = (char)(fs->v[i].i & 0x7F);
    if (!sl) {                      /* "" is the default format */
        switch (a[0].kind) {
        case ILV_I4: return i_i32_tostring(vm, rt, a, 1, out);
        case ILV_I8: return i_i64_tostring(vm, rt, a, 1, out);
        case ILV_R8: return i_dbl_tostring(vm, rt, a, 1, out);
        default: break;
        }
        wobj *bx = obj_of(&a[0]);
        if (bx && bx->kind == WOBJ_BOX && bx->pri) return fmt_prim(vm, rt, bx->pri, bx->v[0], out);
    }
    return num_format(vm, rt, &a[0], fspec, flt, out);
}

static int i_num_tostring_fmt(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return num_tostring_fmt_impl(vm, rt, a, n, out, 0);
}

/* Single.ToString: the same formatter, told which primitive is asking. A Single's default format is
 * G with SEVEN significant digits in .NET Framework -- "3.141593", not the Double's 15 -- and its
 * "R" needs the float round-trip, so both facts have to travel with the call. */
static int i_flt_tostring_fmt(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) return num_format(vm, rt, &a[0], "G7", 1, out);
    return num_tostring_fmt_impl(vm, rt, a, n, out, 1);
}


/* `v.ToString()` on a primitive is a call to an EXTERNAL method with no IL body in reach
 * (Int32::ToString -> Number.FormatInt32, an InternalCall). One wrapper per type so the
 * intrinsic table can carry the identity that the value itself does not. */
static int i_prim_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int pri) {
    if (n < 1) { fail(vm, "ToString without a receiver"); return 0; }
    /* `v.ToString()` on a value type loads the address of the local (`ldloca.s 0`) and calls
     * with that as `this`, so the receiver here is a managed pointer, not the value. */
    wet_ilv v = a[0];
    if (v.kind == ILV_ADDR) {
        wet_ilv *cell = cell_of(&v);
        if (!cell) { fail(vm, "ToString receiver is a managed pointer to storage this "
                              "interpreter does not model"); return 0; }
        v = *cell;
    }
    return fmt_prim(vm, rt, pri, v, out);
}
#define PRIM_TS(name, pri) \
    static int i_##name##_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) { \
        return i_prim_tostring(vm, rt, a, n, out, pri); \
    }
PRIM_TS(i32, PRI_I4)  PRIM_TS(i64, PRI_I8)  PRIM_TS(u32, PRI_U4)  PRIM_TS(u64, PRI_U8)
PRIM_TS(i8,  PRI_I1)  PRIM_TS(u8,  PRI_U1)  PRIM_TS(i16, PRI_I2)  PRIM_TS(u16, PRI_U2)
PRIM_TS(bool, PRI_BOOL)  PRIM_TS(ch, PRI_CHAR)
PRIM_TS(dbl, PRI_R8)     PRIM_TS(flt, PRI_R4)
#undef PRIM_TS

/* ---- Console: the host service that no amount of IL can implement --------------------
 * Console.WriteLine ends in an InternalCall on the host's stdout, so printing is the host's
 * job and lives here. This is what lets a whole PROGRAM be run twice -- once by the CLR, once
 * by this interpreter -- and its stdout compared byte for byte (make program-check).
 *
 * The intrinsic table matches on (type, name, parameter count), not on parameter TYPES, so a
 * `bool` or `char` argument arrives as the same ILV_I4 an int does. WriteLine(1) and
 * WriteLine(true) cannot be told apart here; the program gate is what catches a fixture that
 * leans on that ambiguity, because the CLR's own output is the oracle.
 */
/* A console is not a file of UTF-8: the CLR encodes what it writes through the CONSOLE'S
 * CODEPAGE, so `"é ö ß € ∞ →"` leaves this machine as 82 94 E1 3F EC 1A under code page 437, with
 * a best-fit mapping for the arrows and a '?' for anything the page cannot hold. Writing UTF-8
 * instead made every non-ASCII fixture differ for a reason that had nothing to do with the number
 * or the string, so the same conversion is done here. */
static void put_unit(unsigned long u) {
#ifdef _WIN32
    static UINT cp;
    char ob[16];
    BOOL used = 0;
    wchar_t w = (wchar_t)u;
    if (!cp) { cp = GetConsoleOutputCP(); if (!cp) cp = 437; }
    int k = WideCharToMultiByte(cp, 0, &w, 1, ob, (int)sizeof ob, "?", &used);
    for (int i = 0; i < k; i++) putchar((unsigned char)ob[i]);
#else
    if (u < 0x80) putchar((int)u);
    else if (u < 0x800) { putchar((int)(0xC0 | (u >> 6))); putchar((int)(0x80 | (u & 0x3F))); }
    else if (u < 0x10000) {
        putchar((int)(0xE0 | (u >> 12)));
        putchar((int)(0x80 | ((u >> 6) & 0x3F)));
        putchar((int)(0x80 | (u & 0x3F)));
    } else putchar('?');
#endif
}

static void put_units(const wobj *o) {
    for (int32_t i = 0; i < o->n; i++) put_unit((unsigned long)o->v[i].i);
}

/* STDOUT IS BINARY, and WriteLine spells its own CR LF. In text mode the C runtime turns every
 * '\n' into CRLF, which is right for the line ending and WRONG for a newline INSIDE the string a
 * program printed -- the CLR writes those as bare LF, so a program printing "a\nb" left this
 * runtime one byte longer per embedded newline. Binary mode plus an explicit "\r\n" is exact in
 * both cases. */
static void con_binary(void) {
#ifdef _WIN32
    static int done;
    if (!done) {
        done = 1;
        _setmode(_fileno(stdout), _O_BINARY);
    }
#endif
}

static int i_console_out(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out, int nl) {
    con_binary();
    if (n == 0) {
        if (nl) { putchar('\r'); putchar('\n'); }
        fflush(stdout);
        memset(out, 0, sizeof *out);
        return 1;
    }
    /* `WriteLine(string format, object a, object b)` is COMPOSITE FORMATTING first and writing
     * second: there is no Console state involved and no reason to run mscorlib's own body, which
     * is what pulled `Console..cctor` in and refused `GetStdHandle` for 57 programs. Format the
     * arguments with the same intrinsic `String.Format` uses, then write the string. */
    if (n >= 2) {
        wet_ilv s9;
        memset(&s9, 0, sizeof s9);
        if (!i_str_format(vm, rt, a, n, &s9)) return 0;
        if (is_str(&s9) && obj_of(&s9)) put_units(obj_of(&s9));
        if (nl) { putchar('\r'); putchar('\n'); }
        fflush(stdout);
        memset(out, 0, sizeof *out);
        return 1;
    }
    wet_ilv v = a[0];
    /* The DECLARED parameter type, not the value's kind: `WriteLine(true)` and `WriteLine(1)`
     * both arrive as ILV_I4, and printing "1" for a bool is a wrong answer the compiler cannot
     * see. The call site records the signature just before the intrinsic runs. */
    const char *pt = (vm->ncparam >= 1) ? vm->cparam[0] : "";
    if (!strcmp(pt, "bool")) {
        printf("%s", as_i(&v) ? "True" : "False");
    } else if (!strcmp(pt, "char")) {
        put_unit((unsigned long)(uint16_t)as_i(&v));
    } else if (!strcmp(pt, "object") || !strcmp(pt, "class System.Object")) {
        if (!write_object_tostring(vm, rt, v)) return 0;
    } else if (is_str(&v)) put_units(obj_of(&v));
    else if (!strcmp(pt, "float32") || !strcmp(pt, "single")) {
        /* A Single argument arrives as an ILV_R8, since the value is a double in this runtime;
         * printing it with the double's 15 digits would answer the widening, not the float. */
        wet_ilv s;
        if (!fmt_prim(vm, rt, PRI_R4, v, &s)) return 0;
        put_units(obj_of(&s));
    } else if ((!strcmp(pt, "string") || !strcmp(pt, "object") || !strncmp(pt, "class ", 6)) &&
               !obj_of(&v) && as_i(&v) == 0) {
        /* A null that a REFERENCE parameter receives prints nothing. The slot that carries it does
         * not always keep its kind (`ldnull` into a local is a plain zero), so the DECLARED type is
         * what decides -- reading the zero as an integer printed "0" for a null string. */
    } else if (v.kind == ILV_REF && !obj_of(&v)) {
        /* A NULL REFERENCE prints nothing, whatever the parameter's declared type says. Reading
         * the zero that stands for it as an integer printed "0" where the CLR prints an empty
         * line -- `Console.WriteLine(nullString)`, which gtest-439 does through a generic field. */
    } else if (v.kind == ILV_I4) printf("%d", (int)(int32_t)v.i);
    else if (v.kind == ILV_I8) printf("%lld", (long long)v.i);
    else if (v.kind == ILV_R8) {
        wet_ilv s;
        if (!fmt_prim(vm, rt, PRI_R8, v, &s)) return 0;
        put_units(obj_of(&s));
    } else if (v.kind == ILV_REF) {
        if (obj_of(&v)) {
            if (!write_object_tostring(vm, rt, v)) return 0;
        }
        /* a null reference prints nothing and the newline is still emitted */
    } else {
        fail(vm, "Console.Write of a value whose kind this intrinsic does not model");
        return 0;
    }
    if (nl) { putchar('\r'); putchar('\n'); }
    fflush(stdout);
    memset(out, 0, sizeof *out);
    return 1;
}

static int i_console_writeline(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_console_out(vm, rt, a, n, out, 1);
}
static int i_console_write(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    return i_console_out(vm, rt, a, n, out, 0);
}

/* `callvirt object::ToString()` on a class whose runtime type OVERRIDES ToString must run the
 * override -- the CLR dispatches on the runtime type, and the intrinsic is only the fallback for
 * a type that does not override it. Without this a program printed `Boxed` where the CLR printed
 * `box(9)`: a wrong value, not a refusal, which is the kind of difference this repo treats as a
 * defect rather than a gap. Walk the type chain the way dispatch_once does. */
static int call_tostring_override(wet_ilvm *vm, wet_rt *rt, uint32_t type_row, wet_ilv self,
                                  wet_ilv *out) {
    uint32_t t = type_row;
    for (int guard = 0; t && t <= (uint32_t)rt->ntypes && guard < 64; guard++) {
        wet_netmeta_method ms_small[256];
        wet_netmeta_method *ms = NULL;
        int nm = methods_of(vm, &rt->types[t - 1], ms_small, &ms);
        if (!ms) continue;
        for (int k = 0; k < nm; k++) {
            if (strcmp(ms[k].name, "ToString") || !ms[k].rva) continue;
            const uint8_t *b = NULL;
            size_t bn = 0;
            wet_sig_method sg;
            if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &b, &bn)) continue;
            if (!wet_sig_parse_method(b, bn, &sg) || sg.nparams) continue;
            wet_ilv rv;
            memset(&rv, 0, sizeof rv);
            int rr = run_in_image(vm, vm->cur, ms[k].row, &self, 1, &rv);
            if (rr != 1) {
                fail(vm, "a ToString override did not return a value");
                return -1;
            }
            *out = rv;
            return 1;
        }
        if (ms != ms_small) free(ms);
        t = rt->ext[t];
    }
    return 0;
}

/* ---- enums ---------------------------------------------------------------------- */

typedef struct {
    char name[WET_NET_NAME_MAX];
    int64_t val;
} enum_lit;

/* Defined far below with the array element-kind helper; the "X" format needs it here. */
static uint8_t enum_underlying_kind(wet_ilvm *vm, uint32_t trow);
#define WET_ENUM_MAXLITS 128

/* An enum's literal names and values, from metadata: the FieldDef rows of the type whose
 * Constant row exists. Nothing here is culture-dependent and nothing is guessed -- these are the
 * very names the compiler wrote, which is why `Color.Green.ToString()` must answer "Green". */
static int enum_literals(wet_ilvm *vm, uint32_t trow, enum_lit *lits, int cap, int *n) {
    wet_netmeta_type t;
    if (!wet_netmeta_type_row(vm->buf, vm->len, trow, &t)) return 0;
    wet_netmeta_field flds[WET_ENUM_MAXLITS];
    int nf = wet_netmeta_fields(vm->buf, vm->len, &t, flds, cap);
    if (nf < 0) return 0;
    int k = 0;
    for (int i = 0; i < nf; i++) {
        if (!(flds[i].flags & 0x0040)) continue;          /* not a literal */
        int64_t v = 0;
        if (!wet_netmeta_field_constant(vm->buf, vm->len, flds[i].row, NULL, &v)) continue;
        snprintf(lits[k].name, sizeof lits[k].name, "%s", flds[i].name);
        lits[k].val = v;
        k++;
    }
    *n = k;
    return 1;
}

static int i_type_getenumnames(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out);

/* Enum.GetNames(Type): the static entry point. It asks the same question as the instance
 * GetEnumNames above -- which literal names does this enum declare -- so it hands the argument
 * over rather than repeating the walk. */
static int i_enum_getnames(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 1) { fail(vm, "Enum.GetNames with no argument"); return 0; }
    return i_type_getenumnames(vm, rt, a, n, out);
}

/* Enum.GetNames/GetValues reach RuntimeType.GetEnumNames, an InternalCall -- the enum's literal
 * fields are the answer, and this runtime already reads them for Enum.ToString. */
static int i_type_getenumnames(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 1) { fail(vm, "Type.GetEnumNames with no receiver"); return 0; }
    uint32_t row = 0;
    wet_rt *r2 = NULL;
    int save = 0, sw = 0;
    if (!type_marker_row(vm, a, &row, &r2, &save, &sw)) {
        fail(vm, "Type.GetEnumNames on something that is not a type handle");
        return 0;
    }
    enum_lit lits[WET_ENUM_MAXLITS];
    int nl = 0;
    int got = enum_literals(vm, row, lits, WET_ENUM_MAXLITS, &nl);
    type_marker_done(vm, save, sw);
    if (!got) { fail(vm, "Type.GetEnumNames on a type that is not an enum"); return 0; }
    wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, nl ? nl : 1, ILV_REF);
    if (!arr) { fail(vm, "out of memory"); return 0; }
    arr->rank = 1;
    arr->esz = (int32_t)sizeof(void *);
    arr->n = nl;
    for (int i = 0; i < nl; i++) {
        int64_t u[WET_NET_NAME_MAX];
        int len = (int)strlen(lits[i].name);
        for (int k = 0; k < len; k++) u[k] = (unsigned char)lits[i].name[k];
        arr->v[i] = mk_str(vm, rt, u, len);
    }
    *out = ref_of(arr);
    return 1;
}


static int enum_is_row(wet_ilvm *vm, uint32_t trow) {
    uint32_t etok = wet_netmeta_type_extends_token(vm->buf, vm->len, trow);
    char nm[WET_NET_NAME_MAX];
    return etok && wet_netmeta_token_name(vm->buf, vm->len, etok, nm, sizeof nm) &&
           !strcmp(nm, "System.Enum");
}

/* The same question asked of a type row in a NAMED image. A box made by a constrained call over
 * the program's own `enum Color` carries (row 2, image 0) while mscorlib's IL is running, so
 * testing its row against mscorlib's tables asked about a different type entirely. */
static int enum_is_row_in(wet_ilvm *vm, int img, uint32_t trow) {
    if (img < 0 || img >= vm->nimg) return 0;
    int save = vm->cur;
    if (img != save && !img_switch(vm, img)) return 0;
    int answer = enum_is_row(vm, trow);
    if (img != save) { vm->img[img].rt = vm->rt; img_switch(vm, save); }
    return answer;
}

/* Enum.ToString's four formats, as the BCL defines them: D decimal, X hex, G the name (decomposed
 * into `[Flags]` names when the type carries FlagsAttribute), F the same decomposition without
 * asking. A value with no matching literal is the number, in the requested base -- that is not an
 * approximation, it is what the framework does. */
static int enum_tostring(wet_ilvm *vm, wet_rt *rt, uint32_t trow, int64_t val, char fmt, wet_ilv *out) {
    char buf[1024];
    int bl = 0;
    char f = (fmt >= 'A' && fmt <= 'Z') ? (char)(fmt + 32) : fmt;
    if (f == 'd') {
        snprintf(buf, sizeof buf, "%lld", (long long)val);
        bl = (int)strlen(buf);
    } else if (f == 'x') {
        /* "X" is the value in the UNDERLYING type's width, zero-padded: an int32 enum of 6 prints
         * "00000006", and a negative one prints eight hex digits, not sixteen. */
        int digits = 8;
        uint8_t ek = enum_underlying_kind(vm, trow);
        if (ek == 0x04u || ek == 0x05u) digits = 2;
        else if (ek == 0x07u || ek == 0x08u) digits = 4;
        else if (ek == 0x0Au || ek == 0x0Du) digits = 16;
        unsigned long long uv = (unsigned long long)val;
        if (digits == 2) uv &= 0xFFull;
        else if (digits == 4) uv &= 0xFFFFull;
        else if (digits == 8) uv &= 0xFFFFFFFFull;
        snprintf(buf, sizeof buf, "%0*llX", digits, uv);
        bl = (int)strlen(buf);
    } else {
        enum_lit lits[WET_ENUM_MAXLITS];
        int nl = 0;
        if (!enum_literals(vm, trow, lits, WET_ENUM_MAXLITS, &nl)) {
            if (f != 'g' && f != 'f') {
                fail(vm, "Enum.ToString: this format specifier is not one of D, X, G, F");
                return 0;
            }
            snprintf(buf, sizeof buf, "%lld", (long long)val);
            bl = (int)strlen(buf);
        } else {
            int flagsmode = (f == 'f');
            if (!flagsmode)
                flagsmode = wet_netmeta_type_has_attr(vm->buf, vm->len, trow, "System.FlagsAttribute");
            if (!flagsmode) {
                /* Two literals with the SAME value have no canonical name: the CLI publishes no
                 * rule, and the framework's own answer is whichever index its binary search over
                 * the sorted literals lands on. MEASURED, and not reducible to one rule:
                 * `enum E : sbyte { a = -3, b = d, c = T2.E2.B, d }` answers "a" for -3 (the
                 * first declared) and "d" for -2 (the LAST declared) -- test-437. The first match
                 * is taken, because that is the case the corpus exercises most, and the other is
                 * recorded in docs/net-parity.md as implementation-defined rather than asserted. */
                int found = 0;
                for (int i = 0; i < nl; i++)
                    if (lits[i].val == val) {
                        snprintf(buf, sizeof buf, "%s", lits[i].name);
                        bl = (int)strlen(buf);
                        found = 1;
                        break;
                    }
                if (!found) {
                    snprintf(buf, sizeof buf, "%lld", (long long)val);
                    bl = (int)strlen(buf);
                }
            } else {
                /* NO exact-match shortcut here: a literal of its own (`All = 7`, `AB = 3`) still
                 * wins, because the walk takes the LARGEST literal that fits -- but only after a
                 * zero-valued member has had its chance, which is what the framework does. Asking
                 * for MethodAttributes.Public alone answers "PrivateScope, Public". */
                uint64_t left = (uint64_t)val;
                /* EVERY literal is a candidate, not only the single-bit ones, and the walk is from
                 * the largest value down so a composite name wins over its parts: MethodAttributes
                 * has Public = 6 and FamANDAssem = 2 / Family = 4, and taking only single bits
                 * printed "FamANDAssem, Family, HideBySig" for Public|HideBySig. The names are
                 * then emitted in ASCENDING order, which is the order the framework prints. */
                int ord[WET_ENUM_MAXLITS];
                for (int i = 0; i < nl; i++) ord[i] = i;
                for (int i = 1; i < nl; i++) {          /* insertion sort by value, ascending */
                    int k = ord[i], j = i - 1;
                    /* `>=` deliberately: two literals with the SAME value come out in REVERSE
                     * declaration order, which is where the framework's unstable sort puts the
                     * zero pair of MethodAttributes (ReuseSlot, PrivateScope) -- measured, because
                     * it decides whether value 0 answers "ReuseSlot" and whether the flags walk
                     * takes "PrivateScope". */
                    while (j >= 0 && lits[ord[j]].val >= lits[k].val) { ord[j + 1] = ord[j]; j--; }
                    ord[j + 1] = k;
                }
                int take[WET_ENUM_MAXLITS];
                memset(take, 0, sizeof take);
                /* The framework's loop breaks only at the LOWEST zero-valued member, so a SECOND
                 * zero name is taken by every value: MethodAttributes declares both
                 * PrivateScope = 0 and ReuseSlot = 0, which is why the framework prints
                 * "PrivateScope, Public" for Public and user enums with one zero name do not.
                 * Measured with a probe, not inferred. */
                for (int k = nl - 1; k >= 0; k--) {
                    int i = ord[k];
                    uint64_t lv = (uint64_t)lits[i].val;
                    if (!lv && k == 0) break;
                    if ((left & lv) == lv) { take[i] = 1; left &= ~lv; }
                }
                for (int k = 0; k < nl; k++) {
                    int i = ord[k];
                    if (!take[i]) continue;
                    int w = snprintf(buf + bl, sizeof buf - (size_t)bl, "%s%s", bl ? ", " : "",
                                     lits[i].name);
                    if (w < 0 || bl + w >= (int)sizeof buf) {
                        fail(vm, "Enum.ToString: the combined name is too long to build");
                        return 0;
                    }
                    bl += w;
                }
                if (left) {
                    int w = snprintf(buf + bl, sizeof buf - (size_t)bl, "%s%lld", bl ? ", " : "",
                                     (long long)(int64_t)left);
                    if (w < 0 || bl + w >= (int)sizeof buf) {
                        fail(vm, "Enum.ToString: the combined name is too long to build");
                        return 0;
                    }
                    bl += w;
                }
                if (val == 0 && nl) {
                    /* The framework's own sort decides which zero-valued name a 0 answers, and it
                     * puts the LAST-declared one first: MethodAttributes(0) is "ReuseSlot", not
                     * "PrivateScope". ord[0] is that literal. */
                    snprintf(buf, sizeof buf, "%s", lits[ord[0]].name);
                    bl = (int)strlen(buf);
                }
                if (!bl) {                              /* value 0 with no zero-named literal */
                    /* With MORE THAN ONE zero-valued name the framework answers the last one
                     * (MethodAttributes(0) prints "ReuseSlot", not "PrivateScope"). */
                    int found = 0;
                    for (int i = 0; i < nl; i++)
                        if (lits[i].val == 0) { snprintf(buf, sizeof buf, "%s", lits[i].name); found = 1; }
                    bl = (int)strlen(buf);
                    if (!found) { snprintf(buf, sizeof buf, "0"); bl = 1; }
                }
            }
        }
    }
have_name:
    int64_t u[1024];
    for (int i = 0; i < bl; i++) u[i] = (unsigned char)buf[i];
    *out = mk_str(vm, rt, u, bl);
    return 1;
}

/* The enum a boxed value is: its type row, when that row derives from System.Enum. */
static int box_enum_row(wet_ilvm *vm, const wobj *o, uint32_t *trow) {
    if (!o || o->kind != WOBJ_BOX || !o->type_row) return 0;
    /* The row belongs to the image that DECLARES the enum; testing it against the current image's
     * tables asked about a different type entirely, so a boxed NumberStyles or DayOfWeek was not
     * recognised as an enum at all and fell through to a ToString that could only print the type
     * name. The object records which image its row came from. */
    if (!enum_is_row_in(vm, (int)o->img, o->type_row)) return 0;
    *trow = o->type_row;
    return 1;
}

/* Enum.CompareTo(object): the underlying values' order when the argument is the same enum type,
 * greater-than-null when it is null, and ArgumentException otherwise -- Enum's own IL forwards to
 * InternalCompareTo, a native call with no body to run. */
/* Environment.CurrentManagedThreadId. mscorlib reaches it through
 * Thread.CurrentThread -> GetCurrentThreadNative, an InternalCall with no IL. A managed thread id
 * is a per-thread counter the runtime hands out on first use: measured on this machine the main
 * thread is 1 and the next thread created is 3. This runtime runs ONE thread, so 1 is not a
 * stand-in for "some id" -- it is the id that thread has, and the only use the value has in a
 * single-threaded program is the equality test an iterator's state machine performs when an
 * enumerator is reused (it must run on the thread that created it, which it always does here). */
static int i_cur_thread_id(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)vm; (void)rt; (void)a; (void)n;
    out->kind = ILV_I4;
    out->i = 1;
    out->d = 0;
    return 1;
}

static int i_enum_compareto(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "Enum.CompareTo without an argument"); return 0; }
    wobj *o = obj_of(&a[0]);
    if (!o || o->kind != WOBJ_BOX || !o->type_row || !enum_is_row(vm, o->type_row)) {
        fail(vm, "Enum.CompareTo on a value whose enum type is not known here");
        return 0;
    }
    wobj *bo = obj_of(&a[1]);
    int64_t x = as_i(&o->v[0]), y = 0;
    if (!bo && as_i(&a[1]) == 0) y = 0;                       /* null is less than any value */
    else if (bo && bo->kind == WOBJ_BOX && bo->type_row == o->type_row) y = as_i(&bo->v[0]);
    else if (!bo && (a[1].kind == ILV_I4 || a[1].kind == ILV_I8)) y = as_i(&a[1]);
    else return intrin_raise(vm, rt, "System.ArgumentException");
    out->kind = ILV_I4;
    out->i = x < y ? -1 : x > y ? 1 : 0;
    out->d = 0;
    return 1;
}

/* An enum's literals live in the metadata of the image that DECLARES it, and a program's
 * `box NumberStyles.Number` names a TypeRef whose definition is mscorlib's row. Reading the
 * literals in the caller's image asks a different table and finds nothing -- which is why a
 * framework enum printed as "System.Globalization.NumberStyles" while a program-defined one
 * printed "Green". The lookup switches to the owning image for exactly as long as it takes. */
static int enum_tostring_in(wet_ilvm *vm, wet_rt *rt, uint32_t trow, int img, int64_t val, char fmt,
                            wet_ilv *out) {
    if (img < 0 || img >= vm->nimg || img == (int)vm->cur) return enum_tostring(vm, rt, trow, val, fmt, out);
    int save = (int)vm->cur;
    vm->img[save].rt = vm->rt;
    if (!img_switch(vm, img)) return enum_tostring(vm, rt, trow, val, fmt, out);
    wet_rt *r2 = rt_get(vm);
    int ok = enum_tostring(vm, r2 ? r2 : rt, trow, val, fmt, out);
    vm->img[img].rt = vm->rt;
    img_switch(vm, save);
    return ok;
}

static int i_enum_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wobj *o = obj_of(&a[0]);
    uint32_t trow = 0;
    if (o && o->kind == WOBJ_BOX && o->type_row && enum_is_row(vm, o->type_row)) {
        trow = o->type_row;
        return enum_tostring_in(vm, rt, trow, (int)o->img, as_i(&o->v[0]), 'G', out);
    }
    fail(vm, "Enum.ToString on a value whose enum type is not known here");
    return 0;
}

static int i_enum_tostring_fmt(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2) { fail(vm, "Enum.ToString(format) without a format"); return 0; }
    wobj *o = obj_of(&a[0]);
    if (!o || o->kind != WOBJ_BOX || !o->type_row || !enum_is_row(vm, o->type_row)) {
        fail(vm, "Enum.ToString(format) on a value whose enum type is not known here");
        return 0;
    }
    int sl = str_len(&a[1]);
    if (sl != 1) {
        if (sl == 0) return i_enum_tostring(vm, rt, a, n, out);
        fail(vm, "Enum.ToString: only the single-letter formats D, X, G and F are implemented");
        return 0;
    }
    wobj *fs = obj_of(&a[1]);
    char f = (char)(fs->v[0].i & 0xFF);
    return enum_tostring_in(vm, rt, o->type_row, (int)o->img, as_i(&o->v[0]), f, out);
}

/* The full name of a (row, image) type as the CLR spells it (nested types with '+'). */
static int type_full_in(wet_ilvm *vm, int img, uint32_t row, char *out, size_t cap) {
    if (!row) return 0;
    if (img == vm->cur) return wet_netmeta_type_full_name(vm->buf, vm->len, row, out, cap);
    if (img >= 0 && img < vm->nimg)
        return wet_netmeta_type_full_name(vm->img[img].buf, vm->img[img].len, row, out, cap);
    return 0;
}

/* One generic ARGUMENT as a type token stores it: 0xFF0000ee is a primitive, anything else is a
 * (row, image) pair. */
static int enc_type_name(wet_ilvm *vm, uint32_t tk, int im, char *out, size_t cap) {
    if ((tk >> 24) == 0xFFu) {
        const char *nm = elem_full_name(tk & 0xFFu);
        if (!nm) return 0;
        snprintf(out, cap, "%s", nm);
        return 1;
    }
    /* NOT type_full_in(vm, im, tk, ...): that function's third parameter is a ROW, and handing it
     * the whole token asked for row 0x02000004 -- out of range in every image, so every generic
     * ARGUMENT written as a TypeDef failed to name itself while the open type (which the caller
     * resolved from tt->type_row) succeeded. */
    if ((tk >> 24) == 0x02u) return type_full_in(vm, im, tk & 0x00FFFFFFu, out, cap);
    int save9 = vm->cur;
    int sw9 = (im != save9);
    if (sw9 && (im < 0 || im >= vm->nimg || !img_switch(vm, im))) sw9 = 0;
    int r9 = type_name_of_token(vm, tk, out, cap);
    if (sw9) img_switch(vm, save9);
    return r9;
}

static int type_token_tostring(wet_ilvm *vm, wet_rt *rt, wobj *tt, wet_ilv *out) {
    char full[WET_NET_NAME_MAX * 2];
    if (!type_full_in(vm, (int)tt->img, tt->type_row, full, sizeof full)) return 0;
    if (tt->pri == 1 && tt->n >= 2) {
        /* Type.ToString() of an instantiation is the OPEN name plus its arguments in brackets:
         * "System.Collections.Generic.List`1[System.Int32]". FullName (assembly-qualified) is a
         * different string and is still refused. */
        char args[WET_NET_NAME_MAX * 4];
        args[0] = 0;
        int nargs = (int)tt->n / 2;
        for (int i = 0; i < nargs && i < 4; i++) {
            uint32_t tk = (uint32_t)tt->v[2 * i].i;
            int im = (int)tt->v[2 * i + 1].i;
            char one[WET_NET_NAME_MAX * 2];
            if (!enc_type_name(vm, tk, im, one, sizeof one)) return 0;
            size_t used = strlen(args);
            snprintf(args + used, sizeof args - used, "%s%s", i ? "," : "", one);
        }
        /* NOT snprintf(full, ..., full, ...): the destination and an argument would be the same
         * object, which is undefined behaviour -- gcc says so, and a name that overlaps can come
         * out garbled on another compiler. */
        char both[WET_NET_NAME_MAX * 6];
        snprintf(both, sizeof both, "%s[%s]", full, args);
        snprintf(full, sizeof full, "%s", both);
    } else {
        /* An OPEN generic's ToString lists its parameters by NAME: `typeof(List<>)` is
         * "System.Collections.Generic.List`1[T]", not "List`1". The bracket list is not part of
         * `Name` -- that stays "List`1" -- so it is added here and nowhere else. */
        const uint8_t *ib = vm->buf;
        size_t il = vm->len;
        if (tt->img >= 0 && tt->img < vm->nimg) { ib = vm->img[tt->img].buf; il = vm->img[tt->img].len; }
        char oa[WET_NET_NAME_MAX * 2];
        if (wet_netmeta_open_type_args(ib, il, tt->type_row, oa, sizeof oa) > 0 && oa[0]) {
            char both[WET_NET_NAME_MAX * 6];
            snprintf(both, sizeof both, "%s[%s]", full, oa);
            snprintf(full, sizeof full, "%s", both);
        }
    }
    int len = (int)strlen(full);
    int64_t u[WET_NET_NAME_MAX * 8];
    if (len > (int)(sizeof u / sizeof u[0])) return 0;
    len = u8_units(full, u, (int)(sizeof u / sizeof u[0]));
    *out = mk_str(vm, rt, u, len);
    return 1;
}

static int i_obj_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    wobj *o = obj_of(&a[0]);
    if (!o) { fail(vm, "NullReferenceException (ToString on null)"); return 0; }
    if (o->kind == WOBJ_STR) { *out = a[0]; return 1; }   /* String overrides it: identity */
    /* A TYPE TOKEN (`GetType()`, `typeof(X)`) is a WOBJ_BOX with ek 0xFF. Its ToString is the
     * type's full name -- the CLR prints "System.Int32" where this runtime printed a row number,
     * because the token fell through to "an object with no type row". */
    if (o->kind == WOBJ_BOX && o->ek == 0xFF) {
        if (type_token_tostring(vm, rt, o, out)) return 1;
        fail(vm, "ToString of a type token whose type is not in any loaded image");
        return 0;
    }
    /* The three value types whose ToString is a HOST SERVICE here, not mscorlib IL: a TimeSpan or
     * DateTime built by an intrinsic carries mscorlib's row, and looking that row up in the calling
     * image's metadata found no override at all -- so `"" + offset` printed the type NAME while
     * `((object)offset).ToString()` printed the value. */
    {
        /* The value may arrive as the struct itself or BOXED, and the box of a non-primitive has
         * no primitive marker -- so both shapes are unwrapped before the type is named. */
        wet_ilv inner = a[0];
        wobj *iv = o;
        if (o->kind == WOBJ_BOX && o->n > 0 && obj_of(&o->v[0])) {
            inner = o->v[0];
            iv = obj_of(&inner);
        }
        if (iv && iv->kind == WOBJ_VAL && iv->n >= 1) {
            char fq[WET_NET_NAME_MAX * 2];
            if (full_name_of(vm, iv, fq, sizeof fq)) {
                if (!strcmp(fq, "System.TimeSpan"))
                    return i_timespan_tostring_c(vm, rt, inner, "", out);
                if (!strcmp(fq, "System.DateTime")) {
                    wet_ilv aa[1];
                    aa[0] = inner;
                    return i_datetime_tostring(vm, rt, aa, 1, out);
                }
                if (!strcmp(fq, "System.DateTimeOffset"))
                    return dto_tostring_impl(vm, rt, inner, "", out);
                if (!strcmp(fq, "System.Guid"))
                    return i_guid_tostring(vm, rt, (wet_ilv[]){ inner }, 1, out);
                /* Decimal overrides ToString in mscorlib IL, and dispatching to that body here
                 * answered with the TYPE NAME -- `"x" + d` printed "xSystem.Decimal" while
                 * `d.ToString()` printed the value, because the direct call found the intrinsic
                 * and the boxed one went looking for an override that lands on ValueType. */
                if (!strcmp(fq, "System.Decimal"))
                    return i_dec_tostring(vm, rt, (wet_ilv[]){ inner }, 1, out);
            }
        }
    }
    if (o->kind == WOBJ_BOX && o->pri) return fmt_prim(vm, rt, o->pri, o->v[0], out);
    {
        uint32_t erow = 0;
        if (box_enum_row(vm, o, &erow))
            return enum_tostring_in(vm, rt, erow, (int)o->img, as_i(&o->v[0]), 'G', out);
    }
    if (o->type_row) {
        /* The row is an index into the metadata of the image the OBJECT came from: a TimeSpan
         * built by a host intrinsic carries mscorlib's row, and reading it in the calling image's
         * table named some other type -- which is how `"" + offset` printed "System.TimeSpan"
         * while `((object)offset).ToString()` printed the value. */
        wet_rt *rt2 = rt_for(vm, o->img);
        int tr = call_tostring_override(vm, rt2 ? rt2 : rt, o->type_row, a[0], out);
        if (tr < 0) return 0;
        if (tr == 1) return 1;
    }
    char full[WET_NET_NAME_MAX * 6];
    /* The row belongs to the object's OWN image: an exception allocated from mscorlib has a
     * row that means a different type in this image's table, and reading it here named the
     * wrong type (or reported one that does not exist). An object of an instantiation also
     * carries its arguments, and the name is the CLOSED one. */
    if (!obj_full_name(vm, o, full, sizeof full)) {
        char why2[192];
        snprintf(why2, sizeof why2,
                 "ToString on an object whose type row is not in any loaded image's metadata "
                 "(kind=%d row=%u img=%d ek=%02X n=%d)", (int)o->kind, (unsigned)o->type_row,
                 (int)o->img, (unsigned)o->ek, (int)o->n);
        fail(vm, why2);
        return 0;
    }
    int len = (int)strlen(full);
    int64_t u[WET_NET_NAME_MAX * 6];
    for (int i = 0; i < len; i++) u[i] = (unsigned char)full[i];
    *out = mk_str(vm, rt, u, len);
    return 1;
}

typedef struct {
    const char *type;      /* "System.String" */
    const char *method;
    int nargs;             /* declared parameters, NOT counting `this` */
    int hasthis;
    int (*fn)(wet_ilvm *, wet_rt *, wet_ilv *argv, int nargs, wet_ilv *out);
    /* 1 = this intrinsic REPLACES the method even when the method has IL. Only for a runtime
     * policy that the IL cannot express here -- Environment.GetResourceString(string) runs
     * mscorlib IL that walks CultureInfo to find a satellite assembly, and this interpreter
     * loads no satellites at all, so the neutral resource IS the answer. Every other intrinsic
     * only claims a body it can see is missing. */
    int replace_il;
} wet_intrin;

/* RuntimeHelpers.InitializeArray(Array, RuntimeFieldHandle): copy a FieldRVA blob into an
 * already-allocated array. This is what `new int[]{1,2,3,4}` compiles to (ldtoken + this call),
 * so without it no literal array of more than a few elements can exist. The blob's length is
 * not in metadata; the array's own length times its element size is what the CLR copies. */
static int i_init_array(wet_ilvm *vm, wet_rt *rt, wet_ilv *argv, int nargs, wet_ilv *out) {
    (void)rt; (void)nargs; (void)out;
    wobj *arr = obj_of(&argv[0]);
    if (!arr || arr->kind != WOBJ_ARR) {
        vm->error = "RuntimeHelpers.InitializeArray on a value that is not an array";
        return 0;
    }
    uint32_t tok = (uint32_t)argv[1].i;
    if ((tok >> 24) != 0x04) {
        vm->error = "RuntimeHelpers.InitializeArray was given a handle that is not a Field token";
        return 0;
    }
    uint32_t rva = 0;
    if (!wet_netmeta_field_rva(vm->buf, vm->len, tok & 0xFFFFFFu, &rva)) {
        vm->error = "RuntimeHelpers.InitializeArray: the field token has no FieldRVA blob";
        return 0;
    }
    size_t off = 0;
    if (!wet_netmeta_rva_to_off(vm->buf, vm->len, rva, &off)) {
        vm->error = "RuntimeHelpers.InitializeArray: the FieldRVA does not map to a file offset";
        return 0;
    }
    /* The element SIZE is the array's, not the slot's: a `char[]` from an initializer blob has
     * two-byte elements, and copying four bytes per slot read every other character from the
     * next one -- `new char[]{'w','u','b','u'}` came out `wb??`. */
    int esz = (arr->esz == 1 || arr->esz == 2 || arr->esz == 4 || arr->esz == 8) ? arr->esz
              : arr->ek == ILV_I4 ? 4 : (arr->ek == ILV_I8 || arr->ek == ILV_R8) ? 8 : 0;
    if (!esz) {
        vm->error = "RuntimeHelpers.InitializeArray: only primitive element kinds are modelled";
        return 0;
    }
    if (off + (size_t)arr->n * (size_t)esz > vm->len) {
        vm->error = "RuntimeHelpers.InitializeArray: the blob runs past the end of the image";
        return 0;
    }
    for (int i = 0; i < arr->n; i++) {
        const unsigned char *src = vm->buf + off + (size_t)i * (size_t)esz;
        memset(&arr->v[i], 0, sizeof arr->v[i]);
        if (esz == 1) arr->v[i].i = (int64_t)src[0];
        else if (esz == 2) arr->v[i].i = (int64_t)((uint32_t)src[0] | ((uint32_t)src[1] << 8));
        else if (esz == 8) {
            /* An R8 element's payload is the double, so the eight bytes go there and the cell's
             * kind says so: a `double[] { 0.1, ... }` initialised from an RVA blob printed zeros
             * because the bytes were written to the integer half of every cell. */
            memcpy(&arr->v[i].i, src, sizeof(int64_t));
            if (arr->ek == ILV_R8) {
                double dv = 0;
                memcpy(&dv, src, sizeof dv);
                arr->v[i].kind = ILV_R8;
                arr->v[i].d = dv;
                arr->v[i].i = 0;
            } else arr->v[i].kind = ILV_I8;
        }
        else if (esz == 4) {
            /* An R4 element is four bytes of FLOAT in the blob even when the cell is a double:
             * `float[] { 1.23F }` read back as 0 because those four bytes landed in the cell's
             * integer half and the cell was then read as a double. Decode it, widen it. */
            if (arr->ek == ILV_R8) {
                float fv = 0;
                memcpy(&fv, src, sizeof fv);
                arr->v[i].kind = ILV_R8;
                arr->v[i].d = (double)fv;
                arr->v[i].i = 0;
            } else {
                int32_t iv = 0;
                memcpy(&iv, src, sizeof iv);
                arr->v[i].i = (int64_t)iv;
            }
        }
        else memcpy(&arr->v[i].i, src, (size_t)esz);
        arr->v[i].kind = arr->ek;
    }
    return 1;
}

/* StringComparer.Ordinal: a comparer whose contract this runtime can meet exactly.
 *
 * Touching `StringComparer.Ordinal` runs StringComparer's static ctor, and that ctor constructs its
 * culture-aware members from `CultureInfo.InvariantCulture` -- which walks into nativeInitCultureData,
 * an InternalCall, so the sort refused before it compared a single pair. But the ordinal comparer
 * does not need any of that: `OrdinalComparer.Compare` is `string.CompareOrdinal`, defined by ECMA
 * and the BCL as a comparison of UTF-16 code units. Handing the call site a comparer object whose
 * Compare IS that comparison is not an approximation -- it is the same function the CLR runs -- and
 * the culture-aware kinds still refuse by name, because they do need a culture.
 */
static wobj *g_ordinal_cmp;

static int i_stringcomparer_ordinal(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a;
    if (n != 0) { fail(vm, "StringComparer.Ordinal takes no arguments"); return 0; }
    if (!g_ordinal_cmp) {
        g_ordinal_cmp = obj_new(vm, rt, WOBJ_CMP, 0, 0, 0);
        if (!g_ordinal_cmp) { fail(vm, "out of memory"); return 0; }
    }
    *out = ref_of(g_ordinal_cmp);
    if (getenv("WET_TRACE")) fprintf(stderr, "[ordinal] comparer handed out\n");
    return 1;
}

/* The ordinal comparison as the BCL defines its RESULT: the difference of the first unequal pair of
 * code units (so "b" vs "A" is 33, not 1), or the length difference when one string is a prefix.
 * `String.CompareTo` returns the sign, `String.CompareOrdinal` and `StringComparer.Ordinal.Compare`
 * return this difference -- a program that prints the value distinguishes them. */
static int ordinal_diff(wet_ilvm *vm, wet_ilv *a, int n, wet_ilv *out) {
    if (n < 2 || !is_str(&a[0])) { fail(vm, "an ordinal comparison on a null string"); return 0; }
    if (!is_str(&a[1])) {
        fail(vm, "ordinal comparison with an argument that is not a string: this runtime compares "
                 "strings only");
        return 0;
    }
    wobj *x = obj_of(&a[0]), *y = obj_of(&a[1]);
    int nx = x->n, ny = y->n, lim = nx < ny ? nx : ny;
    for (int k = 0; k < lim; k++) {
        int ux = (int)(x->v[k].i & 0xFFFF), uy = (int)(y->v[k].i & 0xFFFF);
        if (ux != uy) { out->kind = ILV_I4; out->i = ux - uy; out->d = 0; return 1; }
    }
    out->kind = ILV_I4; out->i = nx - ny; out->d = 0;
    return 1;
}

/* String.CompareOrdinal(string, string). */
static int i_str_compareordinal(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    if (n != 2) { fail(vm, "String.CompareOrdinal takes two strings"); return 0; }
    return ordinal_diff(vm, a, n, out);
}

/* Comparer<T>.Default for the primitives, whose Compare is the numeric one.
 *
 * mscorlib builds its comparer by reflection: CreateComparer asks whether `IComparable<T>` is
 * assignable and then MakeGenericType + Activator.CreateInstance. That machinery is not modelled
 * here. The contract for a primitive is exact and culture-free (int.CompareTo is the numeric
 * order), so answering it directly is not an approximation.
 */
/* The name behind a type token (0xFF = a primitive, 0x02 = a TypeDef row in this image), for
 * messages that have to say which type refused. A token this runtime cannot name renders empty and
 * the caller says "the element type" rather than a row number alone. */
/* ---- generic instantiations named INLINE -------------------------------------------------
 * `KeyValuePair<string,int>` written inside a signature blob (a GENERICINST, 0x15) has no
 * metadata token of its own -- only a TypeSpec row has one, and a blob need not have come from
 * one. Recording it as a zero (the old answer) made `List<KeyValuePair<K,V>>.Sort(comparison)`
 * push an EMPTY type argument and the generic call inside it refuse for want of a binding.
 * So the record is kept here and the token 0xF0|index stands for it, which is the same kind of
 * handle the CLI would hand out for an instantiation. */
#define GRECMAX 32
static struct { uint32_t klass; int8_t kimg; uint32_t a[4]; int8_t aimg[4]; int n; } g_grec[GRECMAX];
static int g_ngrec;

static int grec_index(uint32_t tok) {
    return ((tok >> 28) == 0xFu) ? (int)(tok & 0x0FFFFFFFu) : -1;
}

static void type_token_name(wet_rt *rt, uint32_t tok, char *out, size_t cap) {
    out[0] = 0;
    if ((tok >> 24) == 0xFFu) {
        switch (tok & 0xFFu) {
            case 0x08: snprintf(out, cap, "int32"); break;
            case 0x0A: snprintf(out, cap, "int64"); break;
            case 0x0B: snprintf(out, cap, "native int"); break;
            case 0x0E: snprintf(out, cap, "System.String"); break;
            default: snprintf(out, cap, "primitive 0x%02X", tok & 0xFFu); break;
        }
        return;
    }
    if ((tok >> 28) == 0xFu) {
        int gi = (int)(tok & 0x0FFFFFFFu);
        if (gi >= 0 && gi < g_ngrec) {
            char kn[2 * WET_NET_NAME_MAX];
            type_token_name(rt, g_grec[gi].klass, kn, sizeof kn);
            snprintf(out, cap, "%s<%d argument%s>", kn[0] ? kn : "?",
                     g_grec[gi].n, g_grec[gi].n == 1 ? "" : "s");
        }
        return;
    }
    if ((tok >> 24) == 0x02u) {
        uint32_t row = tok & 0x00FFFFFFu;
        if (row >= 1 && row <= rt->ntypes) {
            const wet_netmeta_type *td = &rt->types[row - 1];
            if (td->ns[0]) snprintf(out, cap, "%s.%s", td->ns, td->name);
            else snprintf(out, cap, "%s", td->name);
        }
    }
}

/* Comparer<T>.Default: a CACHED SINGLETON per type argument, and only a primitive's order is
 * actually implemented.
 *
 * Identity is the contract mscorlib itself relies on. Array.Sort(T[], int, int, IComparer<T>)
 * compares the comparer it was handed against `Comparer<T>.Default` BY REFERENCE
 * (`if (comparer == null || comparer == Comparer<T>.Default)`) before it sorts anything, so a
 * getter that refused made `List<string>.Sort(StringComparer.Ordinal)` die on a culture lookup it
 * was never going to use -- the sort had an exact comparer and the getter only had to hand back a
 * distinct object. So the getter now always answers, and Compare is the one that refuses, naming
 * the type: the CLR's own GenericComparer.Compare reaches String.CompareTo ->
 * Thread.CurrentThread.CurrentCulture for a string, and `IComparable<T>.CompareTo` through
 * reflection-built machinery for anything else.
 */
static struct { wet_rt *rt; uint32_t tok; wobj *o; } g_defcmp[16];
static int g_ndefcmp;

static wobj *default_comparer(wet_ilvm *vm, wet_rt *rt, uint32_t tok, int pri) {
    for (int k = 0; k < g_ndefcmp; k++)
        if (g_defcmp[k].tok == tok && g_defcmp[k].rt == rt) return g_defcmp[k].o;
    /* ek = 1 marks the deferred singleton: Compare refuses, identity does not. */
    wobj *c = obj_new(vm, rt, WOBJ_CMP, 0, 1, pri ? 0 : 1);
    if (!c) { fail(vm, "out of memory"); return NULL; }
    c->pri = (uint8_t)pri;
    /* The token is an index into the IMAGE it came from. Comparing later happens inside
     * mscorlib's Sort, whose current image is not that one -- resolving the token there named
     * '<>f__AnonymousType0`1', mscorlib's row 2, for the program's Color. */
    c->img = (int16_t)vm->cur;
    memset(&c->v[0], 0, sizeof c->v[0]);
    c->v[0].kind = ILV_I4;
    c->v[0].i = (int64_t)tok;
    if (pri == 0) c->ek = 1;
    if (g_ndefcmp < 16) {
        g_defcmp[g_ndefcmp].rt = rt;
        g_defcmp[g_ndefcmp].tok = tok;
        g_defcmp[g_ndefcmp].o = c;
        g_ndefcmp++;
    }
    return c;
}

/* The type a deferred comparer was built for, and whether that type is an enum. The token names
 * a row in the image that asked for the comparer, so the question is asked there. */
static int comparer_enum_row(wet_ilvm *vm, const wobj *c, uint32_t *row) {
    if (((uint32_t)c->v[0].i >> 24) != 0x02u) return 0;      /* only a TypeDef can be walked */
    int save = vm->cur, img = c->img;
    if (img < 0 || img >= vm->nimg) return 0;
    if (img == save) {
        uint32_t r0 = (uint32_t)c->v[0].i & 0xFFFFFFu;
        if (!enum_is_row(vm, r0)) return 0;
        *row = r0;
        return 1;
    }
    vm->img[save].rt = vm->rt;
    if (!img_switch(vm, img)) return 0;
    wet_rt *rt2 = rt_get(vm);
    int ise = 0;
    if (rt2 && ((uint32_t)c->v[0].i & 0xFFFFFFu) <= rt2->ntypes &&
        enum_is_row(vm, (uint32_t)c->v[0].i & 0xFFFFFFu)) {
        *row = (uint32_t)c->v[0].i & 0xFFFFFFu;
        ise = 1;
    }
    vm->img[img].rt = vm->rt;
    img_switch(vm, save);
    return ise;
}

static int i_comparer_default(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)a;
    if (n != 0) { fail(vm, "Comparer<T>.Default takes no arguments"); return 0; }
    if (vm->ntarg <= 0) {
        fail(vm, "Comparer<T>.Default: this runtime needs the instantiation argument to know what to "
                 "compare, and none is in flight");
        return 0;
    }
    uint32_t tok = vm->targ[vm->ntarg - 1].t[0];
    /* The token indexes the image that SUPPLIED the instantiation, which is not necessarily the
     * image running the getter: `Array.Sort(colors)` reaches Comparer<Color>.Default from inside
     * mscorlib, where row 2 is an anonymous type. The argument's own image is recorded with it. */
    int tok_img = vm->targ[vm->ntarg - 1].img[0];
    if (tok_img < 0) tok_img = vm->cur;
    int pri = 0;
    if ((tok >> 24) == 0xFFu) {
        switch (tok & 0xFFu) {
            case 0x08: pri = 1; break;   /* int32  */
            case 0x0A: pri = 2; break;   /* int64  */
            case 0x0B: pri = 3; break;   /* native int */
            default: break;              /* string and the rest: singleton, Compare refuses */
        }
    }
    wobj *c = default_comparer(vm, rt, tok, pri);
    if (!c) return 0;
    c->img = (int16_t)tok_img;
    *out = ref_of(c);
    if (getenv("WET_TRACE")) fprintf(stderr, "[comparer] default tok=0x%08X pri=%d\n", tok, pri);
    return 1;
}

/* Array bounds. `Array.Sort(int[])` asks GetLowerBound/GetUpperBound before it decides whether the
 * range is the whole array, and a rank-1 array's answer is exact: lower 0, upper length-1. A rank
 * above one is a layout this runtime does not model, so it refuses by name rather than answer 0 for
 * a dimension it never read. */
/* The CLR element size of the instantiation this frame is running under: `Buffer.Memmove<char>`
 * has !!0 = char in flight, and that -- not the array's internal kind -- is what says how many
 * bytes one element is. 0 means "cannot tell", and the caller refuses rather than guess. */
static int targ_elem_bytes(wet_ilvm *vm) {
    if (vm->ntarg <= 0) return 0;
    uint32_t t = vm->targ[vm->ntarg - 1].t[0];
    if ((t >> 24) != 0xFFu) return 0;
    switch (t & 0xFFu) {
        case 0x02: return 1;                                  /* boolean */
        case 0x03: return 2;                                  /* char    */
        case 0x04: case 0x05: return 1;                        /* i1, u1  */
        case 0x06: case 0x07: return 2;                        /* i2, u2  */
        case 0x08: case 0x09: case 0x0C: return 4;             /* i4, u4, r4 */
        case 0x0A: case 0x0B: case 0x0D: case 0x18: case 0x19: return 8; /* i8,u8,r8,i,u */
        case 0x0E: case 0x1C: return 8;                        /* string, object */
        default: return 0;
    }
}

/* The array an address points into, and the element index within it. Every array this runtime
 * makes is one heap object whose cells are its elements (wobj.n of them), so the search is exact
 * and the answer -- "cell 7 of THAT object" -- is what a byte copy needs. */
static wobj *array_in_heap(wet_rt *rt, wet_ilv *cell, int64_t *idx) {
    if (!rt) return NULL;
    for (int i = 0; i < rt->nheap; i++) {
        wobj *o = rt->heap[i];
        /* A string is a char sequence with the same cell layout, and `fixed (char* p = s)` hands
         * out its first character just as an array does. */
        if (!o || (o->kind != WOBJ_ARR && o->kind != WOBJ_STR) || o->n <= 0) continue;
        wet_ilv *first = &o->v[0];
        wet_ilv *last = &o->v[o->n - 1];
        if (cell >= first && cell <= last) { *idx = cell - first; return o; }
    }
    return NULL;
}

/* Every heap of the VM, not only the current image's: an array the PROGRAM allocated (a
 * StringBuilder's chunk, built in the program's image) is addressed by MSCOFRLIB's IL
 * (StringBuilder.ToString), so the runtime that is current at the copy is not the one that owns
 * the cells. Searching one heap found the source and missed the destination. */
static wobj *array_holding(wet_ilvm *vm, wet_rt *rt, const wet_ilv *addr, int64_t *idx) {
    wet_ilv *cell = cell_of(addr);
    if (!cell) return NULL;
    wobj *o = array_in_heap(rt, cell, idx);
    if (o) return o;
    for (int i = 0; i < vm->nimg; i++) {
        if (vm->img[i].rt == rt) continue;
        o = array_in_heap((wet_rt *)vm->img[i].rt, cell, idx);
        if (o) return o;
    }
    return NULL;
}

/* System.Buffer::__Memmove(dest, src, len) is InternalCall -- row 2656 of mscorlib, rva 0x0, so
 * there is no IL to run. .NET Framework's StringBuilder.ToString reaches it with two managed
 * pointers into a char[] and a length in BYTES; the public Buffer.Memmove is the IL wrapper above
 * it that decides direction when the ranges overlap.
 *
 * It is modelled exactly, not approximated: a managed pointer here IS a pointer to the cell that
 * holds an element (see ILV_ADDR), so a byte length divides by the element size to give a cell
 * count, and both addresses resolve to (array, element index). Both pointers must be into arrays,
 * the byte length must divide the element size, and the two arrays must hold the same kind of
 * element -- otherwise the refusal names what was wrong, because a copy that is off by a cell
 * produces a string that is wrong, and a wrong answer is worse than a refusal. */
static int i_buffer_memmove(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)out;
    if (n != 3) { fail(vm, "Buffer.__Memmove(dest, src, len) takes three arguments"); return 0; }
    if (getenv("WET_TRACE"))
        fprintf(stderr, "[memmove] ntarg=%d tok=0x%08X nbind=%d\n", vm->ntarg,
                vm->ntarg > 0 ? vm->targ[vm->ntarg - 1].t[0] : 0u, vm->ngbind);
    int esz = targ_elem_bytes(vm);
    if (!esz) {
        /* The non-generic overload `Memmove(ref byte, ref byte, uint)` is what StringBuilder calls:
         * the framework passes `ref char` AS a byte reference and multiplies the count by two
         * itself (`ldloc.s 6 / conv.i / ldc.i4.2 / mul`). So there is no instantiation to read the
         * element type from -- the arrays know it, because newarr recorded the size. */
        int64_t di0 = 0, si0 = 0;
        wobj *d0 = array_holding(vm, rt, &a[0], &di0);
        wobj *s0 = array_holding(vm, rt, &a[1], &si0);
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[memmove] d0=%p esz=%d n=%d / s0=%p esz=%d n=%d\n", (void *)d0,
                    d0 ? d0->esz : -1, d0 ? d0->n : -1, (void *)s0, s0 ? s0->esz : -1,
                    s0 ? s0->n : -1);
        int dz = d0 ? (d0->kind == WOBJ_STR ? 2 : d0->esz) : 0;
        int sz2 = s0 ? (s0->kind == WOBJ_STR ? 2 : s0->esz) : 0;
        if (dz && dz == sz2) esz = dz;
    }
    if (!esz) {
        fail(vm, "Buffer.Memmove: the element size of these arrays cannot be stated exactly, so a "
                 "byte count cannot be turned into a copy");
        return 0;
    }
    int64_t len = as_i(&a[2]);
    if (len < 0 || (len % esz)) {
        char why[192];
        snprintf(why, sizeof why,
                 "Buffer.__Memmove: %lld bytes is not a whole number of %d-byte elements",
                 (long long)len, esz);
        fail(vm, why);
        return 0;
    }
    int64_t didx = 0, sidx = 0;
    wobj *d = array_holding(vm, rt, &a[0], &didx);
    wobj *s = array_holding(vm, rt, &a[1], &sidx);
    if (!d || !s) {
        fail(vm, "Buffer.__Memmove: an address does not point into an array this runtime holds");
        return 0;
    }
    if (getenv("WET_TRACE"))
        fprintf(stderr, "[memmove] ek dest=0x%02X src=0x%02X len=%lld ndest=%d nsrc=%d\n",
                d->ek, s->ek, (long long)len, d->n, s->n);
    /* The destination of StringBuilder.ToString is not an array at all: the framework allocates
     * the RESULT STRING and copies the chunks into its interior through a fixed pointer, so the
     * two sides are a char[] and a string. Their internal `ek` differs because a string is not an
     * array; their ELEMENT SIZE does not, and that is what decides the copy. */
    {
        int dz = d->kind == WOBJ_STR ? 2 : d->esz;
        int sz2 = s->kind == WOBJ_STR ? 2 : s->esz;
        if (dz != sz2) {
            char why[192];
            snprintf(why, sizeof why,
                     "Buffer.__Memmove: the sides hold different-sized elements (%d -> %d bytes)",
                     sz2, dz);
            fail(vm, why);
            return 0;
        }
    }
    int64_t count = len / esz;
    if (didx + count > d->n || sidx + count > s->n) {
        char why[192];
        snprintf(why, sizeof why,
                 "Buffer.__Memmove: %lld elements at %lld/%lld do not fit (dest %d, src %d)",
                 (long long)count, (long long)didx, (long long)sidx, d->n, s->n);
        fail(vm, why);
        return 0;
    }
    memmove(&d->v[didx], &s->v[sidx], (size_t)count * sizeof(wet_ilv));
    if (getenv("WET_TRACE"))
        fprintf(stderr, "[memmove] %lld elements: dest[%lld] <- src[%lld]\n",
                (long long)count, (long long)didx, (long long)sidx);
    return 1;
}

static int i_array_lowerbound(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    wobj *arr = n >= 2 ? obj_of(&a[0]) : NULL;
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "Array.GetLowerBound on a reference that is not an array"); return 0; }
    int64_t dim = as_i(&a[1]);
    if (arr->rank > 1 || dim != 0) {
        fail(vm, "Array.GetLowerBound: only a one-dimensional array has a modelled bound");
        return 0;
    }
    out->kind = ILV_I4;
    out->i = 0;
    out->d = 0;
    return 1;
}

static int i_array_upperbound(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    wobj *arr = n >= 2 ? obj_of(&a[0]) : NULL;
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "Array.GetUpperBound on a reference that is not an array"); return 0; }
    int64_t dim = as_i(&a[1]);
    if (arr->rank > 1 || dim != 0) {
        fail(vm, "Array.GetUpperBound: only a one-dimensional array has a modelled bound");
        return 0;
    }
    out->kind = ILV_I4;
    out->i = arr->n - 1;
    out->d = 0;
    return 1;
}

static int i_array_length(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    (void)n;
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "Array.Length on a reference that is not an array"); return 0; }
    out->kind = ILV_I4;
    out->i = arr->n;
    out->d = 0;
    return 1;
}

static int i_array_getlength(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)rt;
    wobj *arr = n >= 2 ? obj_of(&a[0]) : NULL;
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "Array.GetLength on a reference that is not an array"); return 0; }
    if (arr->rank > 1) {
        fail(vm, "Array.GetLength: only a one-dimensional array has a modelled length");
        return 0;
    }
    if (as_i(&a[1]) != 0) { fail(vm, "Array.GetLength: dimension 0 is the only one this runtime has"); return 0; }
    out->kind = ILV_I4;
    out->i = arr->n;
    out->d = 0;
    return 1;
}

static const wet_intrin g_intrin[] = {
    {"<array>", "Get", 2, 1, i_arr_get, 0},
    {"<array>", "Get", 3, 1, i_arr_get, 0},
    {"<array>", "Set", 3, 1, i_arr_set, 0},
    {"<array>", "Set", 4, 1, i_arr_set, 0},
    {"<array>", "Address", 2, 1, i_arr_address, 0},
    {"<array>", "Address", 3, 1, i_arr_address, 0},
    {"System.Array", "Copy", 3, 0, i_arr_copy, 0},
    {"System.Array", "Copy", 5, 0, i_arr_copy, 0},
    /* mscorlib's own `Copy(..., bool reliable)`: six parameters, InternalCall, and the one a
     * growing List<T> reaches. */
    {"System.Array", "Copy", 6, 0, i_arr_copy, 0},
    {"System.Array", "get_Rank", 0, 1, i_arr_rank, 0},
    {"System.Array", "GetLength", 1, 1, i_arr_getlength, 0},
    {"System.Array", "get_Length", 0, 1, i_arr_length, 0},
    {"System.String", "FastAllocateString", 1, 0, i_str_fastalloc, 0},
    {"System.Environment", "get_CurrentManagedThreadId", 0, 0, i_cur_thread_id, 1},
    /* The same answer through the property that LINQ's iterators ask it through. */
    {"System.Threading.Thread", "get_ManagedThreadId", 0, 0, i_cur_thread_id, 1},
    {"System.Enum", "ToString", 0, 1, i_enum_tostring, 1},
    {"System.Enum", "CompareTo", 1, 1, i_enum_compareto, 1},
    {"System.Enum", "ToString", 1, 1, i_enum_tostring_fmt, 1},
    {"System.String", "get_Length", 0, 1, i_str_length, 0},
    {"System.String", "IsAscii", 0, 1, i_str_isascii, 0},
    {"System.String", "get_Chars", 1, 1, i_str_chars, 0},
    {"System.Decimal", "FCallAddSub", 3, 0, i_dec_addsub, 1},
    {"System.Decimal", "FCallCompare", 2, 0, i_dec_compare, 1},
    {"System.Decimal", "FCallMultiply", 2, 0, i_dec_mul, 1},
    {"System.Decimal", "FCallDivide", 2, 0, i_dec_div, 1},
    {"System.Decimal", "FCallRound", 2, 0, i_dec_round, 1},
    {"System.Decimal", "FCallRound", 3, 0, i_dec_round, 1},
    {"System.Decimal", "FCallTruncate", 1, 0, i_dec_truncate, 1},
    {"System.Decimal", "FCallFloor", 1, 0, i_dec_floor, 1},
    {"System.Decimal", "FCallToInt32", 1, 0, i_dec_toint32, 1},
    {"System.Decimal", "ToDouble", 1, 0, i_dec_todouble, 1},
    {"System.Decimal", ".ctor", 5, 1, i_dec_ctor, 1},
    {"System.Decimal", "GetHashCode", 0, 1, i_dec_gethashcode, 1},
    {"System.Decimal", "Round", 2, 0, i_dec_p_round, 1},
    {"System.Decimal", "Round", 3, 0, i_dec_p_round, 1},
    {"System.Decimal", "Truncate", 1, 0, i_dec_p_trunc, 1},
    {"System.Decimal", "Floor", 1, 0, i_dec_p_floor, 1},
    {"System.Decimal", "ToInt32", 1, 0, i_dec_p_toint32, 1},
    {"System.Decimal", "ToDouble", 1, 0, i_dec_p_todouble, 1},
    {"System.Decimal", "Add", 2, 0, i_dec_p_add, 1},
    {"System.Decimal", "Subtract", 2, 0, i_dec_p_sub, 1},
    {"System.Decimal", "Multiply", 2, 0, i_dec_p_mul, 1},
    {"System.Decimal", "Divide", 2, 0, i_dec_p_div, 1},
    {"System.Decimal", "Negate", 1, 0, i_dec_p_neg, 1},
    {"System.Decimal", "Compare", 2, 0, i_dec_compare, 1},
    {"System.Decimal", "Equals", 2, 0, i_dec_p_equals, 1},
    {"System.Decimal", "ToString", 0, 1, i_dec_tostring, 1},
    {"System.Decimal", "ToString", 1, 1, i_dec_tostring, 1},
    {"System.Decimal", "Parse", 1, 0, i_dec_parse, 1},
    {"System.Decimal", "Parse", 2, 0, i_dec_parse, 1},
    {"System.Decimal", "Parse", 3, 0, i_dec_parse, 1},
    {"System.Decimal", "TryParse", 2, 0, i_dec_tryparse, 1},
    {"System.Decimal", "TryParse", 3, 0, i_dec_tryparse, 1},
    {"System.Globalization.CultureInfo", "get_InvariantCulture", 0, 0, i_culture_invariant, 1},
    {"System.DateTime", "IsLeapSecondsSupportedSystem", 0, 0, i_datetime_leapseconds, 1},
    {"System.AppDomain", "nGetAppXFlags", 0, 0, i_appx_flags, 1},
    {"System.Environment", "nGetAppXFlags", 0, 0, i_appx_flags, 1},
    {"System.Environment", "WinRTSupported", 0, 0, i_winrt_supported, 1},
    {"System.Environment", "get_IsWindows8OrAbove", 0, 0, i_winrt_supported, 1},
    {"System.ParseNumbers", "IntToString", 5, 0, i_parsenumbers_inttostring, 1},
    {"System.TimeSpan", "ToString", 0, 1, i_timespan_tostring, 1},
    {"System.TimeSpan", "ToString", 1, 1, i_timespan_tostring, 1},
    {"System.TimeSpan", "ToString", 2, 1, i_timespan_tostring, 1},
    {"System.TimeSpan", "Parse", 1, 1, i_timespan_parse, 1},
    {"System.TimeSpan", "Parse", 2, 1, i_timespan_parse, 1},
    {"System.Globalization.CultureInfo", "get_CurrentCulture", 0, 1, i_ci_currentculture, 1},
    {"System.Globalization.CultureInfo", "get_CompareInfo", 0, 0, i_ci_compareinfo, 1},
    {"System.Globalization.CultureInfo", "get_TextInfo", 0, 0, i_ci_textinfo, 1},
    {"System.Math", "Abs", 1, 0, i_math_abs, 1},
    {"System.Math", "Min", 2, 0, i_math_min, 1},
    {"System.Math", "Max", 2, 0, i_math_max, 1},
    {"System.Math", "Sqrt", 1, 0, i_math_sqrt, 1},
    {"System.Math", "Pow", 2, 0, i_math_pow, 1},
    {"System.Math", "Floor", 1, 0, i_math_floor, 1},
    {"System.Math", "Ceiling", 1, 0, i_math_ceiling, 1},
    {"System.Math", "Truncate", 1, 0, i_math_truncate, 1},
    {"System.Math", "Round", 1, 0, i_math_round, 1},
    {"System.Math", "Round", 2, 0, i_math_round, 1},
    {"System.Math", "Sign", 1, 0, i_math_sign, 1},
    {"System.Globalization.TextInfo", "ToUpper", 1, 0, i_ti_upper, 1},
    {"System.Globalization.TextInfo", "ToLower", 1, 0, i_ti_lower, 1},
    {"System.Globalization.CompareInfo", "Compare", 2, 0, i_cmpinfo_compare, 1},
    {"System.Globalization.CompareInfo", "Compare", 3, 0, i_cmpinfo_compare, 1},
    {"System.Globalization.CompareInfo", "Compare", 4, 0, i_cmpinfo_compare, 1},
    {"System.Globalization.CompareInfo", "Compare", 5, 0, i_cmpinfo_compare, 1},
    {"System.Globalization.CultureInfo", "get_Name", 0, 1, i_ci_name, 1},
    {"System.Globalization.CultureInfo", "get_NumberFormat", 0, 1, i_ci_numberformat, 1},
    {"System.Globalization.NumberFormatInfo", "get_NumberDecimalSeparator", 0, 1, i_nf_decsep, 1},
    {"System.Globalization.NumberFormatInfo", "get_NumberGroupSeparator", 0, 1, i_nf_grpsep, 1},
    {"System.Globalization.NumberFormatInfo", "get_NegativeSign", 0, 1, i_nf_negsign, 1},
    {"System.Globalization.NumberFormatInfo", "get_PositiveSign", 0, 1, i_nf_possign, 1},
    {"System.Globalization.NumberFormatInfo", "get_PercentSymbol", 0, 1, i_nf_pct, 1},
    {"System.Globalization.NumberFormatInfo", "get_CurrencySymbol", 0, 1, i_nf_cur, 1},
    {"System.Globalization.NumberFormatInfo", "get_CurrencyDecimalSeparator", 0, 1, i_nf_curdec, 1},
    {"System.Globalization.NumberFormatInfo", "get_CurrencyGroupSeparator", 0, 1, i_nf_curgrp, 1},
    {"System.Globalization.NumberFormatInfo", "get_CurrencyDecimalDigits", 0, 1, i_nf_curdigits, 1},
    {"System.Globalization.NumberFormatInfo", "get_NumberDecimalDigits", 0, 1, i_nf_decdigits, 1},
    {"System.Globalization.NumberFormatInfo", "get_CurrencyPositivePattern", 0, 1, i_nf_curpospat, 1},
    {"System.Globalization.NumberFormatInfo", "get_CurrencyNegativePattern", 0, 1, i_nf_curnnegpat, 1},
    {"System.Globalization.NumberFormatInfo", "get_NumberNegativePattern", 0, 1, i_nf_negpat, 1},
    {"System.Globalization.NumberFormatInfo", "get_PositiveInfinitySymbol", 0, 1, i_nf_posinf, 1},
    {"System.Globalization.NumberFormatInfo", "get_NegativeInfinitySymbol", 0, 1, i_nf_neginf, 1},
    {"System.Globalization.NumberFormatInfo", "get_NaNSymbol", 0, 1, i_nf_nan, 1},
    {"System.Guid", ".ctor", 1, 0, i_guid_ctor, 1},
    {"System.Guid", ".ctor", 11, 0, i_guid_ctor, 1},
    {"System.Guid", "get_Empty", 0, 1, i_guid_empty, 1},
    {"System.Guid", "NewGuid", 0, 1, i_guid_new, 1},
    {"System.Guid", "ToString", 0, 1, i_guid_tostring, 1},
    {"System.Guid", "ToString", 1, 1, i_guid_tostring, 1},
    {"System.Guid", "ToByteArray", 0, 1, i_guid_tobytes, 1},
    {"System.Guid", "Parse", 1, 1, i_guid_parse_pub, 1},
    {"System.Guid", "TryParse", 2, 0, i_guid_tryparse_pub, 1},
    {"System.Guid", "TryParseExact", 3, 0, i_guid_tryparse_pub, 1},
    {"System.Guid", "TryParseExact", 4, 0, i_guid_tryparse_pub, 1},
    {"System.Guid", "op_Equality", 1, 0, i_guid_equals, 1},
    {"System.Guid", "op_Inequality", 1, 0, i_guid_nequals, 1},
    {"System.Guid", "Equals", 1, 0, i_guid_equals, 0},
    {"System.Guid", "CompareTo", 1, 1, i_guid_compare, 1},
    {"System.Guid", "GetHashCode", 0, 1, i_guid_hash, 1},
    {"System.DateTimeOffset", ".ctor", 1, 0, i_dto_ctor, 1},
    {"System.DateTimeOffset", ".ctor", 2, 0, i_dto_ctor, 1},
    {"System.DateTimeOffset", ".ctor", 7, 0, i_dto_ctor, 1},
    {"System.DateTimeOffset", ".ctor", 8, 0, i_dto_ctor, 1},
    {"System.DateTimeOffset", "get_Offset", 0, 1, i_dto_offset, 1},
    {"System.DateTimeOffset", "get_DateTime", 0, 1, i_dto_datetime, 1},
    {"System.DateTimeOffset", "get_UtcDateTime", 0, 1, i_dto_utcdatetime, 1},
    {"System.DateTimeOffset", "get_LocalDateTime", 0, 1, i_dto_localdatetime, 1},
    {"System.DateTimeOffset", "get_Ticks", 0, 1, i_dto_ticks, 1},
    {"System.DateTimeOffset", "get_UtcTicks", 0, 1, i_dto_utcticks, 1},
    {"System.DateTimeOffset", "get_Year", 0, 1, i_dto_year, 1},
    {"System.DateTimeOffset", "get_Month", 0, 1, i_dto_month, 1},
    {"System.DateTimeOffset", "get_Day", 0, 1, i_dto_day, 1},
    {"System.DateTimeOffset", "get_Hour", 0, 1, i_dto_hour, 1},
    {"System.DateTimeOffset", "get_Minute", 0, 1, i_dto_minute, 1},
    {"System.DateTimeOffset", "get_Second", 0, 1, i_dto_second, 1},
    {"System.DateTimeOffset", "get_Millisecond", 0, 1, i_dto_milli, 1},
    {"System.DateTimeOffset", "get_DayOfWeek", 0, 1, i_dto_dow, 1},
    {"System.DateTimeOffset", "get_DayOfYear", 0, 1, i_dto_doy, 1},
    {"System.DateTimeOffset", "get_Now", 0, 1, i_dto_now, 1},
    {"System.DateTimeOffset", "get_UtcNow", 0, 1, i_dto_utcnow, 1},
    {"System.DateTimeOffset", "get_MinValue", 0, 1, i_dto_min, 1},
    {"System.DateTimeOffset", "get_MaxValue", 0, 1, i_dto_max, 1},
    {"System.DateTimeOffset", "Add", 1, 1, i_dto_addspan, 1},
    {"System.DateTimeOffset", "AddTicks", 1, 1, i_dto_addticks, 1},
    {"System.DateTimeOffset", "AddMilliseconds", 1, 1, i_dto_addms, 1},
    {"System.DateTimeOffset", "AddSeconds", 1, 1, i_dto_adds, 1},
    {"System.DateTimeOffset", "AddMinutes", 1, 1, i_dto_addmi, 1},
    {"System.DateTimeOffset", "AddHours", 1, 1, i_dto_addh, 1},
    {"System.DateTimeOffset", "AddDays", 1, 1, i_dto_addd, 1},
    {"System.DateTimeOffset", "AddMonths", 1, 1, i_dto_addmo, 1},
    {"System.DateTimeOffset", "AddYears", 1, 1, i_dto_addy, 1},
    {"System.DateTimeOffset", "ToOffset", 1, 1, i_dto_tooffset, 1},
    {"System.DateTimeOffset", "ToUniversalTime", 0, 1, i_dto_touniversal, 1},
    {"System.DateTimeOffset", "ToLocalTime", 0, 1, i_dto_tolocal, 1},
    {"System.DateTimeOffset", "CompareTo", 1, 1, i_dto_compareto, 1},
    {"System.DateTimeOffset", "Equals", 1, 0, i_dto_equals, 0},
    {"System.DateTimeOffset", "GetHashCode", 0, 1, i_dto_gethash, 1},
    {"System.DateTimeOffset", "Subtract", 1, 1, i_dto_subtract, 0},
    {"System.DateTimeOffset", "op_Subtraction", 1, 1, i_dto_subtract, 0},
    {"System.DateTimeOffset", "op_Equality", 1, 0, i_dto_equals, 1},
    {"System.DateTimeOffset", "op_Inequality", 1, 0, i_dto_not_equal, 1},
    {"System.DateTimeOffset", "op_LessThan", 1, 0, i_dto_lt, 1},
    {"System.DateTimeOffset", "op_GreaterThan", 1, 0, i_dto_gt, 1},
    {"System.DateTimeOffset", "Parse", 1, 1, i_dto_parse_pub, 1},
    {"System.DateTimeOffset", "Parse", 2, 1, i_dto_parse_pub, 1},
    {"System.DateTimeOffset", "Parse", 3, 1, i_dto_parse_pub, 1},
    {"System.DateTimeOffset", "TryParse", 2, 0, i_dto_tryparse_pub, 1},
    {"System.DateTimeOffset", "TryParse", 3, 0, i_dto_tryparse_pub, 1},
    {"System.DateTimeOffset", "ToString", 0, 1, i_dto_tostring, 1},
    {"System.DateTimeOffset", "ToString", 1, 1, i_dto_tostring, 1},
    {"System.DateTimeOffset", "ToString", 2, 1, i_dto_tostring, 1},
    {"System.DateTime", "Parse", 1, 1, i_datetime_parse, 1},
    {"System.DateTime", "Parse", 2, 1, i_datetime_parse, 1},
    {"System.DateTime", "Parse", 3, 1, i_datetime_parse, 1},
    {"System.DateTime", "ParseExact", 3, 1, i_datetime_parseexact, 1},
    {"System.DateTime", "ParseExact", 4, 1, i_datetime_parseexact, 1},
    {"System.DateTime", "TryParse", 2, 0, i_datetime_tryparse, 1},
    {"System.DateTime", "TryParse", 3, 0, i_datetime_tryparse, 1},
    {"System.DateTime", "TryParseExact", 4, 0, i_datetime_tryparseexact, 1},
    {"System.DateTime", "TryParseExact", 5, 0, i_datetime_tryparseexact, 1},
    {"System.DateTime", "ToUniversalTime", 0, 1, i_datetime_touniversaltime, 1},
    {"System.DateTime", "ToLocalTime", 0, 1, i_datetime_tolocaltime, 1},
    {"System.DateTime", "ToString", 0, 1, i_datetime_tostring, 1},
    {"System.DateTime", "ToString", 1, 1, i_datetime_tostring, 1},
    {"System.DateTime", "ToString", 2, 1, i_datetime_tostring, 1},
    {"System.Decimal", "GetBits", 0, 1, i_dec_getbits, 1},
    {"System.Decimal", "Remainder", 2, 0, i_dec_remainder, 1},
    {"System.Text.StringBuilder", ".ctor", 1, 1, i_sb_ctor, 1},
    {"System.Text.StringBuilder", ".ctor", 2, 1, i_sb_ctor, 1},
    {"System.Text.StringBuilder", "Append", 1, 1, i_sb_append, 1},
    {"System.Text.StringBuilder", "Append", 2, 1, i_sb_append, 1},
    {"System.Text.StringBuilder", "Append", 3, 1, i_sb_append, 1},
    {"System.Text.StringBuilder", "AppendFormat", 2, 1, i_sb_appendformat, 1},
    {"System.Text.StringBuilder", "ToString", 0, 1, i_sb_tostring, 1},
    {"System.Text.StringBuilder", "get_Length", 0, 1, i_sb_length, 1},
    {"System.Text.StringBuilder", "set_Length", 1, 1, i_sb_length, 1},
    {"System.Text.StringBuilder", "get_Capacity", 0, 1, i_sb_capacity, 1},
    {"System.Text.StringBuilder", "set_Capacity", 1, 1, i_sb_capacity, 1},
    {"System.Text.StringBuilder", "Insert", 2, 1, i_sb_insert, 1},
    {"System.Text.StringBuilder", "Remove", 2, 1, i_sb_remove, 1},
    {"System.Text.StringBuilder", "Replace", 2, 1, i_sb_replace, 1},
    {"System.Text.StringBuilder", "Clear", 0, 1, i_sb_clear, 1},
    {"System.Collections.Generic.ArraySortHelper`1", "CreateArraySortHelper", 0, 0,
     i_create_sort_helper, 1},
    {"System.RuntimeTypeHandle", "CreateInstanceForAnotherGenericParameter", 2, 0,
     i_create_for_generic_param, 1},
    {"System.Threading.Interlocked", "CompareExchange", 3, 0, i_interlocked_cas, 1},
    {"System.Threading.Monitor", "Enter", 1, 0, i_mon_void, 1},
    {"System.Threading.Monitor", "Enter", 2, 0, i_mon_enter2, 1},
    {"System.Threading.Monitor", "ReliableEnter", 2, 0, i_mon_enter2, 1},
    {"System.Threading.Monitor", "Exit", 1, 0, i_mon_void, 1},
    {"System.Threading.Monitor", "Pulse", 1, 0, i_mon_void, 1},
    {"System.Threading.Monitor", "PulseAll", 1, 0, i_mon_void, 1},
    {"System.Threading.Monitor", "TryEnter", 1, 0, i_mon_try1, 1},
    {"System.Threading.Monitor", "TryEnter", 2, 0, i_mon_enter2, 1},
    {"System.Threading.Monitor", "TryEnter", 3, 0, i_mon_try1, 1},
    {"System.Threading.Monitor", "TryEnter", 4, 0, i_mon_enter4, 1},
    {"System.Delegate", "Combine", 2, 0, i_del_combine, 1},
    {"System.Delegate", "Remove", 2, 0, i_del_remove, 1},
    {"System.Delegate", "op_Equality", 2, 0, i_del_equals, 1},
    {"System.Delegate", "op_Inequality", 2, 0, i_del_nequals, 1},
    {"System.String", "Format", 2, 0, i_str_format, 0},
    {"System.String", "Format", 3, 0, i_str_format, 0},
    {"System.String", "Format", 4, 0, i_str_format, 0},
    {"System.String", "Concat", 1, 0, i_str_concat_n, 0},
    {"System.String", "Concat", 2, 0, i_str_concat_n, 0},
    {"System.String", "Concat", 3, 0, i_str_concat_n, 0},
    {"System.String", "Concat", 4, 0, i_str_concat_n, 0},
    {"System.Buffer", "__Memmove", 3, 0, i_buffer_memmove, 0},
    /* Memmove<T> is the IL wrapper over __Memmove, and the one StringBuilder actually calls. It is
     * answered here as well because THIS is where the instantiation is in flight: the intrinsic
     * runs while the call site's MethodSpec is on the type-argument stack, so !!0 = char is
     * readable. memmove itself is defined for overlapping ranges, which is the direction logic
     * the wrapper's IL exists for. */
    {"System.Buffer", "Memmove", 3, 0, i_buffer_memmove, 1},
    {"System.String", "op_Equality", 2, 0, i_str_equals2, 0},
    {"System.String", "op_Inequality", 2, 0, i_str_nequals2, 0},
    {"System.String", "Equals", 2, 0, i_str_equals2, 0},
    {"System.String", "Equals", 3, 0, i_str_equals3, 0},
    {"System.String", "Equals", 1, 1, i_str_equals1, 0},
    {"System.String", "GetHashCode", 0, 1, i_str_get_hash, 0},
    {"System.String", "Substring", 1, 1, i_str_substring, 0},
    {"System.String", "Substring", 2, 1, i_str_substring, 0},
    {"System.String", "Replace", 2, 1, i_str_replace, 0},
    {"System.String", "Split", 1, 1, i_str_split, 0},
    {"System.String", "Join", 2, 0, i_str_join, 0},
    {"System.String", "ToString", 0, 1, i_str_self, 0},
    {"System.String", "IndexOf", 1, 1, i_str_index_of, 0},
    {"System.String", "LastIndexOf", 1, 1, i_str_last_index_of, 0},
    {"System.String", "PadLeft", 1, 1, i_str_padleft, 0},
    {"System.String", "PadLeft", 2, 1, i_str_padleft, 0},
    {"System.String", "PadRight", 1, 1, i_str_padright, 0},
    {"System.String", "PadRight", 2, 1, i_str_padright, 0},
    {"System.String", "StartsWith", 1, 1, i_str_starts, 0},
    {"System.String", "EndsWith", 1, 1, i_str_ends, 0},
    {"System.String", "Contains", 1, 1, i_str_contains, 0},
    {"System.String", "CompareTo", 1, 1, i_str_compare, 0},
    {"System.String", "ToUpper", 0, 1, i_str_upper, 0},
    {"System.String", "ToUpperInvariant", 0, 1, i_str_upper, 0},
    {"System.String", "ToLower", 0, 1, i_str_lower, 0},
    {"System.String", "ToLowerInvariant", 0, 1, i_str_lower, 0},
    {"System.String", "Trim", 0, 1, i_str_trim, 0},
    {"System.String", "Trim", 1, 0, i_str_trim_chars, 0},
    {"System.String", "TrimStart", 0, 1, i_str_trimstart, 0},
    {"System.String", "TrimStart", 1, 0, i_str_trimstart, 0},
    {"System.String", "TrimEnd", 0, 1, i_str_trimend, 0},
    {"System.String", "TrimEnd", 1, 0, i_str_trimend, 0},
    {"System.Object", "ToString", 0, 1, i_obj_tostring, 0},
    {"System.Type", "GetTypeFromHandle", 1, 0, i_type_fromhandle, 0},
    /* The reflection ROW model: a method is a MethodDef row, a parameter a Param row, and the
     * metadata answers everything reflection asks about them. mscorlib's Type.GetMethod reaches
     * GetMethodImpl, which is a runtime-internal method with no IL body. */
    /* The DECLARING type is what the intrinsic table sees: mscorlib declares GetMethodImpl on
     * System.Type (RuntimeType only overrides it), and the method/parameter getters on
     * MemberInfo/MethodBase, so every declaration has to be listed. */
    {"System.Type", "GetMethodImpl", 6, 0, i_type_getmethodimpl, 1},
    {"System.RuntimeType", "GetMethodImpl", 6, 0, i_type_getmethodimpl, 1},
    {"System.Reflection.MethodBase", "GetParameters", 0, 0, i_method_getparameters, 1},
    {"System.Reflection.MethodInfo", "GetParameters", 0, 0, i_method_getparameters, 1},
    {"System.Reflection.MemberInfo", "get_Attributes", 0, 0, i_method_attributes, 1},
    {"System.Reflection.MethodBase", "get_Attributes", 0, 0, i_method_attributes, 1},
    {"System.Reflection.MethodInfo", "get_Attributes", 0, 0, i_method_attributes, 1},
    {"System.Reflection.ParameterInfo", "get_Position", 0, 0, i_param_position, 1},
    {"System.Reflection.ParameterInfo", "get_Name", 0, 0, i_type_name, 1},
    {"System.Reflection.MethodInfo", "get_Name", 0, 0, i_type_name, 1},
    {"System.Reflection.MethodBase", "get_Name", 0, 0, i_type_name, 1},
    {"System.Type", "op_Equality", 2, 0, i_type_op_eq, 0},
    {"System.Type", "op_Inequality", 2, 0, i_type_op_ne, 0},
    {"System.Type", "IsAssignableFrom", 1, 1, i_type_isassignable, 1},
    {"System.String", "InternalUseRandomizedHashing", 0, 0, i_string_randhash, 1},
    {"System.Array", "TrySZSort", 4, 0, i_array_tryszsort, 0},
    {"System.Array", "TrySZReverse", 3, 0, i_array_tryszreverse, 0},
    {"System.Array", "GetLowerBound", 1, 1, i_array_lowerbound, 1},
    {"System.Array", "GetUpperBound", 1, 1, i_array_upperbound, 1},
    {"System.Array", "get_Length", 0, 1, i_array_length, 1},
    {"System.Array", "GetLength", 1, 1, i_array_getlength, 1},
    {"System.Runtime.Versioning.BinaryCompatibility", "get_TargetsAtLeast_Desktop_V4_5", 0, 0, i_true, 1},
    {"System.String", "CompareTo", 1, 0, i_str_compareto, 1},
    {"System.String", "CompareOrdinal", 2, 0, i_str_compareordinal, 1},
    {"System.StringComparer", "get_Ordinal", 0, 0, i_stringcomparer_ordinal, 1},
    {"System.Collections.Generic.Comparer`1", "get_Default", 0, 0, i_comparer_default, 1},
    {"System.Type", "get_IsEnum", 0, 1, i_type_isenum, 1},
    {"System.Type", "IsValueTypeImpl", 0, 1, i_type_isvaluetype_impl, 1},
    {"System.Type", "IsPrimitiveImpl", 0, 1, i_type_isprimitive_impl, 1},
    {"System.Type", "IsArrayImpl", 0, 0, i_type_isarray_impl, 1},
    {"System.Type", "get_IsArray", 0, 1, i_type_isarray_impl, 1},
    {"System.Type", "get_HasElementType", 0, 1, i_type_haselement, 1},
    {"System.Type", "GetEnumUnderlyingType", 0, 1, i_type_getenumunderlying, 1},
    {"System.RuntimeType", "GetEnumUnderlyingType", 0, 1, i_type_getenumunderlying, 1},
    {"System.RuntimeType", "get_HasElementType", 0, 1, i_type_haselement, 1},
    {"System.Type", "get_IsSealed", 0, 1, i_type_issealed, 1},
    {"System.Type", "get_IsClass", 0, 1, i_type_isclass, 1},
    {"System.Type", "get_BaseType", 0, 1, i_type_basetype, 1},
    {"System.Type", "GetEnumNames", 0, 1, i_type_getenumnames, 1},
    {"System.Enum", "GetNames", 1, 0, i_enum_getnames, 1},
    {"System.Runtime.CompilerServices.RuntimeHelpers", "ProbeForSufficientStack", 0, 0,
     i_probe_stack, 1},
    {"System.Convert", "ToInt32", 1, 0, i_conv_parse_radix, 1},
    {"System.Convert", "ToInt32", 2, 0, i_conv_parse_radix, 1},
    {"System.Convert", "ToInt64", 1, 0, i_conv_parse_radix, 1},
    {"System.Convert", "ToInt64", 2, 0, i_conv_parse_radix, 1},
    {"System.Convert", "ToString", 2, 0, i_conv_tostring_radix, 1},
    {"System.Convert", "ToBase64String", 1, 0, i_conv_tobase64, 1},
    {"System.Convert", "FromBase64String", 1, 0, i_conv_frombase64, 1},
    {"System.BitConverter", "GetBytes", 1, 0, i_bc_getbytes, 1},
    {"System.BitConverter", "ToInt32", 2, 0, bc_i4, 1},
    {"System.BitConverter", "ToUInt32", 2, 0, bc_u4, 1},
    {"System.BitConverter", "ToInt16", 2, 0, bc_i2, 1},
    {"System.BitConverter", "ToUInt16", 2, 0, bc_u2, 1},
    {"System.BitConverter", "ToChar", 2, 0, bc_u2, 1},
    {"System.BitConverter", "ToInt64", 2, 0, bc_i8, 1},
    {"System.BitConverter", "ToUInt64", 2, 0, bc_i8, 1},
    {"System.BitConverter", "ToSingle", 2, 0, bc_r4, 1},
    {"System.BitConverter", "ToDouble", 2, 0, bc_r8, 1},
    {"System.String", ".ctor", 1, 1, i_string_ctor_arr, 1},
    {"System.String", ".ctor", 3, 1, i_string_ctor_arr3, 1},
    {"System.String", ".ctor", 2, 1, i_string_ctor_rep, 1},
    {"System.Text.Encoding", "get_UTF8", 0, 0, i_enc_get, 1},
    {"System.Text.Encoding", "get_ASCII", 0, 0, i_enc_get_ascii, 1},
    {"System.Text.Encoding", "get_Unicode", 0, 0, i_enc_get_unicode, 1},
    {"System.Text.Encoding", "GetBytes", 1, 1, i_enc_getbytes, 1},
    {"System.Text.Encoding", "GetString", 1, 1, i_enc_getstring, 1},
    {"System.Text.Encoding", "GetByteCount", 1, 1, i_enc_getbytecount, 1},
    {"System.Text.Encoding", "GetCharCount", 1, 1, i_enc_getcharcount, 1},
    {"System.Runtime.CompilerServices.JitHelpers", "UnsafeCast", 1, 0, i_jit_unsafe_cast, 1},
    {"System.Runtime.CompilerServices.JitHelpers", "UnsafeEnumCast", 1, 0, i_jit_unsafe_cast, 1},
    {"System.Threading.Thread", "GetCurrentThreadNative", 0, 0, i_thread_current, 1},
    {"System.Threading.Thread", "get_CurrentThread", 0, 0, i_thread_current, 1},
    {"System.Security.SecurityContext", "GetImpersonationFlowMode", 0, 0, i_impersonation_mode, 1},
    {"System.RuntimeType", "get_IsEnum", 0, 1, i_type_isenum, 1},
    {"System.Type", "GetTypeCode", 0, 1, i_type_gettypecode, 1},
    {"System.Type", "GetTypeCode", 1, 0, i_type_gettypecode, 1},
    {"System.RuntimeType", "GetTypeCode", 0, 1, i_type_gettypecode, 1},
    /* GetTypeCode is the public face and GetTypeCodeImpl the runtime half; both answer a TypeCode
     * from the same table, and mscorlib's public one calls the other. */
    {"System.RuntimeType", "GetTypeCodeImpl", 0, 1, i_type_gettypecode, 1},
    {"System.Type", "GetTypeCodeImpl", 0, 1, i_type_gettypecode, 1},
    {"System.Type", "MakeGenericType", 1, 1, i_type_makegeneric, 1},
    {"System.RuntimeType", "MakeGenericType", 1, 1, i_type_makegeneric, 1},
    {"System.Type", "get_IsGenericType", 0, 1, i_type_isgeneric, 1},
    {"System.RuntimeType", "get_IsGenericType", 0, 1, i_type_isgeneric, 1},
    {"System.Type", "GetGenericTypeDefinition", 0, 1, i_type_getgenericdef, 1},
    {"System.RuntimeType", "GetGenericTypeDefinition", 0, 1, i_type_getgenericdef, 1},
    {"System.Type", "GetGenericArguments", 0, 1, i_type_getgenericargs, 1},
    {"System.RuntimeType", "GetGenericArguments", 0, 1, i_type_getgenericargs, 1},
    {"System.RuntimeType", "IsAssignableFrom", 1, 1, i_type_isassignable, 1},
    {"System.Object", "GetType", 0, 1, i_obj_gettype, 0},
    /* `Name` and `FullName` are declared on MemberInfo, not on Type, so a callvirt to them
     * names MemberInfo as its parent -- a table keyed only on System.Type missed every one. */
    /* Every arity of the lookup, because the extra parameters are a culture and a "look in
     * satellite assemblies" flag -- and this runtime loads no satellites, so the neutral text
     * is the only text there is. Ignoring them is the same answer the CLR gives on a machine
     * with no satellite installed. */
    {"System.Environment", "GetResourceString", 1, 0, i_env_resstring, 1},
    {"System.Environment", "GetResourceString", 2, 0, i_env_resstring, 1},
    {"System.Environment", "GetResourceString", 3, 0, i_env_resstring, 1},
    {"System.Environment", "GetResourceFromDefault", 1, 0, i_env_resstring, 1},
    {"System.Reflection.MemberInfo", "get_Name", 0, 1, i_type_name, 0},
    {"System.Reflection.MemberInfo", "get_FullName", 0, 1, i_type_fullname, 0},
    {"System.Reflection.MemberInfo", "ToString", 0, 1, i_type_fullname, 0},
    {"System.Type", "get_Name", 0, 1, i_type_name, 0},
    {"System.Type", "get_FullName", 0, 1, i_type_fullname, 0},
    {"System.Type", "ToString", 0, 1, i_type_fullname, 0},
    {"System.Int32", "ToString", 0, 1, i_i32_tostring, 0},
    {"System.Int32", "ToString", 1, 1, i_num_tostring_fmt, 1},
    {"System.Int32", "Parse", 1, 0, i_i32_parse, 1},
    {"System.Int32", "Parse", 2, 0, i_i32_parse_style, 1},
    {"System.Int32", "Parse", 3, 0, i_i32_parse_style, 1},
    {"System.Int64", "Parse", 2, 0, i_i64_parse_style, 1},
    {"System.Int64", "Parse", 3, 0, i_i64_parse_style, 1},
    {"System.Int64", "Parse", 1, 0, i_i64_parse, 1},
    {"System.Double", "Parse", 1, 0, i_dbl_parse, 1},
    {"System.Double", "Parse", 2, 0, i_dbl_parse, 1},
    {"System.Double", "Parse", 3, 0, i_dbl_parse, 1},
    {"System.Double", "TryParse", 2, 0, i_dbl_tryparse, 1},
    {"System.Double", "TryParse", 3, 0, i_dbl_tryparse, 1},
    {"System.Double", "TryParse", 4, 0, i_dbl_tryparse, 1},
    {"System.Single", "Parse", 1, 0, i_flt_parse, 1},
    {"System.Single", "Parse", 2, 0, i_flt_parse, 1},
    {"System.Single", "Parse", 3, 0, i_flt_parse, 1},
    {"System.Single", "TryParse", 2, 0, i_flt_tryparse, 1},
    {"System.Single", "TryParse", 3, 0, i_flt_tryparse, 1},
    {"System.Single", "TryParse", 4, 0, i_flt_tryparse, 1},
    {"System.Int64", "ToString", 1, 1, i_num_tostring_fmt, 1},
    {"System.Double", "ToString", 1, 1, i_num_tostring_fmt, 1},
    {"System.IFormattable", "ToString", 2, 1, i_iformattable_tostring, 1},
    {"System.Double", "ToString", 2, 1, i_num_tostring_fmt2_d, 1},
    {"System.Single", "ToString", 2, 1, i_num_tostring_fmt2_f, 1},
    {"System.Int32", "ToString", 2, 1, i_num_tostring_fmt2_d, 1},
    {"System.Int64", "ToString", 2, 1, i_num_tostring_fmt2_d, 1},
    {"System.Single", "ToString", 0, 1, i_flt_tostring_fmt, 1},
    {"System.Single", "ToString", 1, 1, i_flt_tostring_fmt, 1},
    {"System.Int64", "ToString", 0, 1, i_i64_tostring, 0},
    {"System.UInt32", "ToString", 0, 1, i_u32_tostring, 0},
    {"System.UInt64", "ToString", 0, 1, i_u64_tostring, 0},
    {"System.SByte", "ToString", 0, 1, i_i8_tostring, 0},
    {"System.Byte", "ToString", 0, 1, i_u8_tostring, 0},
    {"System.Int16", "ToString", 0, 1, i_i16_tostring, 0},
    {"System.UInt16", "ToString", 0, 1, i_u16_tostring, 0},
    {"System.Boolean", "ToString", 0, 1, i_bool_tostring, 0},
    {"System.Boolean", "Parse", 1, 0, i_bool_parse, 1},
    {"System.Char", "ToString", 0, 1, i_ch_tostring, 0},
    {"System.Console", "WriteLine", 0, 0, i_console_writeline, 0},
    {"System.Console", "WriteLine", 1, 0, i_console_writeline, 0},
    /* composite formatting: (format, arg0), (format, arg0, arg1), (format, arg0, arg1, arg2) */
    {"System.Console", "WriteLine", 2, 0, i_console_writeline, 0},
    {"System.Console", "WriteLine", 3, 0, i_console_writeline, 0},
    {"System.Console", "WriteLine", 4, 0, i_console_writeline, 0},
    {"System.Console", "Write", 2, 0, i_console_write, 0},
    {"System.Console", "Write", 3, 0, i_console_write, 0},
    {"System.Console", "Write", 4, 0, i_console_write, 0},
    {"System.Console", "Write", 0, 0, i_console_write, 0},
    {"System.Console", "Write", 1, 0, i_console_write, 0},
    {"System.Double", "ToString", 0, 1, i_dbl_tostring, 0},
    {"System.Single", "ToString", 0, 1, i_flt_tostring, 0},
    {"System.Runtime.CompilerServices.RuntimeHelpers", "InitializeArray", 2, 0, i_init_array, 0},
};

/* Record the call site's declared parameter types for the intrinsic about to run. */
static void set_cparams(wet_ilvm *vm, const wet_sig_method *sg) {
    vm->ncparam = (int)sg->nparams;
    if (vm->ncparam > 8) vm->ncparam = 8;
    for (int i = 0; i < vm->ncparam; i++)
        snprintf(vm->cparam[i], sizeof vm->cparam[i], "%s", sg->params[i]);
}

static int intrin_find(const char *type, const char *method, int nparams) {
    for (size_t i = 0; i < sizeof g_intrin / sizeof g_intrin[0]; i++) {
        if (strcmp(g_intrin[i].type, type) || strcmp(g_intrin[i].method, method)) continue;
        if (g_intrin[i].nargs != nparams) continue;
        return (int)i + 2;                     /* 0 = none, 1 = Object::.ctor no-op */
    }
    return 0;
}

/* Console.Write(object): the argument's own ToString, which for a type this runtime implements is
 * the intrinsic of that name. Anything else still refuses -- a virtual call would need the
 * receiver's IL, which is exactly what "has its own implementation" means here. */
static int write_object_tostring(wet_ilvm *vm, wet_rt *rt, wet_ilv v) {
    wobj *o = obj_of(&v);
    if (!o && v.kind == ILV_ADDR) {
        wet_ilv *c = cell_of(&v);
        if (c) o = obj_of(c);
    }
    if (!o) return 1;                                   /* null prints nothing */
    /* A TYPE TOKEN (`typeof(X)`, `GetType()`) prints through the same name builder as
     * `Type.ToString()`: an instantiation carries its arguments, an OPEN generic its parameter
     * names. Falling through to the plain full name printed "Foo`1" where the CLR prints
     * "Foo`1[T]". */
    if (o->kind == WOBJ_BOX && o->ek == 0xFF) {
        wet_ilv s;
        memset(&s, 0, sizeof s);
        if (!type_token_tostring(vm, rt, o, &s)) return 0;
        put_units(obj_of(&s));
        return 1;
    }
    uint32_t row = o->type_row;
    int img = (int)o->img;
    if (!row && o->kind == WOBJ_BOX && o->n > 0) {
        row = o->v[0].kind == ILV_REF ? 0 : 0;
    }
    if (!row) {
        /* a boxed primitive with no row prints its value */
        if (o->kind == WOBJ_BOX && o->pri) {
            wet_ilv s;
            if (!fmt_prim(vm, rt, o->pri, o->v[0], &s)) return 0;
            put_units(obj_of(&s));
            return 1;
        }
        /* A STRING prints its characters whether or not anything recorded a type row for it: the
         * row is only ever used to find an override of ToString, and String.ToString is itself.
         * A string built by an intrinsic (or one that arrived through a `params object[]` slot)
         * carries no row, and refusing to print it refused 14 programs that were printing a
         * string. */
        if (o->kind == WOBJ_STR) {
            put_units(o);
            return 1;
        }
        if (o->kind == WOBJ_ARR) {
            /* An array prints as its TYPE: `Console.WriteLine(new int[3])` is "System.Int32[]".
             * The element's row is all that is needed, and it is the row the array carries. */
            char an[2 * WET_NET_NAME_MAX + 2];
            an[0] = 0;
            int sv8 = vm->cur;
            int sw8 = 0;
            if (o->etok) {
                int ti8 = (int)o->eimg;
                if (ti8 != sv8) { vm->img[sv8].rt = vm->rt; if (img_switch(vm, ti8)) sw8 = 1; }
                if (!type_name_of_token(vm, (uint32_t)o->etok, an, sizeof an)) an[0] = 0;
                if (sw8) { vm->img[ti8].rt = vm->rt; img_switch(vm, sv8); sw8 = 0; }
            }
            if (!an[0] && o->type_row) {
                if (o->img != sv8) { vm->img[sv8].rt = vm->rt; if (img_switch(vm, (int)o->img)) sw8 = 1; }
                if (!wet_netmeta_type_full_name(vm->buf, vm->len, o->type_row, an, sizeof an)) an[0] = 0;
                if (sw8) { vm->img[o->img].rt = vm->rt; img_switch(vm, sv8); sw8 = 0; }
            }
            if (an[0]) {
                char full8[2 * WET_NET_NAME_MAX + 8];
                snprintf(full8, sizeof full8, "%s[]", an);
                for (char *q = full8; *q; q++) put_unit((unsigned long)(unsigned char)*q);
                return 1;
            }
        }
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[write] kind=%d pri=%u row=%u n=%d img=%u\n", (int)o->kind,
                    (unsigned)o->pri, o->type_row, o->n, (unsigned)o->img);
        fail(vm, "Console.Write of an object with no type row and no known formatting");
        return 0;
    }
    char fq[2 * WET_NET_NAME_MAX + 2];
    int save = vm->cur;
    if (img < vm->nimg && img != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, img)) return 0;
    }
    /* An enum prints its NAME, which is a fact about the enum's own metadata -- the static
     * literal fields -- not about any ToString this runtime would have to implement. A boxed
     * DayOfWeek is the ordinary case: `Console.WriteLine(d.DayOfWeek)` reaches here. */
    if (o->kind == WOBJ_BOX && enum_is_row(vm, row)) {
        wet_ilv s;
        memset(&s, 0, sizeof s);
        int es = enum_tostring(vm, rt, row, as_i(&o->v[0]), 'G', &s);
        if (img < vm->nimg && img != save) {
            vm->img[img].rt = vm->rt;
            img_switch(vm, save);
        }
        if (!es) return 0;
        if (!is_str(&s)) { fail(vm, "Console.Write: the enum's name did not come back as a string"); return 0; }
        put_units(obj_of(&s));
        return 1;
    }
    int named = wet_netmeta_token_name(vm->buf, vm->len, 0x02000000u | row, fq, sizeof fq);
    int sid = named ? intrin_find(fq, "ToString", 0) : 0;
    if (img < vm->nimg && img != save) {
        vm->img[img].rt = vm->rt;
        img_switch(vm, save);
    }
    if (!sid) {
        /* No intrinsic answers this type's ToString, so run the override the type itself
         * declares: TimeSpan's is ordinary IL, and it was only ever refused because a
         * floating-point .un branch stood in front of it. */
        int save2 = vm->cur;
        if (img < vm->nimg && img != save2) {
            vm->img[save2].rt = vm->rt;
            if (!img_switch(vm, img)) return 0;
        }
        wet_rt *rt2 = rt_get(vm);
        /* A value type's ToString takes `this` as a managed pointer, the way unbox.any would
         * hand it over: the box already holds the struct, so the address of that slot is it. */
        wet_ilv self = v;
        wobj *bo2 = obj_of(&v);
        if (bo2 && bo2->kind == WOBJ_BOX && bo2->n > 0 && bo2->v[0].kind == ILV_REF)
            self = addr_of(&bo2->v[0]);
        wet_ilv tv;
        memset(&tv, 0, sizeof tv);
        int tr = rt2 ? call_tostring_override(vm, rt2, row, self, &tv) : 0;
        if (img < vm->nimg && img != save2) {
            vm->img[img].rt = vm->rt;
            img_switch(vm, save2);
        }
        if (tr < 0) return 0;
        if (tr == 1) {
            if (!is_str(&tv)) {
                fail(vm, "Console.Write: the object's ToString did not answer a string");
                return 0;
            }
            put_units(obj_of(&tv));
            return 1;
        }
        /* No override anywhere in the chain -- which is exactly Object.ToString and
         * ValueType.ToString, both InternalCall -- and their answer is the type's FULL NAME. So
         * `Console.WriteLine(new MyClass())` prints "App+MyClass" instead of nothing. Refusing
         * here was refusing to implement a documented default. */
        char nm9[WET_NET_NAME_MAX * 6];
        if (row && obj_full_name(vm, o, nm9, sizeof nm9)) {
            int64_t u9[WET_NET_NAME_MAX * 6];
            int len9 = u8_units(nm9, u9, (int)(sizeof u9 / sizeof u9[0]));
            wet_ilv s9 = mk_str(vm, rt, u9, len9);
            put_units(obj_of(&s9));
            return 1;
        }
        fail(vm, "Console.Write of an object whose ToString this runtime does not implement");
        return 0;
    }
    wet_ilv argv[2];
    argv[0] = v;
    wet_ilv rv;
    memset(&rv, 0, sizeof rv);
    int rs = g_intrin[sid - 2].fn(vm, rt, argv, 1, &rv);
    if (rs != 1) return 0;
    if (!is_str(&rv)) { fail(vm, "Console.Write: the object's ToString did not answer a string"); return 0; }
    put_units(obj_of(&rv));
    return 1;
}


/* ---- images ---------------------------------------------------------------------
 * The interpreter runs one image at a time. `vm->buf/len/rt` are the CURRENT image; a call into
 * another assembly swaps them, runs the callee to completion and swaps back. A frame captured
 * its own buffer when it started, so nothing it does afterwards can observe another image.
 */

static void img_seed(wet_ilvm *vm) {
    if (vm->nimg) return;
    vm->img[0].buf = vm->buf;
    vm->img[0].len = vm->len;
    vm->img[0].rt = vm->rt;
    vm->nimg = 1;
    vm->cur = 0;
}

int wet_ilvm_add_image(wet_ilvm *vm, const uint8_t *buf, size_t len) {
    if (!vm || !buf || !len) return -1;
    img_seed(vm);
    if (vm->nimg >= WET_ILVM_IMAGES) return -1;
    vm->img[vm->nimg].buf = buf;
    vm->img[vm->nimg].len = len;
    vm->img[vm->nimg].rt = NULL;
    return vm->nimg++;
}

static int img_switch(wet_ilvm *vm, int idx) {
    if (idx < 0 || idx >= vm->nimg) return 0;
    vm->img[vm->cur].rt = vm->rt;
    vm->cur = idx;
    vm->buf = vm->img[idx].buf;
    vm->len = vm->img[idx].len;
    vm->rt = vm->img[idx].rt;
    return 1;
}

/* The metadata-derived runtime for ANY image: built on first use and cached in the same slot
 * run_in_image caches its own, so an object allocated for image k and an object k's own IL
 * touches agree on slot numbering. */
static wet_rt *rt_for(wet_ilvm *vm, int img) {
    if (img == vm->cur) return rt_get(vm);
    if (img < 0 || img >= vm->nimg) return NULL;
    if (vm->img[img].rt) return (wet_rt *)vm->img[img].rt;
    int save = vm->cur;
    if (!img_switch(vm, img)) return NULL;
    wet_rt *r = rt_get(vm);
    vm->img[img].rt = r;
    img_switch(vm, save);
    return r;
}

/* Resolve a type by namespace and name in another image, then a method on it by name and
 * signature. Returns 1 and fills owner/row when both are found there. */
/* One argument of a generic instantiation, in the encoding `targ` uses: 0xFF0000ee a primitive
 * element type, 0x02000000|row a TypeDef row whose image lands in `*img`. An argument this
 * runtime cannot name -- a nested instantiation, an array, a byref -- comes back 0, and `!T` for
 * it refuses by name rather than inventing a type. */
/* Is this token a TypeSpec naming System.Nullable`1<...>? If so, its single type argument is the
 * one that matters, because `box Nullable<T>` is not a box of the struct at all: the CLI says a
 * nullable with a value boxes as the VALUE, and a nullable with no value boxes as a null
 * reference. `object o = a;` on `int? a = 5` is a boxed int32, and `o.ToString()` must answer
 * "5" -- the struct's own ToString would answer "5" too, but `o is int` would be false and the
 * hash would be the struct's. */
static int nullable_spec(wet_ilvm *vm, uint32_t token, uint32_t *inner, int8_t *inner_img) {
    if (((token >> 24) & 0xFF) != 0x1B) return 0;
    const uint8_t *tb = NULL;
    size_t tbn = 0;
    if (!wet_netmeta_typespec_blob(vm->buf, vm->len, token & 0xFFFFFFu, &tb, &tbn)) return 0;
    if (tbn < 2 || tb[0] != 0x15 || (tb[1] != 0x11 && tb[1] != 0x12)) return 0;
    size_t o = 2;
    uint32_t ctok = 0;
    if (!rd_cu(tb, tbn, &o, &ctok)) return 0;
    /* A compressed TypeDefOrRef is a 2-bit tag and a 30-bit row (II.23.2.8), NOT a token:
     * tag 0 = TypeDef, 1 = TypeRef, 2 = TypeSpec in the LOW TWO BITS, the row above them, and
     * the token tables they mean are 0x02, 0x01 and 0x1B. Reading the tag from the high bits
     * looked up TypeDef row 0x25 and matched nothing, so every `box Nullable<T>` fell through to
     * the struct box. */
    uint32_t tag = ctok & 0x3u, row = ctok >> 2;
    if (!row || tag > 2) return 0;
    uint32_t full = ((tag == 0 ? 0x02u : tag == 1 ? 0x01u : 0x1Bu) << 24) | row;
    char nm[WET_NET_NAME_MAX];
    if (!wet_netmeta_token_name(vm->buf, vm->len, full, nm, sizeof nm)) return 0;
    if (strcmp(nm, "System.Nullable`1")) return 0;
    uint32_t argc = 0;
    if (!rd_cu(tb, tbn, &o, &argc) || argc != 1) return 0;
    int8_t im = (int8_t)vm->cur;
    uint32_t t = decode_type_arg(vm, tb, tbn, &o, &im);
    if (!t) return 0;
    *inner = t;
    *inner_img = im;
    return 1;
}

/* The type arguments of a GENERICINST TypeSpec: [0x15][VALUETYPE|CLASS][tok][argc][args...].
 * `constrained. Nullable`1<int32>` needs them as the instantiation in flight, because the method it
 * dispatches to (Nullable`1::ToString) opens with `constrained. !0` -- inside the generic type, and
 * with nothing pushed, that prefix has no layout to name and the call is refused. */
static int genericinst_args(wet_ilvm *vm, const uint8_t *tb, size_t tn, uint32_t *t, int8_t *img,
                            int max, int *n) {
    *n = 0;
    if (tn < 2 || tb[0] != 0x15) return 0;
    size_t o = 1;
    if (tb[o] != 0x11 && tb[o] != 0x12) return 0;
    o++;
    uint32_t tok = 0;
    if (!rd_cu(tb, tn, &o, &tok)) return 0;
    (void)tok;
    uint32_t argc = 0;
    if (!rd_cu(tb, tn, &o, &argc)) return 0;
    if ((int)argc > max) return 0;
    for (uint32_t i = 0; i < argc; i++) {
        int8_t im = (int8_t)vm->cur;
        uint32_t a = decode_type_arg(vm, tb, tn, &o, &im);
        if (!a) return 0;
        t[i] = a;
        img[i] = im;
    }
    *n = (int)argc;
    return 1;
}

static uint32_t decode_type_arg(wet_ilvm *vm, const uint8_t *tb, size_t tn, size_t *o, int8_t *img) {
    *img = (int8_t)vm->cur;
    if (*o >= tn) return 0;
    uint8_t e = tb[(*o)++];
    switch (e) {
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08: case 0x09:
    case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x18: case 0x19: case 0x1C:
        return 0xFF000000u | e;

    case 0x11: case 0x12: {
        uint32_t coded = 0;
        if (!rd_cu(tb, tn, o, &coded)) return 0;
        uint32_t kind = coded & 3, row = coded >> 2;
        if (kind == 0) return 0x02000000u | row;              /* a TypeDef of this image */
        if (kind == 1) {                                       /* a TypeRef: find its own image */
            char tns2[WET_NET_NAME_MAX], tnm2[WET_NET_NAME_MAX];
            uint32_t trow2 = 0;
            int timg2 = vm->cur;
            if (wet_netmeta_typeref_name(vm->buf, vm->len, row, tns2, sizeof tns2, tnm2,
                                         sizeof tnm2) &&
                type_row_of_name(vm, tns2, tnm2, &trow2, &timg2, NULL, 0)) {
                *img = (int8_t)timg2;
                return 0x02000000u | trow2;
            }
        }
        return 0;
    }
    case 0x15: {                                               /* GENERICINST: List<int32> */
        uint32_t coded = 0, argc2 = 0;
        /* `15 <class> <argc> <arg>*` and `<class>` is a FULL type encoding: an 0x11 VALUETYPE or
         * 0x12 CLASS byte, THEN the compressed coded token. Reading the token straight after 0x15
         * took 0x11 for the coded token and 0x11 again as an argument count of 17, so
         * `KeyValuePair<string,int>` inside `List<...>` decoded to nothing. */
        if (*o >= tn) return 0;
        uint8_t cform = tb[(*o)++];
        if (cform != 0x11 && cform != 0x12) return 0;
        if (!rd_cu(tb, tn, o, &coded) || !rd_cu(tb, tn, o, &argc2) || argc2 > 4) return 0;
        uint32_t kind = coded & 3, row = coded >> 2;
        uint32_t klass = 0;
        int8_t kimg = (int8_t)vm->cur;
        if (kind == 0) klass = 0x02000000u | row;
        else if (kind == 1) {
            char tns2[WET_NET_NAME_MAX], tnm2[WET_NET_NAME_MAX];
            uint32_t trow2 = 0;
            int timg2 = vm->cur;
            if (wet_netmeta_typeref_name(vm->buf, vm->len, row, tns2, sizeof tns2, tnm2,
                                         sizeof tnm2) &&
                type_row_of_name(vm, tns2, tnm2, &trow2, &timg2, NULL, 0)) {
                klass = 0x02000000u | trow2;
                kimg = (int8_t)timg2;
            }
        }
        if (!klass || g_ngrec >= GRECMAX) {
            /* skip the arguments so the caller stays aligned */
            for (uint32_t i = 0; i < argc2; i++) { int8_t ign = 0; (void)decode_type_arg(vm, tb, tn, o, &ign); }
            return 0;
        }
        int gi = g_ngrec++;
        g_grec[gi].klass = klass;
        g_grec[gi].kimg = kimg;
        g_grec[gi].n = (int)argc2;
        for (uint32_t i = 0; i < argc2; i++) {
            int8_t aim = (int8_t)vm->cur;
            g_grec[gi].a[i] = decode_type_arg(vm, tb, tn, o, &aim);
            g_grec[gi].aimg[i] = aim;
        }
        return 0xF0000000u | (uint32_t)gi;
    }
    case 0x0F: case 0x1D: {                                    /* PTR / SZARRAY: skip the element */
        int8_t dummy2 = 0;
        (void)decode_type_arg(vm, tb, tn, o, &dummy2);
        return 0;
    }
    case 0x13: case 0x1E: {                                    /* VAR / MVAR: a parameter of one */
        uint32_t idx2 = 0;
        if (!rd_cu(tb, tn, o, &idx2)) return 0;
        /* `EqualityComparer<TKey>.get_Default` is reached with the argument `!0`, so this
         * instantiation's argument IS the one already in flight. Substituting it is what lets
         * `typeof(TKey)` inside Dictionary<int,string> answer Int32. */
        /* ECMA-335 II.23.2.8: `!0` is a parameter of the TYPE, `!!0` of the METHOD. The two stacks
         * were the other way round, so `box !0` inside `Foo<T>` asked for the method's arguments,
         * found none, and left the VARIABLE unresolved -- gtest-134's `int?` boxed as an untyped
         * struct. The other stack stays as a fallback, because a frame can be entered with only one
         * of the two recorded. */
        if (e == 0x13 && vm->ntarg > 0 && (int)idx2 < vm->targ[vm->ntarg - 1].n) {
            *img = vm->targ[vm->ntarg - 1].img[idx2];
            return vm->targ[vm->ntarg - 1].t[idx2];
        }
        if (e == 0x1E && vm->ngbind > 0 && (int)idx2 < vm->gbind[vm->ngbind - 1].n) {
            *img = vm->gbind[vm->ngbind - 1].img[idx2];
            return vm->gbind[vm->ngbind - 1].t[idx2];
        }
        return 0;
    }
    default:
        return 0;
    }
}

/* Does image `idx`'s type ROW `tyrow` itself declare a method of this name and arity with a
 * body? Used to decide whether an object-wide intrinsic like `Object::ToString` is really the
 * answer or only the fallback: a type with its own override must get it, a type without one must
 * not be sent down Object's IL, whose GetType()-based answer is not what a value type can give. */
/* Find a method on a TypeDef row by NAME and arity in a given image (with a body). Used where
 * the caller has no call-site signature to match -- a comparer for a program type calls that
 * type's `CompareTo(T)` by contract, not by a metadata token. */
/* Does the type at (img,row) derive, at any depth, from the type named `target`? The base chain
 * can cross images, and a base is a TypeDef token in the same image or a TypeRef by name. */
static int type_derives_from(wet_ilvm *vm, int img, uint32_t row, const char *target) {
    int save = vm->cur;
    int cur = img;
    uint32_t r = row;
    int answer = 0;
    for (int depth = 0; depth < 32 && r && !answer; depth++) {
        /* A walk that leaves the image switched resolves the CALLER's next token against the
         * wrong tables: that is how `Action both = a + b;` turned the following
         * Interlocked.CompareExchange<Action> into a MemberRef of mscorlib's row 64. */
        if (cur < 0 || cur >= vm->nimg || !img_switch(vm, cur)) break;
        char fq[2 * WET_NET_NAME_MAX + 2];
        if (!wet_netmeta_token_name(vm->buf, vm->len, 0x02000000u | r, fq, sizeof fq)) break;
        if (!strcmp(fq, target)) { answer = 1; break; }
        uint32_t etok = wet_netmeta_type_extends_token(vm->buf, vm->len, r);
        if (!etok) break;
        uint32_t r2 = 0;
        int i2 = cur;
        if (!open_type_of_token(vm, etok, &r2, &i2)) break;
        r = r2; cur = i2;
    }
    if (save != vm->cur && save >= 0 && save < vm->nimg) img_switch(vm, save);
    return answer;
}

static int find_method_in_image_by_name(wet_ilvm *vm, int img, uint32_t tyrow, const char *mname,
                                        int nparams, uint32_t *row_out, int *img_out,
                                        char *why, size_t whycap) {
    if (img < 0 || img >= vm->nimg) return 0;
    int save = vm->cur;
    if (img != save && !img_switch(vm, img)) return 0;
    int found = 0;
    wet_netmeta_type t;
    if (wet_netmeta_type_row(vm->buf, vm->len, tyrow, &t)) {
        wet_netmeta_method ms_small[256];
        wet_netmeta_method *ms = NULL;
        int nm = methods_of(vm, &t, ms_small, &ms);
        if (!ms) return 0;
        for (int k = 0; k < nm && !found; k++) {
            if (strcmp(ms[k].name, mname) || !ms[k].rva) continue;
            const uint8_t *blob = NULL;
            size_t blen = 0;
            wet_sig_method sg;
            if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
                !wet_sig_parse_method(blob, blen, &sg))
                continue;
            if ((int)sg.nparams != nparams) continue;
            *row_out = ms[k].row;
            if (img_out) *img_out = img;
            found = 1;
        }
        if (ms != ms_small) free(ms);
    }
    if (!found && why && whycap) snprintf(why, whycap, "type row %u has no '%s' with %d parameter(s)",
                                          (unsigned)tyrow, mname, nparams);
    if (img != save) img_switch(vm, save);
    return found;
}

static int own_method_in_image(wet_ilvm *vm, int idx, uint32_t tyrow, const char *mname,
                               int nparams, uint32_t *row_out) {
    int save = vm->cur;
    if (idx != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, idx)) return 0;
    }
    int found = 0;
    wet_netmeta m;
    if (wet_netmeta_parse(vm->buf, vm->len, &m)) {
        int cap = (int)m.nrows_typedef + 4;
        wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
        int nt = ts ? wet_netmeta_types(vm->buf, vm->len, ts, cap) : 0;
        for (int i = 0; i < nt && !found; i++) {
            if (ts[i].row != tyrow) continue;
            /* The list is as long as the type's method range, and NO LONGER CAPPED. A fixed 256
             * was not a resource limit but a silent edit of the type: System.Convert declares 317
             * methods, so `ToInt32(string,int)` was never a candidate and the call reported
             * "the method could not be resolved" while the overload sat in the metadata. */
            int mcap = (int)(ts[i].methods_last - ts[i].methods_first) + 16;
            if (mcap < 16) mcap = 16;
            wet_netmeta_method *ms = (wet_netmeta_method *)calloc((size_t)mcap, sizeof *ms);
            if (!ms) continue;
            int nm = wet_netmeta_methods(vm->buf, vm->len, &ts[i], ms, mcap);
            for (int k = 0; k < nm; k++) {
                if (strcmp(ms[k].name, mname)) continue;
                const uint8_t *blob = NULL;
                size_t blen = 0;
                wet_sig_method sg;
                if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
                    !wet_sig_parse_method(blob, blen, &sg)) {
                    if (getenv("WET_TRACE"))
                        fprintf(stderr, "[sigskip] %s row=%u sig_idx=%u: signature did not parse\n",
                                mname, (unsigned)ms[k].row, (unsigned)ms[k].sig_idx);
                    continue;
                }
                if ((int)sg.nparams != nparams || !ms[k].rva) continue;
                *row_out = ms[k].row;
                found = 1;
                break;
            }
        }
        free(ts);
    }
    if (idx != save) {
        vm->img[idx].rt = vm->rt;
        img_switch(vm, save);
    }
    return found;
}

/* How many types in image `idx` carry this metadata name. A NESTED type's name is just its own
 * ("Enumerator"), so ~30 types in mscorlib answer to that one name; a lookup that takes the
 * first is a lookup of the wrong type. */
static int count_types_named_in_image(wet_ilvm *vm, int idx, const char *ns, const char *name) {
    if (idx == vm->cur || idx < 0 || idx >= vm->nimg) return 0;
    int save = vm->cur;
    vm->img[save].rt = vm->rt;
    if (!img_switch(vm, idx)) return 0;
    int n = 0;
    wet_netmeta m;
    if (wet_netmeta_parse(vm->buf, vm->len, &m)) {
        int cap = (int)m.nrows_typedef + 4;
        wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
        int nt = ts ? wet_netmeta_types(vm->buf, vm->len, ts, cap) : 0;
        for (int i = 0; i < nt; i++)
            if (!strcmp(ts[i].name, name) && !strcmp(ts[i].ns, ns)) n++;
        free(ts);
    }
    vm->img[idx].rt = vm->rt;
    img_switch(vm, save);
    return n;
}

/* A method on type ROW `tyrow` in image `idx`, by name and parameter count. The row comes from
 * a live object's own type, so there is no name to disambiguate -- which matters for
 * `List`1/Enumerator`, a nested type whose metadata Name is just "Enumerator" and which has
 * cousins of the same name in the same image. */
static int method_on_row_in_image(wet_ilvm *vm, int idx, uint32_t tyrow, const char *mname,
                                  int nparams, uint32_t *row_out, char *why, size_t whycap) {
    int save = vm->cur;
    int found = 0, cands = 0;
    if (idx != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, idx)) return 0;
    }
    wet_netmeta m;
    if (wet_netmeta_parse(vm->buf, vm->len, &m)) {
        int cap = (int)m.nrows_typedef + 4;
        wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
        int nt = ts ? wet_netmeta_types(vm->buf, vm->len, ts, cap) : 0;
        for (int i = 0; i < nt && cands < 2; i++) {
            if (ts[i].row != tyrow) continue;
            wet_netmeta_method ms_small[256];
            wet_netmeta_method *ms = NULL;
            int nm = methods_of(vm, &ts[i], ms_small, &ms);
            if (!ms) continue;
            for (int k = 0; k < nm; k++) {
                if (strcmp(ms[k].name, mname)) continue;
                const uint8_t *blob = NULL;
                size_t blen = 0;
                wet_sig_method sg;
                if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
                    !wet_sig_parse_method(blob, blen, &sg))
                    continue;
                if ((int)sg.nparams != nparams) continue;
                /* The call site's own signature says which parameters are references, and a
                 * generic declaration's `!0` matches either kind. That is what tells
                 * `List`1::.ctor(IEnumerable`1<!0>)` from `List`1::.ctor(int capacity)` when the
                 * argument is a reference. */
                if (!ms[k].rva) {
                    if (why && whycap)
                        snprintf(why, whycap, "%s.%s row %u is declared native (InternalCall/"
                                 "abstract) in image %d: there is no IL to run", ts[i].ns,
                                 ts[i].name, tyrow, idx);
                    continue;
                }
                cands++;
                *row_out = ms[k].row;
            }
            if (ms != ms_small) free(ms);
        }
        free(ts);
    }
    found = (cands == 1);
    if (cands > 1 && why && whycap)
        snprintf(why, whycap, "type row %u in image %d declares %d '%s' methods of %d "
                 "parameter(s): the overload cannot be chosen", tyrow, idx, cands, mname, nparams);
    if (idx != save) {
        vm->img[idx].rt = vm->rt;
        img_switch(vm, save);
    }
    return found;
}

/* The TYPE NAME behind a rendered generic instantiation: `class#1233<!0>` is a TypeRef row (or a
 * TypeDef row) in the image being read, and that row is what has a name. Two overloads of one arity
 * differ only in this -- `List<T>.Sort(IComparer<T>)` vs `Sort(Comparison<T>)` -- and a call site
 * that names the type through an instantiation has nothing else to say which one it meant.
 *
 * The row is per-image, so this must be called while the image it belongs to is current. Rendering
 * without the table tag means a TypeDef row is tried when the TypeRef lookup finds nothing; a row
 * that resolves to neither is reported as unknown and nothing is filtered on it. */
static int gen_param_type_name(wet_ilvm *vm, const char *rendered, char *out, size_t cap) {
    out[0] = 0;
    const char *h = strchr(rendered, '#');
    if (!h) {
        /* a plain name (`class ref#6` is not plain, but a primitive is): nothing to resolve */
        return 0;
    }
    if (!h[1] || h[1] < '0' || h[1] > '9') return 0;
    uint32_t row = (uint32_t)strtoul(h + 1, NULL, 10);
    if (!row) return 0;
    char tns[WET_NET_NAME_MAX], tnm[WET_NET_NAME_MAX];
    if (wet_netmeta_typeref_name(vm->buf, vm->len, row, tns, sizeof tns, tnm, sizeof tnm)) {
        if (tns[0]) snprintf(out, cap, "%s.%s", tns, tnm);
        else snprintf(out, cap, "%s", tnm);
        return 1;
    }
    wet_rt *rt2 = rt_get(vm);
    if (rt2 && row <= rt2->ntypes) {
        const wet_netmeta_type *td = &rt2->types[row - 1];
        if (td->name[0]) {
            if (td->ns[0]) snprintf(out, cap, "%s.%s", td->ns, td->name);
            else snprintf(out, cap, "%s", td->name);
            return 1;
        }
    }
    return 0;
}

/* A method on a type in image `idx` by name and PARAMETER COUNT only. This exists for generic
 * instantiations: `List<int>::GetEnumerator` returns `List<int>.Enumerator`, a nested generic
 * struct, and the signature comparison cannot match a return type that names `!0` the way the
 * instantiation does. It is only safe because it demands a UNIQUE candidate -- two methods of
 * the same name and arity on one type is an ambiguity this refuses rather than guesses at. */
/* Is this parsed parameter type a REFERENCE? -1 means "a type variable", which names whatever
 * the instantiation binds and therefore matches either kind. */
static int sig_param_ref(const char *p) {
    static const char *vals[] = { "int8", "uint8", "int16", "uint16", "int32", "uint32", "int64",
                                  "uint64", "native int", "native uint", "float32", "float64",
                                  "bool", "char", "typedref", NULL };
    if (!p || !p[0]) return -1;
    if (p[0] == '!') return -1;                 /* a type variable: names whatever is bound */
    if (!strncmp(p, "class", 5)) return 1;      /* `class TypeRef#5` and `class#5<!0>` */
    if (!strncmp(p, "valuetype", 9)) return 0;
    if (!strncmp(p, "object", 6) || !strncmp(p, "string", 6)) return 1;
    for (int i = 0; vals[i]; i++)
        if (!strcmp(p, vals[i])) return 0;
    size_t l = strlen(p);
    if (l >= 2 && !strcmp(p + l - 2, "[]")) return 1;
    return 1;                                   /* a plain type name is a reference */
}

/* A signature match that does not insist on the exact type NAMES: `new List<int>(nums)` calls
 * mscorlib's `List`1::.ctor(IEnumerable`1<!0>)`, whose parameter names an interface the argument
 * implements but does not name. Only the ARITY and which parameters are references are compared,
 * so this answers exactly when the overload set is not ambiguous -- a second match is a refusal,
 * never a pick. */
/* The SHAPE of a parameter type: the name up to its first '<' (a generic name carries its arity
 * in the backtick) and how many top-level arguments it takes. `Func`2<!0,bool>` and
 * `Func`3<!0,int32,bool>` differ here, and that is the only thing telling Enumerable.Where's two
 * overloads apart -- comparing just ref-ness left both as candidates, so the call site's own
 * substituted signature could not choose and `list.Where(x => ...)` refused. A bare type
 * PARAMETER (`!0`) is a wildcard: it is whatever the caller bound it to. */
static int sig_shape_same_d(const char *x, const char *y, int depth) {
    if (depth > 4) return 1;
    if (x[0] == '!' && (x[1] >= '0' && x[1] <= '9')) return 1;
    if (y[0] == '!' && (y[1] >= '0' && y[1] <= '9')) return 1;
    /* The PREFIX is the name up to either its type arguments or the '#' that means "this name did
     * not resolve". Prefixes are compared with an unresolved prefix as a wildcard, because the two
     * sides of a call name the same TypeRef by different rows; but an unresolved prefix on only ONE
     * side is not a licence to ignore the difference between `int32` and `valuetype#110<int32>`,
     * which is the difference between `Sum(IEnumerable<int32>)` and the Nullable overload. */
    const char *lx = strchr(x, '<'), *ly = strchr(y, '<');
    size_t nx = lx ? (size_t)(lx - x) : strlen(x);
    size_t ny = ly ? (size_t)(ly - y) : strlen(y);
    const char *hx0 = memchr(x, '#', nx), *hy0 = memchr(y, '#', ny);
    /* The FIRST TOKEN carries the kind: `class`, `valuetype`, or a primitive keyword. It is the one
     * thing an unresolved name still says, and it is what separates `IEnumerable<int32>` from
     * `IEnumerable<decimal>` -- whose argument prints as the unresolved `valuetype ref#38` and used
     * to look like "an unknown name, so accept it", which made Enumerable.Sum ambiguous between the
     * Int32 and Decimal overloads. */
    {
        size_t tx = 0, ty = 0;
        while (tx < nx && x[tx] != ' ' && x[tx] != '#') tx++;
        while (ty < ny && y[ty] != ' ' && y[ty] != '#') ty++;
        if (tx != ty || strncmp(x, y, tx)) return 0;
    }
    if (hx0) nx = (size_t)(hx0 - x);
    if (hy0) ny = (size_t)(hy0 - y);
    int peq = (nx == ny && strncmp(x, y, nx) == 0);
    if (!lx && !ly) return 1;
    if (!lx || !ly) return peq || hx0 || hy0;
    if (!peq && !hx0 && !hy0) return 0;
    /* Split the top-level argument lists and compare them pairwise, by the same rule: the
     * ARGUMENT is what separates `Sum(IEnumerable<int32>)` from `Sum(IEnumerable<int64>)`, and
     * those two are the same name, arity and shape otherwise. */
    char ax[8][2 * WET_NET_NAME_MAX], ay[8][2 * WET_NET_NAME_MAX];
    int cx = 0, cy = 0;
    for (int side = 0; side < 2; side++) {
        const char *p0 = side ? ly : lx;
        int *cnt = side ? &cy : &cx;
        if (!p0) continue;
        const char *p = p0 + 1;
        int d = 0;
        const char *st = p;
        for (; *p; p++) {
            if (*p == '<') d++;
            else if (*p == '>') {
                if (d == 0) break;
                d--;
            } else if (*p == ',' && d == 0) {
                size_t l = (size_t)(p - st);
                if (l >= sizeof ax[0]) l = sizeof ax[0] - 1;
                if (*cnt < 8) {
                    memcpy(side ? ay[*cnt] : ax[*cnt], st, l);
                    (side ? ay[*cnt] : ax[*cnt])[l] = 0;
                    (*cnt)++;
                }
                st = p + 1;
            }
        }
        size_t l = (size_t)(p - st);
        if (l >= sizeof ax[0]) l = sizeof ax[0] - 1;
        if (*cnt < 8 && l) {
            memcpy(side ? ay[*cnt] : ax[*cnt], st, l);
            (side ? ay[*cnt] : ax[*cnt])[l] = 0;
            (*cnt)++;
        }
    }
    if (cx != cy) return 0;
    for (int i = 0; i < cx; i++)
        if (!sig_shape_same_d(ax[i], ay[i], depth + 1)) return 0;
    return 1;
}

/* The SHAPE of a parameter type: its name up to the first '<' (a generic name carries its arity in
 * the backtick) and the shape of each generic argument, recursively. `Func`2<!0,bool>` and
 * `Func`3<!0,int32,bool>` differ at the top; `IEnumerable`1<int32>` and `IEnumerable`1<int64>` differ
 * one level down, which is what chooses between Enumerable.Sum's eleven one-parameter overloads.
 * A bare type PARAMETER (`!0`) and an unresolved name (`class#84`) are wildcards: one side of a
 * call is substituted and the other is not, and a name that did not resolve names nothing. */
static int sig_shape_same(const char *x, const char *y) { return sig_shape_same_d(x, y, 0); }

static int sig_loose_same(const wet_sig_method *a, const wet_sig_method *b) {
    if (a->nparams != b->nparams) return 0;
    if ((a->cc & 0x20) != (b->cc & 0x20)) return 0;
    for (size_t i = 0; i < a->nparams && i < b->nparams; i++) {
        int x = sig_param_ref(a->params[i]), y = sig_param_ref(b->params[i]);
        if (x >= 0 && y >= 0 && x != y) return 0;
        if (!sig_shape_same(a->params[i], b->params[i])) return 0;
    }
    return 1;
}

/* The full name a type token names, whatever table it lives in: a TypeDef here, a TypeRef in
 * another assembly, or a TypeSpec whose class is one of those. The generic ARGUMENTS are dropped
 * (`ICollection`1<!0>` and `ICollection`1<string>` compare equal): an interface is identified by
 * its open definition. */
/* The primitive a 0xFF0000ee instantiation marker names, by its ELEMENT TYPE byte (II.23.1.16) --
 * the marker records the element type, not the internal PRI_* index. */
static const char *elem_full_name(unsigned e) {
    switch (e) {
    case 0x01: return "System.Void";
    case 0x02: return "System.Boolean";
    case 0x03: return "System.Char";
    case 0x04: return "System.SByte";
    case 0x05: return "System.Byte";
    case 0x06: return "System.Int16";
    case 0x07: return "System.UInt16";
    case 0x08: return "System.Int32";
    case 0x09: return "System.UInt32";
    case 0x0A: return "System.Int64";
    case 0x0B: return "System.UInt64";
    case 0x0C: return "System.Single";
    case 0x0D: return "System.Double";
    case 0x0E: return "System.String";
    case 0x18: return "System.IntPtr";
    case 0x19: return "System.UIntPtr";
    case 0x1C: return "System.Object";
    default: return NULL;
    }
}

/* The name of the generic ARGUMENT bound to parameter `idx` in flight: `!T` in `o is T`, a
 * TypeSpec whose blob is ELEMENT_TYPE_VAR and one index. The binding is the same one `ldtoken !T`
 * and `constrained.` read -- vm->targ (the method instantiation) or vm->gbind (the type's) -- and
 * each entry is a token in the 0xFF0000ee encoding for a primitive or a real metadata token. */
static int tparam_name(wet_ilvm *vm, uint32_t idx, char *out, size_t cap) {
    out[0] = 0;
    uint32_t tk = 0;
    int im = (int)vm->cur;
    if (vm->ntarg > 0 && (int)idx < vm->targ[vm->ntarg - 1].n) {
        tk = vm->targ[vm->ntarg - 1].t[idx];
        im = vm->targ[vm->ntarg - 1].img[idx];
    } else if (vm->ngbind > 0 && (int)idx < vm->gbind[vm->ngbind - 1].n) {
        tk = vm->gbind[vm->ngbind - 1].t[idx];
    } else {
        return 0;
    }
    if (!tk) return 0;
    if ((tk >> 24) == 0xFFu) {
        const char *nm = elem_full_name(tk & 0xFFu);
        if (!nm) return 0;
        snprintf(out, cap, "%s", nm);
        return 1;
    }
    int save = vm->cur;
    if (im >= 0 && im < vm->nimg && im != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, im)) return 0;
    }
    int ok = type_name_of_token(vm, tk, out, cap);
    if (im != save && save >= 0 && save < vm->nimg) img_switch(vm, save);
    return ok;
}

static int type_name_of_token(wet_ilvm *vm, uint32_t tok, char *out, size_t cap) {
    out[0] = 0;
    uint32_t tbl = (tok >> 24) & 0xFF, r = tok & 0x00FFFFFFu;
    if (tbl == 0x02) {
        /* The type's FULL name, not the metadata's own view: a nested type is "Foo`1+Bar`1" to
         * every program that prints it, and wet_netmeta_token_name answers only the leaf. */
        return wet_netmeta_type_full_name(vm->buf, vm->len, r, out, cap);
    }
    if (tbl == 0x01) {
        char ns[WET_NET_NAME_MAX], nm[WET_NET_NAME_MAX];
        if (!wet_netmeta_typeref_name(vm->buf, vm->len, r, ns, sizeof ns, nm, sizeof nm)) return 0;
        snprintf(out, cap, "%s%s%s", ns, ns[0] ? "." : "", nm);
        return 1;
    }
    if (tbl == 0x1B) {
        const uint8_t *sb = NULL;
        size_t sl = 0;
        if (!wet_netmeta_typespec_blob(vm->buf, vm->len, r, &sb, &sl) || sl < 2) return 0;
        size_t o = 0;
        /* `o is T` and `(T)obj` compile to a TypeSpec whose blob is just ELEMENT_TYPE_VAR + index.
         * Before this, that TypeSpec had no name at all, so every such test answered False. */
        if (sb[0] == 0x13 || sb[0] == 0x1E) {
            if (sb[1] & 0x80) return 0;                 /* multi-byte index: not needed yet */
            return tparam_name(vm, sb[1], out, cap);
        }
        if (sb[o] == 0x15) o++;
        if (sb[o] != 0x11 && sb[o] != 0x12) return 0;
        o++;
        uint8_t b0 = sb[o];
        uint32_t coded = 0;
        if ((b0 & 0x80) == 0) coded = b0;
        else if ((b0 & 0xC0) == 0x80 && o + 1 < sl) coded = (uint32_t)((b0 & 0x3F) << 8) | sb[o + 1];
        else if (o + 3 < sl)
            coded = (uint32_t)((b0 & 0x1F) << 24) | ((uint32_t)sb[o + 1] << 16) |
                    ((uint32_t)sb[o + 2] << 8) | sb[o + 3];
        else return 0;
        uint32_t ck = coded & 3u, cr = coded >> 2;
        /* The coded token's width, so the argument list can be read behind it. */
        o += (b0 & 0x80) == 0 ? 1 : (((b0 & 0xC0) == 0x80) ? 2 : 4);
        char base9[WET_NET_NAME_MAX * 2];
        if (!type_name_of_token(vm, (ck == 1 ? 0x01000000u : 0x02000000u) | cr, base9, sizeof base9))
            return 0;
        /* A generic instantiation's NAME carries its arguments: `Type.ToString()` answers
         * "System.Collections.Generic.List`1[D]", not "List`1". Spelling only the open name made
         * every instantiation print the same string, which is a wrong value, not a missing
         * feature -- two different types must not have one name. */
        uint32_t cnt9 = 0;
        if (!rd_cu(sb, sl, &o, &cnt9) || !cnt9 || cnt9 > 8) {
            snprintf(out, cap, "%s", base9);
            return 1;
        }
        char arg9[WET_NET_NAME_MAX * 6];
        arg9[0] = 0;
        for (uint32_t i9 = 0; i9 < cnt9; i9++) {
            int8_t im9 = (int8_t)vm->cur;
            uint32_t at9 = decode_type_arg(vm, sb, sl, &o, &im9);
            char one9[WET_NET_NAME_MAX * 2];
            if (!at9 || !enc_type_name(vm, at9, im9, one9, sizeof one9)) {
                snprintf(out, cap, "%s", base9);
                return 1;
            }
            size_t used9 = strlen(arg9);
            snprintf(arg9 + used9, sizeof arg9 - used9, "%s%s", i9 ? "," : "", one9);
        }
        snprintf(out, cap, "%s[%s]", base9, arg9);
        return 1;
    }
    return 0;
}

/* The kind of slot an array of this element type occupies: -1 when this runtime cannot say, which
 * is a refusal and never a guess. `string[]` and `object[]` are the same kind of array by
 * covariance; `int[]` is not. */
static int elem_kind_of(wet_ilvm *vm, uint32_t et) {
    if ((et >> 24) == 0xFFu) {
        switch (et & 0xFF) {
        case 0x0E: case 0x1C: case 0x12: case 0x11: case 0x0F: case 0x10: case 0x0D:
            return ILV_REF;             /* string, object, class/valuetype handle, array, typedref */
        case 0x08: case 0x04: case 0x02: case 0x05: case 0x06: case 0x07: case 0x0C:
            return ILV_I4;
        case 0x09: case 0x0A:
            return ILV_I8;
        case 0x0B:
            return ILV_R8;
        }
        return -1;
    }
    char n[2 * WET_NET_NAME_MAX + 2];
    if (!type_name_of_token(vm, et, n, sizeof n)) return -1;
    if (!strcmp(n, "System.Object") || !strcmp(n, "System.String")) return ILV_REF;
    if (!strcmp(n, "System.Int32") || !strcmp(n, "System.Boolean") || !strcmp(n, "System.Char") ||
        !strcmp(n, "System.Byte") || !strcmp(n, "System.SByte") || !strcmp(n, "System.Int16") ||
        !strcmp(n, "System.UInt16"))
        return ILV_I4;
    if (!strcmp(n, "System.Int64") || !strcmp(n, "System.UInt64")) return ILV_I8;
    if (!strcmp(n, "System.Double") || !strcmp(n, "System.Single")) return ILV_R8;
    return -1;
}

/* A single-dimension zero-based array implements the generic collection interfaces OF ITS ELEMENT
 * TYPE (ECMA I.8.7.1) and the non-generic ones erased. `Array.Reverse` and `List<T>.AddRange`
 * both ask for that; answering by element type is the whole rule, and a mismatch is a refusal. */
/* The name a TypeDef token carries in WHICHEVER image defines it. A TypeSpec blob written in one
 * assembly names its interface class by a bare TypeDef token (0x02xxxxxx) that belongs to another
 * assembly's table: the cast to `IEnumerable`1[System.Int32]` in gtest-linq-02 carried row 0x4D3,
 * which this image does not have, so naming it here answered nothing and the whole generic branch
 * was skipped. Two images giving DIFFERENT names for one row is ambiguity, and a wrong name is a
 * forbidden failure, so that refuses instead of picking one. */
static int name_across_images(wet_ilvm *vm, uint32_t tok, char *out, size_t cap) {
    /* The RUNNING image answers first: a row number means nothing outside the table it was written
     * in, and mscorlib row 880 is `UrlMembershipCondition` while System.Core row 880 is
     * `Iterator`1`. Searching every image and refusing on disagreement made that ambiguity fatal
     * when the answer was simply "the image the code is standing in". */
    if (wet_netmeta_token_name(vm->buf, vm->len, tok, out, cap)) return 1;
    int hits = 0;
    for (int k = 0; k < vm->nimg; k++) {
        if (k == (int)vm->cur) continue;
        const uint8_t *bb = (k == vm->cur) ? vm->buf : vm->img[k].buf;
        size_t bl = (k == vm->cur) ? vm->len : vm->img[k].len;
        if (!bb) continue;
        char tmp[2 * WET_NET_NAME_MAX + 2];
        if (!wet_netmeta_token_name(bb, bl, tok, tmp, sizeof tmp)) continue;
        if (hits == 0) snprintf(out, cap, "%s", tmp);
        else if (strcmp(tmp, out)) return 0;
        hits++;
    }
    return hits > 0;
}

/* The TypeSpec blob for a row, preferring the RUNNING image. A token names a row in the table it
 * was written in, and the interpreter is not always standing there: `tok=0x1B0001DD` read against
 * the running image found nothing, the generic branch was skipped, and the refusal then printed the
 * PREVIOUS iteration's blob as its evidence. So: read where the code is, and only when that image
 * has no such row look elsewhere -- and then only if exactly ONE other image has it. Two images
 * defining the same row is ambiguity, and an ambiguous decode is a forbidden failure, not a guess. */
static int typespec_blob_any(wet_ilvm *vm, uint32_t row, const uint8_t **out, size_t *outlen) {
    if (wet_netmeta_typespec_blob(vm->buf, vm->len, row, out, outlen)) return 1;
    int hit = -1;
    for (int k = 0; k < vm->nimg; k++) {
        if (k == (int)vm->cur) continue;
        const uint8_t *bb = vm->img[k].buf;
        size_t bl = vm->img[k].len;
        if (!bb) continue;
        const uint8_t *sb = NULL;
        size_t sl = 0;
        if (!wet_netmeta_typespec_blob(bb, bl, row, &sb, &sl)) continue;
        if (hit >= 0) return 0;                 /* two images, one row number: not decidable */
        hit = k;
        *out = sb;
        *outlen = sl;
    }
    return hit >= 0;
}

/* Interface (1) or class (0) for the type a TypeDef token names -- read from the RUNNING image
 * first, for the same reason names are: mscorlib row 880 and System.Core row 880 are different
 * types. `anon` is set when more than one image has the row and they disagree, which answers -1. */
static int type_kind_across_images(wet_ilvm *vm, uint32_t tok, int *anon) {
    if (anon) *anon = 0;
    if ((tok >> 24) != 0x02u) return -1;
    uint32_t row = tok & 0x00FFFFFFu;
    wet_netmeta_type t;
    if (wet_netmeta_type_row(vm->buf, vm->len, row, &t)) return (t.flags & 0x20u) ? 1 : 0;
    int seen = -1;
    for (int k = 0; k < vm->nimg; k++) {
        if (k == (int)vm->cur) continue;
        const uint8_t *bb = vm->img[k].buf;
        size_t bl = vm->img[k].len;
        if (!bb) continue;
        wet_netmeta_type t2;
        if (!wet_netmeta_type_row(bb, bl, row, &t2)) continue;
        int isif = (t2.flags & 0x20u) ? 1 : 0;
        if (seen >= 0 && seen != isif) { if (anon) *anon = 1; return -1; }
        seen = isif;
    }
    return seen;
}

static int array_fits_iface(wet_ilvm *vm, const char *iname, uint32_t arg, int have_arg,
                            wet_ilv_kind ek, int varidx) {
    if (!strcmp(iname, "System.Collections.IList") || !strcmp(iname, "System.Collections.ICollection") ||
        !strcmp(iname, "System.Collections.IEnumerable"))
        return -1;                                  /* erased: fits any element type */
    static const char *const gen[] = { "System.Collections.Generic.ICollection`1",
                                       "System.Collections.Generic.IList`1",
                                       "System.Collections.Generic.IEnumerable`1",
                                       "System.Collections.Generic.IReadOnlyCollection`1",
                                       "System.Collections.Generic.IReadOnlyList`1" };
    int known = 0;
    for (size_t i = 0; i < sizeof gen / sizeof gen[0]; i++)
        if (!strcmp(iname, gen[i])) known = 1;
    /* Three answers, and they are different things: -1 no answer (a type this table does not
     * know), 0 a DEFINITE no (known interface, wrong element), 1 fits. Collapsing "unknown" and
     * "no" into 0 is what made `arr as Iterator`1<int>` refuse instead of answering null. */
    if (!known) return -1;
    if (!have_arg) {
        /* The argument is a generic parameter with no binding in flight. Inside a generic type,
         * `T[]` is cast to `ICollection<T>` where T is the array's OWN element type, so a
         * reference array answers yes and anything else cannot be answered here. */
        return ek == ILV_REF ? 1 : -1;
    }
    /* `List<T>` asks whether its own array is an ICollection<T>, so the element type is the
     * generic parameter itself; what it stands for is the binding in flight, exactly as `box !0`
     * reads it. */
    if ((arg >> 24) == 0xFFu && ((arg & 0xFF) == 0x13 || (arg & 0xFF) == 0x1E)) {
        if (vm->ntarg <= 0 || varidx < 0) return -1;
        int fr = vm->ntarg - 1;
        if (varidx >= vm->targ[fr].n) return -1;
        uint32_t bound = vm->targ[fr].t[varidx];
        if (!bound) return -1;
        arg = bound;
    }
    int k = elem_kind_of(vm, arg);
    if (k < 0) return -1;
    return k == (int)ek;
}


static void sig_type_name(wet_ilvm *vm, int img, const char *in, char *out, size_t cap);

/* ---- variance of an instantiation ----------------------------------------------------
 *
 * `IIn<in T>` says an IIn<object> can be used where an IIn<string> is wanted -- the arguments
 * map the OTHER way from the declaration. So `a_string is IIn<object>` is FALSE while
 * `a_object is IIn<string>` is TRUE, and `IOut<out T>` maps them with the declaration. A test
 * that compares only the open name answers TRUE to both questions and the program takes the
 * wrong branch (gtest-variance-8 returned 2 with nothing printed).
 *
 * The direction lives in the type parameter (`GenericParam.Flags`, II.22.20): 1 Covariant,
 * 2 Contravariant, 0 invariant. The arguments are compared as signature texts; "is this type
 * assignable to that one" is answered for equality and for System.Object, and NOT guessed
 * beyond that -- an arg this runtime cannot place gives no answer rather than a convenient one.
 */

/* A TypeSpec naming a generic INSTANTIATION (`15 <class|valuetype> <coded> <argc> <arg>*`).
 * Fills the open type's full name and its argument texts; returns argc, or -1 when the token is
 * not one. `orow`/`okind` are the open type's coded token (0 TypeDef, 1 TypeRef). */
static int spec_split(wet_ilvm *vm, uint32_t token, char *open, size_t ocap,
                      char args[][WET_SIG_NAME_MAX], int maxargs, uint32_t *orow, int *okind) {
    if ((token >> 24) != 0x1Bu) return -1;
    const uint8_t *sb = NULL;
    size_t sl = 0;
    if (!wet_netmeta_typespec_blob(vm->buf, vm->len, token & 0x00FFFFFFu, &sb, &sl)) return -1;
    if (sl < 3 || sb[0] != 0x15) return -1;
    wet_sig r;
    memset(&r, 0, sizeof r);
    r.p = sb; r.n = sl; r.i = 1;
    uint8_t kind = 0;
    if (r.i >= r.n) return -1;
    kind = r.p[r.i++];
    if (kind != 0x12 && kind != 0x11) return -1;
    uint32_t coded = 0;
    if (!wet_sig_compressed(&r, &coded)) return -1;
    uint32_t ck = coded & 3u, cr = coded >> 2;
    if (orow) *orow = cr;
    if (okind) *okind = (int)ck;
    if (open && ocap) {
        open[0] = 0;
        if (ck == 0) wet_netmeta_token_name(vm->buf, vm->len, 0x02000000u | cr, open, ocap);
        else if (ck == 1) {
            char ns[WET_NET_NAME_MAX], nm[WET_NET_NAME_MAX];
            if (wet_netmeta_typeref_name(vm->buf, vm->len, cr, ns, sizeof ns, nm, sizeof nm))
                snprintf(open, ocap, "%s%s%s", ns, ns[0] ? "." : "", nm);
        }
    }
    uint32_t argc = 0;
    if (!wet_sig_compressed(&r, &argc)) return -1;
    if (argc > 32) return -1;
    for (uint32_t i = 0; i < argc; i++) {
        char one[WET_SIG_NAME_MAX];
        if (!wet_sig_type(&r, one, sizeof one, 0)) return -1;
        if ((int)i < maxargs) snprintf(args[i], WET_SIG_NAME_MAX, "%s", one);
    }
    return (int)argc;
}

/* The full name of ONE argument of an instantiation. `!0` in the implementing type's own
 * InterfaceImpl row stands for the object's first type argument (a wobj records its instantiation
 * in gin/objgen), which is exactly what makes `class Cell<T> : IIn<T>` an `IIn<string>` when the
 * cell was built as `Cell<string>`. Without that substitution every comparison is `!0` against a
 * real type, and a variance test answers "no" to the questions whose answer is yes. */
/* A signature's primitive spelling, and a CLI element code, name the same System type: `object`
 * in a TypeSpec is System.Object, and the token an instantiation records for `string` is
 * ELEMENT_TYPE_STRING. Comparing the SPELLING instead ("object" vs "System.Object") says two
 * identical types are different, so both sides go through this. */
static const char *prim_full_name(const char *t) {
    static const struct { const char *n, *f; } m[] = {
        {"void", "System.Void"}, {"bool", "System.Boolean"}, {"char", "System.Char"},
        {"int8", "System.SByte"}, {"uint8", "System.Byte"}, {"int16", "System.Int16"},
        {"uint16", "System.UInt16"}, {"int32", "System.Int32"}, {"uint32", "System.UInt32"},
        {"int64", "System.Int64"}, {"uint64", "System.UInt64"}, {"float32", "System.Single"},
        {"float64", "System.Double"}, {"string", "System.String"}, {"object", "System.Object"},
        {"intptr", "System.IntPtr"}, {"uintptr", "System.UIntPtr"},
    };
    for (size_t i = 0; i < sizeof m / sizeof m[0]; i++)
        if (!strcmp(m[i].n, t)) return m[i].f;
    return NULL;
}

static int arg_full_name(wet_ilvm *vm, int img, const char *text, wobj *bo, char *out, size_t cap) {
    out[0] = 0;
    if (text[0] == '!') {
        int idx = atoi(text + 1);
        uint32_t t[4];
        int8_t ti[4];
        int ng = objgen_of(bo, t, ti);
        if (idx < 0 || idx >= ng) return 0;
        if ((t[idx] >> 24) == 0xFFu) {          /* an element code, not a token */
            const char *f = elem_full_name((uint8_t)(t[idx] & 0xFF));
            if (!f) return 0;
            snprintf(out, cap, "%s", f);
            return 1;
        }
        return type_name_of_token(vm, t[idx], out, cap);
    }
    sig_type_name(vm, img, text, out, cap);
    char *sp = strchr(out, ' ');           /* "class System.Object" -> "System.Object" */
    if (sp) memmove(out, sp + 1, strlen(sp + 1) + 1);
    const char *pf = prim_full_name(out);
    if (pf) snprintf(out, cap, "%s", pf);
    return out[0] != 0;
}

/* Does `bo` implement the instantiation `token` names, honouring variance?
 * 1 = yes, 0 = no, -1 = the question is not a generic instantiation (the caller's name-based
 * walk answers it unchanged). */
static int variance_fits(wet_ilvm *vm, wobj *bo, uint32_t token) {
    char want_open[2 * WET_NET_NAME_MAX + 2];
    char wargs[8][WET_SIG_NAME_MAX];
    uint32_t orow = 0;
    int okind = -1;
    int nw = spec_split(vm, token, want_open, sizeof want_open, wargs, 8, &orow, &okind);
    if (nw <= 0 || !want_open[0]) return -1;
    int save = vm->cur;
    int bimg = (int)bo->img;
    if (bimg != save && (bimg < 0 || bimg >= vm->nimg || !img_switch(vm, bimg))) return -1;
    /* The open type's row in the image that DECLARES it: variance is a property of that row. */
    uint32_t vrow = 0;
    int vimg = vm->cur;
    char ns[WET_NET_NAME_MAX] = "", nm[WET_NET_NAME_MAX] = "?";
    {
        const char *dot = strrchr(want_open, '.');
        if (dot) {
            size_t nl = (size_t)(dot - want_open);
            if (nl >= sizeof ns) nl = sizeof ns - 1;
            memcpy(ns, want_open, nl);
            ns[nl] = 0;
            snprintf(nm, sizeof nm, "%s", dot + 1);
        } else snprintf(nm, sizeof nm, "%s", want_open);
    }
    uint32_t vrow_t = 0;
    int vimg_t = vm->cur;
    if (okind == 0) { vrow_t = orow; vimg_t = vm->cur; }
    else if (!type_row_of_name(vm, ns, nm, &vrow_t, &vimg_t, NULL, 0)) vrow_t = 0;
    vrow = vrow_t;
    vimg = vimg_t;
    int answer = -1;
    uint32_t toks[64];
    int ni = wet_netmeta_interfaces(vm->buf, vm->len, bo->type_row, toks, 64);
    for (int i = 0; i < ni && answer < 0; i++) {
        char have_open[2 * WET_NET_NAME_MAX + 2];
        char hargs[8][WET_SIG_NAME_MAX];
        int nh = spec_split(vm, toks[i], have_open, sizeof have_open, hargs, 8, NULL, NULL);
        if (nh < 0 || strcmp(have_open, want_open)) continue;
        answer = 1;
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[var] have '%s'<%s> want '%s'<%s> nh=%d nw=%d vrow=%u\n", have_open,
                    nh > 0 ? hargs[0] : "", want_open, nw > 0 ? wargs[0] : "", nh, nw, vrow);
        int n = nh < nw ? nh : nw;
        for (int k = 0; k < n; k++) {
            char hn[2 * WET_NET_NAME_MAX + 2], wn[2 * WET_NET_NAME_MAX + 2];
            if (!arg_full_name(vm, bimg, hargs[k], bo, hn, sizeof hn) ||
                !arg_full_name(vm, bimg, wargs[k], bo, wn, sizeof wn)) {
                answer = -1;      /* an argument this runtime cannot place: no answer, no guess */
                break;
            }
            int flags = -1;
            int sv2 = vm->cur;
            if (vrow && vimg >= 0 && vimg < vm->nimg && img_switch(vm, vimg))
                flags = wet_netmeta_type_param_flags(vm->buf, vm->len, vrow, k);
            if (sv2 != vm->cur) img_switch(vm, sv2);
            int var = (flags >= 0) ? (flags & 3) : 0;
            /* "x is assignable to y" is answered for equality and for Object -- this runtime has
             * no general hierarchy query here, and a guess would be the wrong value. */
            int h2w = !strcmp(hn, wn) || !strcmp(wn, "System.Object");   /* have -> want */
            int w2h = !strcmp(hn, wn) || !strcmp(hn, "System.Object");   /* want -> have */
            int fits;
            if (!strcmp(hn, wn)) fits = 1;
            else if (var == 1) fits = h2w;      /* out T: with the declaration */
            else if (var == 2) fits = w2h;      /* in T:  against it */
            else fits = 0;                      /* invariant: only the same argument */
            if (getenv("WET_TRACE"))
                fprintf(stderr, "[var]   arg%d '%s' vs '%s' flags=%d var=%d fits=%d\n", k, hn, wn,
                        flags, var, fits);
            if (!fits) { answer = 0; break; }
        }
        if (nh != nw) answer = 0;
    }
    if (save != vm->cur) img_switch(vm, save);
    return answer;
}

/* Does the type at (img,row) list `fq` among its interfaces? An interface is matched by its open
 * name, and the walk follows the base chain -- `List<string>` is an ICollection<string> because
 * List`1 says so, and a derived class inherits its base's interfaces. */
static int type_implements(wet_ilvm *vm, int img, uint32_t row, const char *fq) {
    int save = vm->cur;
    int cur = img;
    uint32_t r = row;
    int answer = 0;
    for (int depth = 0; depth < 16 && r && !answer; depth++) {
        if (cur < 0 || cur >= vm->nimg || !img_switch(vm, cur)) break;
        uint32_t toks[64];
        int n = wet_netmeta_interfaces(vm->buf, vm->len, r, toks, 64);
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[impl] type row %u in image %d declares %d interface(s) looking for '%s'\n",
                    (unsigned)r, cur, n, fq);
        for (int i = 0; i < n && !answer; i++) {
            char nm[2 * WET_NET_NAME_MAX + 2];
            if (!type_name_of_token(vm, toks[i], nm, sizeof nm)) {
                if (getenv("WET_TRACE"))
                    fprintf(stderr, "[impl]   token 0x%08X has no name\n", (unsigned)toks[i]);
                continue;
            }
            if (getenv("WET_TRACE")) fprintf(stderr, "[impl]   name '%s'\n", nm);
            char *lt = strchr(nm, '<');
            if (lt) *lt = 0;
            if (!strcmp(nm, fq)) answer = 1;
        }
        if (answer) break;
        uint32_t etok = wet_netmeta_type_extends_token(vm->buf, vm->len, r);
        if (!etok) break;
        if ((etok >> 24) == 0x02u) { r = etok & 0x00FFFFFFu; continue; }
        if ((etok >> 24) == 0x01u) {
            char ns2[WET_NET_NAME_MAX], nm2[WET_NET_NAME_MAX];
            uint32_t r2 = 0;
            int i2 = cur;
            if (!wet_netmeta_typeref_name(vm->buf, vm->len, etok & 0x00FFFFFFu, ns2, sizeof ns2,
                                          nm2, sizeof nm2))
                break;
            if (!type_row_of_name(vm, ns2, nm2, &r2, &i2, NULL, 0)) break;
            r = r2; cur = i2;
            continue;
        }
        break;
    }
    if (save != vm->cur && save >= 0 && save < vm->nimg) img_switch(vm, save);
    return answer;
}

/* (row, image) a type token names when what matters is the OPEN type: a TypeDef here, a TypeRef
 * by name, or a TypeSpec's class part. The base of `GenericEqualityComparer`1` is written
 * `EqualityComparer`1<!0>` -- a TypeSpec -- and a walk that only understood TypeDef/TypeRef
 * stopped there and answered "not an instance of EqualityComparer`1". */
static int open_type_of_token(wet_ilvm *vm, uint32_t tok, uint32_t *row, int *img) {
    uint32_t tbl = (tok >> 24) & 0xFF, r = tok & 0x00FFFFFFu;
    if (tbl == 0x02) { *row = r; *img = vm->cur; return 1; }
    if (tbl == 0x01) {
        char ns[WET_NET_NAME_MAX], nm[WET_NET_NAME_MAX];
        char why[128];
        why[0] = 0;
        if (!wet_netmeta_typeref_name(vm->buf, vm->len, r, ns, sizeof ns, nm, sizeof nm)) return 0;
        return type_row_of_name(vm, ns, nm, row, img, why, sizeof why);
    }
    if (tbl == 0x1B) {
        const uint8_t *sb = NULL;
        size_t sl = 0;
        if (!wet_netmeta_typespec_blob(vm->buf, vm->len, r, &sb, &sl) || sl < 2) return 0;
        size_t o = 0;
        if (sb[o] == 0x15) o++;
        if (o >= sl || (sb[o] != 0x11 && sb[o] != 0x12)) return 0;
        o++;
        uint8_t b0 = sb[o];
        uint32_t coded = 0;
        if ((b0 & 0x80) == 0) coded = b0;
        else if ((b0 & 0xC0) == 0x80 && o + 1 < sl) coded = (uint32_t)((b0 & 0x3F) << 8) | sb[o + 1];
        else if (o + 3 < sl)
            coded = (uint32_t)((b0 & 0x1F) << 24) | ((uint32_t)sb[o + 1] << 16) |
                    ((uint32_t)sb[o + 2] << 8) | sb[o + 3];
        else return 0;
        uint32_t ck = coded & 3u, cr = coded >> 2;
        return open_type_of_token(vm, (ck == 1 ? 0x01000000u : 0x02000000u) | cr, row, img);
    }
    return 0;
}

/* Is this object an instance of the type that name describes? Its own type, any base, or any
 * interface the chain implements. */
static int obj_fits_name(wet_ilvm *vm, wobj *o, const char *fq) {
    if (!o || !fq[0]) return 0;
    if (!strcmp(fq, "System.Object")) return 1;
    /* A STRING HAS NO TYPE ROW -- row 0 is how this runtime spells `string` -- so the chain walk
     * below never ran and `object o = "text"; o as string` answered null while the CLR answers the
     * string. Its interfaces are fixed by the CLI, so they are stated rather than discovered. */
    if (o->kind == WOBJ_STR && !o->type_row) {
        static const char *sif[] = {"System.String", "System.IComparable", "System.ICloneable",
                                    "System.IConvertible", "System.IComparable`1<System.String>",
                                    "System.IEquatable`1<System.String>",
                                    "System.Collections.Generic.IEnumerable`1<System.Char>"};
        for (size_t i = 0; i < sizeof sif / sizeof sif[0]; i++)
            if (!strcmp(fq, sif[i])) return 1;
        return 0;
    }
    int save = vm->cur;
    int img = (int)o->img;
    uint32_t r = o->type_row;
    int answer = 0;
    /* A BOXED PRIMITIVE HAS NO TYPE ROW EITHER: `object o = 1; o is T` with T = int asked for
     * "System.Int32", the chain below started at row 0 and never ran, and the answer was False
     * where the CLR answers True. A box knows its own primitive kind, so the comparison is one
     * step. */
    if (o->kind == WOBJ_BOX && o->pri) {
        int p = prim_of_name(fq);
        if (p == (int)o->pri) return 1;
    }
    for (int depth = 0; depth < 16 && r && !answer; depth++) {
        if (img < 0 || img >= vm->nimg || !img_switch(vm, img)) break;
        char nm[2 * WET_NET_NAME_MAX + 2];
        if (!wet_netmeta_token_name(vm->buf, vm->len, 0x02000000u | r, nm, sizeof nm)) break;
        if (!strcmp(nm, fq)) { answer = 1; break; }
        if (type_implements(vm, img, r, fq)) { answer = 1; break; }
        uint32_t etok = wet_netmeta_type_extends_token(vm->buf, vm->len, r);
        if (!etok) break;
        uint32_t r2 = 0;
        int i2 = img;
        if (!open_type_of_token(vm, etok, &r2, &i2)) break;
        r = r2; img = i2;
    }
    if (save != vm->cur && save >= 0 && save < vm->nimg) img_switch(vm, save);
    return answer;
}

static int find_loose_in_image(wet_ilvm *vm, int idx, const char *ns, const char *name,
                               const char *mname, int nparams, const char *p0,
                               const wet_sig_method *csig,
                               uint32_t *owner, uint32_t *row,
                               char *why, size_t whycap) {
    if (idx == vm->cur || idx < 0 || idx >= vm->nimg) return 0;
    int save = vm->cur;
    vm->img[save].rt = vm->rt;
    if (!img_switch(vm, idx)) return 0;
    int found = 0, cands = 0;
    uint32_t bowner = 0, brow = 0;          /* a bodyless INSTANCE candidate, see below */
    int bodyless = 0;
    wet_netmeta m;
    if (wet_netmeta_parse(vm->buf, vm->len, &m)) {
        int cap = (int)m.nrows_typedef + 4;
        wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
        int nt = ts ? wet_netmeta_types(vm->buf, vm->len, ts, cap) : 0;
        for (int i = 0; i < nt && cands < 2; i++) {
            if (strcmp(ts[i].name, name) || (ns[0] && strcmp(ts[i].ns, ns))) continue;
            wet_netmeta_method ms_small[256];
            wet_netmeta_method *ms = NULL;
            int nm = methods_of(vm, &ts[i], ms_small, &ms);
            if (!ms) continue;
            if (getenv("WET_TRACE")) {
                fprintf(stderr, "[type] %s.%s row=%u ntype=%d methods=%d mrange=%u..%u\n", ts[i].ns,
                        ts[i].name, (unsigned)ts[i].row, nt, nm, (unsigned)ts[i].methods_first,
                        (unsigned)ts[i].methods_last);
                int hit = 0;
                for (int q = 0; q < nm && hit < 24; q++)
                    if (!strcmp(ms[q].name, mname)) {
                        wet_sig_method t;
                        const uint8_t *tb = NULL;
                        size_t tbl = 0;
                        fprintf(stderr, "[cand] row=%u rva=%d np=%u", (unsigned)ms[q].row,
                                (int)ms[q].rva,
                                (wet_netmeta_blob(vm->buf, vm->len, ms[q].sig_idx, &tb, &tbl) &&
                                 wet_sig_parse_method(tb, tbl, &t)) ? t.nparams : 99);
                        if (tb && t.nparams <= 3)
                            for (uint32_t z = 0; z < t.nparams; z++)
                                fprintf(stderr, " %s", t.params[z]);
                        fprintf(stderr, "\n");
                        hit++;
                    }
            }
            for (int k = 0; k < nm; k++) {
                if (strcmp(ms[k].name, mname)) continue;
                const uint8_t *blob = NULL;
                size_t blen = 0;
                wet_sig_method sg;
                if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
                    !wet_sig_parse_method(blob, blen, &sg))
                    continue;
                if ((int)sg.nparams != nparams) continue;
                if (csig && !sig_loose_same(csig, &sg)) continue;
                /* One parameter, two overloads: the parameter TYPE decides, when the call site
                 * states it. `List<T>.Sort(IComparer<T>)` and `Sort(Comparison<T>)` are the case
                 * that matters -- both take one argument and both are reached through `List<T>`. */
                if (p0 && p0[0] && nparams >= 1 && sg.params[0][0]) {
                    char cand[2 * WET_NET_NAME_MAX];
                    int known = gen_param_type_name(vm, sg.params[0], cand, sizeof cand);
                    if (getenv("WET_TRACE"))
                        fprintf(stderr, "[loose] %s param0='%.60s' -> '%.60s' call='%.60s'\n",
                                mname, sg.params[0], known ? cand : "(unresolved)", p0);
                    if (known && strcmp(cand, p0)) continue;
                }
                if (!ms[k].rva) {
                    if (why && whycap)
                        snprintf(why, whycap, "%s%s%s.%s is declared native (InternalCall/abstract) "
                                 "in image %d: there is no IL to run", ns, ns[0] ? "." : "", name,
                                 mname, idx);
                    /* An INSTANCE method with no body is how an INTERFACE member is declared
                     * (`IComparable<T>::CompareTo`), and its body is on the receiver's type -- so
                     * this is not a dead end and must not be reported as one. Remember the row and
                     * let the call site dispatch by name on the runtime type; a STATIC one with no
                     * body is InternalCall and really has no IL anywhere, so it stays a refusal. */
                    if (sg.cc & 0x20) { bowner = ts[i].row; brow = ms[k].row; bodyless = 1; }
                    continue;
                }
                cands++;
                *owner = ts[i].row;
                *row = ms[k].row;
            }
            if (ms != ms_small) free(ms);
        }
        free(ts);
    }
    found = (cands == 1);
    if (!found && !cands && bodyless) {
        *owner = bowner;
        *row = brow;
        found = 1;
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[loose] %s.%s: bodyless instance member row %u -> dispatch by name\n",
                    name, mname, brow);
    }
    if (cands > 1 && why && whycap)
        snprintf(why, whycap, "%s.%s.%s has %d overloads of %d parameter(s) and this call names "
                 "the type through a generic instantiation, so the overload cannot be chosen",
                 ns, name, mname, cands, nparams);
    vm->img[idx].rt = vm->rt;
    img_switch(vm, save);
    return found;
}

static uint32_t field_row_of_token(wet_ilvm *vm, wet_rt *rt, uint32_t token, int *ok,
                                   uint64_t *inst_key);
static int type_row_of_typeref(wet_ilvm *vm, uint32_t tr, uint32_t *row, int *img, char *why,
                               size_t whycap);

/* The FieldDef row AND the image that declares it. `field_row_of_token` answers for the image
 * whose IL is running, which is where a program's own fields live -- but a framework static like
 * `BitConverter.IsLittleEndian` is a FieldDef in MSCRORLIB, named from the program's IL by a
 * MemberRef whose parent is a TypeRef. The row alone is not enough then: the row is only
 * meaningful inside its own image, so the image comes back with it and the caller switches.
 * A static field's storage belongs to its image's type cache, so reading one from another image
 * is one switch, one .cctor and one cell -- not a copy. */
static uint32_t field_row_any(wet_ilvm *vm, wet_rt *rt, uint32_t token, int *ok, uint64_t *key,
                              int *fimg) {
    *fimg = (int)vm->cur;
    *ok = 1;
    int ok0 = 1;
    const char *err0 = vm->error;
    vm->error = NULL;
    uint32_t r0 = field_row_of_token(vm, rt, token, &ok0, key);
    if (ok0 && r0) {
        vm->error = err0;
        return r0;
    }
    vm->error = NULL;
    uint32_t table = (token >> 24) & 0xFF;
    if (table == 0x04) { vm->error = err0; *ok = 0; return 0; }
    if (table == 0x0A) {
        uint32_t class_tok = 0, sig_idx = 0;
        char nm[WET_NET_NAME_MAX];
        if (wet_netmeta_memberref(vm->buf, vm->len, token & 0x00FFFFFFu, &class_tok, nm,
                                  sizeof nm, &sig_idx) &&
            ((class_tok >> 24) & 0xFF) == 0x01u) {
            uint32_t trow = 0;
            int timg = (int)vm->cur;
            char why[200];
            why[0] = 0;
            if (type_row_of_typeref(vm, class_tok & 0x00FFFFFFu, &trow, &timg, why, sizeof why) &&
                timg != (int)vm->cur) {
                int save = (int)vm->cur;
                vm->img[save].rt = vm->rt;
                if (img_switch(vm, timg)) {
                    wet_rt *rt2 = rt_get(vm);
                    uint32_t fr = 0;
                    if (rt2 && trow && trow <= (uint32_t)rt2->ntypes) {
                        wet_netmeta_field fs[128];
                        int nf = wet_netmeta_fields(vm->buf, vm->len, &rt2->types[trow - 1], fs, 128);
                        for (int i = 0; i < nf; i++)
                            if (!strcmp(fs[i].name, nm)) { fr = fs[i].row; break; }
                    }
                    vm->img[timg].rt = vm->rt;
                    img_switch(vm, save);
                    if (fr) { *fimg = timg; return fr; }
                } else {
                    vm->img[save].rt = vm->rt;
                }
            }
        }
    }
    char why2[320];
    snprintf(why2, sizeof why2,
             "a field token could not be resolved in this image and its parent names no type in "
             "another image%s%s", vm->error && vm->error != err0 ? ": " : "",
             (vm->error && vm->error != err0) ? vm->error : "");
    vm->error = NULL;
    fail(vm, why2);
    *ok = 0;
    return 0;
}

/* ---- static storage per generic instantiation ------------------------------------------------
 * `Foo<int>.x` and `Foo<string>.x` are different variables (ECMA-335 II.9.5: statics of a generic
 * type are per instantiation). One cell per FieldDef cannot say that. The cell is chosen by a KEY,
 * and the key has to be the same number whichever road the access took:
 *   - a MemberRef whose parent is a TypeSpec (`Foo<int>.x` from outside)  -> the TypeSpec BODY
 *   - a FieldDef token inside the type's own shared code (`Bar<T>.Inc` -> `n`) -> the binding in
 *     flight, re-encoded into the same canonical bytes.
 * Both are hashed as FNV(body bytes ++ field name). If they disagreed, the two accesses would land
 * on different cells and the program would read a zero where it wrote a value -- a silent wrong
 * value, the one failure this project forbids.
 */
static size_t put_cu8(uint8_t *b, uint32_t v) {
    if (v < 0x80) { b[0] = (uint8_t)v; return 1; }
    if (v < 0x4000) { b[0] = (uint8_t)(0x80 | (v >> 8)); b[1] = (uint8_t)v; return 2; }
    b[0] = (uint8_t)(0xC0 | (v >> 24)); b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8); b[3] = (uint8_t)v;
    return 4;
}

static size_t inst_arg_bytes(uint32_t tk, int im, uint8_t *out) {
    (void)im;
    uint32_t hi = tk >> 24;
    if (hi == 0xFFu) { out[0] = (uint8_t)(tk & 0xFFu); return 1; }
    if (hi == 0xFEu) { out[0] = 0x13; return 1 + put_cu8(out + 1, tk & 0x00FFFFFFu); }
    if (hi == 0xFDu) { out[0] = 0x1E; return 1 + put_cu8(out + 1, tk & 0x00FFFFFFu); }
    out[0] = 0x12;
    return 1 + put_cu8(out + 1, (tk & 0x00FFFFFFu) << 2);
}

static uint64_t name_key(uint32_t decl, char args[][WET_SIG_NAME_MAX], int n) {
    uint64_t h = 1469598103934665603ull;
    char hdr[16];
    int hn = snprintf(hdr, sizeof hdr, "%u|", (unsigned)decl);
    if (hn < 0) hn = 0;
    if (hn > (int)sizeof hdr) hn = (int)sizeof hdr;
    for (int i = 0; i < hn; i++) { h ^= (uint8_t)hdr[i]; h *= 1099511628211ull; }
    for (int a = 0; a < n && a < 4; a++) {
        const char *s = args[a];
        const char *dot = strrchr(s, '.');
        if (dot && dot[1]) s = dot + 1;
        for (const char *q = s; *q; q++) { h ^= (uint8_t)*q; h *= 1099511628211ull; }
        h ^= '|'; h *= 1099511628211ull;
    }
    return h ? h : 1;
}

static uint64_t type_key_of(wet_ilvm *vm, uint32_t decl) {
    const uint32_t *at = NULL;
    const int8_t *ai = NULL;
    int n = 0, src = 0;
    for (int i = vm->ntarg - 1; i >= 0; i--) {
        if ((uint32_t)vm->targ[i].owner != decl) continue;
        at = vm->targ[i].t; ai = vm->targ[i].img; n = vm->targ[i].n; src = 1;
        break;
    }
    if (!n && vm->ngbind > 0) {
        at = vm->gbind[vm->ngbind - 1].t; ai = vm->gbind[vm->ngbind - 1].img;
        n = vm->gbind[vm->ngbind - 1].n; src = 2;
    }
    if (n <= 0) return 0;
    char nm[4][WET_SIG_NAME_MAX];
    memset(nm, 0, sizeof nm);
    int got = 0;
    for (int i = 0; i < n && i < 4; i++) {
        if (!type_name_of_token(vm, at[i], nm[got], sizeof nm[got]))
            snprintf(nm[got], sizeof nm[got], "tok%u_img%d", (unsigned)at[i],
                     ai ? (int)ai[i] : (int)vm->cur);
        got++;
    }
    uint64_t kk = name_key(decl, nm, got);
    if (getenv("WET_TRACE"))
        fprintf(stderr, "[key] decl=%u src=%s args=%s,%s key=%llu\n", (unsigned)decl,
                src == 1 ? "targ" : "gbind", got ? nm[0] : "-", got > 1 ? nm[1] : "-",
                (unsigned long long)kk);
    return kk;
}

static uint64_t inst_key_of(wet_ilvm *vm, wet_rt *rt, uint32_t decl, const char *fname) {
    (void)rt; (void)fname;
    return type_key_of(vm, decl);
}

/* Is this TypeDef generic? The metadata writes the arity into the name (`Bar`1`), which is what a
 * reader sees and what the CLR prints. */
static int type_is_generic(wet_rt *rt, uint32_t t) {
    if (!t || t > rt->ntypes) return 0;
    return strchr(rt->types[t - 1].name, '`') != NULL;
}

/* The FieldDef row a field token names. A field of a generic type is reached through a
 * MemberRef whose parent is the TypeSpec `Box`1<!0>` -- the field is `Box`1::v`, an ordinary
 * FieldDef on the open type, because a generic instantiation introduces no new fields. Returns 0
 * with vm->error set when the token names a field this interpreter cannot find. */
static uint32_t field_row_of_token(wet_ilvm *vm, wet_rt *rt, uint32_t token, int *ok,
                                   uint64_t *inst_key) {
    *ok = 1;
    if (inst_key) *inst_key = 0;
    uint32_t table = (token >> 24) & 0xFF, row = token & 0x00FFFFFFu;
    if (table == 0x04) {
        /* A FieldDef token carries no instantiation: the code that reads it is SHARED between
         * `Bar<int>` and `Bar<string>`. The instantiation is the binding in flight. */
        if (inst_key && row && row <= rt->nfields && rt->fdecl[row] &&
            type_is_generic(rt, rt->fdecl[row]) && vm->ngbind > 0) {
            char fname[WET_NET_NAME_MAX];
            fname[0] = 0;
            wet_netmeta_field fs[256];
            int nf = wet_netmeta_fields(vm->buf, vm->len, &rt->types[rt->fdecl[row] - 1], fs, 256);
            for (int i = 0; i < nf; i++)
                if (fs[i].row == row) { snprintf(fname, sizeof fname, "%s", fs[i].name); break; }
            if (fname[0]) *inst_key = inst_key_of(vm, rt, rt->fdecl[row], fname);
        }
        return row;
    }
    if (table != 0x0A) {
        char why[160];
        snprintf(why, sizeof why, "field token kind 0x%02X is not a FieldDef or a MemberRef", table);
        fail(vm, why);
        *ok = 0;
        return 0;
    }
    uint32_t class_tok = 0, sig_idx = 0;
    char nm[WET_NET_NAME_MAX];
    if (!wet_netmeta_memberref(vm->buf, vm->len, row, &class_tok, nm, sizeof nm, &sig_idx)) {
        fail(vm, "field MemberRef row not readable");
        *ok = 0;
        return 0;
    }
    if (((class_tok >> 24) & 0xFF) == 0x1B) {
        const uint8_t *tb = NULL;
        size_t tn = 0;
        if (wet_netmeta_typespec_blob(vm->buf, vm->len, class_tok & 0x00FFFFFFu, &tb, &tn) &&
            tn >= 3 && tb[0] == 0x15) {
            size_t to = 1;
            uint8_t form = tb[to++];
            uint32_t coded = 0;
            if ((form == 0x12 || form == 0x11) && rd_cu(tb, tn, &to, &coded)) {
                uint32_t tyrow = 0;
                if ((coded & 3) == 0) {
                    tyrow = coded >> 2;
                } else if ((coded & 3) == 1) {
                    /* The generic type is another image's, named by a TypeRef. While that image's
                     * IL runs, it IS the current image, so its own type table has the row. */
                    char gns[WET_NET_NAME_MAX], gnm[WET_NET_NAME_MAX];
                    if (wet_netmeta_typeref_name(vm->buf, vm->len, coded >> 2, gns, sizeof gns,
                                                 gnm, sizeof gnm)) {
                        for (uint32_t ti = 1; ti <= rt->ntypes && !tyrow; ti++)
                            if (!strcmp(rt->types[ti - 1].name, gnm) &&
                                !strcmp(rt->types[ti - 1].ns, gns))
                                tyrow = ti;
                    }
                }
                if (tyrow && tyrow <= rt->ntypes) {
                    wet_netmeta_field fs[128];
                    int nf = wet_netmeta_fields(vm->buf, vm->len, &rt->types[tyrow - 1], fs, 128);
                    for (int i = 0; i < nf; i++)
                        if (!strcmp(fs[i].name, nm)) {
                            /* The instantiation key: the TypeSpec body itself. Two uses of the
                             * same field under the same instantiation share a key; List<int>
                             * and List<string> do not. */
                            if (inst_key) {
                                /* This token is OPEN: a field of `Foo<T>` written inside Foo<T>
                                 * is `Foo`1<!0>::n`, and `!0` is not a type until the binding
                                 * says which. Prefer the binding -- the key the .cctor's run is
                                 * keyed on -- and fall back to the token's own names. */
                                char an[4][WET_SIG_NAME_MAX];
                                memset(an, 0, sizeof an);   /* spec_split fills only argc of them */
                                uint32_t orow2 = tyrow;
                                int argc2 = 0;
                                spec_split(vm, class_tok, NULL, 0, an, 4, &orow2, NULL);
                                for (; argc2 < 4 && an[argc2][0]; argc2++) { }
                                uint64_t tk2 = type_key_of(vm, orow2);
                                *inst_key = tk2 ? tk2 : (argc2 ? name_key(orow2, an, argc2) : 0);
                            }
                            return fs[i].row;
                        }
                }
            }
        }
    }
    char why[WET_NET_NAME_MAX * 2];
    snprintf(why, sizeof why, "field '%s' is not a FieldDef of a type in this image, and its "
             "parent token (kind 0x%02X) is not a generic instantiation of one", nm,
             (unsigned)((class_tok >> 24) & 0xFF));
    fail(vm, why);
    *ok = 0;
    return 0;
}

/* Claim a static field's single cell for one generic instantiation. Returns 1 when this
 * instantiation owns (or now owns) the cell, 0 with vm->error naming the two instantiations
 * when a different one already does -- sharing would be silently wrong, and a second cell is
 * representation this model does not have yet. */
static int claim_static_inst(wet_ilvm *vm, wet_rt *rt, uint32_t frow, uint64_t key) {
    /* Bookkeeping, not a refusal. It used to fail loudly because keyed storage without a keyed
     * .cctor run leaves the second instantiation's initialisers unrun -- `a|` where the CLR reads
     * `a|init`. The run is now triggered by the block's own absence (see static_slot_k), so a
     * second instantiation simply gets its own block and its own run. */
    if (!frow || frow > rt->nfields || !rt->finst) return 1;
    if (!rt->finst[frow]) rt->finst[frow] = key ? key : 1;
    (void)vm;
    return 1;
}

/* A method declared on a TypeDef in THIS image, by name and signature. This is what a generic
 * instantiation needs: `Box`1<int32>::.ctor` names the method on the OPEN type `Box`1`, whose
 * members are ordinary MethodDefs. The instantiation changes what `!0` means, not which methods
 * exist, and this interpreter already stores one slot per field regardless of its type. */
static int method_on_typedef(wet_ilvm *vm, wet_rt *rt, uint32_t tyrow, const char *mname,
                             const wet_sig_method *sig, uint32_t *row_out) {
    if (!tyrow || tyrow > rt->ntypes) return 0;
    wet_netmeta_method ms_small[256];
    wet_netmeta_method *ms = NULL;
    int nm = methods_of(vm, &rt->types[tyrow - 1], ms_small, &ms);
    if (!ms) return 0;
    for (int k = 0; k < nm; k++) {
        if (strcmp(ms[k].name, mname)) continue;
        const uint8_t *blob = NULL;
        size_t blen = 0;
        wet_sig_method sg;
        if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
            !wet_sig_parse_method(blob, blen, &sg))
            continue;
        sig_expand_sig(vm, (int)vm->cur, &sg);
        if (!sig_same(&sg, sig)) continue;
        *row_out = ms[k].row;
        return 1;
    }
    if (ms != ms_small) free(ms);
    return 0;
}

static int find_in_image(wet_ilvm *vm, int idx, const char *ns, const char *name,
                         const char *mname, const wet_sig_method *sig, uint32_t *owner,
                         uint32_t *row, char *why, size_t whycap, int *bodyless_inst) {
    if (idx == vm->cur || idx < 0 || idx >= vm->nimg) return 0;
    int save = vm->cur;
    vm->img[save].rt = vm->rt;
    if (!img_switch(vm, idx)) return 0;
    int found = 0;
    wet_netmeta m;
    if (wet_netmeta_parse(vm->buf, vm->len, &m)) {
        int cap = (int)m.nrows_typedef + 4;
        wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
        int nt = ts ? wet_netmeta_types(vm->buf, vm->len, ts, cap) : 0;
        for (int i = 0; i < nt && !found; i++) {
            if (strcmp(ts[i].name, name) || (ns[0] && strcmp(ts[i].ns, ns))) continue;
            wet_netmeta_method ms_small[256];
            wet_netmeta_method *ms = NULL;
            int nm = methods_of(vm, &ts[i], ms_small, &ms);
            if (!ms) continue;

            for (int k = 0; k < nm && !found; k++) {
                if (strcmp(ms[k].name, mname)) continue;
                const uint8_t *blob = NULL;
                size_t blen = 0;
                wet_sig_method sg;
                if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
                    !wet_sig_parse_method(blob, blen, &sg))
                    continue;
                sig_expand_sig(vm, (int)vm->cur, &sg);
                if (!sig_same(&sg, sig)) {
                    if (getenv("WET_TRACE"))
                        fprintf(stderr,
                                "[sigmiss] %s: cand(%s %s,%s) vs call(%s %s,%s) np=%u/%u rva=%d\n",
                                mname, sg.ret, sg.nparams > 0 ? sg.params[0] : "",
                                sg.nparams > 1 ? sg.params[1] : "", sig->ret,
                                sig->nparams > 0 ? sig->params[0] : "",
                                sig->nparams > 1 ? sig->params[1] : "", sg.nparams, sig->nparams,
                                (int)ms[k].rva);
                    continue;
                }
                if (!ms[k].rva) {
                    /* The method EXISTS and its signature matches, but it has no IL: it is
                     * InternalCall (or abstract). Skipping it silently made the caller report
                     * "no method with this name and arity on the runtime type chain", which
                     * points at the wrong thing -- Math.Sqrt is right there, it is just native.
                     * Name the real obstacle instead, and keep searching other images in case
                     * one of them has a body. */
                    if (why && whycap)
                        snprintf(why, whycap,
                                 "%s%s%s.%s is declared native (InternalCall/abstract) in image "
                                 "%d: there is no IL to run", ns, ns[0] ? "." : "", name, mname,
                                 idx);
                    /* An INSTANCE method with no body is how an interface member looks. The
                     * body, if any, is on the receiver's own type, so this is not a dead end:
                     * the caller dispatches by name and the runtime type answers (or does not,
                     * and says so). A STATIC one with no body is InternalCall and really has no
                     * IL anywhere -- Math.Sqrt -- so it stays a refusal. */
                    if (bodyless_inst && (sg.cc & 0x20)) *bodyless_inst = 1;
                    continue;
                }
                *owner = ts[i].row;
                *row = ms[k].row;
                found = 1;
            }
            if (ms != ms_small) free(ms);
        }
        free(ts);
    }
    vm->img[idx].rt = vm->rt;
    img_switch(vm, save);
    return found;
}

/* Run a method that lives in image `idx`, leaving the caller's image current afterwards. */
static int run_in_image(wet_ilvm *vm, int idx, uint32_t row, const wet_ilv *argv, int np,
                        wet_ilv *rv) {
    uint32_t save_row = vm->mrow;
    int8_t save_img = vm->mimg;
    vm->mrow = row;
    vm->mimg = (int8_t)idx;
    if (idx == vm->cur) {
        int rr0 = run(vm, row, argv, np, rv);
        vm->mrow = save_row;
        vm->mimg = save_img;
        return rr0;
    }
    int save = vm->cur;
    vm->img[save].rt = vm->rt;
    if (!img_switch(vm, idx)) {
        fail(vm, "no such image");
        vm->mrow = save_row;
        vm->mimg = save_img;
        return 0;
    }
    int rr = run(vm, row, argv, np, rv);
    vm->img[idx].rt = vm->rt;
    img_switch(vm, save);
    vm->mrow = save_row;
    vm->mimg = save_img;
    return rr;
}

/* A type's static storage, zeroed on first use (CLI statics start zeroed). */
static wet_ilv *statics_of(wet_rt *rt, uint32_t t) {
    if (t == 0 || t > rt->ntypes) return NULL;
    if (rt->statics[t]) return rt->statics[t];
    int32_t n = rt->nstat[t];
    if (n <= 0) return NULL;
    rt->statics[t] = (wet_ilv *)calloc((size_t)n, sizeof(wet_ilv));
    return rt->statics[t];
}

/* The static block of one INSTANTIATION of a type. key 0 is the type itself. Two instantiations of
 * `Foo<T>` therefore hold separate cells, which is what the CLI says and what a single cell could
 * only refuse. */
static wet_ilv *statics_of_key(wet_rt *rt, uint32_t t, uint64_t key) {
    if (!key) return statics_of(rt, t);
    if (t == 0 || t > rt->ntypes || rt->nstat[t] <= 0) return NULL;
    for (int i = 0; i < rt->nsblk; i++)
        if (rt->sblk[i].t == t && rt->sblk[i].key == key) return rt->sblk[i].cells;
    if (rt->nsblk == rt->capsblk) {
        int nc = rt->capsblk ? rt->capsblk * 2 : 8;
        wet_staticblk *nb = (wet_staticblk *)realloc(rt->sblk, (size_t)nc * sizeof *nb);
        if (!nb) return NULL;
        rt->sblk = nb;
        rt->capsblk = nc;
    }
    wet_ilv *cells = (wet_ilv *)calloc((size_t)rt->nstat[t], sizeof(wet_ilv));
    if (!cells) return NULL;
    rt->sblk[rt->nsblk].t = t;
    rt->sblk[rt->nsblk].key = key;
    rt->sblk[rt->nsblk].cells = cells;
    rt->nsblk++;
    return cells;
}

static wet_staticblk *sblk_for(wet_rt *rt, uint32_t t, uint64_t key) {
    if (!key) return NULL;
    for (int i = 0; i < rt->nsblk; i++)
        if (rt->sblk[i].t == t && rt->sblk[i].key == key) return &rt->sblk[i];
    return NULL;
}

/* ---- generic method bindings ----------------------------------------------------- */

/* A MethodSpec's Instantiation column: a GenArg* list, each a type signature. Only concrete
 * handles are modelled -- `valuetype <TypeDefOrRef>` and `class <TypeDefOrRef>` -- because a
 * binding for `!!U` would need a substitution map this interpreter does not build. Refusing
 * by name beats binding the wrong type. */
static int parse_geninst(wet_ilvm *vm, const uint8_t *b, size_t n, uint32_t *out, int *nout) {
    /* ELEMENT_TYPE_* values used here (II.23.1.16); wet_sig.h keeps its enum private. */
    enum { ET_VALUETYPE = 0x11, ET_CLASS = 0x12 };
    if (!b || !out || !nout) return 0;
    if (getenv("WET_TRACE")) {
        fprintf(stderr, "[geninst] blob len=%zu bytes=", n);
        for (size_t i = 0; i < n && i < 12; i++) fprintf(stderr, "%02X ", b[i]);
        fprintf(stderr, "\n");
    }
    wet_sig r;
    memset(&r, 0, sizeof r);
    r.p = b; r.n = n; r.i = 0;
    /* Roslyn writes the Instantiation column as a GENERICINST-headed signature: 0x0A (the
     * GENERICINST calling-convention byte), then the argument count, then that many GenArgs
     * (`0A 01 11 80 90` is `Show<Tagged>` -- one argument, valuetype TypeDef#36). ECMA-335
     * II.23.2.15 describes it as a bare GenArg*, so accept that too rather than insist on
     * the compiler's habit. */
    if (r.i < n && b[r.i] == 0x0A) r.i++;
    uint32_t count = 0;
    if (!wet_sig_compressed(&r, &count) || count == 0) return 0;
    int k = 0;
    while (k < (int)count && r.i < n) {
        if (k >= 4) return 0;
        uint8_t e = b[r.i++];
        /* A primitive generic argument is legal -- `Show<string>("abcd")` instantiates over
         * ELEMENT_TYPE_STRING with no handle at all. It is recorded as 0xFF0000<element> so the
         * constrained path can tell "a reference type, nothing to box" from "a value type this
         * interpreter cannot box" without inventing a TypeDef row. */
        if (e == 0x13 || e == 0x1E) {
            /* A type variable as a method's generic argument: `List`1::Sort()` forwards its OWN
             * `!0` to `Array.Sort<T>(T[])`, so the MethodSpec says `0A 01 13 00` -- one argument,
             * VAR 0. It names whatever the type-in-flight is bound to, so record the variable and
             * let the call site substitute the binding. */
            uint32_t vi = 0;
            if (!wet_sig_compressed(&r, &vi)) return 0;
            out[k++] = (e == 0x13 ? 0xFE000000u : 0xFD000000u) | (vi & 0x00FFFFFFu);
            continue;
        }
        if (e == 0x15) {
            /* A generic INSTANTIATION as a generic argument: `Interlocked.CompareExchange<
             * Action<int>>` binds a MethodSpec whose single argument is written `15 12 09 01 08`.
             * The instantiation has no token of its own, so it is recorded and named 0xF0|index
             * exactly as a type argument anywhere else is. */
            r.i--;
            int8_t gim = (int8_t)vm->cur;
            out[k] = decode_type_arg(vm, b, n, &r.i, &gim);
            if (!out[k]) return 0;
            k++;
            continue;
        }
        if (e != ET_VALUETYPE && e != ET_CLASS) {
            switch (e) {
            case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08:
            case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x18:
            case 0x19: case 0x1C:
                out[k++] = 0xFF000000u | e;
                continue;
            default:
                return 0;
            }
        }
        uint32_t code = 0;
        if (!wet_sig_compressed(&r, &code)) return 0;
        uint32_t tag = code & 3u, idx = code >> 2;
        if (tag == 0) out[k++] = 0x02000000u | idx;        /* TypeDef, this image */
        else if (tag == 1) out[k++] = 0x01000000u | idx;   /* TypeRef, another assembly */
        else return 0;                                     /* a nested spec: refused above */
    }
    *nout = k;
    return k == (int)count;                                /* a short list is not a binding */
}

/* Returns 1 when a binding was pushed, so the caller pops exactly what it pushed: a call
 * with no instantiation must not decrement someone else's binding. */
/* `!T` is relative to the type a method is DECLARED in. When the call site writes the argument
 * as `!X` (a method of C<X,Y> called with C's own parameters), it must be resolved against the
 * frame that instantiates C -- not against whatever frame is on top, which for a call made from a
 * nested `Q<A,B>` is Q's. The owner travels with each frame so that question can be asked. */
static int targ_push_owned(wet_ilvm *vm, const uint32_t *t, const int8_t *img, int n,
                           uint32_t owner, int owner_img) {
    if (!vm || n <= 0 || vm->ntarg >= WET_ILVM_GENSTACK) return 0;
    uint32_t res[4];
    int8_t rimg[4];
    for (int i = 0; i < n && i < 4; i++) {
        res[i] = t[i];
        rimg[i] = img[i];
        /* NOTHING IS REWRITTEN HERE. 0xF0 is decode_type_arg's GENERIC-RECORD encoding
         * (`0xF0000000 | index into g_grec`), not a variable's index -- treating it as `!<idx>`
         * would replace a real instantiation with an unrelated argument. A VAR that cannot be
         * resolved comes back as 0, so there is nothing to substitute. */
    }
    vm->targ[vm->ntarg].n = n;
    for (int i = 0; i < n && i < 4; i++) {
        vm->targ[vm->ntarg].t[i] = res[i];
        vm->targ[vm->ntarg].img[i] = rimg[i];
    }
    vm->targ[vm->ntarg].owner = owner;
    vm->targ[vm->ntarg].owner_img = (int8_t)owner_img;
    vm->ntarg++;
    return 1;
}


static void targ_pop(wet_ilvm *vm) {
    if (vm && vm->ntarg > 0) vm->ntarg--;
}

static int gen_push(wet_ilvm *vm, const uint32_t *t, const int8_t *img, int n) {
    if (!vm || n <= 0 || vm->ngbind >= WET_ILVM_GENSTACK) return 0;
    vm->gbind[vm->ngbind].n = n;
    memset(vm->gbind[vm->ngbind].t, 0, sizeof vm->gbind[vm->ngbind].t);
    memcpy(vm->gbind[vm->ngbind].t, t, sizeof(uint32_t) * (size_t)n);
    for (int i = 0; i < n && i < 4; i++)
        vm->gbind[vm->ngbind].img[i] = img ? img[i] : (int8_t)vm->cur;
    vm->ngbind++;
    if (getenv("WET_TRACE")) fprintf(stderr, "[gbind] push n=%d depth now %d\n", n, vm->ngbind);
    return 1;
}

static void gen_pop(wet_ilvm *vm) {
    if (vm && vm->ngbind > 0) vm->ngbind--;
    if (getenv("WET_TRACE") && vm) fprintf(stderr, "[gbind] pop depth now %d\n", vm->ngbind);
}

/* ---- tokens: resolving a call target, a field, an element type ------------------- */

typedef struct {
    uint32_t row;                    /* MethodDef row, 0 when only a name is known */
    uint32_t ctok;                   /* the CALL SITE's own metadata token (0x0A MemberRef etc.) */
    uint32_t owner;                  /* declaring TypeDef row, 0 when external */
    int      img;                    /* image the target row belongs to */
    int      intrin;                 /* 1 = a runtime-provided no-op (see below) */
    char     name[WET_NET_NAME_MAX];
    wet_sig_method sig;
    /* A MethodSpec call: the generic arguments the callee runs under. Resolved type tokens
     * (0x02 TypeDef / 0x01 TypeRef), not type names -- `constrained. !!T` needs the handle. */
    uint32_t mv[4];
    int8_t   mimg[4];                /* image each mv token indexes */
    int      nmv;
    /* An ARRAY type named through a TypeSpec: `new int[2,3]` calls
     * `int32[0...,0...]::.ctor(int32,int32)`, and `m[i,j]` calls `::Get`/`::Set` on the same
     * kind of token. arr = 1 when the parent type is an array, arr_rank/arr_ek its shape. */
    uint8_t  arr;
    uint8_t  arr_rank;
    uint8_t  arr_ek;
    /* The call names a member of an INTERFACE (the resolved method was abstract), so the body is
     * the receiver's implementation of it -- not necessarily the method of the same name. C#
     * writes an explicit implementation under a dotted name, and `callvirt IDisposable::Dispose`
     * must reach `void S.IDisposable.Dispose()` rather than S's own public `Dispose`. */
    uint8_t  iface;
    /* The ELEMENT's width in CLR bytes. ek cannot answer it -- every primitive from one to four
     * bytes is ILV_I4 here -- and it is what an initializer blob is copied by: a `short[,]` filled
     * from a FieldRVA read every OTHER element ("0,2,4,6" for {0,1},{2,3}) because the copy used
     * four bytes per element. */
    uint8_t  arr_esz;
    /* A call on a generic TYPE's instantiation: the type's arguments (see wet_ilvm.targ). */
    uint32_t ta[4];
    int8_t   taimg[4];
    int      nta;
    /* The primitive the declaring type names, when it names one (`System.Single::GetHashCode`
     * through `call`): its instance methods take `this` as a byref to the value. */
    uint8_t  prim;
} call_t;

/* Is this rendered type name a generic parameter ("!0", "!!1")? Such a parameter is the ONLY
 * thing the arity-only fallback in dispatch is allowed to treat as a wildcard. */
static int is_generic_param(const char *n) { return n[0] == '!' ; }

/* sig_same with generic parameters as wildcards: `Box<T>::Add(!0)` matches a call site that
 * spells the type argument (`int32`). Everything else must still match exactly -- the fallback
 * used to accept ANY same-arity overload, and that is how `sb.Append('!')` (Append(char)) landed
 * in Append(string), which then called String.get_Length on a char and raised
 * NullReferenceException on a program with no nulls in it. */
static int sig_generic_ok(const wet_sig_method *a, const wet_sig_method *b) {
    if (a->nparams != b->nparams) return 0;
    if (!ret_ok(a->ret, b->ret) && !is_generic_param(a->ret) && !is_generic_param(b->ret)) return 0;
    uint32_t n = a->nparams < 8 ? a->nparams : 8;
    for (uint32_t i = 0; i < n; i++) {
        if (is_generic_param(a->params[i]) || is_generic_param(b->params[i])) continue;
        if (strcmp(a->params[i], b->params[i])) return 0;
    }
    return 1;
}

/* Return types are compared, but a TYPE REFERENCE renders as "class ref#4" -- the ROW NUMBER is
 * per-image, so `Append` returning StringBuilder is "class ref#4" at the call site and
 * "class ref#57" inside mscorlib. Comparing that text refused every fluent StringBuilder method.
 * A name carrying '#' is compared by KIND only; primitives must still agree exactly. */
/* A signature type spelled with a row number ("valuetype type#212", "class ref#4", "spec#17")
 * names a row of ONE image's tables. Two images can only be compared by name, so this turns such
 * a string into the type's full name using the image it belongs to, and leaves primitives alone. */
static void sig_type_name(wet_ilvm *vm, int img, const char *in, char *out, size_t cap) {
    const char *h = strchr(in, '#');
    if (!h) { snprintf(out, cap, "%s", in); return; }
    const char *b = h;
    while (b > in && b[-1] >= '0' && b[-1] <= '9') b--;
    while (b > in && ((b[-1] >= 'a' && b[-1] <= 'z') || (b[-1] >= 'A' && b[-1] <= 'Z'))) b--;
    uint32_t row = (uint32_t)strtoul(h + 1, NULL, 10);
    uint32_t table = 0;
    if (!strncmp(b, "ref#", 4)) table = 0x01000000u;
    else if (!strncmp(b, "type#", 5)) table = 0x02000000u;
    else if (!strncmp(b, "spec#", 5)) table = 0x1B000000u;
    else if (!strncmp(b, "mref#", 5)) table = 0x0A000000u;
    else { snprintf(out, cap, "%s", in); return; }
    int save = vm->cur;
    wet_rt *srt = vm->rt;
    if (img != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, img)) {
            if (getenv("WET_TRACE"))
                fprintf(stderr, "[sig] cannot switch to img=%d for '%s' (cur=%d nimg=%d)\n", img,
                        in, save, (int)vm->nimg);
            snprintf(out, cap, "%s", in);
            return;
        }
    }
    char nm[WET_NET_NAME_MAX * 2];
    nm[0] = 0;
    int ok = 0;
    if (table == 0x02000000u) {
        /* a TypeDef's row knows its namespace and name separately, and a bare name would not
         * compare with the TypeRef spelling of the same type */
        wet_netmeta_type ty;
        if (wet_netmeta_type_row(vm->buf, vm->len, row, &ty)) {
            snprintf(nm, sizeof nm, "%s%s%s", ty.ns, ty.ns[0] ? "." : "", ty.name);
            ok = 1;
        }
    } else if (table == 0x01000000u) {
        char trns[WET_NET_NAME_MAX], trnm[WET_NET_NAME_MAX];
        if (wet_netmeta_typeref_name(vm->buf, vm->len, row, trns, sizeof trns, trnm, sizeof trnm)) {
            snprintf(nm, sizeof nm, "%s%s%s", trns, trns[0] ? "." : "", trnm);
            ok = 1;
        }
    }
    if (!ok) ok = wet_netmeta_token_name(vm->buf, vm->len, table | row, nm, sizeof nm);
    if (img != save) {
        vm->img[img].rt = vm->rt;
        img_switch(vm, save);
        vm->rt = srt;
    }
    if (!ok) {
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[sig] unresolved '%s' table=0x%02X row=%u img=%d cur=%d nrows=%u\n", in,
                    (unsigned)(table >> 24), (unsigned)row, img, (int)vm->cur,
                    (unsigned)0);
        snprintf(out, cap, "%s", in);
        return;
    }
    const char *kind = strncmp(in, "valuetype", 9) ? "class" : "valuetype";
    snprintf(out, cap, "%s %s", kind, nm);
}

static int ret_ok(const char *a, const char *b) {
    if (!strcmp(a, b)) return 1;
    /* VOID IS NOT UNKNOWN. The placeholder escape below exists because a signature written in one
     * image cannot spell another image's rows; it must not let a body that returns nothing answer a
     * call that returns a value. `f.Bar<int>()` beside `f.Bar()` -- one generic, one not, both with
     * no parameters -- dispatched to the void body and printed "Bar" twice, because the site's
     * return spelling carried a '#' and that was taken as agreement. */
    if (!strcmp(a, "void") || !strcmp(b, "void")) return 0;
    return strchr(a, '#') != NULL || strchr(b, '#') != NULL;
}

/* One type, two spellings. The signature parser writes a primitive as `int32` -- that is the
 * only text the blob carries -- while a metadata row spells the same type `System.Int32`. An
 * overload chosen by text alone therefore misses, and a call to `Convert.ToInt32(string,int)`
 * ends up "unresolvable" beside eighteen other ToInt32s. A byref or an array keeps its suffix, so
 * `int32&` and `System.Int32&` still compare with each other and not with their values. */
static void tn_full(const char *in, char *out, size_t cap) {
    static const struct { const char *s, *f; } nm[] = {
        {"bool", "System.Boolean"}, {"char", "System.Char"}, {"int8", "System.SByte"},
        {"uint8", "System.Byte"}, {"int16", "System.Int16"}, {"uint16", "System.UInt16"},
        {"int32", "System.Int32"}, {"uint32", "System.UInt32"}, {"int64", "System.Int64"},
        {"uint64", "System.UInt64"}, {"float32", "System.Single"}, {"float64", "System.Double"},
        {"string", "System.String"}, {"object", "System.Object"},
        {"native int", "System.IntPtr"}, {"native uint", "System.UIntPtr"},
        {"typedref", "System.TypedReference"},
    };
    for (size_t i = 0; i < sizeof nm / sizeof nm[0]; i++) {
        size_t ls = strlen(nm[i].s);
        if (!strncmp(in, nm[i].s, ls)) {
            snprintf(out, cap, "%s%s", nm[i].f, in + ls);
            return;
        }
    }
    snprintf(out, cap, "%s", in);
}

static int tn_same(const char *a, const char *b) {
    if (!strcmp(a, b)) return 1;
    char xa[WET_SIG_NAME_MAX], xb[WET_SIG_NAME_MAX];
    tn_full(a, xa, sizeof xa);
    tn_full(b, xb, sizeof xb);
    return !strcmp(xa, xb);
}

static int sig_same(const wet_sig_method *a, const wet_sig_method *b) {
    if (a->nparams != b->nparams) return 0;
    if (!ret_ok(a->ret, b->ret)) return 0;
    uint32_t n = a->nparams < 8 ? a->nparams : 8;
    for (uint32_t i = 0; i < n; i++)
        if (!tn_same(a->params[i], b->params[i])) return 0;
    return 1;
}

/* Spell out the placeholders in a parsed signature. A signature blob is written in ONE image and
 * its row numbers mean nothing in another, so the only comparison two images can make is by name. */
static void sig_expand_sig(wet_ilvm *vm, int img, wet_sig_method *sg) {
    char tmp[WET_SIG_NAME_MAX];
    sig_type_name(vm, img, sg->ret, tmp, sizeof tmp);
    if (strcmp(tmp, sg->ret)) snprintf(sg->ret, sizeof sg->ret, "%s", tmp);
    uint32_t np = sg->nparams < 8 ? sg->nparams : 8;
    for (uint32_t i = 0; i < np; i++) {
        sig_type_name(vm, img, sg->params[i], tmp, sizeof tmp);
        if (strcmp(tmp, sg->params[i])) snprintf(sg->params[i], sizeof sg->params[i], "%s", tmp);
    }
}

static int resolve_call(wet_ilvm *vm, wet_rt *rt, uint32_t token, call_t *out);

static int resolve_call_raw(wet_ilvm *vm, wet_rt *rt, uint32_t token, call_t *out) {
    if (getenv("WET_TRACE"))
        fprintf(stderr, "[rcall] token=0x%08X cur=%d\n", (unsigned)token, vm->cur);
    uint32_t table = (token >> 24) & 0xFF, row = token & 0x00FFFFFFu;
    memset(out, 0, sizeof *out);
    out->ctok = token;
    /* A token is only meaningful inside the image it came from, so the default target image is
     * the current one -- not 0. Without this a MethodDef call inside mscorlib ran its row
     * number against the caller's image and reported "method row not found". */
    out->img = vm->cur;
    int trace = getenv("WET_TRACE") != NULL;
    if (table == 0x06) {
        wet_netmeta_method m;
        if (!method_by_row(vm, row, &m)) { fail(vm, "call target row not found"); return 0; }
        for (uint32_t t = 1; t <= rt->ntypes; t++) {
            const wet_netmeta_type *ty = &rt->types[t - 1];
            if (row >= ty->methods_first && row <= ty->methods_last) { out->owner = t; break; }
        }
        out->row = row;
        if (trace) fprintf(stderr, "[resolve] MethodDef row=%u name='%s' owner=%u\n", row,
                           m.name, out->owner);
        memcpy(out->name, m.name, sizeof out->name);
        const uint8_t *blob = NULL;
        size_t blen = 0;
        if (!wet_netmeta_blob(vm->buf, vm->len, m.sig_idx, &blob, &blen) ||
            !wet_sig_parse_method(blob, blen, &out->sig)) {
            fail(vm, "call target signature unreadable");
            return 0;
        }
        /* A framework image can reach its own InternalCall through a MethodDef -- mscorlib's
         * GetResourceString calls GetResourceFromDefault that way, with no MemberRef in sight.
         * A method WITH IL runs its IL unless the intrinsic is marked replace_il, which only the
         * runtime-policy lookups are (see wet_intrin). */
        if (out->owner && out->owner <= rt->ntypes) {
            const wet_netmeta_type *ty = &rt->types[out->owner - 1];
            char fulltype[WET_NET_NAME_MAX * 2];
            snprintf(fulltype, sizeof fulltype, "%s.%s", ty->ns, ty->name);
            int id = intrin_find(fulltype, m.name, (int)out->sig.nparams);
            if (trace)
                fprintf(stderr, "[resolve]   %s %s::%s/%d -> intrinsic %d (replace=%d)\n",
                        m.rva ? "body" : "bodyless", fulltype, m.name,
                        (int)out->sig.nparams, id, id >= 2 ? g_intrin[id - 2].replace_il : -1);
            if (id && (!m.rva || g_intrin[id - 2].replace_il) && !getenv("WET_PREFER_IL")) {
                out->intrin = id;
                out->row = 0;
                if (trace) fprintf(stderr, "[resolve]   intrinsic %s::%s (by MethodDef)\n",
                                   fulltype, m.name);
                return 1;
            }
        }
        return 1;
    }
    if (table == 0x0A) {
        uint32_t class_tok = 0, sig_idx = 0;
        char nm[WET_NET_NAME_MAX];
        if (trace) fprintf(stderr, "[resolve] MemberRef row=%u\n", row);
        if (!wet_netmeta_memberref(vm->buf, vm->len, row, &class_tok, nm, sizeof nm, &sig_idx)) {
            fail(vm, "MemberRef row not readable");
            return 0;
        }
        memcpy(out->name, nm, sizeof out->name);
        char why[160];                    /* why the name was found but not usable */
        int bodyless_inst = 0;            /* the bodyless match was an interface member */
        why[0] = 0;
        if (((class_tok >> 24) & 0xFF) == 0x02) out->owner = class_tok & 0x00FFFFFFu;
        const uint8_t *blob = NULL;
        size_t blen = 0;
        if (!wet_netmeta_blob(vm->buf, vm->len, sig_idx, &blob, &blen) ||
            !wet_sig_parse_method(blob, blen, &out->sig)) {
            fail(vm, "MemberRef signature unreadable");
            return 0;
        }
        /* A call site names its parameter types by TOKEN -- `valuetype ref#12`, a TypeRef in the
         * CALLER's image -- and the candidate names the same type by its TypeDef row in ITS OWN
         * image. The row numbers mean nothing across images, so both sides are spelled out in
         * full before any comparison: `Int32.Parse(string, NumberStyles)` was unresolvable for
         * exactly this reason, with the overload sitting in mscorlib. */
        sig_expand_sig(vm, (int)vm->cur, &out->sig);
        /* A constructor's first instruction is `call instance void <base>::.ctor()`, and the
         * base is System.Object for every root type. ECMA-335 defines that constructor as
         * doing nothing, and it has no IL body anywhere -- so it is the ONE external method
         * treated as a no-op here. Everything else outside this image still fails. */
        if (((class_tok >> 24) & 0xFF) == 0x01) {
            char tns[WET_NET_NAME_MAX], tnm[WET_NET_NAME_MAX];
            int have = wet_netmeta_typeref_name(vm->buf, vm->len, class_tok & 0x00FFFFFFu, tns,
                                                sizeof tns, tnm, sizeof tnm);
            if (trace) fprintf(stderr, "[resolve]   parent TypeRef %u -> have=%d '%s.%s'\n",
                               class_tok & 0x00FFFFFFu, have, have ? tns : "?", have ? tnm : "?");
            if (have &&
                !strcmp(tns, "System") && !strcmp(tnm, "Object") && !strcmp(nm, ".ctor") &&
                out->sig.nparams == 0) {
                out->intrin = 1;
                out->owner = 0;
                return 1;
            }
            /* Another image: resolve the named type there and the method on it. This is the
             * whole point of registering a second assembly -- `call Math.Abs` stops being an
             * external method and becomes a MethodDef with IL that this interpreter runs. */
            if (have) {
                /* INTRINSIC FIRST, and the order is deliberate. With mscorlib registered as a
                 * second image, `String.Concat` and `String.Equals` DO have IL there -- but that
                 * IL is written against mscorlib's own allocation primitives
                 * (`String.FastAllocateString` is an InternalCall with no body) and against
                 * vectorised `ref char` loops (`EqualsHelper`, which reads through ldind in ways
                 * this interpreter does not model). Running it is not more honest than running a
                 * verified intrinsic; it is a longer path to a refusal. The intrinsic table holds
                 * only methods a probe has proved against the CLR, so it goes first. Any method
                 * NOT in the table still resolves to its IL in another image, which is what
                 * makes cross-image calls work at all. */
                char fulltype[WET_NET_NAME_MAX * 2];
                snprintf(fulltype, sizeof fulltype, "%s.%s", tns, tnm);
                /* The declaring type may BE a primitive: `1.5f.GetHashCode()` names System.Single
                 * and has the float itself on the stack. Its methods are the value's, and their
                 * `this` is a byref to that value (see do_call). */
                {
                    int opri = prim_of_name(fulltype);
                    if (opri) out->prim = (uint8_t)opri;
                }
                int id = intrin_find(fulltype, nm, (int)out->sig.nparams);
                /* GetType has ONE implementation -- Object's -- and every MemberRef to it in
                 * mscorlib names the *receiver's* type as the parent (`Exception::GetType` from
                 * inside Exception.get_Message), so a table keyed by declaring type misses it
                 * and dispatch lands on the InternalCall. Key it by name and arity instead. */
                if (!id && !strcmp(nm, "GetType") && out->sig.nparams == 0)
                    id = intrin_find("System.Object", "GetType", 0);
                if (id && !getenv("WET_PREFER_IL")) {
                    out->intrin = id;
                    out->owner = 0;
                    if (trace) fprintf(stderr, "[resolve]   intrinsic %s::%s\n", fulltype, nm);
                    return 1;
                }
                for (int k = 0; k < vm->nimg; k++) {
                    uint32_t owner = 0, row = 0;
                    if (!find_in_image(vm, k, tns, tnm, nm, &out->sig, &owner, &row, why,
                                       sizeof why, &bodyless_inst)) continue;
                    out->owner = owner;
                    out->row = row;
                    out->img = k;
                    if (trace)
                        fprintf(stderr, "[resolve]   found in image %d: type %u row %u\n", k,
                                owner, row);
                    return 1;
                }
                /* A GENERIC METHOD on a NON-generic type -- `Enumerable.OrderBy<TSource,TKey>` is
                 * called with its type arguments already substituted into the call site's
                 * signature, so an exact text match against the open `OrderBy<TSource,TKey>(
                 * IEnumerable<TSource>, Func<TSource,TKey>)` cannot succeed: one side says
                 * `IEnumerable<KeyValuePair<string,int32>>` and the other says
                 * `IEnumerable<!0>`. The fallback is name + arity with a UNIQUE candidate, and the
                 * MethodSpec's own arguments bind !0/!1 when the body runs. */
                for (int k = 0; k < vm->nimg; k++) {
                    uint32_t owner = 0, row = 0;
                    char whyg[220];
                    whyg[0] = 0;
                    if (!find_loose_in_image(vm, k, tns, tnm, nm, (int)out->sig.nparams, NULL,
                                             &out->sig, &owner, &row, whyg, sizeof whyg)) continue;
                    /* Only a row with IL is an answer: `Action..ctor` and friends are bodyless
                     * InternalCalls whose construction is already modelled by `newobj`, and
                     * returning one of those here turned a working delegate into "row 572 has no
                     * body". A name and arity the metadata only declares is not a call target. */
                    {
                        int savek = vm->cur;
                        wet_netmeta_method mm;
                        int hask = 0;
                        if (k != savek && img_switch(vm, k)) {
                            hask = method_by_row(vm, row, &mm) && mm.rva != 0;
                            vm->img[vm->cur].rt = vm->rt;
                            img_switch(vm, savek);
                        } else hask = method_by_row(vm, row, &mm) && mm.rva != 0;
                        if (!hask) continue;
                    }
                    out->owner = owner;
                    out->row = row;
                    out->img = k;
                    if (trace)
                        fprintf(stderr, "[resolve]   generic method %s.%s in image %d: row %u "
                                "(by name and %d parameter(s))\n", tns, tnm, k, row,
                                (int)out->sig.nparams);
                    return 1;
                }
            }
        }
        /* An ARRAY type reached through a TypeSpec: `int32[0...,0...]::.ctor(int32,int32)`,
         * `::Get(int32,int32)`, `::Set(int32,int32,int32)`. The type has no metadata row of its
         * own -- that is what a TypeSpec is -- so its members are the runtime's, and they are
         * keyed in the intrinsic table under "<array>", a name no TypeDef can have. Without
         * this the .ctor fell through to the delegate branch and refused with a message about
         * delegates for a program that contains none: a refusal has to name its real obstacle. */
        if (((class_tok >> 24) & 0xFF) == 0x1B) {
            uint8_t aek = 0;
            int arank = 0;
            uint8_t aesz = 0;
            /* GENERICINST: 0x15 <TypeDefOrRefOrSpec coded> <argc> <arg>*. When the generic type
             * is a TypeDef in this image its members are ordinary methods, so the call resolves
             * to a real MethodDef and the ctor's own IL runs. `Box<int>` is this case; a
             * framework generic (List<int>) names a TypeRef, which is not this case. */
            const uint8_t *tb = NULL;
            size_t tn = 0;
            if (wet_netmeta_typespec_blob(vm->buf, vm->len, class_tok & 0x00FFFFFFu, &tb, &tn) &&
                tn >= 3 && tb[0] == 0x15) {
                /* GENERICINST := 0x15 Type argc arg* -- and `Type` is a FULL type encoding, so
                 * the generic type comes as 0x11 VALUETYPE / 0x12 CLASS followed by a compressed
                 * TypeDefOrRefOrSpec token. Reading the token straight after 0x15 gave 0x12 as
                 * if it were the low bits of the token, which is why this looked like a TypeRef
                 * and fell through to "a type outside this assembly" for `Box<int>`.
                 *
                 * The coded token is read ONCE: the first version read it in the TypeDef test and
                 * again in the TypeRef test, so the second read started one byte late and
                 * reported row 0 -- a trace, not a guess, is how that was found. */
                size_t to = 1;
                uint8_t form = tb[to++];
                uint32_t coded = 0;
                if ((form == 0x12 || form == 0x11) && rd_cu(tb, tn, &to, &coded)) {
                    uint32_t kind = coded & 3, grow = coded >> 2;
                    /* The instantiation's ARGUMENTS, carried with the resolution: `!0` inside
                     * `Dictionary`2::.ctor` is `int` because THIS call site said so. */
                    out->nta = 0;
                    {
                        size_t ao = to;
                        uint32_t argc = 0;
                        if (rd_cu(tb, tn, &ao, &argc)) {
                            for (uint32_t ai = 0; ai < argc && ai < 4; ai++) {
                                int8_t aimg = 0;
                                out->ta[ai] = decode_type_arg(vm, tb, tn, &ao, &aimg);
                                out->taimg[ai] = aimg;
                            }
                            out->nta = (int)(argc < 4 ? argc : 4);
                        }
                    }
                    if (kind == 0) {                      /* TypeDef: a generic declared here */
                        /* An intrinsic on a generic type is reached through this path, not the
                         * MethodDef one: `Comparer<T>.Default` names `get_Default` on TypeDef
                         * 1210 through a TypeSpec, so without this the getter ran mscorlib's
                         * reflection-based CreateComparer and the comparer it built asked for a
                         * culture. The instantiation's arguments are already in out->ta. */
                        if (grow >= 1 && grow <= rt->ntypes) {
                            const wet_netmeta_type *td = &rt->types[grow - 1];
                            char full[2 * WET_NET_NAME_MAX];
                            if (td->ns[0]) snprintf(full, sizeof full, "%s.%s", td->ns, td->name);
                            else snprintf(full, sizeof full, "%s", td->name);
                            int iid = intrin_find(full, nm, (int)out->sig.nparams);
                            if (iid && !getenv("WET_PREFER_IL")) {
                                out->intrin = iid;
                                out->owner = grow;
                                out->row = 0;
                                out->img = vm->cur;
                                if (trace)
                                    fprintf(stderr, "[resolve]   intrinsic %s::%s (generic "
                                            "TypeDef %u)\n", full, nm, grow);
                                return 1;
                            }
                        }
                        uint32_t mrow = 0;
                        if (method_on_typedef(vm, rt, grow, nm, &out->sig, &mrow)) {
                            out->owner = grow;
                            out->row = mrow;
                            out->img = vm->cur;
                            if (trace)
                                fprintf(stderr, "[resolve]   generic instantiation: '%s' on TypeDef "
                                        "%u row %u\n", nm, grow, mrow);
                            return 1;
                        }
                        if (trace)
                            fprintf(stderr, "[resolve]   generic TypeDef %u has no '%s' with this "
                                    "signature\n", grow, nm);
                    } else if (kind == 1) {               /* TypeRef: another image's generic */
                        /* `List<int>` is mscorlib's List`1. The open type is named by a TypeRef,
                         * so the members are found by naming that type in each loaded image and
                         * asking for the method there; the body is then that image's own IL, run
                         * against that image's own field layout -- the same mechanism that
                         * already runs Math.Abs. */
                        char gns[WET_NET_NAME_MAX], gnm[WET_NET_NAME_MAX];
                        int gok = wet_netmeta_typeref_name(vm->buf, vm->len, grow, gns, sizeof gns,
                                                           gnm, sizeof gnm);
                        if (trace)
                            fprintf(stderr, "[resolve]   generic TypeRef %u -> have=%d '%s.%s'\n",
                                    grow, gok, gok ? gns : "?", gok ? gnm : "?");
                        for (int k = 0; gok && k < vm->nimg; k++) {
                            /* An AMBIGUOUS type name -- `Enumerator` with an empty namespace is
                             * every nested enumerator in the image -- must not be resolved by
                             * taking the first one: that is how a foreach over List<int> ran
                             * some other struct's MoveNext and produced a loop that never ran.
                             * The receiver's own type row says which type it is, so the call is
                             * left to dispatch by name on the runtime type. */
                            int named = count_types_named_in_image(vm, k, gns, gnm);
                            if (named > 1) {
                                out->intrin = 0;
                                out->owner = 0;
                                out->row = 0;
                                out->img = vm->cur;
                                if (trace)
                                    fprintf(stderr, "[resolve]   %s.%s is %d types in image %d: "
                                            "dispatch by name on the receiver\n", gns, gnm, named, k);
                                return 1;
                            }
                            uint32_t gowner = 0, grow2 = 0;
                            int gbody = 0;
                            char gwhy[200];
                            gwhy[0] = 0;
                            if (find_in_image(vm, k, gns, gnm, nm, &out->sig, &gowner, &grow2, gwhy,
                                              sizeof gwhy, &gbody)) {
                                out->owner = gowner;
                                out->row = grow2;
                                out->img = k;
                                if (trace)
                                    fprintf(stderr, "[resolve]   generic %s.%s in image %d: '%s' "
                                            "row %u\n", gns, gnm, k, nm, grow2);
                                return 1;
                            }
                            /* An INTERFACE member (`IComparable<T>::CompareTo`) has no body of
                             * its own: the implementation is the receiver's. Leaving that to the
                             * `gwhy` refusal below made `where T : IComparable<T>` unrunnable, with
                             * a message about a method this interpreter does not have to run. The
                             * call site dispatches by name on the runtime type instead. */
                            if (gbody) {
                                out->intrin = 0;
                                out->owner = 0;
                                out->row = 0;
                                out->img = vm->cur;
                                if (trace)
                                    fprintf(stderr, "[resolve]   %s.%s is a bodyless instance "
                                            "member: dispatch by name at the call\n", gns, nm);
                                return 1;
                            }
                            /* Same reasoning as below: `.ctor`/`Invoke` on a generic
                             * instantiation is newobj's and callvirt's to judge. */
                            if (gwhy[0] && strcmp(nm, ".ctor") && strcmp(nm, "Invoke")) {
                                fail(vm, gwhy);
                                return 0;
                            }
                            /* Fall back to name + parameter count, which is what a method whose
                             * signature mentions `!0` needs. Unique candidate only. */
                            gwhy[0] = 0;
                            char p0name[2 * WET_NET_NAME_MAX];
                            p0name[0] = 0;
                            if (out->sig.nparams >= 1 && out->sig.params[0][0])
                                (void)gen_param_type_name(vm, out->sig.params[0], p0name,
                                                          sizeof p0name);
                            if (find_loose_in_image(vm, k, gns, gnm, nm, (int)out->sig.nparams,
                                                    p0name[0] ? p0name : NULL, &out->sig,
                                                    &gowner, &grow2, gwhy, sizeof gwhy)) {
                                out->owner = gowner;
                                out->row = grow2;
                                out->img = k;
                                if (trace)
                                    fprintf(stderr, "[resolve]   generic %s.%s in image %d: '%s' "
                                            "row %u (by name and %d parameter(s))\n", gns, gnm, k,
                                            nm, grow2, (int)out->sig.nparams);
                                return 1;
                            }
                            /* A bodyless `.ctor`/`Invoke` is not this lookup's verdict to give:
                             * `newobj Func<int,int>::.ctor` builds a delegate whose .ctor is
                             * native by design, and the construction is modelled in newobj. The
                             * refusal belongs there. */
                            if (gwhy[0] && strcmp(nm, ".ctor") && strcmp(nm, "Invoke")) {
                                fail(vm, gwhy);
                                return 0;
                            }
                        }
                    }
                }
            }
            if (typespec_array_kind(vm, class_tok & 0x00FFFFFFu, &aek, &arank, &aesz)) {
                int id = intrin_find("<array>", nm, (int)out->sig.nparams);
                if (id && !getenv("WET_PREFER_IL")) {
                    out->intrin = id;
                    out->owner = 0;
                    out->row = 0;
                    out->arr = 1;
                    out->arr_rank = (uint8_t)arank;
                    out->arr_ek = aek;
                    out->arr_esz = aesz;
                    if (trace) fprintf(stderr, "[resolve]   intrinsic <array>::%s rank=%d ret='%s' np=%d\n", nm, arank,
                                       out->sig.ret, (int)out->sig.nparams);
                    return 1;
                }
                if (!strcmp(nm, ".ctor")) {
                    out->intrin = 0;
                    out->owner = 0;
                    out->row = 0;
                    out->arr = 1;
                    out->arr_rank = (uint8_t)arank;
                    out->arr_ek = aek;
                    out->arr_esz = aesz;
                    if (trace) fprintf(stderr, "[resolve]   array .ctor rank=%d\n", arank);
                    return 1;
                }
                char why2[WET_NET_NAME_MAX * 2];
                snprintf(why2, sizeof why2, "call to '%s' on an array type: only the runtime's own "
                         "array members (Get/Set/Address/.ctor) are modelled", nm);
                fail(vm, why2);
                return 0;
            }
        }
        /* Nothing resolved. A MemberRef whose parent is a TypeSpec -- `newobj List<int>` names
         * a generic instantiation -- lands here, and returning 1 with owner 0 used to send the
         * dispatch after type row 0, which is <Module>: the failure then read "no method with
         * this name and arity on the runtime type chain" and pointed at a type nobody named.
         * A refusal that names the actual obstacle is the only useful answer. */
        if (trace) fprintf(stderr, "[resolve]   unresolved: '%s' parent kind 0x%02X owner=%u row=%u intrin=%d\n",
                           nm, (unsigned)((class_tok >> 24) & 0xFF), out->owner, out->row, out->intrin);
        if (bodyless_inst) {
            /* An interface member: the implementation is the receiver's, so let the call site
             * dispatch by name and signature on the runtime type. This is what `using` does --
             * `callvirt instance void IDisposable::Dispose()` -- and refusing it at resolution
             * time made every `using` statement in the fixture unrunnable, with a message about
             * a method this interpreter does not have to run in the first place. */
            out->intrin = 0;
            out->owner = 0;
            out->row = 0;
            out->img = vm->cur;
            out->iface = 1;
            if (trace) fprintf(stderr, "[resolve]   interface member: dispatch by name at the call\n");
            return 1;
        }
        if (why[0]) { fail(vm, why); return 0; }
        /* A `.ctor` on a TypeSpec parent is allowed through: `newobj Func<int,int>::.ctor` names
         * a generic instantiation, and the delegate construction is modelled, so the refusal
         * belongs to the caller (newobj). `Invoke` gets the same treatment: callvirt checks the
         * receiver for a delegate before it dispatches, so a non-delegate receiver still fails,
         * with the dispatch's own message. Every other member on a TypeSpec keeps the explicit
         * refusal below. */
        if (((class_tok >> 24) & 0xFF) != 0x01 && ((class_tok >> 24) & 0xFF) != 0x02 &&
            strcmp(nm, ".ctor") && strcmp(nm, "Invoke") &&
            !out->owner && !out->row && out->intrin < 2) {
            char why[WET_NET_NAME_MAX * 2];
            snprintf(why, sizeof why, "call to member '%s' names a type token kind 0x%02X "
                     "(a generic instantiation is 0x1B) that this interpreter cannot resolve",
                     nm, (unsigned)((class_tok >> 24) & 0xFF));
            fail(vm, why);
            return 0;
        }
        return 1;
    }
    if (table == 0x2B) {
        /* A generic method instantiation: `Show<Tagged>(...)` calls a MethodSpec whose Method
         * column names the MethodDef of `Show` and whose Instantiation column binds its `!!T`s.
         * Resolve the method through the first column (so name, signature, owner and row are
         * the ordinary ones) and carry the binding alongside it. */
        uint32_t mtok = 0;
        const uint8_t *inst = NULL;
        size_t ilen = 0;
        if (trace) fprintf(stderr, "[resolve] MethodSpec row=%u token=0x%08X [%zu]\n", row,
                           (unsigned)token, vm->len);
        if (!wet_netmeta_methodspec(vm->buf, vm->len, row, &mtok, &inst, &ilen)) {
            fail(vm, "MethodSpec row not readable");
            return 0;
        }
        if (trace) fprintf(stderr, "[resolve] MethodSpec -> method token 0x%08X\n", (unsigned)mtok);
        vm->resolving_mspec = 1;
        int msok = resolve_call(vm, rt, mtok, out);
        vm->resolving_mspec = 0;
        if (!msok) return 0;
        if (!parse_geninst(vm, inst, ilen, out->mv, &out->nmv)) {
            fail(vm, "generic method instantiation names an argument this interpreter does not model "
                     "(only concrete valuetype/class handles are bound)");
            return 0;
        }
        for (int mi = 0; mi < out->nmv; mi++) out->mimg[mi] = (int8_t)vm->cur;
        for (int mi = 0; mi < out->nmv; mi++) {
            uint32_t a = out->mv[mi];
            int var = 0, kidx2 = (int)(a & 0x00FFFFFFu);
            if ((a >> 24) == 0xFE) var = 1;
            else if ((a >> 24) == 0xFD) var = 2;
            if (!var) continue;
            uint32_t got = 0;
            const uint32_t *src = NULL;
            int nsrc = 0;
            if (var == 1 && vm->ntarg > 0) {
                src = vm->targ[vm->ntarg - 1].t; nsrc = (int)vm->targ[vm->ntarg - 1].n;
            } else if (var == 2 && vm->ngbind > 0) {
                src = vm->gbind[vm->ngbind - 1].t; nsrc = (int)vm->gbind[vm->ngbind - 1].n;
            }
            if (src && kidx2 < nsrc) {
                got = src[kidx2];
                /* The forwarded token keeps the image it was written in. */
                out->mimg[mi] = (var == 1) ? vm->targ[vm->ntarg - 1].img[kidx2]
                                           : vm->gbind[vm->ngbind - 1].img[kidx2];
            }
            if (!got) {
                char why3[256];
                snprintf(why3, sizeof why3,
                         "generic method instantiation forwards %s but the %s in flight has no "
                         "binding for it (call '%.64s' token 0x%08X arg %d of %d, ntarg=%d "
                         "ngbind=%d)",
                         var == 1 ? "!T" : "!!T", var == 1 ? "type" : "method",
                         out->name, (unsigned)token, mi, out->nmv, vm->ntarg, vm->ngbind);
                fail(vm, why3);
                return 0;
            }
            out->mv[mi] = got;
        }
        return 1;
    }
    fail(vm, "call to a token table this interpreter does not resolve (only MethodDef, MemberRef "
             "and MethodSpec)");
    return 0;
}

/* The caller's signature is spelled in the caller's image -- and that image is the current one
 * right now, which is the only moment its row numbers can be turned into names. */
static int resolve_call(wet_ilvm *vm, wet_rt *rt, uint32_t token, call_t *out) {
    if (!resolve_call_raw(vm, rt, token, out)) return 0;
    sig_expand_sig(vm, vm->cur, &out->sig);
    return 1;
}

/* Walk a runtime type's chain for the method the caller named. A virtual call resolves to
 * the most-derived body; a method with no IL body (abstract, or an internal call) makes the
 * dispatch fail honestly instead of running an empty body. */
/* A body that RETURNS A VALUE TYPE cannot be the body of a call that declares a REFERENCE result.
 * `List<T>` has a public `GetEnumerator()` returning the ENUMERATOR STRUCT; `IEnumerable<T>` is
 * served by an explicit implementation that returns the boxed `IEnumerator<T>`. Both are named
 * "GetEnumerator", both are arity 0, both have IL, and the struct one resolved first -- so `foreach`
 * over an `IEnumerable<T>` received a value whose every `MoveNext` mutated a COPY and answered true
 * forever. Only a RESOLVED reference on the call side rejects a struct body: an unresolved name
 * (`class#42<...>`) or a type parameter says nothing about the kind. */
static int ret_kind_ok(const wet_sig_method *cand, const call_t *c) {
    if (strncmp(cand->ret, "valuetype", 9)) return 1;      /* the body does not return a struct */
    if (!strncmp(c->sig.ret, "valuetype", 9)) return 1;    /* the call wants a struct too */
    if (!strncmp(c->sig.ret, "class", 5)) return 0;        /* a reference is not a struct */
    if (!strncmp(c->sig.ret, "string", 6)) return 0;
    if (!strncmp(c->sig.ret, "object", 6)) return 0;
    return 1;                                             /* anything else says nothing */
}

static int dispatch_once(wet_ilvm *vm, wet_rt *rt, const call_t *c, uint32_t rtype,
                         uint32_t *row, int *img, int fallback) {
    uint32_t t = rtype, last = 0;
    int guard = 0;
    int trace = getenv("WET_TRACE") != NULL;
    if (trace)
        fprintf(stderr, "[dispatch] rtype=%u name='%s' nparams=%u fallback=%d\n", rtype,
                c->name, c->sig.nparams, fallback);
    while (t && t <= rt->ntypes && guard++ < 64) {
        wet_netmeta_method ms_small[256];
        wet_netmeta_method *ms = NULL;
        int nm = methods_of(vm, &rt->types[t - 1], ms_small, &ms);
        if (!ms) continue;
        if (trace) fprintf(stderr, "[dispatch]   type %u '%s' has %d methods\n", t,
                           rt->types[t - 1].name, nm);
        for (int k = 0; k < nm; k++) {
            if (trace && !strcmp(ms[k].name, c->name))
                fprintf(stderr, "[dispatch]   candidate '%s' row=%u rva=%u\n", ms[k].name,
                        ms[k].row, ms[k].rva);
            if (strcmp(ms[k].name, c->name)) continue;
            const uint8_t *blob = NULL;
            size_t blen = 0;
            wet_sig_method sg;
            if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
                !wet_sig_parse_method(blob, blen, &sg)) continue;
            /* A MethodDef's parameter types are TOKENS: `sig_type_name` on the parse would need
             * the emitting image's row tables, so the parse leaves them spelling `class type#2`
             * and the call site -- resolved from a MemberRef in the program's own image -- spells
             * `class MonoVirtuals.Y`. Comparing the two without resolving the def side is why
             * `f (X o)` won every overload race against `f (Y o)`: no candidate could ever match,
             * so dispatch fell through to name+arity and took the first body it saw. Resolve here,
             * with the image the method's own row came from, before any comparison. */
            {
                char rz[WET_NET_NAME_MAX * 2];
                sig_type_name(vm, vm->cur, sg.ret, rz, sizeof rz);
                snprintf(sg.ret, sizeof sg.ret, "%s", rz);
                uint32_t nq = sg.nparams < 8 ? sg.nparams : 8;
                for (uint32_t q = 0; q < nq; q++) {
                    sig_type_name(vm, vm->cur, sg.params[q], rz, sizeof rz);
                    memcpy(sg.params[q], rz, sizeof rz < sizeof sg.params[q] ? sizeof rz
                                                                          : sizeof sg.params[q]);
                    sg.params[q][sizeof sg.params[q] - 1] = 0;
                }
            }
            /* A body that RETURNS A VALUE TYPE cannot be the body of a call that declares a
             * reference result. `List<T>` has a public `GetEnumerator()` returning the ENUMERATOR
             * STRUCT; `IEnumerable<T>` is served by an explicit implementation that returns the
             * boxed `IEnumerator<T>`. Both are name "GetEnumerator", arity 0, both have IL, and the
             * struct one resolved first -- so `foreach` over an `IEnumerable<T>` received a value
             * whose every `MoveNext` mutated a COPY and answered true forever. */
            if (!ret_kind_ok(&sg, c)) {
                if (trace)
                    fprintf(stderr, "[dispatch]   '%s' row=%u returns a value type where a ref was "
                            "asked for\n", ms[k].name, ms[k].row);
                continue;
            }
            /* The resolver already chose a row for this call -- it is the only place that can,
             * because two overloads of one arity differ by a parameter type whose signature
             * strings are per-image rows. A row the caller named wins over name+arity guessing. */
            if (c->row && ms[k].row == c->row) {
                if (!ms[k].rva) {
                    fail(vm, "dispatch found the method but it has no IL body (abstract or native)");
                    return 0;
                }
                *row = ms[k].row;
                return 1;
            }
            /* A `new` method is a DIFFERENT SLOT, so it can never be the body of a call that named
             * another row. `b.Foo2()` compiles to `callvirt A::Foo2(int)` with the base's
             * optional 99 inserted at the call site, and B.Foo2 is `new` -- accepting it by
             * name+arity answered 77 where the reference answers 99 (gtest-optional-13, which
             * then returned 5 with nothing printed). */
            /* The rule needs the call to have NAMED a MethodDef of this image: only then does
             * "this row's slot" mean anything. A MemberRef (interface members, framework
             * generics) resolves to a row in another image and an explicit implementation of it
             * is always a fresh slot -- skipping those broke Dictionary and LINQ enumeration. */
            /* Only an OVERRIDE can stand in for the named row: virtual (0x0040) and reusing the
             * base slot (NewSlot 0x0100 clear). `public new int Foo2(int)` is not virtual at all
             * (flags 0x0086: Public|HideBySig), which is why testing 0x0100 alone never fired. */
            if (c->row && (c->ctok >> 24) == 0x06u && c->img == vm->cur && t != c->owner &&
                (!(ms[k].flags & 0x0040u) || (ms[k].flags & 0x0100u))) {
                if (trace)
                    fprintf(stderr, "[dispatch]   row=%u is `new` (NewSlot): not this call's "
                            "body\n", ms[k].row);
                continue;
            }
            /* An exact signature match first. A generic type's instantiated call-site
             * signature spells the type argument (int32) where the MethodDef spells the
             * generic parameter (!0), so the same name and arity is accepted as a second
             * pass -- recorded here because it is a real relaxation, not a formality. */
            int same9 = sig_same(&sg, &c->sig);
            if (trace) fprintf(stderr, "[dispatch]   row=%u same=%d fallback=%d def='%s' call='%s'\n",
                               ms[k].row, same9, fallback, sg.ret, c->sig.ret);
            if (!same9) {
                if (trace) fprintf(stderr, "[dispatch]   row=%u ret def='%s' call='%s'\n", ms[k].row,
                                   sg.ret, c->sig.ret);
                if (trace && sg.nparams == c->sig.nparams && sg.nparams <= 2) {
                    for (uint32_t q = 0; q < sg.nparams; q++)
                        fprintf(stderr, "[dispatch]   row=%u p%u def='%s' call='%s'\n", ms[k].row, q,
                                sg.params[q], c->sig.params[q]);
                }
                if (!fallback || sg.nparams != c->sig.nparams) continue;
                if (!sig_generic_ok(&sg, &c->sig)) continue;
            }
            if (!ms[k].rva) {
                fail(vm, "dispatch found the method but it has no IL body (abstract or native)");
                return 0;
            }
            *row = ms[k].row;
            return 1;
        }
        if (ms != ms_small) free(ms);
        /* An EXPLICIT interface implementation is private and its metadata name is MANGLED:
         * `System.Collections.Generic.IEnumerable<System.Int32>.GetEnumerator`. The CLR reaches it
         * through MethodImpl; Roslyn's iterator state machines carry no MethodImpl row at all,
         * only that name. So a method whose name ends in `.` + the asked name, with the SAME
         * signature, is the row the call means -- and the return type is what tells
         * `IEnumerable<int>.GetEnumerator` from `IEnumerable.GetEnumerator`. */
        for (int loose = 0; loose < 2; loose++)
        for (int k = 0; k < nm; k++) {
            size_t nl2 = strlen(ms[k].name), cl2 = strlen(c->name);
            if (nl2 <= cl2 + 1 || ms[k].name[nl2 - cl2 - 1] != '.') continue;
            if (strcmp(ms[k].name + nl2 - cl2, c->name)) continue;
            const uint8_t *blob = NULL;
            size_t blen = 0;
            wet_sig_method sg;
            if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
                !wet_sig_parse_method(blob, blen, &sg)) continue;
            /* Exact first; then the relaxation the primary pass already uses, because an
             * implementation of `IEnumerator<int>.get_Current` spells its result `!0` where the
             * call site spells it `int32`. */
            if (!sig_same(&sg, &c->sig)) {
                if (!loose || sg.nparams != c->sig.nparams) continue;
                if (!sig_generic_ok(&sg, &c->sig)) continue;
            }
            if (!ms[k].rva) {
                fail(vm, "dispatch found the explicit interface implementation but it has no IL "
                         "body (abstract or native)");
                return 0;
            }
            if (trace)
                fprintf(stderr, "[dispatch]   explicit '%s' row=%u\n", ms[k].name, ms[k].row);
            *row = ms[k].row;
            return 1;
        }
        last = t;
        t = rt->ext[t];
    }

    /* The chain ended at a type whose base is a TypeRef into another assembly: `Point` inherits
     * object::ToString, and Point's ext is 0 because its base lives in mscorlib. Linear search of
     * this image cannot see that method, so the search continues in the image the base names. */
    if (last) {
        uint32_t ext = wet_netmeta_type_extends_token(vm->buf, vm->len, last);
        if ((ext >> 24) == 0x01) {
            char tns[WET_NET_NAME_MAX], tnm[WET_NET_NAME_MAX];
            if (wet_netmeta_typeref_name(vm->buf, vm->len, ext & 0x00FFFFFFu, tns, sizeof tns,
                                         tnm, sizeof tnm)) {
                for (int k = 0; k < vm->nimg; k++) {
                    if (k == vm->cur) continue;
                    uint32_t owner = 0, r = 0;
                    if (!find_in_image(vm, k, tns, tnm, c->name, &c->sig, &owner, &r,
                                       NULL, 0, NULL)) continue;
                    if (trace)
                        fprintf(stderr, "[dispatch]   inherited from image %d '%s.%s'\n", k, tns,
                                tnm);
                    *row = r;
                    if (img) *img = k;
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int dispatch_method(wet_ilvm *vm, wet_rt *rt, const call_t *c, uint32_t rtype,
                           uint32_t *row, int *img);

/* Dispatch in the image the runtime type belongs to: an object made by mscorlib's IL has a
 * type row that only means something in mscorlib's metadata. */
/* An EXPLICIT interface implementation carries the interface's name in its own metadata name:
 * `void IDisposable.Dispose()` is a MethodDef named "System.IDisposable.Dispose". A call through
 * the interface token names only "Dispose", so a name-only search finds the type's PUBLIC
 * `Dispose` -- a different method, and in the corpus one that throws while the explicit one counts
 * (`using (s)` raised ApplicationException where the CLR incremented a counter). Try the qualified
 * name first; the unqualified search still answers every IMPLICIT implementation, where the public
 * method is the implementation. */
static uint32_t explicit_iface_impl(wet_ilvm *vm, int timg, uint32_t trow, const call_t *c) {
    if (!trow || !c->owner || !c->name || !c->name[0]) return 0;
    char iname[WET_NET_NAME_MAX];
    if (!type_full_in(vm, (int)c->img, c->owner, iname, sizeof iname) || !iname[0]) return 0;
    char want[WET_NET_NAME_MAX * 2];
    snprintf(want, sizeof want, "%s.%s", iname, c->name);
    uint32_t r = 0;
    char why[WET_NET_NAME_MAX * 2];
    why[0] = 0;
    int hit = method_on_row_in_image(vm, timg, trow, want, (int)c->sig.nparams, &r, why, sizeof why);
    if (getenv("WET_TRACE"))
        fprintf(stderr, "[exp] iname='%s' name='%s' nta=%d want='%s' hit=%d why='%s'\n",
                iname, c->name, (int)c->nta, want, hit, why);
    if (hit) return r;
    if (!strchr(iname, '`')) return 0;
    {   /* arguments of an INSTANTIATED generic interface, from the binding in flight */
        char base[WET_NET_NAME_MAX];
        snprintf(base, sizeof base, "%s", iname);
        char *tick = strrchr(base, '`');
        if (!tick) return 0;
        /* The arity the backtick states is the interface's OWN: `IOp`1` takes one argument, and
         * asking for four read the method's second parameter (`OP`) as a type argument and built
         * `IOp<System.UInt16, Test1+Op>`, which names nothing. The metadata name ALSO spells the
         * nested-type separator as `.` where the type's full name uses `+`:
         * `Test1.IOp<System.UInt16>.Func`. */
        int ar = atoi(tick + 1);
        *tick = 0;
        if (ar < 1 || ar > 4) ar = 1;
        for (char *q = base; *q; q++) if (*q == '+') *q = '.';
        char ga[4 * WET_NET_NAME_MAX];
        size_t at = 0;
        ga[0] = 0;
        for (int i = 0; i < ar; i++) {
            char a1[WET_NET_NAME_MAX];
            if (!tparam_name(vm, (uint32_t)i, a1, sizeof a1) || !a1[0]) break;
            at += (size_t)snprintf(ga + at, sizeof ga - at, "%s%s", i ? ", " : "", a1);
            if (at >= sizeof ga - 1) break;
        }
        if (!at) return 0;
        snprintf(want, sizeof want, "%s<%s>.%s", base, ga, c->name);
        if (getenv("WET_TRACE")) fprintf(stderr, "[exp] instantiated want='%s'\n", want);
        if (method_on_row_in_image(vm, timg, trow, want, (int)c->sig.nparams, &r, why, sizeof why))
            return r;
    }
    return 0;
}

/* When nothing names the interface -- the resolver reached the member "loosely", so the call
 * carries no owner -- an explicit implementation is still identifiable by its SHAPE: its metadata
 * name is "<Interface>.<Method>", the only place a '.' appears in a method name. Exactly one such
 * method of this arity answers; two are a refusal, because choosing between them would be a guess.
 * `struct S : IDisposable { void IDisposable.Dispose(){} public void Dispose(){throw ...;} }` is
 * the corpus case: `using (s)` must increment, not throw. */
static uint32_t explicit_any_impl(wet_ilvm *vm, int timg, uint32_t trow, const char *mname, int np) {
    if (!trow || !mname || !mname[0]) return 0;
    int save = vm->cur;
    uint32_t found = 0;
    int cands = 0;
    if (timg != save) {
        vm->img[save].rt = vm->rt;
        if (!img_switch(vm, timg)) return 0;
    }
    wet_netmeta m;
    if (wet_netmeta_parse(vm->buf, vm->len, &m)) {
        int cap = (int)m.nrows_typedef + 4;
        wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
        int nt = ts ? wet_netmeta_types(vm->buf, vm->len, ts, cap) : 0;
        for (int i = 0; i < nt && cands < 2; i++) {
            if (ts[i].row != trow) continue;
            wet_netmeta_method ms_small[256];
            wet_netmeta_method *ms = NULL;
            int nm = methods_of(vm, &ts[i], ms_small, &ms);
            if (!ms) continue;
            size_t ml = strlen(mname);
            for (int k = 0; k < nm && cands < 2; k++) {
                const char *n = ms[k].name;
                size_t nl = strlen(n);
                if (nl <= ml + 1 || strcmp(n + nl - ml, mname)) continue;
                if (n[nl - ml - 1] != '.') continue;
                const uint8_t *blob = NULL;
                size_t blen = 0;
                wet_sig_method sg;
                if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
                    !wet_sig_parse_method(blob, blen, &sg))
                    continue;
                if ((int)sg.nparams != np || !ms[k].rva) continue;
                cands++;
                found = ms[k].row;
            }
            if (ms != ms_small) free(ms);
        }
        free(ts);
    }
    if (timg != save) {
        vm->img[timg].rt = vm->rt;
        img_switch(vm, save);
    }
    return cands == 1 ? found : 0;
}

static int dispatch_in_image(wet_ilvm *vm, const call_t *c, uint32_t rtype, int img,
                             uint32_t *row, int *target_img) {
    /* `Type.FindMembers` walks a type's member table through mscorlib's own reflection IL, which
     * this model cannot run faithfully: it returned an element whose ToString printed a single
     * control byte where the CLR prints `System.Reflection.RuntimeEventInfo` (test-xml-037). A named
     * refusal is the honest answer until the member objects exist. */
    if (c->name && !strcmp(c->name, "FindMembers")) {
        fail(vm, "Type.FindMembers: reflection over member lists is not modelled, and a wrong "
                 "value is worse than none");
        return 0;
    }

    *target_img = img;
    if (img < 0 || img >= vm->nimg || img == vm->cur) {
        wet_rt *rt = rt_get(vm);
        return rt ? dispatch_method(vm, rt, c, rtype, row, target_img) : 0;
    }
    int save = vm->cur;
    vm->img[save].rt = vm->rt;
    if (!img_switch(vm, img)) return 0;
    wet_rt *rt = rt_get(vm);
    int ok = rt ? dispatch_method(vm, rt, c, rtype, row, target_img) : 0;
    vm->img[img].rt = vm->rt;
    img_switch(vm, save);
    return ok;
}

/* Walk the base chain across IMAGES and through generic instantiations. `extends` may be a
 * TypeDef row in this image, a TypeRef into another assembly, or a TypeSpec naming a generic base
 * -- `WhereSelectListIterator`2 : Iterator`1<!1>`, which is how every LINQ iterator inherits
 * `GetEnumerator`. `rt->ext[t]` only follows the first case, so a nested runtime type looked like
 * it declared no `GetEnumerator` at all. The search compares name, arity and parameter SHAPES (the
 * site is closed, the declaration open, and shape is the only honest comparison), and answers only
 * when exactly one candidate matches. */
static int dispatch_up_chain(wet_ilvm *vm, const call_t *c, uint32_t rtype, int img,
                             uint32_t *row, int *out_img) {
    if (vm->no_chain_walk) return 0;
    int save = vm->cur;
    uint32_t t = 0, found = 0;
    int ti = img, found_img = img, nf = 0;
    /* Start at the receiver's FIRST BASE, not at the receiver: the same-image walk in
     * dispatch_once has already searched the type and its base chain as far as `rt->ext` reaches,
     * and only the step it cannot take -- cross-image, or through a generic instantiation -- is
     * this function's business. Starting at the type itself shadowed top-level declarations
     * (`Enum.InternalCompareTo` answered for a call that had its own override) and broke enums.cs. */
    {
        vm->img[vm->cur].rt = vm->rt;
        if (ti != vm->cur && !img_switch(vm, ti)) return 0;
        uint32_t etok = wet_netmeta_type_extends_token(vm->buf, vm->len, rtype);
        int i2 = ti;
        int ok0 = etok && open_type_of_token(vm, etok, &t, &i2);
        vm->img[vm->cur].rt = vm->rt;
        if (!ok0) {
            if (save != vm->cur) img_switch(vm, save);
            return 0;
        }
        ti = i2;
    }
    for (int guard = 0; guard < 64 && t; guard++) {
        vm->img[vm->cur].rt = vm->rt;
        if (ti != vm->cur && !img_switch(vm, ti)) break;
        wet_rt *r = rt_get(vm);
        if (!r || t > (uint32_t)r->ntypes) break;
        wet_netmeta_method ms[256];
        int nm = wet_netmeta_methods(vm->buf, vm->len, &r->types[t - 1], ms, 256);
        for (int i = 0; i < nm && nf < 2; i++) {
            if (strcmp(ms[i].name, c->name) || !ms[i].rva) continue;
            const uint8_t *b = NULL;
            size_t bl = 0;
            wet_sig_method sg;
            if (!wet_netmeta_blob(vm->buf, vm->len, ms[i].sig_idx, &b, &bl) ||
                !wet_sig_parse_method(b, bl, &sg))
                continue;
            if (sg.nparams != c->sig.nparams) continue;
            char cret[WET_NET_NAME_MAX * 2];
            sig_type_name(vm, ti, sg.ret, cret, sizeof cret);
            if (!sig_shape_same(cret, c->sig.ret)) continue;
            int allok = 1;
            uint32_t np = sg.nparams < 8 ? sg.nparams : 8;
            for (uint32_t q = 0; q < np; q++) {
                char cp[WET_NET_NAME_MAX * 2];
                sig_type_name(vm, ti, sg.params[q], cp, sizeof cp);
                if (!sig_shape_same(cp, c->sig.params[q])) { allok = 0; break; }
            }
            if (!allok) continue;
            found = ms[i].row;
            found_img = ti;
            nf++;
        }
        if (nf) break;
        uint32_t etok = wet_netmeta_type_extends_token(vm->buf, vm->len, t);
        if (!etok) break;
        uint32_t t2 = 0;
        int i2 = ti;
        if (!open_type_of_token(vm, etok, &t2, &i2)) break;
        if (t2 == t && i2 == ti) break;
        t = t2;
        ti = i2;
    }
    vm->img[vm->cur].rt = vm->rt;
    /* An intrinsic outranks a body found this way: `Enum.CompareTo(object)` exists in mscorlib but
     * its body asks `InternalCompareTo`, an InternalCall with no IL, while this runtime answers the
     * comparison itself from the enum's underlying type. Finding the body and running it would be
     * a worse answer than the one already available, so a name+arity the intrinsic table owns is
     * left to it. */
    int intrin_wins = 0;
    if (nf == 1) {
        char tnm3[2 * WET_NET_NAME_MAX + 2];
        tnm3[0] = 0;
        if (ti != vm->cur && img_switch(vm, ti)) {
            wet_netmeta_token_name(vm->buf, vm->len, 0x02000000u | t, tnm3, sizeof tnm3);
            vm->img[vm->cur].rt = vm->rt;
        }
        if (tnm3[0] && intrin_find(tnm3, c->name, (int)c->sig.nparams) >= 0) intrin_wins = 1;
    }
    if (save != vm->cur) img_switch(vm, save);
    if (nf == 1 && !intrin_wins) {
        *row = found;
        *out_img = found_img;
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[disp]   %s found up the chain in image %d row %u\n", c->name,
                    found_img, found);
        return 1;
    }
    return 0;
}

static int dispatch_method(wet_ilvm *vm, wet_rt *rt, const call_t *c, uint32_t rtype,
                           uint32_t *row, int *img) {
    /* A call through an INTERFACE names the interface's member, and the body is the receiver's
     * implementation OF THAT MEMBER. When the implementation is explicit, C# writes it under the
     * dotted name `Ns.IFace.Method` and keeps the public `Method` as a different function --
     * `struct S : IDisposable { void IDisposable.Dispose(){hit++;} public void Dispose(){throw
     * ...;} }` -- so a name-only dispatch picks the public one and `using (s)` throws where the
     * CLR increments. The dotted name is the only method name with a '.' in it, so a unique
     * suffix match of this arity is the implementation; two are left to the ordinary search,
     * because choosing between them would be a guess. */
    /* The resolver marks a call `iface` when the member was UNRESOLVED and abstract; a resolved
     * abstract member leaves the flag clear. Both are calls through an interface, and the owner's
     * flags say so without a second resolution. */
    int iface_call = c->iface;
    if (!iface_call && c->owner) {
        wet_netmeta_type tw;
        if (wet_netmeta_type_row(vm->buf, vm->len, c->owner, &tw) && (tw.flags & 0x0020u))
            iface_call = 1;
    }
    /* The CLR's IMPLICIT mapping, which the explicit routes must not pre-empt: a class that lists
     * an interface is implemented by its own public method of that name and shape. `class AA : A, I`
     * re-lists the interface its base already implements and declares `public int Foo()`, so
     * `((I)new AA()).Foo()` is AA's body, while a plain `class B : A` keeps the base's EXPLICIT
     * `I.Foo` -- test-826 asserts both from one interface. Nearest type first. */
    if (iface_call && c->owner && c->name[0]) {
        char iname[2 * WET_NET_NAME_MAX + 2];
        if (wet_netmeta_token_name(vm->buf, vm->len, (0x02u << 24) | c->owner, iname,
                                   sizeof iname)) {
            uint32_t t = rtype;
            for (int depth = 0; depth < 16 && t && t <= rt->ntypes; depth++) {
                uint32_t toks[64];
                int n = wet_netmeta_interfaces(vm->buf, vm->len, t, toks, 64);
                int lists = 0;
                for (int i = 0; i < n && !lists; i++) {
                    char nm[2 * WET_NET_NAME_MAX + 2];
                    if (!type_name_of_token(vm, toks[i], nm, sizeof nm)) continue;
                    char *lt = strchr(nm, '<');
                    if (lt) *lt = 0;
                    if (!strcmp(nm, iname)) lists = 1;
                }
                if (lists) {
                    wet_netmeta_method ms_small[256];
                    wet_netmeta_method *ms = NULL;
                    int nms = methods_of(vm, &rt->types[t - 1], ms_small, &ms);
                    char wantfull[4 * WET_NET_NAME_MAX + 4];
                    snprintf(wantfull, sizeof wantfull, "%s.%s", iname, c->name);
                    /* An explicit implementation of an INSTANTIATED generic interface spells its
                     * arguments in its own metadata name -- `Test1.IOp<System.UInt16>.Func`. The
                     * name built from the interface ROW (`Test1.IOp`1.Func`) matches neither of two
                     * implementations that differ only by argument, so the FIRST one answered for
                     * both (gtest-150: 200 where the CLR prints 400). The argument is not in the
                     * call -- it is the method's `!0`, bound in flight -- so tparam_name reads it
                     * from exactly the binding `ldtoken !T` and `constrained.` read. */
                    char wantinst[6 * WET_NET_NAME_MAX + 8];
                    wantinst[0] = 0;
                    {
                        char b0[2 * WET_NET_NAME_MAX + 2];
                        snprintf(b0, sizeof b0, "%s", iname);
                        char *tick = strrchr(b0, '`');
                        if (tick) {
                            *tick = 0;                          /* `IOp`1` -> `IOp` */
                            char ga[4 * WET_NET_NAME_MAX];
                            size_t at = 0;
                            ga[0] = 0;
                            for (int i = 0; i < 4; i++) {
                                char a1[WET_NET_NAME_MAX];
                                if (!tparam_name(vm, (uint32_t)i, a1, sizeof a1) || !a1[0]) break;
                                at += (size_t)snprintf(ga + at, sizeof ga - at, "%s%s",
                                                       i ? ", " : "", a1);
                                if (at >= sizeof ga - 1) break;
                            }
                            if (at) snprintf(wantinst, sizeof wantinst, "%s<%s>.%s", b0, ga, c->name);
                        }
                    }
                    /* Pass 0 is the EXPLICIT body of THIS instantiation (`IOp<ushort>.Func`) when
                     * the arguments could be named, then the EXPLICIT body by open name
                     * (`IAutomobile.Stop`), which beats the public method at the same level --
                     * without that, `public void Stop()` whose body calls
                     * `((IAutomobile)this).Stop()` maps the interface call onto itself and the run
                     * dies of depth. The last pass is the implicit one. */
                    for (int pass = 0; pass < 3 && ms; pass++) {
                        const char *wn = pass == 0 ? wantinst : pass == 1 ? wantfull : c->name;
                        if (!wn || !wn[0]) continue;
                        for (int k = 0; k < nms; k++) {
                            if (strcmp(ms[k].name, wn)) continue;
                            if (pass == 2 && (!(ms[k].flags & 0x0006u) || (ms[k].flags & 0x0010u)))
                                continue;
                            const uint8_t *blob = NULL;
                            size_t blen = 0;
                            wet_sig_method sg;
                            if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
                                !wet_sig_parse_method(blob, blen, &sg)) continue;
                            if (sg.nparams != c->sig.nparams || !ms[k].rva) continue;
                            if (getenv("WET_TRACE"))
                                fprintf(stderr,
                                        "[impl] %s: type %u lists '%s' -> %s row %u\n",
                                        pass == 2 ? "implicit" : "explicit", (unsigned)t, wn,
                                        ms[k].name, ms[k].row);
                            /* A mapping answers with the method the LISTING type declared, and
                             * that method can be virtual: `FailingTest : GenericFileNode` does not
                             * re-list FileNode, so Node::GetStat maps to GenericNode's virtual
                             * body -- but the CLR calls it VIRTUALLY and lands in FailingTest's
                             * override (test-372 prints "FailingTest -- Passed" for exactly this
                             * reason). Resolve the override for the receiver's type before
                             * returning; a non-virtual body comes back unchanged. */
                            int vimg = (int)vm->cur;
                            *row = virt_row_for_type(vm, (int)vm->cur, ms[k].row, rtype, vimg, &vimg);
                            *img = vimg;
                            vm->error = NULL;
                            return 1;
                        }
                    }
                }
                uint32_t etok = wet_netmeta_type_extends_token(vm->buf, vm->len, t);
                if ((etok >> 24) != 0x02u) break;
                t = etok & 0x00FFFFFFu;
            }
        }
    }
    if (iface_call && c->name[0]) {
        /* The interface the call NAMES decides which explicit implementation is the body. Two
         * interfaces with the same method signature (`IA.Draw`, `IB.Draw`) both look like
         * "<something>.Draw", and a shape match took the first of them -- test-30 ran IA's body
         * for a call through IB and left ib_called false. `<interface full name>.<method>` is
         * exact; the shape match remains the fallback for a loose call that carries no owner. */
        uint32_t ifx = explicit_iface_impl(vm, (int)vm->cur, rtype, c);
        if (!ifx) ifx = explicit_any_impl(vm, (int)vm->cur, rtype, c->name, (int)c->sig.nparams);
        if (ifx) {
            *row = ifx;
            if (img) *img = (int)vm->cur;
            if (getenv("WET_TRACE"))
                fprintf(stderr, "[disp] %s np=%d rtype=%u -> explicit implementation row=%u\n",
                        c->name, (int)c->sig.nparams, rtype, ifx);
            return 1;
        }
    }
    if (dispatch_once(vm, rt, c, rtype, row, img, 0)) {
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[disp] %s np=%d rtype=%u -> row=%u img=%d\n", c->name,
                    (int)c->sig.nparams, rtype, *row, *img);
        return 1;
    }
    vm->error = NULL;
    if (dispatch_once(vm, rt, c, rtype, row, img, 1)) return 1;
    /* An explicit interface implementation is not reachable by name: `int IFace.Do(int)` has
     * the metadata name `Ns.IFace.Do` and is private, so both name lookups above miss. The
     * MethodImpl table is the mapping the CLR uses, and it names the body outright. */
    /* A signature comparison cannot decide between images: a MemberRef's parameter type spells
     * `valuetype ref#4` here and `valuetype System.Decimal` in the defining image, because the
     * TypeRef rows are per-image. So when the whole chain declares exactly ONE method of this
     * name and arity, that method is the call -- there is nothing else it could mean. Two
     * same-arity overloads still refuse, which is where an overload choice belongs. */
    {
        uint32_t only = 0, nfound = 0, t2 = rtype, last2 = 0;
        int oimg = *img, guard2 = 0;
        const char *sret = c->sig.ret;
        uint32_t np_site = c->sig.nparams < 8 ? c->sig.nparams : 8;
        const char (*sprm)[WET_SIG_NAME_MAX] = c->sig.params;
        for (int k = 0; k < vm->nimg && nfound < 2; k++) {
            int save = vm->cur;
            if (k != save) {
                vm->img[save].rt = vm->rt;
                if (!img_switch(vm, k)) continue;
            }
            wet_rt *r2 = rt_get(vm);
            t2 = rtype;
            guard2 = 0;
            while (r2 && t2 && t2 <= r2->ntypes && guard2++ < 64) {
                wet_netmeta_method ms2[256];
                int nm2 = wet_netmeta_methods(vm->buf, vm->len, &r2->types[t2 - 1], ms2, 256);
                for (int i2 = 0; i2 < nm2 && nfound < 2; i2++) {
                    if (strcmp(ms2[i2].name, c->name) || !ms2[i2].rva) continue;
                    const uint8_t *bl2 = NULL;
                    size_t bln2 = 0;
                    wet_sig_method sg2;
                    if (!wet_netmeta_blob(vm->buf, vm->len, ms2[i2].sig_idx, &bl2, &bln2) ||
                        !wet_sig_parse_method(bl2, bln2, &sg2)) continue;
                    if (sg2.nparams != c->sig.nparams) continue;
                    /* Compare by NAME, because a row number is a row of one image's tables: the
                     * site says `valuetype ref#4` and mscorlib's own method says
                     * `valuetype type#212` about the same type. */
                    char cret[WET_NET_NAME_MAX * 2];
                    sig_type_name(vm, k, sg2.ret, cret, sizeof cret);
                    if (strcmp(cret, sret)) continue;
                    int allok = 1;
                    uint32_t np2 = sg2.nparams < 8 ? sg2.nparams : 8;
                    for (uint32_t q = 0; q < np2; q++) {
                        char cp[WET_NET_NAME_MAX * 2];
                        sig_type_name(vm, k, sg2.params[q], cp, sizeof cp);
                        if (strcmp(cp, sprm[q])) { allok = 0; break; }
                    }
                    if (!allok) continue;
                    only = ms2[i2].row;
                    oimg = k;
                    nfound++;
                }
                if (nfound > 1) break;
                last2 = r2->ext[t2];
                t2 = last2;
            }
            if (k != save) {
                vm->img[k].rt = vm->rt;
                img_switch(vm, save);
            }
        }
        if (nfound == 1) {
            *row = only;
            *img = oimg;
            return 1;
        }
    }
    if (getenv("WET_TRACE"))
        fprintf(stderr, "[dispatch] miss name=%s arity=%d row=%u rtype=%u\n",
                c->name, (int)c->sig.nparams, c->row, rtype);
    /* An EXPLICIT interface implementation (`IEnumerable<int>.GetEnumerator`) is private with a
     * dotted name, so neither name lookup can see it. The MethodImpl table names the body
     * outright -- and it is keyed on the CALL SITE's declaration token, which for `foreach` is the
     * MemberRef in THIS image, not the MethodDef row the interface method resolved to in
     * mscorlib. Trying only the resolved row asked the wrong image for the wrong row. */
    if ((c->ctok >> 24) == 0x0Au) {
        uint32_t body2 = 0;
        if (wet_netmeta_methodimpl_body(vm->buf, vm->len, rtype, c->ctok, &body2) && body2) {
            *row = body2 & 0x00FFFFFFu;
            if (img) *img = vm->cur;
            return 1;
        }
    }
    if (c->row) {
        uint32_t body = 0;
        wet_netmeta md;
        if (wet_netmeta_methodimpl_body(vm->buf, vm->len, rtype, (0x06000000u | c->row), &body) &&
            (body >> 24) == 0x06 && wet_netmeta_parse(vm->buf, vm->len, &md) &&
            (body & 0xFFFFFFu) <= md.nrows_methoddef) {
            if (getenv("WET_TRACE"))
                fprintf(stderr, "[impl] iface method row %u on type %u -> body row %u\n",
                        c->row, rtype, body & 0xFFFFFFu);
            *row = body & 0xFFFFFFu;
            *img = vm->cur;
            vm->error = NULL;
            return 1;
        }
    }
    /* The other explicit-implementation route, and the one this assembly actually carries:
     * the CLR names such a body `<interface full name>.<method name>` (`WideProbes.IFace.Do`)
     * and marks it private, so a search by the interface method's own name cannot see it. */
    if (c->owner && c->name[0]) {
        char iface[WET_NET_NAME_MAX];
        if (wet_netmeta_token_name(vm->buf, vm->len, (0x02u << 24) | c->owner, iface, sizeof iface)) {
            char want[WET_NET_NAME_MAX * 2];
            snprintf(want, sizeof want, "%s.%s", iface, c->name);
            uint32_t t = rtype;
            int guard = 0;
            while (t && t <= rt->ntypes && guard++ < 64) {
                wet_netmeta_method ms_small[256];
                wet_netmeta_method *ms = NULL;
                int nm = methods_of(vm, &rt->types[t - 1], ms_small, &ms);
                if (!ms) continue;
                for (int k = 0; k < nm; k++) {
                    if (strcmp(ms[k].name, want)) continue;
                    const uint8_t *blob = NULL;
                    size_t blen = 0;
                    wet_sig_method sg;
                    if (!wet_netmeta_blob(vm->buf, vm->len, ms[k].sig_idx, &blob, &blen) ||
                        !wet_sig_parse_method(blob, blen, &sg) ||
                        sg.nparams != c->sig.nparams) continue;
                    if (!ms[k].rva) {
                        fail(vm, "explicit interface implementation has no IL body");
                        return 0;
                    }
                    if (getenv("WET_TRACE"))
                        fprintf(stderr, "[impl] '%s' -> row %u\n", want, ms[k].row);
                    *row = ms[k].row;
                    *img = vm->cur;
                    vm->error = NULL;
                    return 1;
                }
                if (ms != ms_small) free(ms);
                t = rt->ext[t];
            }
        }
    }
    if (vm->error) vm->error = NULL;
    if (dispatch_up_chain(vm, c, rtype, *img, row, img)) return 1;
    {
        /* Name what the reader needs: the receiver's type, the method, and how many candidates of
         * that name and arity it declares. A bare "no method" hid that `List<T>` declares
         * `Sort(IComparer<T>)` and `Sort(Comparison<T>)` both with one parameter, which is an
         * overload the CALL SITE has to choose, not something dispatch can decide. */
        char tm[2 * WET_NET_NAME_MAX];
        int nc = 0;
        tm[0] = 0;
        if (rtype >= 1 && rtype <= rt->ntypes) {
            const wet_netmeta_type *td = &rt->types[rtype - 1];
            if (td->ns[0]) snprintf(tm, sizeof tm, "%s.%s", td->ns, td->name);
            else snprintf(tm, sizeof tm, "%s", td->name);
            wet_netmeta_method ms2[256];
            int nm2 = wet_netmeta_methods(vm->buf, vm->len, td, ms2, 256);
            for (int k2 = 0; k2 < nm2; k2++) {
                if (strcmp(ms2[k2].name, c->name)) continue;
                const uint8_t *b2 = NULL;
                size_t n2 = 0;
                wet_sig_method s2;
                if (!wet_netmeta_blob(vm->buf, vm->len, ms2[k2].sig_idx, &b2, &n2) ||
                    !wet_sig_parse_method(b2, n2, &s2))
                    continue;
                if ((int)s2.nparams == (int)c->sig.nparams) nc++;
            }
        }
        char msg[640];
        snprintf(msg, sizeof msg,
                 "dispatch: '%s' with %d argument(s) has no body on the runtime type chain; type "
                 "'%s' declares %d method(s) of that name and arity, so the overload had to be "
                 "chosen at the call site and was not",
                 c->name, (int)c->sig.nparams, tm[0] ? tm : "?", nc);
        fail(vm, msg);
    }
    return 0;
}

/* The element kind an array's type token implies. Anything not a primitive is a reference. */
/* The CLR size of one element, in BYTES -- not this runtime's cell size. `sizeof(wet_ilv)` is 8
 * or 16 and is uniform; the CLR's char is two bytes and its int is four, and Buffer.Memmove is
 * handed a byte count. Only the primitives have a size that can be stated without a layout
 * engine; a reference is a pointer (8) and everything else answers 0, which the caller must treat
 * as "cannot copy exactly". */
static uint8_t elem_size(wet_ilvm *vm, uint32_t token) {
    char nm[WET_NET_NAME_MAX];
    if (!wet_netmeta_token_name(vm->buf, vm->len, token, nm, sizeof nm)) return 0;
    if (!strcmp(nm, "System.Boolean") || !strcmp(nm, "System.Byte") || !strcmp(nm, "System.SByte"))
        return 1;
    if (!strcmp(nm, "System.Char") || !strcmp(nm, "System.Int16") || !strcmp(nm, "System.UInt16"))
        return 2;
    if (!strcmp(nm, "System.Int32") || !strcmp(nm, "System.UInt32") || !strcmp(nm, "System.Single"))
        return 4;
    if (!strcmp(nm, "System.Int64") || !strcmp(nm, "System.UInt64") || !strcmp(nm, "System.Double"))
        return 8;
    if (!strcmp(nm, "System.IntPtr") || !strcmp(nm, "System.UIntPtr")) return 8;
    /* Everything that is not a primitive is stored as a reference cell, so a byte count over it
     * divides by the pointer size. A struct element is NOT covered by that -- it is not a
     * reference -- and must answer 0 so the copy is refused rather than mis-scaled. */
    {
        uint8_t ek = elem_kind(vm, token);
        return ek == ILV_REF ? 8 : 0;
    }
}

/* The element kind an ENUM's underlying type has, from its `value__` field's signature. An
 * enum is a value type whose storage is that field, so `Color[]` is an array of int32 cells, not
 * an array of references: `newarr Color` used to allocate a REF array, and `{ Blue, Red, Green }`
 * -- where csc skips storing the default Red -- left element 1 reading as a null REFERENCE. */
static uint8_t enum_underlying_kind(wet_ilvm *vm, uint32_t trow) {
    wet_netmeta_type t;
    if (!wet_netmeta_type_row(vm->buf, vm->len, trow, &t)) return 0;
    wet_netmeta_field flds[64];
    int nf = wet_netmeta_fields(vm->buf, vm->len, &t, flds, 64);
    for (int i = 0; i < nf; i++) {
        if (strcmp(flds[i].name, "value__")) continue;
        const uint8_t *b = NULL;
        size_t n = 0;
        if (!wet_netmeta_blob(vm->buf, vm->len, flds[i].sig_idx, &b, &n) || n < 2) return 0;
        size_t o = 1;                                   /* 0x06 = FIELD */
        int save = vm->cur;
        uint8_t ek = sig_elem_kind(vm, b, n, &o);
        (void)save;
        return ek;
    }
    return 0;
}

static uint8_t elem_kind(wet_ilvm *vm, uint32_t token) {
    char nm[WET_NET_NAME_MAX];
    if (!wet_netmeta_token_name(vm->buf, vm->len, token, nm, sizeof nm)) return ILV_REF;
    if (!strcmp(nm, "System.Int32") || !strcmp(nm, "System.Boolean") ||
        !strcmp(nm, "System.Byte") || !strcmp(nm, "System.SByte") ||
        !strcmp(nm, "System.Char") || !strcmp(nm, "System.Int16") ||
        !strcmp(nm, "System.UInt16") || !strcmp(nm, "System.UInt32"))
        return ILV_I4;
    if (!strcmp(nm, "System.Int64") || !strcmp(nm, "System.UInt64")) return ILV_I8;
    if (!strcmp(nm, "System.Double") || !strcmp(nm, "System.Single")) return ILV_R8;
    if ((token >> 24) == 0x02u) {                   /* a TypeDef: an enum's storage is value__ */
        uint32_t erow = token & 0xFFFFFFu;
        if (enum_is_row(vm, erow)) {
            uint8_t ek = enum_underlying_kind(vm, erow);
            if (ek) return ek;
        }
    }
    return ILV_REF;
}

/* Is `type_row` the same as, or derived from, `want`? */
static int is_a(wet_rt *rt, uint32_t type_row, uint32_t want) {
    uint32_t cur = type_row;
    int guard = 0;
    /* BOUNDS. `ext` is indexed by a TypeDef row of THIS image, and the row being asked about can
     * belong to another one: a catch clause in the program image asking whether mscorlib's
     * ArgumentException (row 1454 there) is a local type read `ext[1454]` of a 12-entry table and
     * followed whatever was there -- a jump into garbage, 18 of 20 runs. A row outside this image
     * is simply not a type of this image. */
    while (cur && cur <= rt->ntypes && guard++ < 64) {
        if (cur == want) return 1;
        cur = rt->ext[cur];
    }
    return 0;
}

/* Slot of an instance field inside an object of its declaring type, or -1 with the reason
 * in vm->error. */
static int field_slot(wet_ilvm *vm, wet_rt *rt, uint32_t frow) {
    if (!frow || frow > rt->nfields || !rt->fdecl[frow]) {
        fail(vm, "field token does not resolve to a field of this assembly");
        return -1;
    }
    if (rt->fstatic[frow]) { fail(vm, "instance access to a static field"); return -1; }
    return base_slots(vm, rt, vm->cur, rt->fdecl[frow]) + rt->fslot[frow];
}

/* Run a type's .cctor once, before its first static field access or instance creation.
 *
 * Without this, `static int v = 42;` read as 0: a SILENT WRONG VALUE, the one failure the rules
 * in this repo exist to forbid. The CLR's exact timing (beforefieldinit permits it any time
 * before the first static field access) is wider than running it at first access, so running it
 * here is a subset of legal behaviours, not a different one. A .cctor that touches its own
 * statics re-enters through the same type, so `cinit_busy` marks the type while it runs -- the
 * CLR sees a partially initialised type in that case, not a second run. */
static int cctor_run_once(wet_ilvm *vm, wet_rt *rt, uint32_t trow) {
    if (!trow || trow > rt->ntypes) return 1;
    if (rt->cinit_busy[trow]) return 1;
    wet_netmeta_method ms_small[256];
    wet_netmeta_method *ms = NULL;
    int nm = methods_of(vm, &rt->types[trow - 1], ms_small, &ms);
    if (!ms) return 0;
    for (int k = 0; k < nm; k++) {
        if (strcmp(ms[k].name, ".cctor") || !ms[k].rva) continue;
        rt->cinit_busy[trow] = 1;
        wet_ilv rv;
        memset(&rv, 0, sizeof rv);
        /* The body assigns through OPEN tokens (`Foo`1<!0>::tag`), so it needs the binding in
         * flight -- otherwise the write resolves key 0 while the read resolves the keyed block. */
        int tpushed = 0;
        for (int q = vm->ntarg - 1; q >= 0; q--) {
            if ((uint32_t)vm->targ[q].owner != trow) continue;
            tpushed = targ_push_owned(vm, vm->targ[q].t, vm->targ[q].img, vm->targ[q].n, trow,
                                      (int)vm->cur);
            break;
        }
        int rr = run_in_image(vm, vm->cur, ms[k].row, NULL, 0, &rv);
        if (tpushed) targ_pop(vm);
        rt->cinit_busy[trow] = 0;
        if (rr != 1) return 0;               /* refused, or threw: the reason is in vm->error */
        return 1;
    }
    if (ms != ms_small) free(ms);
    return 1;                                /* nothing to run: not an error, and not a flag */
}

/* Exactly once per TYPE -- correct only for the uninstantiated block (`key == 0`). */
static int ensure_type_init(wet_ilvm *vm, wet_rt *rt, uint32_t trow) {
    if (!trow || trow > rt->ntypes) return 1;
    if (rt->cinited[trow]) return 1;
    if (!cctor_run_once(vm, rt, trow)) return 0;
    rt->cinited[trow] = 1;
    return 1;
}

static wet_ilv *static_slot_k(wet_ilvm *vm, wet_rt *rt, uint32_t frow, uint64_t key) {
    if (!frow || frow > rt->nfields || !rt->fdecl[frow]) {
        fail(vm, "field token does not resolve to a field of this assembly");
        return NULL;
    }
    if (!rt->fstatic[frow]) { fail(vm, "static access to an instance field"); return NULL; }
    if (!ensure_type_init(vm, rt, rt->fdecl[frow])) return NULL;
    /* Only the instantiation the field has CLAIMED gets a keyed block; anything else would be a
     * second cell for a type whose .cctor has run once. */
    /* One .cctor run per INSTANTIATION, and the instantiation's own block IS the record of it: a
     * block statics_of_key has not made yet means this instantiation's initialisers have not run.
     * No separate keyed flag, so the flag and the cells cannot disagree -- which is what every
     * earlier attempt got wrong. `key == 0` keeps the per-type flag. */
    uint64_t use = key;
    if (use) {
        if (!sblk_for(rt, rt->fdecl[frow], use) && !cctor_run_once(vm, rt, rt->fdecl[frow]))
            return NULL;
    } else if (!ensure_type_init(vm, rt, rt->fdecl[frow])) {
        return NULL;
    }
    wet_ilv *st = statics_of_key(rt, rt->fdecl[frow], use);
    if (!st) { fail(vm, "the declaring type has no static field storage"); return NULL; }
    return &st[rt->fslot[frow]];
}

/* ---- exception handling ---------------------------------------------------------
 * `leave` and `throw` both start ONE unwind per frame; eh_advance walks the clause table
 * from the innermost region outward, running each finally it exits and transferring to the
 * first catch that matches. A clause is marked once considered, which is what makes the
 * outward walk terminate and what keeps a finally from running twice.
 *
 * Not implemented: filter clauses (mscorlib 4.8 contains none) and faults are only run on
 * the throw path, never on leave -- which is what II.25.4.5 requires.
 */

static int eh_in_try(const wet_cil_eh *c, uint32_t off) {
    return off >= c->try_off && off < c->try_off + c->try_len;
}

static int bcl_catch_matches(wet_ilvm *vm, uint32_t class_token);
static void set_exc_name_from_obj(wet_ilvm *vm, const wobj *o);
static int full_name_of(wet_ilvm *vm, const wobj *o, char *out, size_t cap);

static int eh_pick(frame *f) {
    int best = -1;
    uint32_t span = 0xFFFFFFFFu;
    for (int i = 0; i < f->neh; i++) {
        if (f->eh_done[i]) continue;
        if (!eh_in_try(&f->eh[i], f->uw_from)) continue;
        if (f->eh[i].try_len < span) { span = f->eh[i].try_len; best = i; }
    }
    return best;
}

/* 1 = control moved inside this frame (pc updated), 0 = nothing encloses the origin,
 * -1 = refused. */
static int eh_advance(wet_ilvm *vm, wet_rt *rt, frame *f, uint32_t *pc) {
    for (;;) {
        int i = eh_pick(f);
        if (i < 0) return 0;
        wet_cil_eh *c = &f->eh[i];
        f->eh_done[i] = 1;

        /* a leave that stays inside the region does not run its finally */
        if (f->uw_kind == 0 && eh_in_try(c, f->uw_target)) continue;

        if (c->kind == 2 || c->kind == 3) {                 /* finally / fault */
            if (c->kind == 3 && f->uw_kind != 1) continue;  /* fault: throw only */
            if (f->nfin >= FINMAX) {
                fail(vm, "finally nesting deeper than this interpreter tracks");
                return -1;
            }
            f->fin[f->nfin].resume = c->try_off;
            f->fin[f->nfin].region_off = c->try_off;
            f->fin[f->nfin].region_len = c->try_len;
            f->nfin++;
            f->sp = 0;
            *pc = c->handler_off;
            return 1;
        }
        if (c->kind == 0) {                                 /* catch */
            if (f->uw_kind != 1) continue;                  /* a leave skips catches */
            uint32_t tbl = (c->class_token >> 24) & 0xFF, row = c->class_token & 0x00FFFFFFu;
            wobj *ex = obj_of(&f->uw_exc);
            if (!ex) {
                fail(vm, "catch clause reached with a non-object on the exception slot");
                return -1;
            }
            if (tbl == 0x02) {
                /* The object's row only means something in its OWN image: a local catch clause
                 * must not be answered by a framework type's row number. */
                if (ex->img != (uint8_t)vm->cur || !is_a(rt, ex->type_row, row)) continue;
            } else if (tbl == 0x01) {
                /* An external exception type (System.OverflowException, System.Exception) is a
                 * TypeRef: match it by full name. A local exception carries its own name, and a
                 * runtime-raised one carries the name it was raised with. */
                if (ex->type_row) set_exc_name_from_obj(vm, ex);
                if (!bcl_catch_matches(vm, c->class_token)) continue;
            } else {
                fail(vm, "catch clause names a token this interpreter cannot match");
                return -1;
            }
            f->sp = 0;
            f->st[f->sp++] = f->uw_exc;                     /* the handler receives it */
            f->cur_exc = f->uw_exc;
            f->has_cur_exc = 1;
            f->uw_active = 0;
            /* The exception is no longer in flight: a frame ESCAPED with it (that is what set
             * this flag), and this catch is where it stops. Leaving the flag set made a program
             * whose catch ran look unhandled at exit. */
            vm->exc_escaped = 0;
            memset(f->eh_done, 0, sizeof f->eh_done);
            *pc = c->handler_off;
            return 1;
        }
        fail(vm, "filter clauses are not implemented");
        return -1;
    }
}

static int eh_throw(wet_ilvm *vm, wet_rt *rt, frame *f, uint32_t from, wet_ilv exc,
                    uint32_t *pc) {
    /* The SAME exception leaving the SAME instruction twice in one frame means the previous
     * search found no handler and nothing advanced: re-searching cannot find one either, it just
     * spins (measured: mscorlib's FormatHelper looped forever here). Once per frame is enough. */
    if (f->uw_active && f->uw_kind == 1 && f->uw_from == from) {
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[eh] il_%04X raised twice in this frame with no handler: escaping\n",
                    from);
        return 0;
    }
    if (getenv("WET_TRACE")) {
        fprintf(stderr, "[eh] from il_%04X frame.uw_from=%u active=%d kind=%d clauses=%d\n", from,
                f->uw_from, f->uw_active, f->uw_kind, f->neh);
        for (int q = 0; q < f->neh; q++)
            fprintf(stderr, "[eh]   [%d] kind=%u try=il_%04X..il_%04X handler=il_%04X done=%d\n", q,
                    f->eh[q].kind, f->eh[q].try_off, f->eh[q].try_off + f->eh[q].try_len,
                    f->eh[q].handler_off, f->eh_done[q]);
    }
    f->uw_active = 1;
    f->uw_kind = 1;
    f->uw_exc = exc;
    f->uw_from = from;
    memset(f->eh_done, 0, sizeof f->eh_done);
    return eh_advance(vm, rt, f, pc);
}

static int eh_leave(wet_ilvm *vm, wet_rt *rt, frame *f, uint32_t from, uint32_t target,
                    uint32_t *pc) {
    f->uw_active = 1;
    f->uw_kind = 0;
    f->uw_target = target;
    f->uw_from = from;
    memset(f->eh_done, 0, sizeof f->eh_done);
    int r = eh_advance(vm, rt, f, pc);
    if (r == 0) { f->uw_active = 0; *pc = target; return 1; }   /* nothing to run */
    return r;
}

/* ---- exceptions the runtime raises itself ----------------------------------------
 * `checked` arithmetic (add.ovf and friends) must throw System.OverflowException, and a catch
 * clause must be able to catch it. Our exception objects carry a type_row in THIS image; a BCL
 * exception type lives in mscorlib, so the object cannot name it that way. The cap does: an
 * exception raised here is an object with type_row 0 and img 255, and vm->exc_name holds its
 * full type name, which is what a catch clause naming an external TypeRef is matched against.
 * That is the honest limit of this model and it is stated here rather than guessed at.
 */
static void set_exc_name(wet_ilvm *vm, const char *name) {
    snprintf(vm->exc_name, sizeof vm->exc_name, "%.95s", name ? name : "");
}

/* The name a plain `throw` carries. A local exception names its own type; one raised by the
 * runtime already set exc_name and keeps it. */
static void set_exc_name_from_obj(wet_ilvm *vm, const wobj *o) {
    char full[WET_NET_NAME_MAX * 2];
    /* The row belongs to the object's own image: an exception allocated from mscorlib has a row
     * that means a different type here, so reading it with this image's metadata named the wrong
     * exception -- or none at all, which is what made a thrown framework exception report
     * "UNHANDLED: (unnamed)" instead of matching the catch clause that named it. */
    if (o && full_name_of(vm, o, full, sizeof full)) {
        set_exc_name(vm, full);
        return;
    }
    if (o && o->img == 255 && vm->exc_name[0]) return;   /* runtime-raised: name already set */
    set_exc_name(vm, "");
}

static int bcl_catch_matches(wet_ilvm *vm, uint32_t class_token) {
    char full[WET_NET_NAME_MAX * 2];
    if (!wet_netmeta_token_name(vm->buf, vm->len, class_token, full, sizeof full)) return 0;
    if (!strcmp(full, "System.Exception") || !strcmp(full, "System.Object")) return 1;
    return vm->exc_name[0] && !strcmp(full, vm->exc_name);
}

/* 1 = caught (pc updated), 0 = escapes this frame (caller propagates), -1 = refused. */
static int raise_bcl(wet_ilvm *vm, wet_rt *rt, frame *f, const char *name, const char *msg,
                     uint32_t *pc, wet_ilv *esc) {
    wobj *e = obj_new(vm, rt, WOBJ_OBJ, 0, 0, 0);
    if (!e) { fail(vm, "out of memory while raising an exception"); return -1; }
    e->type_row = 0;
    e->img = 255;
    set_exc_name(vm, name);
    wet_ilv ex = ref_of(e);
    uint32_t npc = *pc;
    int h = eh_throw(vm, rt, f, *pc, ex, &npc);
    if (h < 0) return -1;
    /* Escaping is not an error yet: a caller may catch it. The message is kept so that an
     * exception that nobody catches can still say what happened. */
    if (h == 0) { *esc = ex; snprintf(vm->exc_msg, sizeof vm->exc_msg, "%s", msg ? msg : ""); return 0; }
    *pc = npc;
    return 1;
}

/* ---- the interpreter ------------------------------------------------------------ */

/* run() returns 1 on completion, 0 on a refusal (vm->error says why) and 2 when an
 * exception escaped the frame (the value is in vm->exc_value). */
static int run(wet_ilvm *vm, uint32_t row, const wet_ilv *args, int nargs, wet_ilv *result);

static int do_call(wet_ilvm *vm, frame *f, uint32_t token, wet_ilv *out) {
    wet_rt *rt = rt_get(vm);
    if (!rt) { fail(vm, "cannot build the field/type table for this assembly"); return 0; }
    call_t c;
    if (!resolve_call(vm, rt, token, &c)) return 0;
    /* `call` is non-virtual: a MethodDef row is the target itself; a MemberRef names a type
     * and a method, so the row is looked up on that exact type. */
    if (c.intrin == 1) { out->kind = ILV_VOID; out->i = 0; out->d = 0; return 1; }  /* Object::.ctor */
    uint32_t row = c.row;
    int dimg = c.img;
    wet_sig_method sg = c.sig;
    /* An instance method pops its `this` as well: the HASTHIS bit (II.23.2.1) in the
     * calling convention is what says so. Counting only the declared parameters left the
     * receiver on the stack and shifted every argument -- inside a constructor that meant
     * `this` was the first ARGUMENT, so the base ctor wrote through a null pointer. */
    int np = (int)sg.nparams + ((sg.cc & 0x20) ? 1 : 0);
    if (f->sp < np) {
        char why[200];
        snprintf(why, sizeof why,
                 "call with too few arguments on the stack (need %d = %u declared%s, have %d)",
                 np, (unsigned)sg.nparams, (sg.cc & 0x20) ? " + this" : "", f->sp);
        fail(vm, why);
        return 0;
    }
    wet_ilv argv[16];
    if (np > 16) { fail(vm, "call with more than 16 arguments"); return 0; }
    for (int i = 0; i < np; i++) argv[i] = f->st[f->sp - np + i];
    f->sp -= np;
    wet_ilv rv;
    memset(&rv, 0, sizeof rv);
    /* A primitive's OWN method through `call` has the value on the stack, not an object:
     * `1.5f.GetHashCode()` is `ldc.r4 1.5; call instance int32 Single::GetHashCode()`, and
     * `'A'.GetHashCode()` the same with a char. mscorlib's bodies read `this` as a managed pointer
     * (`ldind.r4` on ldarg.0), which this stack has no cell for; the value answers directly, with
     * exactly the arithmetic its own IL performs -- Char's `v | v << 16`, Single's bit pattern. */
    if (c.prim && (sg.cc & 0x20) && np >= 1 && !obj_of(&argv[0])) {
        wet_ilv recv = argv[0];
        wet_ilv *rc = cell_of(&recv);
        if (rc) recv = *rc;
        if (!strcmp(c.name, "GetHashCode") && sg.nparams == 0) {
            int32_t h = 0;
            if (!prim_hash(c.prim, &recv, &h)) { fail(vm, "hash of a primitive kind this runtime "
                                                         "does not model"); return 0; }
            out->kind = ILV_I4; out->i = h; out->d = 0;
            return 1;
        }
        if (!strcmp(c.name, "ToString") && sg.nparams == 0)
            return fmt_prim(vm, rt, c.prim, recv, out);
        if (!strcmp(c.name, "Equals") && sg.nparams == 1) {
            wet_ilv other = argv[1];
            wet_ilv *oc = cell_of(&other);
            if (oc) other = *oc;
            wobj *bo = obj_of(&other);
            if (bo && bo->kind == WOBJ_BOX && bo->pri == c.prim && !bo->type_row) other = bo->v[0];
            out->kind = ILV_I4; out->i = prim_equal(c.prim, &recv, &other) ? 1 : 0; out->d = 0;
            return 1;
        }
        if (!strcmp(c.name, "CompareTo") && sg.nparams == 1) {
            wet_ilv other = argv[1];
            wet_ilv *oc = cell_of(&other);
            if (oc) other = *oc;
            wobj *bo = obj_of(&other);
            if (bo && bo->kind == WOBJ_BOX && bo->pri == c.prim && !bo->type_row) other = bo->v[0];
            int32_t r = 0;
            if (!prim_cmp(c.prim, &recv, &other, &r)) { fail(vm, "CompareTo between different "
                                                                 "primitive kinds"); return 0; }
            out->kind = ILV_I4; out->i = r; out->d = 0;
            return 1;
        }
    }
    if (getenv("WET_TRACE") && c.prim)
        fprintf(stderr, "[call] prim=%d row=%u intrin=%d np=%d recvkind=%d obj=%p name=%s\n",
                (int)c.prim, row, c.intrin, np, (int)argv[0].kind, (void *)obj_of(&argv[0]), c.name);
    if (c.intrin >= 2) {                       /* a native method the runtime owns */
        const wet_intrin *it = &g_intrin[c.intrin - 2];
        set_cparams(vm, &sg);
        int ir = it->fn(vm, rt, argv, np, &rv);
        /* 1 = answered, 2 = raised (catchable), anything else = REFUSED with vm->error set.
         * Treating 0 as "carry on" pushed a garbage value and kept executing -- the shape of a
         * bug that hangs instead of stopping. */
        if (ir == 2) return 2;
        if (ir != 1) return 0;
        if (!strcmp(sg.ret, "void")) { memset(out, 0, sizeof *out); return 1; }
        *out = rv;
        return 1;
    }
    /* A MemberRef whose parent type name is AMBIGUOUS -- `Enumerator` is four types in
     * mscorlib -- is resolved by the receiver instead: `foreach` over a List<int> emits
     * `call instance bool List`1/Enumerator<int32>::MoveNext()` with `ldloca` as the receiver,
     * so the address points at a struct whose own type row IS the answer. */
    if (!row && c.intrin < 2 && c.owner &&
        !dispatch_method(vm, rt, &c, c.owner, &row, &dimg)) {
        vm->error = NULL;   /* the receiver may still name the type; try that below */
    }
    if (!row) {
        wet_ilv *cell = (np > 0) ? cell_of(&argv[0]) : NULL;
        wet_ilv recv = cell ? *cell : (np > 0 ? argv[0] : (wet_ilv){0});
        wobj *ro = obj_of(&recv);
        if (!ro || !ro->type_row) {
            fail(vm, "call: the method could not be resolved and the receiver names no type");
            return 0;
        }
        /* A type token is a System.Type OBJECT -- RuntimeType here -- so the methods it answers are
         * Type's, whatever type it describes. Dispatching on the described type's row searched
         * Int32 for get_IsGenericType and found nothing, which is how `typeof(TKey).IsGenericType`
         * inside EqualityComparer.CreateComparer became a refusal. */
        uint32_t drtype = ro->type_row;
        int drimg = (int)ro->img;
        if (ro->ek == 0xFF) {
            uint32_t rtr = 0;
            int rti = drimg;
            if (type_row_of_name(vm, "System", "RuntimeType", &rtr, &rti, NULL, 0)) {
                drtype = rtr;
                drimg = rti;
            }
        }
        if (!dispatch_in_image(vm, &c, drtype, drimg, &row, &dimg)) return 0;
    }
    int pushed = gen_push(vm, c.mv, c.mimg, c.nmv); /* a MethodSpec call binds the callee's !!T's */
    int tpushed = 0;
    if (c.nta > 0) tpushed = targ_push_owned(vm, c.ta, c.taimg, c.nta, c.owner, c.img);
    else if (np > 0) {
        /* The call site names no instantiation (`grouped.GetEnumerator()` -- an interface
         * receiver), so the witness is the receiver itself: an object built from a TypeSpec
         * carries the arguments of that TypeSpec. */
        uint32_t ot[4];
        int8_t oi[4];
        int on = objgen_of(obj_of(argv), ot, oi);
        if (on > 0) tpushed = targ_push_owned(vm, ot, oi, on, c.owner, c.img);
    }
    int rr = run_in_image(vm, dimg, row, argv, np, &rv);
    if (tpushed) targ_pop(vm);
    if (pushed) gen_pop(vm);
    if (rr == 2) return 2;                  /* an exception left the callee */
    if (!rr) return 0;
    if (strcmp(sg.ret, "void")) *out = rv; else memset(out, 0, sizeof *out);
    return 1;
}

/* Statics the RUNTIME supplies rather than any IL. mscorlib's static constructors never run
 * here, so `String.Empty` would read as null and the first `new StringBuilder()` -- whose ctor
 * substitutes `String.Empty` for a null value and then calls `get_Length` on it -- died with a
 * NullReferenceException where the CLR has an empty string. Named one at a time, deliberately:
 * every other static keeps reading as its type's zero, and a wrong value is worse than a zero. */
static int wellknown_static(wet_ilvm *vm, wet_rt *rt, uint32_t frow, wet_ilv *out) {
    uint32_t decl = rt->fdecl[frow];
    if (!decl || decl > rt->ntypes) return 0;
    const wet_netmeta_type *t = &rt->types[decl - 1];
    if (strcmp(t->name, "String")) return 0;
    wet_netmeta_field fs[64];
    int nf = wet_netmeta_fields(vm->buf, vm->len, t, fs, 64);
    for (int i = 0; i < nf; i++) {
        if (fs[i].row != frow) continue;
        if (strcmp(fs[i].name, "Empty")) return 0;
        int64_t none = 0;
        *out = mk_str(vm, rt, &none, 0);
        return 1;
    }
    return 0;
}

/* A STATIC whose value is in the module's data rather than in IL: `public static readonly Guid
 * Empty = new Guid(0,...)` never reaches a .cctor -- the compiler writes sixteen bytes into a
 * FieldRVA blob and Guid's own .cctor is literally `ret`. Reading the cell gave VOID, which the
 * default-kind fix turned into a null, and `Guid.Empty.ToString()` was an unhandled
 * NullReferenceException. The blob is split into one slot per FIELD, in metadata order, which is
 * the layout a sequentially-laid-out value type has. */
static int static_rva_value(wet_ilvm *vm, wet_rt *rt, uint32_t frow, wet_ilv *out) {
    uint32_t decl = rt->fdecl[frow];
    if (!decl || decl > rt->ntypes) return 0;
    uint32_t rva = 0;
    if (!wet_netmeta_field_rva(vm->buf, vm->len, frow, &rva) || !rva) {
        /* No blob at all: a static FIELD WHOSE TYPE IS A VALUE TYPE is its default value, not
         * null. `Guid.Empty` is exactly this -- sixteen zero bytes and a .cctor that is literally
         * `ret`, because the default Guid already IS Empty.
         *
         * The check is on the FIELD's type, not on the declaring type: `struct S { public static
         * int hit; }` has no blob either, and answering with a default S put a value-type object
         * in an int's cell -- `S.hit` read back as the name of the type. */
        int field_is_valuetype = 0;
        if (decl && decl <= (uint32_t)rt->ntypes) {
            wet_netmeta_field fs0[64];
            int nf0 = wet_netmeta_fields(vm->buf, vm->len, &rt->types[decl - 1], fs0, 64);
            for (int i = 0; i < nf0; i++) {
                if (fs0[i].row != frow) continue;
                const uint8_t *fb = NULL;
                size_t fn = 0;
                if (wet_netmeta_blob(vm->buf, vm->len, fs0[i].sig_idx, &fb, &fn) && fn >= 2 &&
                    fb[0] == 0x06 && fb[1] == 0x11)     /* FIELD, ELEMENT_TYPE_VALUETYPE */
                    field_is_valuetype = 1;
                break;
            }
        }
        if (field_is_valuetype && decl <= (uint32_t)rt->ntypes && rt->isval[decl]) {
            int32_t n = rt->ninst[decl];
            wobj *z = obj_new(vm, rt, WOBJ_VAL, decl, n > 0 ? n : 1, 0);
            if (!z) { fail(vm, "out of memory"); return 0; }
            z->n = n > 0 ? n : 1;
            for (int i = 0; i < z->n; i++) { z->v[i].kind = ILV_I4; z->v[i].i = 0; }
            memset(out, 0, sizeof *out);
            out->kind = ILV_REF;
            out->i = (int64_t)(intptr_t)z;
            return 1;
        }
        return 0;
    }
    size_t off = 0;
    if (!wet_netmeta_rva_to_off(vm->buf, vm->len, rva, &off)) return 0;
    const wet_netmeta_type *t = &rt->types[decl - 1];
    wet_netmeta_field fs[64];
    int nf = wet_netmeta_fields(vm->buf, vm->len, t, fs, 64);
    if (nf <= 0 || nf > 64) return 0;
    int32_t sz[64];
    size_t total = 0;
    for (int i = 0; i < nf; i++) {
        const uint8_t *b = NULL;
        size_t bn = 0;
        if (!wet_netmeta_blob(vm->buf, vm->len, fs[i].sig_idx, &b, &bn) || bn < 2 || b[0] != 0x06)
            return 0;
        switch (b[1]) {
        case 0x02: case 0x04: case 0x05: sz[i] = 1; break;             /* bool, i1, u1 */
        case 0x06: case 0x07: sz[i] = 2; break;                        /* i2, u2 */
        case 0x03: case 0x08: case 0x09: case 0x0C: sz[i] = 4; break;  /* char, i4, u4, r4 */
        case 0x0A: case 0x0B: case 0x0D: sz[i] = 8; break;             /* i8, u8, r8 */
        default: return 0;                     /* a nested value type: not modelled here */
        }
        total += (size_t)sz[i];
    }
    if (off + total > vm->len) return 0;
    wobj *o = obj_new(vm, rt, WOBJ_VAL, decl, nf, 0);
    if (!o) { fail(vm, "out of memory"); return 0; }
    o->n = nf;
    size_t at = off;
    for (int i = 0; i < nf; i++) {
        const uint8_t *q = vm->buf + at;
        int64_t v = 0;
        if (sz[i] == 1) v = (int64_t)q[0];
        else if (sz[i] == 2) v = (int64_t)(int16_t)(q[0] | (q[1] << 8));
        else if (sz[i] == 4) {
            int32_t x = (int32_t)((uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16) |
                                  ((uint32_t)q[3] << 24));
            v = x;
        } else if (sz[i] == 8) {
            uint64_t x = 0;
            for (int k = 7; k >= 0; k--) x = (x << 8) | q[k];
            v = (int64_t)x;
        }
        o->v[i].kind = sz[i] == 8 ? ILV_I8 : ILV_I4;
        o->v[i].i = v;
        o->v[i].d = 0;
        at += (size_t)sz[i];
    }
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = (int64_t)(intptr_t)o;
    return 1;
}

static int g_op_row = -1;   /* WET_OP_TRACE: emit [op] for this MethodDef row only */

static int run_body(wet_ilvm *vm, uint32_t row, const wet_ilv *args, int nargs, wet_ilv *result);

/* Every frame owns whatever `localloc` handed it, and nothing else: the wrapper marks the arena
 * on entry and releases back to the mark on every exit path -- normal return, refusal and
 * escape alike -- so a stackalloc inside a loop cannot grow without bound. */
static int run(wet_ilvm *vm, uint32_t row, const wet_ilv *args, int nargs, wet_ilv *result) {
    int mark = vm->nraw;
    int r = run_body(vm, row, args, nargs, result);
    while (vm->nraw > mark) free(vm->raw[--vm->nraw]);
    return r;
}

static int run_body(wet_ilvm *vm, uint32_t row, const wet_ilv *args, int nargs, wet_ilv *result) {
    if (g_op_row == -1) {
        const char *e = getenv("WET_OP_TRACE");
        g_op_row = e && *e ? (int)strtol(e, NULL, 10) : 0;
    }
    if (vm->depth >= CALLMAX) { fail(vm, "call depth exceeded"); return 0; }
    vm->depth++;
    wet_rt *rt = rt_get(vm);
    if (!rt) { fail(vm, "cannot build the field/type table for this assembly"); vm->depth--; return 0; }

    wet_netmeta_method m;
    if (!method_by_row(vm, row, &m)) { fail(vm, "method row not found"); vm->depth--; return 0; }
    wet_cil_body body;
    if (!wet_cil_body_info(vm->buf, vm->len, m.rva, &body)) {
        /* Name it: "method has no body (abstract or native)" made the reader go back to the
         * caller to guess which call it was. */
        char why[320];
        snprintf(why, sizeof why,
                 "method row %u (%s) has no body: it is abstract or native (InternalCall), so "
                 "there is no IL to run", row, m.name);
        fail(vm, why);
        vm->depth--;
        return 0;
    }
    if (trace_on()) fprintf(stderr, "[enter] img=%d row=%u %s depth=%d\n", vm->cur, row, m.name,
                            vm->depth);
    if (trace_on() && getenv("WET_ARGS_TRACE")) {
        fprintf(stderr, "[args] row=%u nargs=%d:", row, nargs);
        for (int i = 0; i < nargs && i < 8; i++)
            fprintf(stderr, " %d/%lld", (int)args[i].kind, (long long)args[i].i);
        fprintf(stderr, "\n");
    }

    /* An entry point may declare `string[] args`. Starting it with no arguments underflows the
     * frame, so the array the CLR would have passed is built here: empty, never NULL -- a program
     * asks `args.Length` and the two answers differ. */
    wet_ilv entry_arg;
    if (vm->entry_args && nargs == 0) {
        wet_sig_method sm0;
        const uint8_t *sb0 = NULL;
        size_t sl0 = 0;
        memset(&sm0, 0, sizeof sm0);
        if (wet_netmeta_blob(vm->buf, vm->len, m.sig_idx, &sb0, &sl0) &&
            wet_sig_parse_method(sb0, sl0, &sm0) && sm0.nparams == 1 &&
            (!strcmp(sm0.params[0], "string[]") || !strcmp(sm0.params[0], "System.String[]"))) {
            wobj *ea = obj_new(vm, rt, WOBJ_ARR, 0, 0, ILV_REF);
            if (!ea) { fail(vm, "out of memory"); vm->depth--; return 0; }
            ea->esz = 8;
            ea->v[0].kind = ILV_REF;
            memset(&entry_arg, 0, sizeof entry_arg);
            entry_arg = ref_of(ea);
            args = &entry_arg;
            nargs = 1;
        }
    }

    frame f;
    memset(&f, 0, sizeof f);
    f.buf = vm->buf;
    f.len = vm->len;
    f.neh = wet_cil_eh_parse(vm->buf, vm->len, &body, f.eh, EHMAX);
    if (f.neh < 0) f.neh = 0;
    f.nargs = nargs;
    if (nargs > LOCALMAX) { fail(vm, "too many arguments"); vm->depth--; return 0; }
    for (int i = 0; i < nargs; i++) f.arg[i] = args[i];
    f.nloc = 0;

    /* locals beyond the arguments come from the LocalVarSig; the count is what matters */
    if (body.fat && body.locals_tok) {
        uint32_t srow = body.locals_tok & 0x00FFFFFFu;
        const uint8_t *blob = NULL;
        size_t blen = 0;
        if (wet_netmeta_standalonesig_blob(vm->buf, vm->len, srow, &blob, &blen)) {
            wet_sig_locals lv;
            int n = wet_sig_parse_locals(blob, blen, &lv);
            if (n > f.nloc) {
                if (n > LOCALMAX) n = LOCALMAX;
                for (int i = f.nloc; i < n; i++) {
                    f.loc[i].kind = ILV_I4;
                    f.loc[i].i = 0;
                }
                f.nloc = n;
            }
        }
    }

    uint32_t pc = 0;
    /* `constrained. <typeTok>` applies to the NEXT callvirt/call (ECMA-335 III.2.1). The prefix
     * is remembered here and consumed by the call; a prefix that never gets a call is a decode
     * error, not something to carry into the following instruction. */
    uint32_t constrained_tok = 0;
    wet_ilv ret;
    memset(&ret, 0, sizeof ret);
    wet_ilv esc;
    memset(&esc, 0, sizeof esc);
    int have_ret = 0;
    int ok = 1;

    /* `ok == 1`, not `ok`: 3 means "this exception left the frame", and as a truthy value it
     * kept the loop running at the SAME pc -- the instruction was re-executed after its call
     * had already popped the arguments, which is what "call with too few arguments on the
     * stack" was reporting, and what turned every unhandled raise into a loop (String.Format,
     * the fixture harness, cstack-shaped programs). Escaping has to be a loop exit. */
    while (pc < body.code_size && ok == 1) {
        if (--vm->budget <= 0) { fail(vm, "instruction budget exhausted"); ok = 0; break; }
        wet_cil_ins in;
        int sz = wet_cil_decode(vm->buf, vm->len, &body, pc, &in);
        if (sz <= 0) { fail(vm, "decode failure"); ok = 0; break; }
        uint32_t next = pc + (uint32_t)sz;
        uint8_t op = in.op;
        /* Per-instruction stack trace for ONE method body: `WET_OP_TRACE=<MethodDef row>`.
         * A stack-shape refusal names the instruction that reports it, not the one that caused
         * it; this is how the cause is read instead of guessed. */
        if (trace_on() && g_op_row == (int)row)
            fprintf(stderr, "[op] il_%04X %02X sp=%d\n", pc, op, f.sp);

#define NEED(n) do { if (f.sp < (n)) { fail(vm, "stack underflow"); ok = 0; break; } } while (0)
        if (in.prefix == 0) {
            switch (op) {
            case 0x00: break;                                      /* nop          */
            case 0x01: break;                                      /* break: no-op */
            /* A struct-typed local or argument holds a wobj, and both directions copy: this is
             * where value semantics actually live. */
            case 0x02: case 0x03: case 0x04: case 0x05:            /* ldarg.0-3    */
                f.st[f.sp++] = copy_val(vm, rt, f.arg[op - 0x02]);
                break;
            case 0x06: case 0x07: case 0x08: case 0x09:            /* ldloc.0-3    */
                f.st[f.sp++] = copy_val(vm, rt, f.loc[op - 0x06]);
                break;
            case 0x0A: case 0x0B: case 0x0C: case 0x0D:            /* stloc.0-3    */
                NEED(1);
                f.loc[op - 0x0A] = copy_val(vm, rt, f.st[--f.sp]);
                break;
            case 0x0E: f.st[f.sp++] = copy_val(vm, rt, f.arg[(int)in.imm]); break;  /* ldarg.s */
            case 0x0F: f.st[f.sp++] = addr_of(&f.arg[(int)in.imm]); break;     /* ldarga.s */
            case 0x11: f.st[f.sp++] = copy_val(vm, rt, f.loc[(int)in.imm]); break;  /* ldloc.s */
            case 0x12: f.st[f.sp++] = addr_of(&f.loc[(int)in.imm]); break;     /* ldloca.s */
            case 0x13: NEED(1); f.loc[(int)in.imm] = copy_val(vm, rt, f.st[--f.sp]); break; /* stloc.s */
            case 0x10: NEED(1); f.arg[(int)in.imm] = copy_val(vm, rt, f.st[--f.sp]); break; /* starg.s */
            case 0x14: push_i4(&f, 0); break;                                  /* ldnull  */
            case 0x15: push_i4(&f, -1); break;
            case 0x16: case 0x17: case 0x18: case 0x19: case 0x1A:
            case 0x1B: case 0x1C: case 0x1D: case 0x1E:
                push_i4(&f, (int64_t)(op - 0x16));
                break;
            case 0x1F: push_i4(&f, in.imm); break;                             /* ldc.i4.s */
            case 0x20: push_i4(&f, in.imm); break;                             /* ldc.i4   */
            case 0x21: push_i8(&f, in.imm); break;                             /* ldc.i8   */
            case 0x22: {                                                       /* ldc.r4   */
                /* The decoder hands back the 4-byte immediate as an INTEGER (WET_CIL_R4 and
                 * WET_CIL_I4 share the read), so it is the float's BIT PATTERN, not its value:
                 * casting the integer widened 1.5f into 1069547520.0, which printed as
                 * "1069547520" and hashed as something else again. Reinterpret the four bytes. */
                float fv = 0.0f;
                int32_t bits = (int32_t)in.imm;
                memcpy(&fv, &bits, sizeof fv);
                push_r8(&f, (double)fv);
                break;
            }
            case 0x23: {
                double d;
                memcpy(&d, &in.imm, sizeof d);
                push_r8(&f, d);
                break;
            }
            case 0x25: NEED(1); f.st[f.sp] = f.st[f.sp - 1]; f.sp++; break;    /* dup      */
            case 0x26: NEED(1); f.sp--; break;                                 /* pop      */
            case 0x28: {                                                       /* call     */
                /* A `constrained.` prefix modifies exactly ONE instruction. A `call`
                 * does not consume it, so it must not survive into the next
                 * callvirt: Dictionary.Insert has no prefix at all, yet a stale
                 * one from an earlier method made every callvirt after it try to
                 * treat a plain reference receiver as a type parameter. */
                constrained_tok = 0;
                wet_ilv rv;
                int sp_before = f.sp;
                int rr = do_call(vm, &f, in.token, &rv);
                if (trace_on()) fprintf(stderr, "[call] row=%u il_%04X tok=%u rr=%d sp=%d->%d\n", row, pc,
                                        in.token, rr, sp_before, f.sp);
                if (rr == 2) {                                  /* the callee threw out */
                    uint32_t npc = pc;
                    int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                    if (trace_on()) fprintf(stderr, "[call]   eh -> h=%d npc=%u\n", h, npc);
                    if (h < 0) { ok = 0; break; }
                    if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                    pc = npc;
                    continue;
                }
                if (!rr) { ok = 0; break; }
                /* push only when the callee returns something */
                if (rv.kind != ILV_VOID) f.st[f.sp++] = rv;
                break;
            }
            case 0x7A: {                                                       /* throw    */
                NEED(1);
                wet_ilv exc = f.st[--f.sp];
                if (!obj_of(&exc)) { fail(vm, "throw of a value that is not an exception object"); ok = 0; break; }
                set_exc_name_from_obj(vm, obj_of(&exc));
                if (getenv("WET_TRACE"))
                    fprintf(stderr, "[throw] %s from method row=%u il=%u\n",
                            vm->error ? vm->error : "?", m.row, (unsigned)(pc - 1));
                uint32_t npc = pc;
                int h = eh_throw(vm, rt, &f, pc, exc, &npc);
                if (h < 0) { ok = 0; break; }
                if (h == 0) { esc = exc; ok = 3; break; }
                pc = npc;
                continue;
            }
            case 0xD6: case 0xD7: case 0xD8: case 0xD9: case 0xDA: case 0xDB: {
                /* add.ovf / add.ovf.un / mul.ovf / mul.ovf.un / sub.ovf / sub.ovf.un.
                 * `checked { }` in C# compiles to these, so a program that uses checked
                 * arithmetic needs them to exist AND to throw OverflowException, which a catch
                 * clause must be able to catch (see raise_bcl). The opcode is polymorphic over
                 * int32/int64: the operand kinds decide, exactly as they do for add. */
                NEED(2);
                wet_ilv b = f.st[--f.sp], a = f.st[--f.sp];
                if (is_real(&a) || is_real(&b)) {
                    fail(vm, "checked arithmetic on a floating-point value");
                    ok = 0;
                    break;
                }
                int wide = (a.kind == ILV_I8 || b.kind == ILV_I8);
                int64_t x = as_i(&a), y = as_i(&b);
                if (!wide) { x = i4(x); y = i4(y); }
                int64_t r = 0;
                int ovf = 0;
                switch (op) {
                case 0xD6:
                    if (wide) ovf = __builtin_add_overflow(x, y, &r);
                    else { int32_t t; ovf = __builtin_add_overflow((int32_t)x, (int32_t)y, &t); r = t; }
                    break;
                case 0xD7: {   /* unsigned add: overflow is unsigned wraparound */
                    if (wide) { uint64_t t; ovf = __builtin_add_overflow((uint64_t)x, (uint64_t)y, &t); r = (int64_t)t; }
                    else { uint32_t t; ovf = __builtin_add_overflow((uint32_t)x, (uint32_t)y, &t); r = (int64_t)t; }
                    break;
                }
                case 0xD8:
                    if (wide) ovf = __builtin_mul_overflow(x, y, &r);
                    else { int32_t t; ovf = __builtin_mul_overflow((int32_t)x, (int32_t)y, &t); r = t; }
                    break;
                case 0xD9: {
                    if (wide) { uint64_t t; ovf = __builtin_mul_overflow((uint64_t)x, (uint64_t)y, &t); r = (int64_t)t; }
                    else { uint32_t t; ovf = __builtin_mul_overflow((uint32_t)x, (uint32_t)y, &t); r = (int64_t)t; }
                    break;
                }
                case 0xDA:
                    if (wide) ovf = __builtin_sub_overflow(x, y, &r);
                    else { int32_t t; ovf = __builtin_sub_overflow((int32_t)x, (int32_t)y, &t); r = t; }
                    break;
                case 0xDB: {
                    if (wide) { uint64_t t; ovf = __builtin_sub_overflow((uint64_t)x, (uint64_t)y, &t); r = (int64_t)t; }
                    else { uint32_t t; ovf = __builtin_sub_overflow((uint32_t)x, (uint32_t)y, &t); r = (int64_t)t; }
                    break;
                }
                }
                if (ovf) {
                    int rr = raise_bcl(vm, rt, &f, "System.OverflowException",
                                       "Arithmetic operation resulted in an overflow.",
                                       &pc, &esc);
                    if (rr < 0) { ok = 0; break; }
                    if (rr == 0) { ok = 3; break; }
                    continue;
                }
                if (wide) push_i8(&f, r); else push_i4(&f, r);
                break;
            }

            case 0xDC: {                                                       /* endfinally */
                if (f.nfin <= 0) { fail(vm, "endfinally outside a finally handler"); ok = 0; break; }
                uint32_t ro = f.fin[f.nfin - 1].region_off;
                uint32_t rl = f.fin[f.nfin - 1].region_len;
                f.uw_from = f.fin[--f.nfin].resume;
                /* Everything nested inside the region just left is finished for this
                 * unwind. Without this the search restarted at the try's own offset and an
                 * INNER finally ran a second time: nested-finally digits came out 1332
                 * where the CLR prints 133. */
                for (int k = 0; k < f.neh; k++)
                    if (f.eh[k].try_off >= ro && f.eh[k].try_off + f.eh[k].try_len <= ro + rl)
                        f.eh_done[k] = 1;
                uint32_t npc = pc;
                int h = eh_advance(vm, rt, &f, &npc);
                if (h < 0) { ok = 0; break; }
                if (h == 0) {                                  /* the unwind is finished */
                    if (f.uw_kind == 0) { f.uw_active = 0; pc = f.uw_target; continue; }
                    esc = f.uw_exc; ok = 3; break;
                }
                pc = npc;
                continue;
            }
            case 0xDD: case 0xDE: {                                            /* leave.s / leave */
                f.sp = 0;                                      /* leave empties the stack */
                uint32_t npc = 0;
                int h = eh_leave(vm, rt, &f, pc, in.target, &npc);
                if (h < 0) { ok = 0; break; }
                pc = npc;
                continue;
            }
            case 0x2A:                                                         /* ret      */
                if (f.sp > 0) ret = f.st[f.sp - 1];
                else { ret.kind = ILV_VOID; ret.i = 0; ret.d = 0; }
                have_ret = 1;
                ok = 2;                    /* sentinel: normal completion */
                break;
            case 0x2B: pc = in.target; continue;                               /* br.s     */
            case 0x38: pc = in.target; continue;                               /* br       */
            case 0x2C: case 0x39: { NEED(1); int64_t v = as_i(&f.st[--f.sp]);
                                    pc = v ? next : in.target; continue; }     /* brfalse  */
            case 0x2D: case 0x3A: { NEED(1); int64_t v = as_i(&f.st[--f.sp]);
                                    pc = v ? in.target : next; continue; }     /* brtrue   */
            case 0x2E: case 0x2F: case 0x30: case 0x31: case 0x32: case 0x33:
            case 0x34: case 0x35: case 0x36: case 0x37:
            case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F: case 0x40:
            case 0x41: case 0x42: case 0x43: case 0x44: {
                NEED(2);
                wet_ilv b = f.st[--f.sp], a = f.st[--f.sp];
                int take;
                uint8_t k = (op >= 0x3B) ? (op - 0x3B + 0x2E) : op;   /* fold the long forms */
                int uns = 0;
                if (a.kind == ILV_RAW || b.kind == ILV_RAW || a.kind == ILV_ADDR || b.kind == ILV_ADDR) {
                    unsigned long long ua = (unsigned long long)a.i, ub2 = (unsigned long long)b.i;
                    int take2 = 0;
                    switch (k) {
                    case 0x2E: take2 = (ua == ub2); break;
                    case 0x2F: take2 = (ua >= ub2); break;
                    case 0x30: take2 = (ua > ub2); break;
                    case 0x31: take2 = (ua <= ub2); break;
                    case 0x32: take2 = (ua < ub2); break;
                    case 0x33: take2 = (ua != ub2); break;
                    default: take2 = 0; break;
                    }
                    pc = take2 ? in.target : next;
                    continue;
                }
                if (is_real(&a) || is_real(&b)) {
                    double x = as_d(&a), y = as_d(&b);
                    /* A floating branch is where "unordered" is a real answer, which is what
                     * the .un forms exist for: bge.un is true when either side is NaN, and it
                     * is spelled !(x < y) rather than !(x < y) && ordered. Without the four
                     * .un cases a TimeSpan comparison refused outright. */
                    switch (k) {
                    case 0x2E: take = (x == y); break;
                    case 0x2F: take = (x >= y); break;
                    case 0x30: take = (x > y); break;
                    case 0x31: take = (x <= y); break;
                    case 0x32: take = (x < y); break;
                    case 0x33: take = !(x == y); break;              /* bne.un */
                    case 0x34: take = !(x < y); break;               /* bge.un */
                    case 0x35: take = !(x <= y); break;              /* bgt.un */
                    case 0x36: take = !(x > y); break;               /* ble.un */
                    case 0x37: take = !(x >= y); break;              /* blt.un */
                    default: take = 0; uns = 1; break;
                    }
                } else {
                    int64_t x = as_i(&a), y = as_i(&b);
                    int wide = (a.kind == ILV_I8 || b.kind == ILV_I8);
                    if (!wide) { x = i4(x); y = i4(y); }
                    /* The .un forms compare as UNSIGNED -- and on the integer side that is not
                     * a formality: bge.un with -1 against 1 is true here and false in the signed
                     * reading, so mapping them onto the signed cases answers the wrong branch
                     * for every negative value that reaches them. */
                    unsigned long long ux = wide ? (unsigned long long)x : (unsigned long long)(uint32_t)x;
                    unsigned long long uy = wide ? (unsigned long long)y : (unsigned long long)(uint32_t)y;
                    switch (k) {
                    case 0x2E: take = (x == y); break;
                    case 0x2F: take = (x >= y); break;
                    case 0x30: take = (x > y); break;
                    case 0x31: take = (x <= y); break;
                    case 0x32: take = (x < y); break;
                    case 0x33: take = (x != y); break;
                    case 0x34: take = (ux >= uy); break;             /* bge.un  */
                    case 0x35: take = (ux > uy); break;              /* bgt.un  */
                    case 0x36: take = (ux <= uy); break;             /* ble.un  */
                    case 0x37: take = (ux < uy); break;              /* blt.un  */
                    default: take = 0; uns = 1; break;
                    }
                }
                if (uns) { fail(vm, "unsupported branch form"); ok = 0; break; }
                pc = take ? in.target : next;
                continue;
            }
            case 0x45: {                                                       /* switch   */
                NEED(1);
                int64_t sel = as_i(&f.st[--f.sp]);
                uint32_t base = next;
                uint32_t p = (uint32_t)body.code_off + next - in.nswitch * 4;
                if (sel >= 0 && (uint32_t)sel < in.nswitch) {
                    uint32_t q = p + (uint32_t)sel * 4;
                    if (q > vm->len || (uint64_t)q + 4 > vm->len) {
                        char wsw[192];
                        snprintf(wsw, sizeof wsw,
                                 "switch table entry lies outside the image (sel=%lld n=%u base=%u "
                                 "table=%u len=%u code_off=%u)",
                                 (long long)sel, in.nswitch, base, q, (unsigned)vm->len,
                                 (unsigned)body.code_off);
                        fail(vm, wsw);
                        ok = 0;
                        break;
                    }
                    uint32_t d = (uint32_t)vm->buf[q] | ((uint32_t)vm->buf[q + 1] << 8) |
                                 ((uint32_t)vm->buf[q + 2] << 16) | ((uint32_t)vm->buf[q + 3] << 24);
                    pc = base + (uint32_t)(int32_t)d;
                    if (trace_on())
                        fprintf(stderr, "[switch] sel=%lld n=%u base=il_%04X -> il_%04X size=%u\n",
                                (long long)sel, in.nswitch, base, pc, (unsigned)body.code_size);
                } else {
                    if (trace_on())
                        fprintf(stderr, "[switch] sel=%lld n=%u OUT OF RANGE -> il_%04X size=%u\n",
                                (long long)sel, in.nswitch, base, (unsigned)body.code_size);
                    pc = base;
                }
                continue;
            }
            case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E:
            case 0x5F: case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: {
                NEED(2);
                wet_ilv b = f.st[--f.sp], a = f.st[--f.sp];
                if (is_real(&a) || is_real(&b)) {
                    double x = as_d(&a), y = as_d(&b);
                    switch (op) {
                    case 0x58: push_r8(&f, x + y); break;
                    case 0x59: push_r8(&f, x - y); break;
                    case 0x5A: push_r8(&f, x * y); break;
                    case 0x5B: push_r8(&f, x / y); break;
                    case 0x5D: push_r8(&f, x - y * (double)(int64_t)(x / y)); break;
                    default: fail(vm, "unsupported floating-point operator"); ok = 0; break;
                    }
                } else if (op == 0x59 && a.kind == b.kind &&
                           (a.kind == ILV_ADDR || a.kind == ILV_RAW)) {
                    /* pointer minus pointer: the CLI counts ELEMENTS, so two pointers into an
                     * array differ by whole cells. A byte view has no element size to divide by
                     * and its offset is already in bytes, so that difference stays as it is. */
                    int64_t pa = a.i + (int64_t)a.d, pb2 = b.i + (int64_t)b.d;
                    int64_t diff = pa - pb2;
                    if (a.kind == ILV_ADDR && a.d == 0 && b.d == 0)
                        diff /= (int64_t)sizeof(wet_ilv);
                    push_i8(&f, diff);
                } else if ((op == 0x58 || op == 0x59) &&
                           (a.kind == ILV_RAW || b.kind == ILV_RAW)) {
                    /* Raw memory is addressed in bytes, so the delta is the count the IL
                     * computed -- no element size to divide by and nothing to scale. */
                    wet_ilv addr = (a.kind == ILV_RAW) ? a : b;
                    int64_t delta = (a.kind == ILV_RAW) ? as_i(&b) : as_i(&a);
                    if (op == 0x59) {
                        if (a.kind != ILV_RAW) { fail(vm, "integer minus a raw pointer"); ok = 0; break; }
                        delta = -delta;
                    }
                    f.st[f.sp].kind = ILV_RAW;
                    f.st[f.sp].i = addr.i + delta;
                    f.st[f.sp].d = 0;
                    f.sp++;
                } else if ((op == 0x58 || op == 0x59) && (a.kind == ILV_ADDR || b.kind == ILV_ADDR)) {
                    /* Pointer arithmetic is in BYTES, and this runtime's pointer is a cell
                     * address: `ldelema char[]` then `conv.u` then `+ startIndex * 2` is how
                     * StringBuilder addresses its chunks. The element size comes from the array
                     * the pointer is inside -- recorded at newarr -- and a delta that is not a
                     * whole number of elements is refused, because scaling it approximately would
                     * copy the wrong characters and still print something. */
                    wet_ilv addr = (a.kind == ILV_ADDR) ? a : b;
                    int64_t delta = (a.kind == ILV_ADDR) ? as_i(&b) : as_i(&a);
                    if (op == 0x59 && a.kind != ILV_ADDR) {
                        char why4[192];
                        snprintf(why4, sizeof why4,
                                 "subtraction of a managed pointer from an integer (row %u il_%04X)",
                                 (unsigned)row, (unsigned)pc);
                        fail(vm, why4);
                        ok = 0;
                        break;
                    }
                    if (op == 0x59) delta = -delta;
                    int64_t idx2 = 0;
                    wobj *arr2 = array_holding(vm, rt, &addr, &idx2);
                    int esz2 = arr2 ? (arr2->kind == WOBJ_STR ? 2 : arr2->esz) : 0;
                    if (!esz2) {
                        /* A BYTE view of a scalar: `(byte*)&value` addresses the eight bytes of
                         * the cell's payload, so the delta is an offset inside that payload and
                         * not a whole element of anything. Outside those eight bytes the pointer
                         * would name memory this runtime does not lay out contiguously. */
                        int64_t off2 = (int64_t)addr.d + delta;
                        if (off2 < -8 || off2 > 8) {
                            char why8[192];
                            snprintf(why8, sizeof why8,
                                     "a managed pointer moved %lld bytes from a value, which is "
                                     "outside the %d bytes of a cell this runtime can address",
                                     (long long)off2, 8);
                            fail(vm, why8);
                            ok = 0;
                            break;
                        }
                        f.st[f.sp].kind = ILV_ADDR;
                        f.st[f.sp].i = addr.i;
                        f.st[f.sp].d = (double)off2;
                        f.sp++;
                        break;
                    }
                    if (delta % esz2) {
                        char why3[192];
                        snprintf(why3, sizeof why3,
                                 "arithmetic on a managed pointer moved %lld bytes, which is not a "
                                 "whole number of %d-byte elements",
                                 (long long)delta, esz2);
                        fail(vm, why3);
                        ok = 0;
                        break;
                    }
                    f.st[f.sp].kind = ILV_ADDR;
                    f.st[f.sp].i = addr.i + (delta / esz2) * (int64_t)sizeof(wet_ilv);
                    f.st[f.sp].d = 0;
                    f.sp++;
                } else {
                    int wide = (a.kind == ILV_I8 || b.kind == ILV_I8);
                    int64_t x = as_i(&a), y = as_i(&b);
                    if (!wide) { x = i4(x); y = i4(y); }
                    int64_t r = 0;
                    switch (op) {
                    case 0x58: r = x + y; break;
                    case 0x59: r = x - y; break;
                    case 0x5A: r = x * y; break;
                    case 0x5B:
                        if (!y) { int rz = raise_bcl(vm, rt, &f, "System.DivideByZeroException",
                                                    "Attempted to divide by zero.", &pc, &esc);
                                  if (rz < 0) { ok = 0; break; }
                                  if (rz == 0) { ok = 3; break; }
                                  continue; }
                        r = x / y; break;
                    case 0x5C: { /* div.un */
                        if (!y) { int rz = raise_bcl(vm, rt, &f, "System.DivideByZeroException",
                                                     "Attempted to divide by zero.", &pc, &esc);
                                  if (rz < 0) { ok = 0; break; }
                                  if (rz == 0) { ok = 3; break; }
                                  continue; }
                        uint64_t ux = (uint64_t)x, uy = (uint64_t)y;
                        r = wide ? (int64_t)(ux / uy) : (int64_t)(uint32_t)((uint32_t)ux / (uint32_t)uy);
                        break;
                    }
                    case 0x5D:
                        if (!y) { int rz = raise_bcl(vm, rt, &f, "System.DivideByZeroException",
                                                    "Attempted to divide by zero.", &pc, &esc);
                                  if (rz < 0) { ok = 0; break; }
                                  if (rz == 0) { ok = 3; break; }
                                  continue; }
                        r = x % y; break;
                    case 0x5E: { /* rem.un */
                        if (!y) { int rz = raise_bcl(vm, rt, &f, "System.DivideByZeroException",
                                                     "Attempted to divide by zero.", &pc, &esc);
                                  if (rz < 0) { ok = 0; break; }
                                  if (rz == 0) { ok = 3; break; }
                                  continue; }
                        uint64_t ux = (uint64_t)x, uy = (uint64_t)y;
                        r = wide ? (int64_t)(ux % uy) : (int64_t)(uint32_t)((uint32_t)ux % (uint32_t)uy);
                        break;
                    }
                    case 0x5F: r = x & y; break;
                    case 0x60: r = x | y; break;
                    case 0x61: r = x ^ y; break;
                    case 0x62: r = (int64_t)((uint64_t)x << (y & (wide ? 63 : 31))); break;
                    case 0x63: r = x >> (y & (wide ? 63 : 31)); break;
                    case 0x64: { uint64_t ux = (uint64_t)x;
                                 r = (int64_t)(ux >> (y & (wide ? 63 : 31))); break; }
                    default: break;
                    }
                    if (!ok) break;
                    if (wide) push_i8(&f, r); else push_i4(&f, r);
                }
                break;
            }
            case 0x65: NEED(1); { wet_ilv a = f.st[f.sp-1];
                                  if (is_real(&a)) { f.st[f.sp-1].d = -a.d; }
                                  else if (a.kind == ILV_I8) f.st[f.sp-1].i = -a.i;
                                  else f.st[f.sp-1].i = i4(-a.i);
                                  break; }                                     /* neg      */
            case 0x66: NEED(1); { wet_ilv a = f.st[f.sp-1];
                                  if (a.kind == ILV_I8) f.st[f.sp-1].i = ~a.i;
                                  else f.st[f.sp-1].i = i4(~a.i);
                                  break; }                                     /* not      */
            case 0x67: case 0x68: case 0x69: case 0x6A: case 0x6B: case 0x6C:
            case 0x6D: case 0x6E: case 0xD1: case 0xD2: case 0xD3: case 0xE0: {
                NEED(1);
                wet_ilv a = f.st[--f.sp];
                /* conv.u / conv.i / conv.i8 on a REFERENCE to an array is what `fixed (char* p =
                 * buf)` compiles to, and the pointer it makes is to the FIRST ELEMENT, not to the
                 * object: StringBuilder.ToString takes exactly that pointer and then adds
                 * `startIndex * 2`. Answering with the object's own address put every such
                 * pointer outside the array's cells, so Buffer.Memmove could not find the
                 * destination -- the copy was refused for a pointer that was one conversion away
                 * from valid. A reference to something that is not an array keeps its integer
                 * value (untruncated: push_i4 cut a 64-bit pointer in half). */
                if (a.kind == ILV_REF &&
                    (op == 0x69 || op == 0x6A || op == 0x6E || op == 0xD1 || op == 0xD3 ||
                     op == 0xE0)) {
                    wobj *r = obj_of(&a);
                    if (r && r->kind == WOBJ_STR) {
                        /* mscorlib does not point AT a string's characters: it converts the
                         * string reference and then adds RuntimeHelpers.OffsetToStringData, which
                         * is 12 in this mscorlib -- the byte distance from the object to its
                         * first char. That is an object-LAYOUT offset, and this runtime's objects
                         * are wet_ilv cells with no such header, so answering with the data
                         * pointer would put every subsequent offset 6 characters out. Refused by
                         * name instead: a StringBuilder.ToString that copies the wrong half of
                         * the buffer prints something plausible. */
                        /* The layout is emulated instead of refused: the pointer is the start
                         * of a raw buffer with twelve bytes of header, so `ptr + 12` -- which is
                         * exactly what mscorlib does with OffsetToStringData -- lands on the
                         * characters. Reading a string this way is all mscorlib ever does with
                         * it (wstrcpy, GetString); a write through the pointer would not reach
                         * the string, which the CLI leaves undefined anyway. The buffer is owned
                         * by the frame and freed when the call returns. */
                        int32_t slen = r->n;
                        size_t sbytes = 12 + (size_t)(slen + 1) * 2;
                        if (sbytes > (1u << 24)) {
                            fail(vm, "conv.u of a string too long for the raw arena");
                            ok = 0;
                            break;
                        }
                        if (vm->nraw >= (int)(sizeof vm->raw / sizeof vm->raw[0])) {
                            fail(vm, "conv.u of a string: too many raw buffers alive in this frame");
                            ok = 0;
                            break;
                        }
                        unsigned char *sbuf = (unsigned char *)calloc(1, sbytes);
                        if (!sbuf) { fail(vm, "out of memory"); ok = 0; break; }
                        for (int si = 0; si < slen; si++) {
                            uint16_t ch = (uint16_t)as_i(&r->v[si]);
                            memcpy(sbuf + 12 + 2 * si, &ch, 2);
                        }
                        vm->raw[vm->nraw++] = sbuf;
                        f.st[f.sp].kind = ILV_RAW;
                        f.st[f.sp].i = (int64_t)(intptr_t)sbuf;
                        f.st[f.sp].d = 0;
                        f.sp++;
                        break;
                    }
                    if (r && r->kind == WOBJ_ARR && r->n > 0) {
                        f.st[f.sp].kind = ILV_ADDR;
                        f.st[f.sp].i = (int64_t)(intptr_t)&r->v[0];
                        f.st[f.sp].d = 0;
                        f.sp++;
                        break;
                    }
                    f.st[f.sp].kind = ILV_I8;
                    f.st[f.sp].i = a.i;
                    f.st[f.sp].d = 0;
                    f.sp++;
                    break;
                }
                /* A MANAGED POINTER SURVIVES conv.i / conv.u / conv.i8 / conv.u8. The CLI says
                 * so, and it matters here: push_i4 truncated a 64-bit cell address to 32 bits, so
                 * `conv.u` on `ldelema char[]` produced an integer that pointed nowhere, and the
                 * byte arithmetic StringBuilder does on it (`+ startIndex * 2`) was built on a
                 * value that had already lost its identity. */
                if (a.kind == ILV_ADDR &&
                    (op == 0x69 || op == 0x6A || op == 0x6E || op == 0xD1 || op == 0xD3 ||
                     op == 0xE0)) {
                    f.st[f.sp].kind = ILV_ADDR;
                    f.st[f.sp].i = a.i;
                    f.st[f.sp].d = a.d;          /* a byte offset is part of the address */
                    f.sp++;
                    break;
                }
                if (is_real(&a)) {
                    switch (op) {
                    case 0x69: push_i4(&f, (int64_t)(int32_t)(int64_t)a.d); break;   /* conv.i4 */
                    case 0x6A: push_i8(&f, (int64_t)a.d); break;                     /* conv.i8 */
                    case 0x6C: push_r8(&f, a.d); break;                              /* conv.r8 */
                    case 0x6B: push_r8(&f, (double)(float)a.d); break;               /* conv.r4 */
                    case 0x6D: push_i4(&f, (int64_t)(uint32_t)(int64_t)a.d); break;  /* conv.u4 */
                    default: push_i8(&f, (int64_t)a.d); break;
                    }
                } else {
                    switch (op) {
                    case 0x67: push_i4(&f, (int64_t)(int8_t)a.i); break;             /* i1 */
                    case 0x68: push_i4(&f, (int64_t)(int16_t)a.i); break;            /* i2 */
                    case 0x69: push_i4(&f, i4(a.i)); break;                          /* i4 */
                    case 0x6A: push_i8(&f, a.i); break;                              /* i8 */
                    case 0x6B: push_r8(&f, (double)(float)a.i); break;               /* r4 */
                    case 0x6C: push_r8(&f, (double)a.i); break;                      /* r8 */
                    case 0x6D: push_i4(&f, (int64_t)(uint32_t)a.i); break;           /* u4 */
                    /* conv.u8 ZERO-EXTENDS an i4: -1294967296 is 3000000000 here.
                     * It used to be a plain widening copy, which kept the sign and made
                     * `3000000000L` compile to a negative long -- LongProbe returned 5 where
                     * the CLR returns 7, with no error anywhere. */
                    case 0x6E: push_i8(&f, (a.kind == ILV_I8) ? a.i
                                                              : (int64_t)(uint32_t)a.i); break;
                    case 0xD1: push_i4(&f, (int64_t)(uint16_t)a.i); break;           /* u2 */
                    case 0xD2: push_i4(&f, (int64_t)(uint8_t)a.i); break;            /* u1 */
                    case 0xD3: push_i8(&f, a.i); break;                              /* i  */
                    case 0xE0: push_i4(&f, (int64_t)(uint32_t)a.i); break;           /* u  */
                    default: break;
                    }
                }
                break;
            }
            /* conv.ovf.<type> (0xB3..0xBC) and conv.ovf.<type>.un (0x82..0x8B). The check is the
             * whole point of the opcode: a truncated byte where the program asked for a checked
             * cast is a wrong answer the compiler cannot see. The `.un` form changes how an
             * INTEGER source is read -- unsigned -- but a FLOATING source is always read as the
             * double it is, which is why `checked((int)-5.5)` is -5 rather than an overflow. */
            case 0x82: case 0x83: case 0x84: case 0x85: case 0x86:
            case 0x87: case 0x88: case 0x89: case 0x8A: case 0x8B:
            case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
            case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: {
                NEED(1);
                wet_ilv a = f.st[--f.sp];
                int uns = (op >= 0x82 && op <= 0x8B);
                int tgt = uns ? (op - 0x82) : (op - 0xB3);
                int isreal = is_real(&a);
                int neg = 0, ovf = 0;
                unsigned __int128 u = 0;
                if (isreal) {
                    double d0 = a.d;
                    if (d0 != d0) { ovf = 1; }                      /* NaN has no integer */
                    else {
                        double t0 = d0 < 0 ? -d0 : d0;
                        if (t0 >= 1.8446744073709552e19) ovf = 1;   /* beyond any target */
                        else {
                            u = (unsigned __int128)t0;              /* truncation toward zero */
                            neg = d0 < 0;
                        }
                    }
                } else if (uns) {
                    u = (a.kind == ILV_I8) ? (unsigned __int128)(uint64_t)a.i
                                           : (unsigned __int128)(uint32_t)a.i;
                } else {
                    int64_t v0 = a.i;
                    if (v0 < 0) { neg = 1; u = (unsigned __int128)(-(v0 + 1)) + 1; }
                    else u = (unsigned __int128)(uint64_t)v0;
                }
                if (!ovf) {
                    /* the target's range, compared in the sign-aware form */
                    unsigned __int128 umax = 0;
                    unsigned __int128 negmax = 0;                    /* how far below zero is legal */
                    int targetwide = 0;
                    switch (tgt) {
                    case 0: umax = 127; negmax = 128; break;          /* i1 */
                    case 1: umax = 255; break;                        /* u1 */
                    case 2: umax = 32767; negmax = 32768; break;      /* i2 */
                    case 3: umax = 65535; break;                      /* u2 */
                    case 4: umax = 2147483647u; negmax = 2147483648u; break;
                    case 5: umax = 4294967295u; break;
                    case 6: case 8: umax = ((unsigned __int128)1 << 63) - 1;
                            negmax = (unsigned __int128)1 << 63; targetwide = 1; break;
                    case 7: case 9: umax = (((unsigned __int128)1) << 64) - 1; targetwide = 1; break;
                    default: ovf = 1; break;
                    }
                    if (!ovf) {
                        if (neg && (negmax == 0 || u > negmax)) ovf = 1;
                        if (!neg && u > umax) ovf = 1;
                    }
                }
                if (ovf) {
                    int rr = raise_bcl(vm, rt, &f, "System.OverflowException",
                                       "Arithmetic operation resulted in an overflow.",
                                       &pc, &esc);
                    if (rr < 0) { ok = 0; break; }
                    if (rr == 0) { ok = 3; break; }
                    continue;
                }
                int64_t sv = neg ? -(int64_t)u : (int64_t)u;
                switch (tgt) {
                case 0: push_i4(&f, (int64_t)(int8_t)sv); break;
                case 1: push_i4(&f, (int64_t)(uint8_t)sv); break;
                case 2: push_i4(&f, (int64_t)(int16_t)sv); break;
                case 3: push_i4(&f, (int64_t)(uint16_t)sv); break;
                case 4: push_i4(&f, (int64_t)(int32_t)sv); break;
                case 5: push_i4(&f, (int64_t)(uint32_t)sv); break;
                case 6: case 8: push_i8(&f, sv); break;
                case 7: case 9: push_i8(&f, neg ? -(int64_t)u : (int64_t)u); break;
                default: break;
                }
                break;
            }

            /* ---- the object model ------------------------------------------------ */
            case 0x6F: {                                                       /* callvirt */
                call_t c;
                if (!resolve_call(vm, rt, in.token, &c)) { ok = 0; break; }
                /* `constrained. T callvirt M`: no boxing when T is a value type and M is declared
                 * ON T -- the managed pointer on the stack is `this` directly. Without this,
                 * `p.ToString()` on a struct (and every generic method over a struct) boxes
                 * first and the call needs a reference the stack does not hold. */
                if (constrained_tok) {
                    uint32_t ctype = constrained_tok;
                    constrained_tok = 0;
                    uint32_t crow = (ctype >> 24) == 2 ? (ctype & 0xFFFFFFu) : 0;
                    /* `constrained. [mscorlib]System.Guid` names the type through a TYPEREF, not a
                     * TypeDef of this image: the IL of the program never holds another image's
                     * rows. Reading only the 0x02 form left row 0, so the prefix became a no-op and
                     * the following callvirt saw a managed pointer as a null receiver -- an NRE
                     * from `default(Guid).ToString()`. The TypeRef is resolved here, and the image it
                     * resolves INTO is remembered because the box must carry it. */
                    int crow_img_early = -1;
                    if (!crow && (ctype >> 24) == 0x01) {
                        uint32_t r2 = 0;
                        int i2 = -1;
                        char why2[160];
                        why2[0] = 0;
                        if (type_row_of_typeref(vm, ctype & 0xFFFFFFu, &r2, &i2, why2, sizeof why2)) {
                            crow = r2;
                            crow_img_early = i2;
                        }
                    }
                    /* A constrained type that lives in ANOTHER image (the generic value type
                     * above): its method row is that image's, and calling it there is correct --
                     * the "a hit in another image needs the box" rule is about an INHERITED
                     * method, not about a method the constrained type declares itself. */
                    uint32_t c_xrow = 0;
                    int c_ximg = -1;
                    /* A primitive TYPE ARGUMENT (the binding names it as 0xFF|element-type) is a
                     * value type whose layout this runtime knows exactly, so a constrained call on
                     * it boxes instead of refusing. 0 = no primitive is named here. */
                    int cprim = 0;
                    /* Which image `crow` belongs to, when the constrained value type lives
                     * outside the image whose IL is running: the box made below has to carry it. */
                    int crow_img = crow_img_early;
                    uint32_t cta[4];
                    int8_t ctaimg[4];
                    int cnta = 0;
                    /* `constrained. !!T` names its type through a TypeSpec whose signature is
                     * ELEMENT_TYPE_MVAR: there is no TypeDef row in the token, so the row has to
                     * come from the generic binding the caller pushed. Without this the prefix
                     * silently degraded to a no-op and the callvirt then failed on a managed
                     * pointer receiver -- the last probe in the matrix that disagreed. */
                    if ((ctype >> 24) == 0x1B) {
                        const uint8_t *tb = NULL;
                        size_t tbn = 0;
                        if (!wet_netmeta_typespec_blob(vm->buf, vm->len, ctype & 0xFFFFFFu, &tb, &tbn) ||
                            tbn < 1 || (tb[0] != 0x1E && tb[0] != 0x13 && tb[0] != 0x15)) {
                            /* 0x15 GENERICINST: `foreach` over a List<T> constrains its
                             * enumerator, `List`1/Enumerator<int32>`, a generic VALUE type in
                             * another image. */
                            fail(vm, "constrained. names a TypeSpec that is not a generic parameter");
                            ok = 0;
                            break;
                        }
                        if (tb[0] == 0x15) {
                            genericinst_args(vm, tb, tbn, cta, ctaimg, 4, &cnta);
                            /* `foreach` over a List<T> constrains its enumerator:
                             * `constrained. List`1/Enumerator<int32> callvirt MoveNext()`. The
                             * enumerator is a generic VALUE type in another image, and its
                             * metadata Name is just "Enumerator" -- a nested type whose cousins
                             * share it -- so the type is never looked up by NAME. It is read off
                             * the value on the stack: GetEnumerator returned a struct whose own
                             * type_row and image say exactly which Enumerator this is. */
                            int np0 = (int)c.sig.nparams;
                            uint32_t trow = 0;
                            int timg = -1;
                            if (f.sp >= np0 + 1) {
                                wet_ilv recv = f.st[f.sp - np0 - 1];
                                wet_ilv *cell = cell_of(&recv);
                                wet_ilv val = cell ? *cell : recv;
                                wobj *vo = obj_of(&val);
                                if (vo && vo->type_row && vo->img < 16) {
                                    trow = vo->type_row;
                                    timg = vo->img;
                                }
                            }
                            uint32_t mrow2 = 0;
                            char w2[220];
                            w2[0] = 0;
                            if (trow && timg >= 0 &&
                                method_on_row_in_image(vm, timg, trow, c.name, np0, &mrow2, w2,
                                                       sizeof w2)) {
                                c_ximg = timg;
                                c_xrow = mrow2;
                                if (getenv("WET_TRACE"))
                                    fprintf(stderr, "[constrained] generic value type row %u in "
                                            "image %d: '%s' row %u\n", trow, timg, c.name, mrow2);
                            } else if (w2[0]) {
                                fail(vm, w2);
                                ok = 0;
                                break;
                            } else {
                                fail(vm, "constrained. on a generic instantiation: the receiver is "
                                         "not a value whose type row names the method to call");
                                ok = 0;
                                break;
                            }
                        } else if (tb[0] == 0x13) {
                            /* A TYPE parameter (`!0`) inside a generic TYPE. The instantiation of
                             * the enclosing type is in flight when the method was entered through
                             * the call that named it (`targ_push`), and `typeof(TKey)` already reads
                             * it that way -- so ask it for the argument rather than guess from the
                             * value. Dictionary<int,string> reaches
                             * `constrained. !0 callvirt object::GetHashCode` from
                             * EqualityComparer<TKey>, and the answer settles whether the prefix is a
                             * no-op (a reference argument), a box over a known primitive layout, or
                             * a call into a value type's own method (a TypeDef row). */
                            size_t voff = 0;
                            int8_t vimg = (int8_t)vm->cur;
                            uint32_t vtok = decode_type_arg(vm, tb, tbn, &voff, &vimg);
                            /* The RECEIVER, not the top of the stack: callvirt pushes the
                             * receiver first and its arguments after, so `x.Equals(y)` on a
                             * constrained value looks at sp-2, and reading sp-1 found the argument
                             * and reported a missing managed pointer. */
                            int npr = (int)c.sig.nparams;
                            wet_ilv *rslot = (f.sp >= npr + 1) ? &f.st[f.sp - npr - 1] : NULL;
                            wet_ilv *cell = rslot ? cell_of(rslot) : NULL;
                            if (!cell) {
                                fail(vm, "constrained. !0 without a managed pointer on the stack");
                                ok = 0;
                                break;
                            }
                            if ((vtok >> 24) == 0xFFu) {
                                uint8_t pe = (uint8_t)(vtok & 0xFF);
                                if (pe == 0x0E || pe == 0x1C || pe == 0x18 || pe == 0x19) {
                                    *rslot = *cell;               /* a reference: the prefix is a no-op */
                                    crow = 0;
                                } else if ((cprim = pri_of_elem(pe)) != 0) {
                                    crow = 0;                     /* boxed below, layout is exact */
                                } else if (cell->kind == ILV_REF || cell->kind == ILV_VOID) {
                                    *rslot = *cell;               /* no binding: the value decides */
                                    crow = 0;
                                } else {
                                    /* The binding is not in flight, but the CELL says what the value
                                     * is: `Comparer<int>.Compare` runs `constrained. !0; callvirt
                                     * CompareTo` with nothing naming `!0`, and the cell holds an
                                     * int32. A primitive's layout is exact, so boxing by the cell's
                                     * own kind is the same call the CLR makes -- and refusing here
                                     * turned every `OrderBy` into a refusal. */
                                    int pcell = cell->kind == ILV_I4 ? 0x08 :
                                                cell->kind == ILV_I8 ? 0x0A :
                                                cell->kind == ILV_R8 ? 0x0C : 0;
                                    if (pcell) {
                                        cprim = pri_of_elem((uint8_t)pcell);
                                        crow = 0;
                                    } else {
                                        fail(vm, "constrained. !0 holds a value type at runtime: a "
                                                 "box for a type parameter has no layout this "
                                                 "interpreter can name");
                                        ok = 0;
                                        break;
                                    }
                                }
                            } else if ((vtok >> 24) == 0x02u) {
                                /* A value type from ANOTHER image: `!0` bound to the program's
                                 * own `enum Color`. Its methods live in that image, so ask there
                                 * first; when the type inherits the method (every enum's
                                 * CompareTo is System.Enum's) the call boxes the value and the
                                 * box has to remember which image its row belongs to. */
                                crow = vtok & 0xFFFFFFu;
                                crow_img = (int)vimg;
                                if ((int)vimg != vm->cur) {
                                    int npq = (int)c.sig.nparams;
                                    uint32_t xrow = 0;
                                    int ximg = (int)vimg;
                                    vm->no_chain_walk++;
                                    int din = dispatch_in_image(vm, &c, crow, (int)vimg, &xrow,
                                                                &ximg);
                                    vm->no_chain_walk--;
                                    if (din && xrow) {
                                        c_ximg = ximg;
                                        c_xrow = xrow;
                                        crow = 0;
                                        if (getenv("WET_TRACE"))
                                            fprintf(stderr, "[constrained] value type row %u in "
                                                    "image %d declares '%s' row %u\n", (unsigned)
                                                    (vtok & 0xFFFFFFu), (int)vimg, c.name, xrow);
                                    } else {
                                        /* inherited: the box keeps the value type's own row, and
                                         * the inherited method runs on it */
                                        vm->error = NULL;
                                    }
                                }
                            } else if (cell->kind == ILV_REF || cell->kind == ILV_VOID) {
                                /* A struct travels as a reference to a WOBJ_VAL, and THAT object
                                 * knows its row and image -- which is all `constrained.` needs in
                                 * order to find the called method. The instantiation may only be
                                 * a generic RECORD (0xF0...) this frame never expanded, as it is
                                 * for `x.ToString()` on a `T` bound to `int?`: without the object's
                                 * own row the call went through Object.ToString and printed the
                                 * type name, which is a wrong value rather than a refusal. */
                                wobj *so = obj_of(cell);
                                if (so && so->kind == WOBJ_VAL && so->type_row) {
                                    crow = so->type_row;
                                    crow_img = (int)so->img;
                                    uint32_t xrow = 0;
                                    int ximg = crow_img;
                                    if (dispatch_in_image(vm, &c, crow, crow_img, &xrow, &ximg)) {
                                        c_ximg = ximg;
                                        c_xrow = xrow;
                                        crow = 0;
                                    }
                                } else {
                                    *rslot = *cell;               /* no instantiation in flight */
                                    crow = 0;
                                }
                            } else {
                                /* The instantiation is not in flight, but the CELL says what the
                                 * value is: `Comparer<int>.Compare` runs `constrained. !0; callvirt
                                 * CompareTo` with nothing naming `!0`, and its receiver cell holds
                                 * an int32. A primitive's layout is exact, so boxing by the cell's
                                 * own kind is the call the CLR makes; refusing here turned every
                                 * `OrderBy` into a refusal. */
                                int pcell = cell->kind == ILV_I4 ? 0x08 :
                                            cell->kind == ILV_I8 ? 0x0A :
                                            cell->kind == ILV_R8 ? 0x0C : 0;
                                if (!pcell) {
                                    char w9[220];
                                    snprintf(w9, sizeof w9,
                                             "constrained. !0 holds a value type at runtime and no "
                                             "instantiation is in flight to name its layout "
                                             "(ntarg=%d vtok=0x%08X cellkind=%d name=%s)",
                                             vm->ntarg, vtok, (int)cell->kind, c.name);
                                    fail(vm, w9);
                                    ok = 0;
                                    break;
                                }
                                cprim = pri_of_elem((uint8_t)pcell);
                                crow = 0;
                            }
                            if (getenv("WET_TRACE"))
                                fprintf(stderr, "[constrained] !%d tok=0x%08X crow=%u cprim=%d "
                                        "off=%u\n",
                                        (tbn >= 2) ? tb[1] : 0, vtok, crow, cprim, (unsigned)pc);
                        } else {
                        uint32_t midx = (tbn >= 2) ? tb[1] : 0;   /* compressed; < 128 in practice */
                        if (vm->ngbind <= 0 || (int)midx >= vm->gbind[vm->ngbind - 1].n) {
                            fail(vm, "constrained. !!T where no generic instantiation is in flight");
                            ok = 0;
                            break;
                        }
                        uint32_t btok = vm->gbind[vm->ngbind - 1].t[midx];
                        if ((btok >> 24) == 0x02) crow = btok & 0xFFFFFFu;
                        else if ((btok >> 24) == 0xFF) {
                            /* a primitive argument: string/object are reference types and the
                             * prefix is a no-op (crow stays 0); a primitive VALUE type is boxed
                             * with the layout its element type names -- `GH<int>(7)`'s
                             * `v.GetHashCode()` is exactly that call. */
                            uint8_t pe = (uint8_t)(btok & 0xFF);
                            if (pe != 0x0E && pe != 0x1C && pe != 0x18 && pe != 0x19) {
                                cprim = pri_of_elem(pe);
                                if (!cprim) {
                                    fail(vm, "constrained. over a primitive value type: this "
                                             "interpreter has no box layout for it");
                                    ok = 0;
                                    break;
                                }
                            }
                        } else {
                            /* The binding names neither a TypeDef of this image nor a primitive
                             * (a TypeRef encoding, or an instantiation). Proceeding with row 0
                             * left the managed pointer on the stack and the following callvirt
                             * read it as a null reference -- an unhandled NRE where the honest
                             * answer is "this prefix has no type to ask". */
                            fail(vm, "constrained. !!T: the in-flight binding names a type this "
                                     "interpreter cannot resolve to a row (not a TypeDef of this "
                                     "image, not a primitive)");
                            ok = 0;
                            break;
                        }
                        if (getenv("WET_TRACE"))
                            fprintf(stderr, "[constrained] !!%u -> token 0x%08X row=%u\n",
                                    midx, btok, crow);
                        }
                    }
                    /* Does the constrained type itself provide the called method? The IL token
                     * names the method on Object/the interface (`object::ToString`), so ask the
                     * value type's own chain: a hit that lands back in THIS image is T's own
                     * override and can be called directly. A hit in another image is the
                     * inherited method, which needs the box. */
                    uint32_t ctarget = 0;
                    int cimg = (int)c.img;
                    /* NOTE: no `!c.intrin` guard here. `object::ToString` HAS an intrinsic
                     * entry, and letting that entry preempt the search is wrong for this
                     * prefix: ECMA-335 resolves the constrained call to T's override FIRST,
                     * and the intrinsic only applies when T does not provide one. */
                    int cximg0 = crow_img_early >= 0 ? crow_img_early : (int)c.img;
                    /* Where the CONSTRAINED type lives: its own row space, not the call's. An
                     * explicit interface implementation is declared ON the value type, so the
                     * qualified-name search runs in the value type's image. */
                    int crowimg = crow_img_early >= 0 ? crow_img_early : (int)vm->cur;
                    uint32_t cexp = crow ? explicit_iface_impl(vm, crowimg, crow, &c) : 0;
                    if (!cexp && crow) cexp = explicit_any_impl(vm, crowimg, crow, c.name, (int)c.sig.nparams);
                    int cfound = 0;
                    if (cexp) {
                        cfound = 1;
                        ctarget = cexp;
                        cimg = crowimg;
                    } else if (crow) {
                        cfound = dispatch_in_image(vm, &c, crow, cximg0, &ctarget, &cimg);
                    }
                    if (c_ximg >= 0) {
                        cfound = 1;
                        ctarget = c_xrow;
                        cimg = c_ximg;
                        c.img = c_ximg;
                    }
                    if (getenv("WET_TRACE"))
                        fprintf(stderr, "[constrained] type_tok=0x%08X row=%u cur=%d cfound=%d "
                                "cimg=%d ctarget=%u method=%s owner=%u row(of method)=%u off=%u\n",
                                ctype, crow, vm->cur, cfound, cimg, ctarget, c.name, c.owner, c.row,
                                (unsigned)pc);
                    /* "A hit in another image is an inherited method" holds for a value type
                     * declared in THIS image. When the constrained type itself lives in the other
                     * image (System.Guid), the hit IS its own override and running it there is the
                     * direct call this prefix is for -- treating it as inherited boxed and then
                     * dispatched virtually, which called ToString on a box of a raw pointer. */
                    if (!cfound ||
                        (cimg != vm->cur && c_ximg < 0 && (crow_img_early < 0 || cimg != crow_img_early)))
                    { vm->error = NULL; cfound = 0; }
                    if (cfound && ctarget) {
                        int npc0 = (int)c.sig.nparams;
                        if (npc0 + 1 > 16) { fail(vm, "constrained. call with more than 16 arguments"); ok = 0; break; }
                        if (f.sp < npc0 + 1) { fail(vm, "constrained. call with too few arguments"); ok = 0; break; }
                        wet_ilv cargv[17];
                        for (int i = 0; i < npc0 + 1; i++) cargv[i] = f.st[f.sp - npc0 - 1 + i];
                        f.sp -= npc0 + 1;
                        wet_ilv crv;
                        memset(&crv, 0, sizeof crv);
                        int pushed = gen_push(vm, c.mv, c.mimg, c.nmv);
                        int tpushed2 = cnta ? targ_push_owned(vm, cta, ctaimg, cnta, c.owner, c.img) : 0;
                        /* A type whose formatting THIS runtime owns must not run mscorlib's IL:
                         * Guid.ToString's body builds a 36-character array through internal
                         * helpers this interpreter does not model, and the answer was 35 NULs.
                         * The intrinsic is the definition here, so it wins. */
                        int iid = 0;
                        if (!getenv("WET_PREFER_IL")) {
                            wet_rt *crt = rt_for(vm, cimg >= 0 ? cimg : (int)c.img);
                            if (crt && crow >= 1 && crow <= (uint32_t)crt->ntypes) {
                                const wet_netmeta_type *td = &crt->types[crow - 1];
                                char full[2 * WET_NET_NAME_MAX];
                                if (td->ns[0]) snprintf(full, sizeof full, "%s.%s", td->ns, td->name);
                                else snprintf(full, sizeof full, "%s", td->name);
                                iid = intrin_find(full, c.name, npc0);
                                if (iid < 2) iid = 0;
                            }
                        }
                        /* The method row is cimg's, which is NOT always the calling image: a
                         * TypeRef-resolved constrained type carries its own row space. */
                        int rr = iid >= 2
                                     ? g_intrin[iid - 2].fn(vm, rt, cargv, npc0 + 1, &crv)
                                     : run_in_image(vm, cimg >= 0 ? cimg : (int)c.img, ctarget,
                                                    cargv, npc0 + 1, &crv);
                        if (tpushed2) targ_pop(vm);
                        if (pushed) gen_pop(vm);
                        if (rr == 2) {
                            uint32_t npc = pc;
                            int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                            if (h < 0) { ok = 0; break; }
                            if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                            pc = npc;
                            continue;
                        }
                        if (!rr) { ok = 0; break; }
                        if (strcmp(c.sig.ret, "void")) f.st[f.sp++] = crv;
                        break;
                    }
                    /* T does not declare the method, so `constrained. T callvirt
                     * object::ToString()` is the BOXING case: the value must be copied into a
                     * box and the inherited method called on it. Replace the receiver slot with
                     * that box and let the normal callvirt path run -- its intrinsic dispatch
                     * for Object::ToString then sees a box whose type is T, which is exactly
                     * what the CLR prints. */
                    if (crow || cprim) {
                        int npb = (int)c.sig.nparams;
                        if (f.sp < npb + 1) { fail(vm, "constrained. box: stack underflow"); ok = 0; break; }
                        wet_ilv recv = f.st[f.sp - npb - 1];
                        wet_ilv inner = recv;
                        if (recv.kind == ILV_ADDR) {
                            wet_ilv *cellp = cell_of(&recv);
                            if (!cellp) {
                                fail(vm, "constrained. box: the receiver is a managed pointer to "
                                         "storage this interpreter does not model");
                                ok = 0;
                                break;
                            }
                            inner = *cellp;
                        }
                        wobj *box = obj_new(vm, rt, WOBJ_BOX, crow, 1, (uint8_t)inner.kind);
                        if (box && cprim) box->pri = (uint8_t)cprim;   /* a primitive: no TypeDef row */
                        if (box && crow_img >= 0) box->img = (uint8_t)crow_img;
                        if (!box) { fail(vm, "out of memory"); ok = 0; break; }
                        box->v[0] = copy_val(vm, rt, inner);
                        f.st[f.sp - npb - 1] = ref_of(box);
                    }
                    /* A reference type: the prefix is a no-op EXCEPT that the receiver is a
                     * managed pointer to the reference (`ldarga.s 0` before `constrained.`), and
                     * the callee wants the object itself. Without this deref the callvirt saw
                     * ILV_ADDR, obj_of returned NULL, and `Show<string>("abcd")` reported a
                     * NullReferenceException on a string that was never null. */
                    else {
                        int npd = (int)c.sig.nparams;
                        if (f.sp >= npd + 1) {
                            wet_ilv *recvd = &f.st[f.sp - npd - 1];
                            if (recvd->kind == ILV_ADDR) {
                                wet_ilv *cellp = cell_of(recvd);
                                if (!cellp) {
                                    fail(vm, "constrained. on a reference type: the receiver is a "
                                             "managed pointer to storage this interpreter does not model");
                                    ok = 0;
                                    break;
                                }
                                *recvd = *cellp;
                            }
                        }
                    }
                    /* fall through to the ordinary callvirt */
                }
                if (c.intrin == 1) { f.sp -= (int)c.sig.nparams + 1; break; }   /* Object::.ctor() */
                int np = (int)c.sig.nparams;
                if (np + 1 > 16) { fail(vm, "callvirt with more than 16 arguments"); ok = 0; break; }
                if (f.sp < np + 1) {
                    char mm[192];
                    snprintf(mm, sizeof mm,
                             "callvirt '%s' needs %d argument(s) plus a receiver but the stack holds "
                             "%d slot(s)", c.name, np, f.sp);
                    fail(vm, mm);
                    ok = 0;
                    break;
                }
                wet_ilv self = f.st[f.sp - np - 1];
                wobj *o = obj_of(&self);
                if (!o) {
                    if (getenv("WET_TRACE"))
                        fprintf(stderr, "[callvirt] null receiver for '%s' np=%d kind=%d i=%lld off=%u\n",
                                c.name, np, (int)self.kind, (long long)self.i, (unsigned)pc);
                    /* a null receiver is a MANAGED exception, not a refusal: C# catches it */
                    int rz = raise_bcl(vm, rt, &f, "System.NullReferenceException", "",
                                       &pc, &esc);
                    if (rz < 0) { ok = 0; break; }
                    if (rz == 0) { ok = 3; break; }
                    continue;
                }
                /* A comparer this runtime provides: Compare(x, y) is the ordinal comparison, and
                 * nothing else is claimed for it. */
                if (o->kind == WOBJ_CMP && o->ek == 1 && !o->pri) {
                    /* Comparer<T>.Default's singleton: identity (what mscorlib compares) is exact,
                     * the order is not, so the refusal belongs here, on the call that would need
                     * one, and it names the type the getter was asked about. */
                    uint32_t erow = 0;
                    if (np == 2 && !strcmp(c.name, "Compare") && comparer_enum_row(vm, o, &erow)) {
                        /* An enum's IComparable<T>.CompareTo compares the underlying values, and
                         * that is what GenericComparer<T> does with it -- so for an enum the order
                         * IS exact, and the comparer can answer instead of refusing. */
                        /* The arguments are the enum values: boxed when they came through
                         * `Compare(object,object)`-shaped code, bare cells when the caller passed
                         * the value type directly. Both are the same number. */
                        int64_t a1 = 0, a2 = 0;
                        {
                            const wet_ilv *xs[2] = { &f.st[f.sp - 2], &f.st[f.sp - 1] };
                            int64_t *outs[2] = { &a1, &a2 };
                            for (int ai2 = 0; ai2 < 2; ai2++) {
                                wobj *bo2 = obj_of(xs[ai2]);
                                if (bo2 && bo2->kind == WOBJ_BOX) *outs[ai2] = as_i(&bo2->v[0]);
                                else if (!bo2 && (xs[ai2]->kind == ILV_I4 || xs[ai2]->kind == ILV_I8))
                                    *outs[ai2] = as_i(xs[ai2]);
                                else {
                                    fail(vm, "Comparer<Enum>.Compare got an argument that is "
                                             "neither a boxed enum nor an integer value");
                                    ok = 0;
                                }
                            }
                            if (!ok) break;
                        }
                        f.sp -= np + 1;
                        push_i4(&f, a1 < a2 ? -1 : a1 > a2 ? 1 : 0);
                        break;
                    }
                    /* Comparer<T>.Default where T is a LOCAL type: mscorlib builds a
                     * GenericComparer through reflection, and what that comparer does is call
                     * IComparable<T>.CompareTo on the first value. The type's own CompareTo is IL
                     * this interpreter can run, so the answer is exact -- no reflection, no
                     * culture, and no guess about "some other order". */
                    {
                        uint32_t etok = (uint32_t)o->v[0].i;
                        if ((etok >> 24) == 0x02u) {
                            uint32_t erow = etok & 0x00FFFFFFu;
                            int eimg = (int)o->img;
                            char ewhy[200];
                            uint32_t crow = 0;
                            int cim2 = eimg;
                            if (find_method_in_image_by_name(vm, eimg, erow, "CompareTo", 1, &crow,
                                                             &cim2, ewhy, sizeof ewhy)) {
                                wet_ilv cargv[3], hold[2];
                                for (int k = 0; k < 2; k++) {
                                    wet_ilv src = f.st[f.sp - np + k];
                                    wobj *so2 = obj_of(&src);
                                    /* `this` is a MANAGED POINTER to a cell that holds the
                                     * reference (the same shape newobj passes), while a by-value
                                     * struct parameter is the reference itself. Passing the
                                     * address of the field slots made CompareTo read the address
                                     * as the number: 2006539408c. */
                                    if (k == 0 && so2 && so2->kind == WOBJ_VAL) {
                                        hold[k] = ref_of(so2);
                                        cargv[k] = addr_of(&hold[k]);
                                    } else cargv[k] = src;
                                }
                                wet_ilv crv;
                                memset(&crv, 0, sizeof crv);
                                f.sp -= np + 1;
                                int cr = run_in_image(vm, cim2, crow, cargv, 2, &crv);
                                if (cr == 2) {
                                    uint32_t npc = pc;
                                    int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                                    if (h < 0) { ok = 0; break; }
                                    if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                                    pc = npc;
                                    continue;
                                }
                                if (!cr) { ok = 0; break; }
                                f.st[f.sp++] = crv;
                                break;
                            }
                        }
                    }
                    char tn[2 * WET_NET_NAME_MAX], dm[640];
                    tn[0] = 0;
                    {
                        int save = vm->cur, cimg = o->img;
                        if (cimg >= 0 && cimg < vm->nimg && cimg != save) {
                            vm->img[save].rt = vm->rt;
                            if (img_switch(vm, cimg)) {
                                wet_rt *rt3 = rt_get(vm);
                                if (rt3) type_token_name(rt3, (uint32_t)o->v[0].i, tn, sizeof tn);
                                vm->img[cimg].rt = vm->rt;
                                img_switch(vm, save);
                            }
                        } else {
                            type_token_name(rt, (uint32_t)o->v[0].i, tn, sizeof tn);
                        }
                    }
                    if (!strcmp(tn, "System.String"))
                        snprintf(dm, sizeof dm,
                                 "Comparer<string>.Default.%.60s compares with String.CompareTo, "
                                 "which asks Thread.CurrentThread.CurrentCulture -- a culture this "
                                 "runtime does not have, so the comparer refuses instead of comparing "
                                 "in some other order. Pass StringComparer.Ordinal, whose contract is "
                                 "exact and culture-free",
                                 c.name ? c.name : "Compare");
                    else
                        snprintf(dm, sizeof dm,
                                 "Comparer<T>.Default for '%s' (token 0x%08X): its %.60s is "
                                 "mscorlib's reflection-built GenericComparer, which calls "
                                 "IComparable<T>.CompareTo on the value -- not modelled here, so the "
                                 "call refuses rather than order by something else",
                                 tn[0] ? tn : "the element type",
                                 (unsigned)(uint32_t)o->v[0].i, c.name ? c.name : "Compare");
                    fail(vm, dm);
                    ok = 0;
                    break;
                }
                if (o->kind == WOBJ_CMP && o->pri) {
                    /* A primitive comparer: the order is int.CompareTo's, which returns the SIGN. */
                    if (np == 2 && strstr(c.name, "Compare")) {
                        /* Inside generic IL a `T` is the value itself (ILV_I4/ILV_I8), not a box;
                         * through an interface it arrives boxed. Both are the same number. */
                        wet_ilv *ax = &f.st[f.sp - 2], *ay = &f.st[f.sp - 1];
                        int64_t vx = 0, vy = 0;
                        int okc = 1;
                        if (ax->kind == ILV_I4 || ax->kind == ILV_I8) vx = ax->i;
                        else {
                            wobj *bx = obj_of(ax);
                            if (bx && bx->kind == WOBJ_BOX && bx->pri == o->pri) vx = bx->v[0].i;
                            else okc = 0;
                        }
                        if (ay->kind == ILV_I4 || ay->kind == ILV_I8) vy = ay->i;
                        else {
                            wobj *by = obj_of(ay);
                            if (by && by->kind == WOBJ_BOX && by->pri == o->pri) vy = by->v[0].i;
                            else okc = 0;
                        }
                        if (!okc) {
                            fail(vm, "the primitive comparer was given a value that is not a boxed "
                                     "primitive of its element type");
                            ok = 0;
                            break;
                        }
                        f.sp -= np + 1;
                        push_i4(&f, vx < vy ? -1 : (vx > vy ? 1 : 0));
                        break;   /* break, not continue: `continue` skips `pc = next` and the
                                  * call is executed a second time with its arguments already
                                  * popped -- which is exactly what "too few arguments" reported */
                    }
                    fail(vm, "the primitive comparer has no body for anything but Compare(x, y)");
                    ok = 0;
                    break;
                }
                if (o->kind == WOBJ_CMP) {
                    /* Ordinal equality is the same comparison read for its answer, and it is exact
                     * (equal code units, equal length), so it is answered rather than refused. */
                    if (np == 2 && strstr(c.name, "Equals")) {
                        wet_ilv eargs[2] = { f.st[f.sp - 2], f.st[f.sp - 1] };
                        wet_ilv eout;
                        memset(&eout, 0, sizeof eout);
                        if (!ordinal_diff(vm, eargs, 2, &eout)) { ok = 0; break; }
                        f.sp -= np + 1;
                        push_i4(&f, eout.i == 0 ? 1 : 0);
                        break;
                    }
                    if (np == 2 && strstr(c.name, "Compare")) {
                        int rz2;
                        wet_ilv cargs[2] = { f.st[f.sp - 2], f.st[f.sp - 1] };
                        wet_ilv cout;
                        memset(&cout, 0, sizeof cout);
                        if (!ordinal_diff(vm, cargs, 2, &cout)) { ok = 0; break; }
                        rz2 = (int)cout.i;
                        f.sp -= np + 1;
                        push_i4(&f, rz2);
                        break;   /* same rule: the switch's break advances pc */
                    }
                    char cmsg[256];
                    snprintf(cmsg, sizeof cmsg,
                             "the runtime ordinal comparer has no body for '%.80s': only Compare(x, y) "
                             "is implemented, so a call to anything else refuses instead of guessing",
                             c.name ? c.name : "?");
                    fail(vm, cmsg);
                    ok = 0;
                    break;
                }
                /* Invoke on a delegate: the callee is the method the delegate carries, and the
                 * `this` it expects is the delegate's target -- nothing for a static method. */
                if (o->kind == WOBJ_DELEGATE && o->ek == 1 && o->n >= 2) {
                    /* a delegate over an intrinsic: no IL, no `this`, just the table entry */
                    wet_ilv iargv[17];
                    for (int i = 0; i < np; i++) iargv[i] = f.st[f.sp - np + i];
                    f.sp -= np + 1;
                    wet_ilv irv;
                    memset(&irv, 0, sizeof irv);
                    int ir = g_intrin[o->n - 2].fn(vm, rt, iargv, np, &irv);
                    if (ir != 1) { ok = 0; break; }
                    if (strcmp(c.sig.ret, "void")) f.st[f.sp++] = irv;
                    break;
                }
                if (dl_is_list(o)) {
                    /* An event's invocation list: every delegate in order, the LAST one's value is
                     * the result, and null-only lists are never created (Combine drops them). */
                    wet_ilv lrv;
                    memset(&lrv, 0, sizeof lrv);
                    int dead = 0;
                    for (int li = 0; li < o->n && !dead; li++) {
                        wobj *d = obj_of(&o->v[li]);
                        if (!d || d->kind != WOBJ_DELEGATE) {
                            fail(vm, "a multicast delegate holds something that is not a delegate");
                            ok = 0;
                            dead = 1;
                            break;
                        }
                        wet_ilv dargv[17];
                        int dn = 0;
                        if (obj_of(&d->v[0])) dargv[dn++] = d->v[0];
                        for (int i = 0; i < np; i++) dargv[dn + i] = f.st[f.sp - np + i];
                        dn += np;
                        int pushed = gen_push(vm, c.mv, c.mimg, c.nmv);
                        int rr = run_in_image(vm, (int)d->img, (uint32_t)d->n, dargv, dn, &lrv);
                        if (pushed) gen_pop(vm);
                        if (rr == 2) {
                            f.sp -= np + 1;
                            uint32_t npc = pc;
                            int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                            if (h < 0) { ok = 0; dead = 1; break; }
                            if (h == 0) { esc = vm->exc_value; ok = 3; dead = 1; break; }
                            pc = npc;
                            continue;
                        }
                        if (!rr) { ok = 0; dead = 1; break; }
                    }
                    if (!ok) break;
                    f.sp -= np + 1;
                    if (strcmp(c.sig.ret, "void")) f.st[f.sp++] = lrv;
                    break;
                }
                if (o->kind == WOBJ_DELEGATE) {
                    wet_ilv dargv[17];
                    int dn = 0;
                    /* A delegate over a VIRTUAL method calls the override for its target, not the
                     * row it was built from -- see delegate_virtual_row. */
                    int vimg = (int)o->img;
                    /* ek 2 says `ldftn` built this delegate: the token named the slot, so the
                     * override is the wrong answer and no walk happens. */
                    uint32_t dro = (uint32_t)o->n;
                    uint32_t vrow = (o->ek == 2)
                                  ? dro
                                  : delegate_virtual_row(vm, o->img, dro, obj_of(&o->v[0]), &vimg);
                    if (obj_of(&o->v[0])) dargv[dn++] = o->v[0];   /* instance: target is `this` */
                    for (int i = 0; i < np; i++) dargv[dn + i] = f.st[f.sp - np + i];
                    dn += np;
                    f.sp -= np + 1;
                    wet_ilv drv;
                    memset(&drv, 0, sizeof drv);
                    int pushed = gen_push(vm, c.mv, c.mimg, c.nmv);
                    int rr = run_in_image(vm, vimg, vrow, dargv, dn, &drv);
                    if (pushed) gen_pop(vm);
                    if (rr == 2) {
                        uint32_t npc = pc;
                        int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                        if (h < 0) { ok = 0; break; }
                        if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                        pc = npc;
                        continue;
                    }
                    if (!rr) { ok = 0; break; }
                    if (strcmp(c.sig.ret, "void")) f.st[f.sp++] = drv;
                    break;
                }
                /* An intrinsic keyed `System.Object` is the object-wide family -- ToString,
                 * GetHashCode, Equals -- and those are VIRTUAL: the CLR reaches the override on
                 * the receiver's own type. Taking the intrinsic first printed
                 * "System.Text.StringBuilder" where StringBuilder's own ToString was meant. The
                 * The intrinsic still answers for everything else, and the test is "does this type
                 * DECLARE its own method with a body": a BOX (a boxed int's ToString really is
                 * native -- Number.FormatInt32) and a type with no override both keep it. */
                uint32_t ownrow = 0;
                if (c.intrin >= 2 && !strcmp(g_intrin[c.intrin - 2].type, "System.Object") &&
                    o && o->type_row &&
                    own_method_in_image(vm, o->img, o->type_row, c.name, (int)c.sig.nparams,
                                        &ownrow)) {
                    if (getenv("WET_TRACE"))
                        fprintf(stderr, "[callvirt] %s is virtual: dispatch to the runtime type\n",
                                c.name);
                    c.intrin = 0;
                }
                if (c.intrin >= 2) {                        /* a native method on any receiver */
                    wet_ilv argv[17];
                    for (int i = 0; i < np + 1; i++) argv[i] = f.st[f.sp - np - 1 + i];
                    f.sp -= np + 1;
                    wet_ilv rv;
                    memset(&rv, 0, sizeof rv);
                    set_cparams(vm, &c.sig);
                    int ir = g_intrin[c.intrin - 2].fn(vm, rt, argv, np + 1, &rv);
                    if (ir != 1 && ir != 2) { ok = 0; break; }   /* 0 = refused */
                    if (ir == 2) {                       /* the intrinsic raised */
                        uint32_t npc = pc;
                        int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                        if (h < 0) { ok = 0; break; }
                        if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                        pc = npc;
                        continue;
                    }
                    if (strcmp(c.sig.ret, "void")) f.st[f.sp++] = rv;
                    break;
                }
                /* A boxed primitive answers as its VALUE. The CLR resolves `object o = 5;
                 * o.GetHashCode()` virtually to Int32::GetHashCode -> `return m_value`, and
                 * `o.Equals(other)` to Int32::Equals -> `obj is int && m_value == (int)obj`. A box
                 * made by `box int32` or by a constrained call has no TypeDef row (the token was a
                 * primitive), so before this it fell to the STRING branch below and answered with
                 * String's FNV hash over the box's own slots -- a wrong number, not a refusal. */
                /* An ENUM box answers the same way, and for the same reason: the CLR's
                 * `Enum` compares and hashes the underlying value (`Color.Green == (Color)5`
                 * is true, `Green.GetHashCode()` is 5), and its Equals is Object's, which is a
                 * native call this runtime does not have. Two boxes of the SAME enum type are
                 * equal exactly when their values are; a box of another type is not equal. */
                if (o->kind == WOBJ_BOX && !o->pri && o->type_row &&
                    enum_is_row_in(vm, (int)o->img, o->type_row)) {
                    if (np == 0 && !strcmp(c.name, "GetHashCode")) {
                        f.sp -= np + 1;
                        push_i4(&f, (int32_t)as_i(&o->v[0]));
                        break;
                    }
                    if (np == 1 && !strcmp(c.name, "Equals")) {
                        wet_ilv other = f.st[f.sp - 1];
                        wobj *bo = obj_of(&other);
                        int eq = 0;
                        if (bo && bo->kind == WOBJ_BOX && bo->type_row == o->type_row &&
                            bo->img == o->img)
                            eq = (as_i(&o->v[0]) == as_i(&bo->v[0])) ? 1 : 0;
                        f.sp -= np + 1;
                        push_i4(&f, eq);
                        break;
                    }
                    if (np == 1 && !strcmp(c.name, "CompareTo")) {
                        wet_ilv other = f.st[f.sp - 1];
                        wobj *bo = obj_of(&other);
                        int64_t y = 0;
                        if (bo && bo->kind == WOBJ_BOX && bo->type_row == o->type_row &&
                            bo->img == o->img)
                            y = as_i(&bo->v[0]);
                        else if (!bo && (other.kind == ILV_I4 || other.kind == ILV_I8 ||
                                         other.kind == ILV_R8))
                            /* `IComparable<T>.CompareTo(T other)` takes the VALUE: after
                             * `constrained. !0` the argument is the enum's scalar, not a box. */
                            y = as_i(&other);
                        else {
                            fail(vm, "Enum.CompareTo with an argument that is not the same enum type");
                            ok = 0;
                            break;
                        }
                        int64_t x = as_i(&o->v[0]);
                        f.sp -= np + 1;
                        push_i4(&f, x < y ? -1 : x > y ? 1 : 0);
                        break;
                    }
                }
                if (o->kind == WOBJ_BOX && o->pri && !o->type_row) {
                    if (np == 0 && !strcmp(c.name, "GetHashCode")) {
                        int32_t h = 0;
                        if (!prim_hash(o->pri, &o->v[0], &h)) {
                            fail(vm, "a boxed primitive has no GetHashCode here");
                            ok = 0;
                            break;
                        }
                        f.sp -= np + 1;
                        push_i4(&f, h);
                        break;
                    }
                    if (np == 1 && !strcmp(c.name, "Equals")) {
                        wet_ilv other = f.st[f.sp - 1];
                        wobj *bo = obj_of(&other);
                        int eq = 0;
                        if (bo && bo->kind == WOBJ_BOX && bo->pri == o->pri && !bo->type_row)
                            eq = prim_equal(o->pri, &o->v[0], &bo->v[0]);
                        else if (!bo && (other.kind == ILV_I4 || other.kind == ILV_I8 ||
                                         other.kind == ILV_R8))
                            /* `constrained. !0 callvirt object::Equals(object)` inside a generic
                             * method: the receiver is boxed by the constraint, the ARGUMENT is not
                             * -- it arrives as the scalar itself. Accepting only a box made
                             * `EqualityComparer<int>.Default.Equals(5,5)` answer False. */
                            eq = prim_equal(o->pri, &o->v[0], &other);
                        f.sp -= np + 1;
                        push_i4(&f, eq ? 1 : 0);
                        break;
                    }
                    /* `static int CMP<T>(T a, T b) where T : IComparable<T>` is
                     * `constrained. !!T callvirt IComparable<T>::CompareTo`: the interface method
                     * has no IL, so the answer is the primitive's own CompareTo, exactly as the
                     * boxed Equals above is the primitive's own Equals. */
                    if (np == 1 && !strcmp(c.name, "CompareTo")) {
                        wet_ilv other = f.st[f.sp - 1];
                        wobj *bo = obj_of(&other);
                        int32_t r = 0;
                        /* `IComparable<T>.CompareTo(T other)` takes the VALUE, not an object: the
                         * argument arrives as the scalar itself, and only a call through
                         * `IComparable.CompareTo(object)` boxes it. */
                        const wet_ilv *ov = NULL;
                        if (bo && bo->kind == WOBJ_BOX && bo->pri == o->pri && !bo->type_row)
                            ov = &bo->v[0];
                        else if (!bo && (other.kind == ILV_I4 || other.kind == ILV_I8 ||
                                         other.kind == ILV_R8))
                            ov = &other;
                        if (!ov || !prim_cmp(o->pri, &o->v[0], ov, &r)) {
                            fail(vm, "CompareTo on a boxed primitive was given a value that is not "
                                     "the same primitive");
                            ok = 0;
                            break;
                        }
                        f.sp -= np + 1;
                        push_i4(&f, r);
                        break;
                    }
                }
                /* An array here has no type row -- its element kind is all it records -- and the
                 * collection interfaces the CLR gives a single-dimension array are answered from
                 * that length, exactly as SZArrayHelper does: Count is the length, the indexer is
                 * the slot, CopyTo copies slots, IsReadOnly is true. */
                if (o->kind == WOBJ_ARR) {
                    int an = (int)c.sig.nparams;
                    if (an == 0 && (!strcmp(c.name, "get_Count") || !strcmp(c.name, "get_Length"))) {
                        push_i4(&f, o->n);
                        break;
                    }
                    if (an == 0 && !strcmp(c.name, "get_IsReadOnly")) {
                        push_i4(&f, 1);
                        break;
                    }
                    if (an == 1 && !strcmp(c.name, "get_Item")) {
                        wet_ilv ix = f.st[f.sp - 1];
                        f.sp--;
                        int64_t k2 = as_i(&ix);
                        if (k2 < 0 || k2 >= o->n) {
                            fail(vm, "an array index outside its bounds");
                            ok = 0;
                            break;
                        }
                        f.st[f.sp++] = o->v[k2];
                        break;
                    }
                    if ((an == 1 || an == 2) && !strcmp(c.name, "GetValue")) {
                        /* Array.GetValue is InternalCall and takes the slot as an OBJECT: a
                         * value-type element is boxed on the way out, exactly as stelem boxes it on
                         * the way in. Without this the call fell past every array case into the
                         * String fallback, which then reported "callvirt on a string" for a call
                         * whose receiver was an array -- collections2.cs and everyday.cs. */
                        wet_ilv idxs[2];
                        for (int i2 = 0; i2 < an; i2++) idxs[i2] = f.st[f.sp - an + i2];
                        f.sp -= an;
                        int64_t k2 = (an == 1) ? as_i(&idxs[0]) : mdarr_index(vm, o, idxs, an);
                        if (k2 < 0 || k2 >= o->n) {
                            fail(vm, "an array index outside its bounds");
                            ok = 0;
                            break;
                        }
                        wet_ilv gv = o->v[k2];
                        if (o->ek == ILV_REF && gv.kind != ILV_REF) {
                            uint8_t pt = (gv.kind == ILV_I4) ? 0x08 : (gv.kind == ILV_I8) ? 0x0A
                                       : (gv.kind == ILV_R8) ? 0x0D : 0;
                            if (pt) {
                                wobj *bx2 = obj_new(vm, rt, WOBJ_BOX, 0, 1, (uint8_t)gv.kind);
                                if (!bx2) { fail(vm, "out of memory"); ok = 0; break; }
                                bx2->v[0] = gv;
                                bx2->pri = (uint8_t)pri_of_elem(pt);
                                gv = ref_of(bx2);
                            }
                        }
                        f.st[f.sp++] = gv;
                        break;
                    }
                    if ((an == 2 || an == 3) && !strcmp(c.name, "SetValue")) {
                        wet_ilv val = f.st[f.sp - 1];
                        int ni2 = an - 1;
                        wet_ilv idxs[2];
                        for (int i2 = 0; i2 < ni2; i2++) idxs[i2] = f.st[f.sp - 1 - ni2 + i2];
                        f.sp -= an;
                        int64_t k2 = (ni2 == 1) ? as_i(&idxs[0]) : mdarr_index(vm, o, idxs, ni2);
                        if (k2 < 0 || k2 >= o->n) {
                            fail(vm, "an array index outside its bounds");
                            ok = 0;
                            break;
                        }
                        o->v[k2] = val;
                        break;
                    }
                    if (an == 2 && !strcmp(c.name, "CopyTo")) {
                        wet_ilv dstv = f.st[f.sp - 2], offv = f.st[f.sp - 1];
                        f.sp -= 2;
                        wobj *dst = obj_of(&dstv);
                        int64_t off = as_i(&offv);
                        if (!dst || dst->kind != WOBJ_ARR || off < 0 || off + o->n > dst->n) {
                            fail(vm, "CopyTo whose destination is not an array with room");
                            ok = 0;
                            break;
                        }
                        for (int i = 0; i < o->n; i++) dst->v[off + i] = o->v[i];
                        break;
                    }
                }
                if (o->kind == WOBJ_STR || !o->type_row) {
                    /* A string's runtime type is String, so its overrides are what `callvirt` on a
                     * String virtual reaches -- `a.GetHashCode()` compiles to
                     * `callvirt object::GetHashCode()` and lands here.
                     *
                     * The kind matters as much as the type row: a string that arrived through a
                     * typed parameter can carry `type_row` (its declared type) while still being a
                     * string, and testing only the row sent those calls to dispatch, which found
                     * String::get_Length -- a native property with no IL body -- and refused a
                     * call the intrinsic table answers exactly. */
                    int sid = intrin_find("System.String", c.name, (int)c.sig.nparams);
                    if (!sid) {
                        {
                            /* The message used to say "String::%s" no matter what the callee was,
                             * and the failing call was `Iterator`1::Select` -- a name that is not
                             * String's is a wrong name, which is a forbidden failure even inside an
                             * error message. The REAL declaring type is named here; String remains
                             * the fallback only for a caller whose owner row is unknown. */
                            char why2[320];
                            char own2[256];
                            own2[0] = 0;
                            if (c.owner) {
                                const uint8_t *ob = (c.img == (int)vm->cur) ? vm->buf
                                                   : (c.img >= 0 && c.img < vm->nimg) ? vm->img[c.img].buf : NULL;
                                size_t ol = (c.img == (int)vm->cur) ? vm->len
                                          : (c.img >= 0 && c.img < vm->nimg) ? vm->img[c.img].len : 0;
                                if (ob) wet_netmeta_token_name(ob, ol, (0x02u << 24) | c.owner,
                                                              own2, sizeof own2);
                            }
                            if (getenv("WET_TRACE"))
                                fprintf(stderr, "[where] method_row=%u method_img=%d cur=%d pc=%u "
                                        "np=%u recv_kind=%d recv_i=%lld\n", (unsigned)vm->mrow,
                                        (int)vm->mimg, (int)vm->cur, (unsigned)pc, (unsigned)np,
                                        (int)self.kind, (long long)self.i);
                            snprintf(why2, sizeof why2,
                                     "callvirt on a string: no intrinsic covers %s::%s/%u",
                                     own2[0] ? own2 : "System.String", c.name,
                                     (unsigned)c.sig.nparams);
                            fail(vm, why2);
                        }
                        ok = 0;
                        break;
                    }
                    wet_ilv sargv[17];
                    for (int i = 0; i < np + 1; i++) sargv[i] = f.st[f.sp - np - 1 + i];
                    f.sp -= np + 1;
                    wet_ilv srv;
                    memset(&srv, 0, sizeof srv);
                    set_cparams(vm, &c.sig);
                    int irs = g_intrin[sid - 2].fn(vm, rt, sargv, np + 1, &srv);
                    if (irs != 1 && irs != 2) { ok = 0; break; }   /* 0 = refused */
                    if (irs == 2) {                      /* the intrinsic raised */
                        uint32_t npc = pc;
                        int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                        if (h < 0) { ok = 0; break; }
                        if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                        pc = npc;
                        continue;
                    }
                    if (strcmp(c.sig.ret, "void")) f.st[f.sp++] = srv;
                    break;
                }
                /* An intrinsic IS this runtime's implementation of a type's method, so a
                 * virtual call whose receiver names a type with one runs the intrinsic instead
                 * of dispatching into IL. Without this `StringBuilder.ToString()` was dispatched
                 * to mscorlib's override, whose copy loops are pointers over a string layout this
                 * runtime does not share. */
                /* A type handle is a System.Type whatever its type_row names: the marker carries
                 * the token's row so `Name` can answer, but `GetEnumNames` is a member of Type and
                 * is looked up there. */
                if (o->ek == 0xFF) {
                    int sidt = intrin_find("System.Type", c.name, np);
                    if (sidt) {
                        wet_ilv targv[17];
                        for (int i = 0; i < np + 1; i++) targv[i] = f.st[f.sp - np - 1 + i];
                        f.sp -= np + 1;
                        wet_ilv trv;
                        memset(&trv, 0, sizeof trv);
                        set_cparams(vm, &c.sig);
                        int trs = g_intrin[sidt - 2].fn(vm, rt, targv, np + 1, &trv);
                        if (trs != 1 && trs != 2) { ok = 0; break; }
                        if (trs == 2) {
                            uint32_t npc = pc;
                            int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                            if (h < 0) { ok = 0; break; }
                            if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                            pc = npc;
                            continue;
                        }
                        if (strcmp(c.sig.ret, "void")) f.st[f.sp++] = trv;
                        break;
                    }
                }
                if (o->type_row) {
                    char fq3[2 * WET_NET_NAME_MAX + 2];
                    int save3 = vm->cur;
                    if ((int)o->img != save3) {
                        vm->img[save3].rt = vm->rt;
                        if (!img_switch(vm, (int)o->img)) { ok = 0; break; }
                    }
                    int named3 = wet_netmeta_token_name(vm->buf, vm->len, 0x02000000u | o->type_row,
                                                        fq3, sizeof fq3);
                    if ((int)o->img != save3) {
                        vm->img[o->img].rt = vm->rt;
                        img_switch(vm, save3);
                    }
                    int sid3 = named3 ? intrin_find(fq3, c.name, np) : 0;
                    if (!sid3 && named3) {
                        /* An intrinsic declared on a BASE type covers its derived instances --
                         * that is what "this runtime implements this method for this type" means.
                         * The name chain is read straight from the metadata (extends tokens), so
                         * it costs one walk and no image switch: `Enum.GetNames` calls
                         * RuntimeType.GetEnumNames, and RuntimeType declares no GetEnumNames
                         * because System.Type does. */
                        uint32_t base2 = 0;
                        int saveb = vm->cur;
                        if ((int)o->img != saveb) {
                            vm->img[saveb].rt = vm->rt;
                            if (!img_switch(vm, (int)o->img)) { ok = 0; break; }
                        }
                        uint32_t walk = o->type_row;
                        char bn[2 * WET_NET_NAME_MAX + 2];
                        for (int depth2 = 0; depth2 < 6 && walk; depth2++) {
                            uint32_t et = wet_netmeta_type_extends_token(vm->buf, vm->len, walk);
                            if (!et) break;
                            if (!wet_netmeta_token_name(vm->buf, vm->len, et, bn, sizeof bn)) break;
                            sid3 = intrin_find(bn, c.name, np);
                            if (sid3) break;
                            walk = ((et >> 24) == 0x02u) ? (et & 0x00FFFFFFu) : 0;
                        }
                        base2 = walk;
                        (void)base2;
                        if ((int)o->img != saveb) {
                            vm->img[o->img].rt = vm->rt;
                            img_switch(vm, saveb);
                        }
                    }
                    if (sid3) {
                        wet_ilv oargv[17];
                        for (int i = 0; i < np + 1; i++) oargv[i] = f.st[f.sp - np - 1 + i];
                        f.sp -= np + 1;
                        wet_ilv orv;
                        memset(&orv, 0, sizeof orv);
                        set_cparams(vm, &c.sig);
                        int ors = g_intrin[sid3 - 2].fn(vm, rt, oargv, np + 1, &orv);
                        if (ors != 1 && ors != 2) { ok = 0; break; }
                        if (ors == 2) {
                            uint32_t npc = pc;
                            int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                            if (h < 0) { ok = 0; break; }
                            if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                            pc = npc;
                            continue;
                        }
                        if (strcmp(c.sig.ret, "void")) f.st[f.sp++] = orv;
                        break;
                    }
                }
                uint32_t target = 0;
                int timg = o->img;
                if (!dispatch_in_image(vm, &c, o->type_row, o->img, &target, &timg)) { ok = 0; break; }
                wet_ilv argv[17];
                for (int i = 0; i < np + 1; i++) argv[i] = f.st[f.sp - np - 1 + i];
                f.sp -= np + 1;
                wet_ilv rv;
                memset(&rv, 0, sizeof rv);
                int pushed = gen_push(vm, c.mv, c.mimg, c.nmv);
                int tpushed = 0;
                if (c.nta > 0) tpushed = targ_push_owned(vm, c.ta, c.taimg, c.nta, c.owner, c.img);
                else {
                    /* `IW w = new W<int>(); w.Who()` -- the call site names an INTERFACE, so it
                     * carries no instantiation and `typeof(T)` inside the body had nothing to
                     * name. The receiver was built from a TypeSpec and remembers it. */
                    uint32_t ot[4];
                    int8_t oi[4];
                    int on = objgen_of(o, ot, oi);
                    if (on > 0) tpushed = targ_push_owned(vm, ot, oi, on, c.owner, c.img);
                }
                int rr = run_in_image(vm, timg, target, argv, np + 1, &rv);
                if (tpushed) targ_pop(vm);
                if (pushed) gen_pop(vm);
                if (rr == 2) {
                    uint32_t npc = pc;
                    int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                    if (h < 0) { ok = 0; break; }
                    if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                    pc = npc;
                    continue;
                }
                if (!rr) { ok = 0; break; }
                if (strcmp(c.sig.ret, "void")) f.st[f.sp++] = rv;
                break;
            }
            case 0x73: {                                                       /* newobj */
                call_t c;
                if (!resolve_call(vm, rt, in.token, &c)) { ok = 0; break; }
                if (c.arr) {
                    /* `new int[2,3]` -- one argument per dimension, allocates a zeroed array
                     * whose shape Rank/GetLength answer. A negative or absurd dimension is the
                     * CLR's OverflowException/OutOfMemoryException territory; refusing with the
                     * dimension named is better than a silent wrong shape. */
                    int rank = c.arr_rank ? c.arr_rank : 1;
                    if (f.sp < rank) { fail(vm, "new array with fewer arguments than dimensions"); ok = 0; break; }
                    int32_t dims[8];
                    int64_t total = 1;
                    for (int i = 0; i < rank; i++) {
                        dims[i] = (int32_t)as_i(&f.st[f.sp - rank + i]);
                        if (dims[i] < 0) { fail(vm, "new array with a negative dimension"); ok = 0; break; }
                        total *= dims[i];
                        if (total > 1000000) { fail(vm, "new array larger than 1000000 elements"); ok = 0; break; }
                    }
                    if (ok == 0) break;
                    wobj *a = obj_new_mdarr(vm, rt, c.arr_ek, c.arr_esz, rank, dims, total);
                    if (!a) { fail(vm, "out of memory"); ok = 0; break; }
                    f.sp -= rank;
                    f.st[f.sp++] = ref_of(a);
                    break;
                }
                /* A type's .cctor runs before its first INSTANCE is created, not only before its
                 * first static field access. test-anon-53 (Mono) proves it: Test's static
                 * constructor prints "5" before Main builds one, and this runtime printed only
                 * the instance's "9". Only a type of THIS image can be run here -- a constructor
                 * inherited from mscorlib names a row that means something else in this table. */
                if (c.owner && c.img == (int)vm->cur && c.owner <= (uint32_t)rt->ntypes) {
                    const wet_netmeta_type *ty = &rt->types[c.owner - 1];
                    if (!(ty->flags & 0x0080) && !(ty->flags & 0x0020) &&
                        !ensure_type_init(vm, rt, c.owner)) {
                        ok = 0;
                        break;
                    }
                }
                if (c.intrin) {
                    /* An intrinsic constructor is this runtime's implementation of the type, so
                     * newobj allocates the object the way it always would and hands the receiver
                     * plus the arguments to the intrinsic. Decimal's five-argument constructor
                     * has no IL at all in mscorlib -- it is InternalCall -- so without this the
                     * cctor that builds MaxValue and MinValue cannot run. */
                    if (c.intrin == 1) {
                        /* `new object()`: resolve_call marks exactly ONE external method as a
                         * body-less no-op -- Object::.ctor ("the ONE external method treated as a
                         * no-op here") -- so this branch is that constructor and nothing else. The
                         * allocation IS the whole operation: refusing it made every
                         * `static readonly object gate = new object();` -- the first line of most
                         * programs that lock -- unloadable. */
                        uint32_t orow = 0;
                        int oimg = (int)vm->cur;
                        char why9[160];
                        why9[0] = 0;
                        if (!type_row_of_name(vm, "System", "Object", &orow, &oimg, why9, sizeof why9))
                            orow = 0;
                        wobj *oo = obj_new(vm, rt, WOBJ_OBJ, orow, 0, 0);
                        if (!oo) { fail(vm, "out of memory"); ok = 0; break; }
                        oo->img = (uint8_t)(orow ? oimg : (int)vm->cur);
                        f.st[f.sp++] = ref_of(oo);
                        break;
                    }
                    int iown = (int)c.owner;
                    int iownimg = c.img;
                    if (!iown) {
                        uint32_t irow = 0;
                        int iimg2 = vm->cur;
                        if (!type_row_by_fullname(vm, g_intrin[c.intrin - 2].type, &irow, &iimg2)) {
                            fail(vm, "newobj of an intrinsic constructor whose type cannot be named");
                            ok = 0;
                            break;
                        }
                        iown = (int)irow;
                        iownimg = iimg2;
                    }
                    int inp = (int)c.sig.nparams;
                    if (inp + 1 > 16) { fail(vm, "newobj with more than 16 arguments"); ok = 0; break; }
                    if (f.sp < inp) { fail(vm, "newobj with too few arguments on the stack"); ok = 0; break; }
                    int idimg = iownimg;
                    wet_rt *itrt = rt;
                    if (idimg != vm->cur) {
                        wet_rt *r3 = rt_for(vm, idimg);
                        if (!r3) { fail(vm, "newobj: no metadata runtime for the image of this type"); ok = 0; break; }
                        itrt = r3;
                    }
                    int iisval = itrt->isval[iown] != 0;
                    int32_t inslots = base_slots(vm, itrt, idimg, (uint32_t)iown) + itrt->ninst[iown];
                    wobj *ino = obj_new(vm, itrt, iisval ? WOBJ_VAL : WOBJ_OBJ, (uint32_t)iown, inslots, 0);
                    if (!ino) { fail(vm, "out of memory"); ok = 0; break; }
                    ino->img = (uint8_t)idimg;
                    wet_ilv iargv[17];
                    wet_ilv iself = ref_of(ino);
                    iargv[0] = iisval ? addr_of(&iself) : ref_of(ino);
                    for (int i = 0; i < inp; i++) iargv[i + 1] = f.st[f.sp - inp + i];
                    f.sp -= inp;
                    wet_ilv irv;
                    memset(&irv, 0, sizeof irv);
                    int iors = g_intrin[c.intrin - 2].fn(vm, rt, iargv, inp + 1, &irv);
                    if (iors != 1 && iors != 2) { ok = 0; break; }
                    if (iors == 2) {
                        uint32_t npc = pc;
                        int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                        if (h < 0) { ok = 0; break; }
                        if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                        pc = npc;
                        continue;
                    }
                    /* An intrinsic ctor may answer with a DIFFERENT object: a string has no
                     * field layout to fill, so `new string(char[])` cannot mutate the blank
                     * object the newobj path made. The contract is "leave out alone unless you
                     * have a better object". */
                    f.st[f.sp++] = (irv.kind != ILV_VOID) ? irv
                                   : (iisval ? copy_val(vm, rt, ref_of(ino)) : ref_of(ino));
                    break;
                }
                /* `Func<int,int> f = Twice;` is ldnull/ldftn + newobj Func`2::.ctor(object,
                 * native int). The ctor is InternalCall in mscorlib, so the object it would
                 * build is exactly the pair on the stack. */
                if (!strcmp(c.name, ".ctor") && c.sig.nparams == 2 &&
                    (!c.owner || type_is_delegate(vm, c.owner, c.img))) {
                    uint32_t ftok = (uint32_t)f.st[f.sp - 1].i;
                    int nonvirt = (ftok & 0x80000000u) != 0;   /* ldftn: the token names a slot */
                    ftok &= 0x7FFFFFFFu;
                    uint32_t frow = 0;
                    int fimg = vm->cur;
                    if ((ftok >> 24) == 0x06u) frow = ftok & 0x00FFFFFFu;
                    else if ((ftok >> 24) == 0x0Au) {
                        /* A method group over a framework method (`names.Sort(a.CompareTo)`,
                         * `list.ForEach(Console.WriteLine)`) is a MemberRef into another image;
                         * the delegate only needs the row AND the image the row belongs to. */
                        call_t fc;
                        if (!resolve_call(vm, rt, ftok, &fc)) { ok = 0; break; }
                        if (fc.intrin >= 2 && !fc.row) {
                            /* The target is an intrinsic (`string.CompareOrdinal`,
                             * `Console.WriteLine`): it has an answer but no IL row, and the
                             * delegate can carry the table index as well as it carries a row. */
                            wobj *di = obj_new(vm, rt, WOBJ_DELEGATE, 0, (int32_t)fc.intrin, 0);
                            if (!di) { fail(vm, "out of memory"); ok = 0; break; }
                            di->v[0] = f.st[f.sp - 2];
                            di->img = (uint8_t)vm->cur;
                            di->ek = 1;                   /* ek: this delegate targets an intrinsic */
                            f.sp -= 2;
                            f.st[f.sp++] = ref_of(di);
                            break;
                        }
                        if (!fc.row) {
                            fail(vm, "newobj delegate: the MemberRef target does not resolve to a "
                                     "method with a body");
                            ok = 0;
                            break;
                        }
                        frow = fc.row;
                        fimg = fc.img;
                    } else {
                        fail(vm, "newobj delegate: the method handle is not a MethodDef or "
                                 "MemberRef token");
                        ok = 0;
                        break;
                    }
                    if (getenv("WET_TRACE"))
                        fprintf(stderr, "[newobj-delegate] frow=%u nonvirt=%d fimg=%d\n",
                                frow, nonvirt, fimg);
                    /* ek 2 marks a delegate whose slot `ldftn` already named. It cannot ride in
                     * `n`: obj_new clamps a negative length to zero, so a sign-bit flag in the
                     * row field is silently discarded (measured: the delegate arrived at Invoke
                     * with n=0 and the run refused with "method row not found"). */
                    wobj *d = obj_new(vm, rt, WOBJ_DELEGATE, 0, (int32_t)frow,
                                      (uint8_t)(nonvirt ? 2 : 0));
                    if (!d) { fail(vm, "out of memory"); ok = 0; break; }
                    d->v[0] = f.st[f.sp - 2];        /* target; null for a static method */
                    d->img = (uint8_t)fimg;
                    f.sp -= 2;
                    f.st[f.sp++] = ref_of(d);
                    break;
                }
                if (!c.owner) { fail(vm, "newobj on a type outside this assembly"); ok = 0; break; }
                int np = (int)c.sig.nparams;
                if (np + 1 > 16) { fail(vm, "newobj with more than 16 arguments"); ok = 0; break; }
                if (f.sp < np) { fail(vm, "newobj with too few arguments on the stack"); ok = 0; break; }
                /* An object whose type lives in ANOTHER image. Resolve_call DOES find the
                 * constructor there (find_in_image), and allocating in that image's type table
                 * works far enough for `new StringBuilder()` to run its ctor -- and then its own
                 * IL loops forever on get_Length, because the field layout this interpreter
                 * builds for a framework class is not the layout that class's IL expects. That
                 * was measured, not guessed, and a hang is worse than a refusal: the honest
                 * answer until the layout is understood is to refuse and say so. */
                /* A type in ANOTHER image. The object's slot count has to come from THAT
                 * image's field table, and its type row has to be that image's row, because
                 * the constructor this is about to run indexes its own fields -- stfld in
                 * mscorlib's IL means mscorlib's slot numbers. Allocating with this image's
                 * row instead is what made StringBuilder's constructor run and then loop:
                 * measured, and the reason this used to be refused outright. The refusal
                 * went once the slot numbering was taken from the right image; what is still
                 * missing is reading those fields back from THIS image's IL (ldfld with a
                 * FieldRef token), which refuses by name. */
                int dimg = vm->cur;
                wet_rt *trt = rt;
                if (c.img != vm->cur) {
                    wet_rt *r2 = rt_for(vm, c.img);
                    if (!r2) { fail(vm, "newobj: no metadata runtime for the image of this type"); ok = 0; break; }
                    trt = r2;
                    dimg = c.img;
                }
                int isval = trt->isval[c.owner] != 0;
                int32_t nslots = base_slots(vm, trt, dimg, c.owner) + trt->ninst[c.owner];
                /* A struct's constructor writes through `this`, which in CIL is the address of
                 * the destination (newobj on a value type is ldloca + call). A wobj of kind
                 * WOBJ_VAL is that destination here: its slots are the struct's fields. */
                wobj *o = obj_new(vm, trt, isval ? WOBJ_VAL : WOBJ_OBJ, c.owner, nslots, 0);
                if (!o) { fail(vm, "out of memory"); ok = 0; break; }
                o->img = (uint8_t)dimg;
                uint32_t ctor = c.row;
                int cimg = dimg;
                if (!ctor && !dispatch_method(vm, trt, &c, c.owner, &ctor, &cimg)) { ok = 0; break; }
                /* The instantiation this object was built from: `!0`/`!1` inside its methods. */
                if (c.nta > 0) o->gin = (int16_t)objgen_record(c.ta, c.taimg, c.nta);
                wet_ilv argv[17];
                wet_ilv self = ref_of(o);          /* lives until the ctor returns */
                argv[0] = isval ? addr_of(&self) : ref_of(o);
                for (int i = 0; i < np; i++) argv[i + 1] = f.st[f.sp - np + i];
                f.sp -= np;
                wet_ilv rv;
                memset(&rv, 0, sizeof rv);
                /* The constructor runs under the SAME bindings a call would carry: the arguments
                 * of `new Dictionary<int,string>()` are what `!0` means inside its own IL. */
                int npushed = gen_push(vm, c.mv, c.mimg, c.nmv);
                int tps = targ_push_owned(vm, c.ta, c.taimg, c.nta, c.owner, c.img);
                int rr = run_in_image(vm, cimg, ctor, argv, np + 1, &rv);
                if (tps) targ_pop(vm);
                if (npushed) gen_pop(vm);
                if (rr == 2) {
                    uint32_t npc = pc;
                    int h = eh_throw(vm, rt, &f, pc, vm->exc_value, &npc);
                    if (h < 0) { ok = 0; break; }
                    if (h == 0) { esc = vm->exc_value; ok = 3; break; }
                    pc = npc;
                    continue;
                }
                if (!rr) { ok = 0; break; }
                f.st[f.sp++] = isval ? copy_val(vm, rt, ref_of(o)) : ref_of(o);
                break;
            }
            case 0x72: {                                                       /* ldstr */
                uint16_t u16[1024];
                int n = wet_netmeta_us_string(vm->buf, vm->len, in.token & 0x00FFFFFFu, u16, 1024);
                if (n < 0) { fail(vm, "ldstr with an unreadable #US index"); ok = 0; break; }
                if (n == 1024) { fail(vm, "ldstr literal longer than the 1024-character buffer"); ok = 0; break; }
                /* String literals are interned: the CLR hands back the SAME object for the same
                 * text, so ReferenceEquals("x", "x") is true even across methods and across
                 * repeated executions of one ldstr. Allocating per execution made it false --
                 * measured as IdentityProbes.InternProbe = 0 against the CLR's 1. */
                wobj *s = intern_lookup(u16, n);
                if (!s) {
                    s = obj_new(vm, rt, WOBJ_STR, 0, n, 0);
                    if (!s) { fail(vm, "out of memory"); ok = 0; break; }
                    for (int i = 0; i < n; i++) {
                        s->v[i].kind = ILV_I4;
                        s->v[i].i = u16[i];
                        s->v[i].d = 0;
                    }
                    intern_add(s);
                }
                f.st[f.sp++] = ref_of(s);
                break;
            }
            case 0x7B: {                                                       /* ldfld */
                NEED(1);
                int fok = 1;
                uint32_t frow = field_row_of_token(vm, rt, in.token, &fok, NULL);
                if (!fok) { ok = 0; break; }
                int slot = field_slot(vm, rt, frow);
                if (slot < 0) { ok = 0; break; }
                wobj *o = NULL;
                wet_ilv *direct = NULL;
                if (!resolve_obj(vm, rt, &f.st[f.sp - 1], rt->fdecl[frow], &o, &direct)) {
                    fail(vm, "NullReferenceException (ldfld on a null reference)");
                    ok = 0; break;
                }
                if (direct) {
                    wet_ilv dv = copy_val(vm, rt, *direct);
                    if (dv.kind == ILV_VOID) dv.kind = (uint8_t)rt->fkind[frow];
                    f.st[f.sp - 1] = dv;
                    break;
                }
                o = unbox_val(o);
                if (slot >= o->n) {
                    char whyf[224];
                    snprintf(whyf, sizeof whyf,
                             "ldfld of field slot %d on an object of kind 0x%02X with %d slot(s): "
                             "it was made smaller than the field table of its type says",
                             slot, (unsigned)o->ek, o->n);
                    fail(vm, whyf);
                    ok = 0;
                    break;
                }
                {
                    /* A field that has never been written reads as a ZERO OF ITS DECLARED KIND,
                     * not as nothing. `int? b = null;` zeroes the local, the first `ldarg.0 /
                     * ldfld hasValue` materialises the struct with empty cells, and answering
                     * ILV_VOID pushed no value at all: the caller's stack lost one slot and the
                     * next three-argument Concat was refused for "too few arguments", two lines
                     * after the real mistake. The `direct` path above already did this. */
                    wet_ilv dv = copy_val(vm, rt, o->v[slot]);
                    if (dv.kind == ILV_VOID) dv.kind = (uint8_t)rt->fkind[frow];
                    f.st[f.sp - 1] = dv;
                }
                break;
            }
            case 0x7D: {                                                       /* stfld */
                NEED(2);
                int fok = 1;
                uint32_t frow = field_row_of_token(vm, rt, in.token, &fok, NULL);
                if (!fok) { ok = 0; break; }
                int slot = field_slot(vm, rt, frow);
                if (slot < 0) { ok = 0; break; }
                wet_ilv val = f.st[f.sp - 1];          /* value on top, object beneath it */
                wobj *o = NULL;
                wet_ilv *direct = NULL;
                if (!resolve_obj(vm, rt, &f.st[f.sp - 2], rt->fdecl[frow], &o, &direct)) {
                    if (getenv("WET_TRACE"))
                    {
                        wet_netmeta_method mm;
                        method_by_row(vm, row, &mm);
                        fprintf(stderr, "[stfld] in %s pc=%u sp=%d obj kind=%d i=%lld fdecl=%u\n",
                                mm.name, pc, f.sp, (int)f.st[f.sp - 2].kind,
                                (long long)f.st[f.sp - 2].i,
                                rt->fdecl[frow]);
                    }
                    fail(vm, "NullReferenceException (stfld on a null reference)");
                    ok = 0; break;
                }
                f.sp -= 2;
                if (direct) { *direct = copy_val(vm, rt, val); break; }
                o = unbox_val(o);
                if (slot >= o->n) { fail(vm, "stfld outside the object's field slots"); ok = 0; break; }
                o->v[slot] = copy_val(vm, rt, val);
                break;
            }
            case 0x7E: {                                                       /* ldsfld */
                {
                    int stok = 1;
                    uint64_t skey = 0;
                    int simg = (int)vm->cur;
                    uint32_t srow = field_row_any(vm, rt, in.token, &stok, &skey, &simg);
                    if (!stok) { ok = 0; break; }
                    int ssave = (int)vm->cur;
                    wet_rt *srt = rt;
                    if (simg != ssave) {
                        vm->img[ssave].rt = vm->rt;
                        if (!img_switch(vm, simg)) { fail(vm, "ldsfld: cannot switch to the field's image"); ok = 0; break; }
                        srt = rt_get(vm);
                        if (!srt) { vm->img[simg].rt = vm->rt; img_switch(vm, ssave); fail(vm, "ldsfld: the field's image has no metadata"); ok = 0; break; }
                    }
                    if (skey && !claim_static_inst(vm, srt, srow, skey)) {
                        if (simg != ssave) { vm->img[simg].rt = vm->rt; img_switch(vm, ssave); }
                        ok = 0;
                        break;
                    }
                    /* The declaring type's .cctor is what gives a framework static its value:
                     * `static readonly bool IsLittleEndian = true` is assigned there, and a
                     * .cctor that never ran reads as the type's zero -- the silent wrong value
                     * this repo forbids. */
                    if (!ensure_type_init(vm, srt, srt->fdecl[srow])) {
                        if (simg != ssave) { vm->img[simg].rt = vm->rt; img_switch(vm, ssave); }
                        ok = 0;
                        break;
                    }
                    wet_ilv swv;
                    memset(&swv, 0, sizeof swv);
                    if (wellknown_static(vm, srt, srow, &swv)) {
                        if (simg != ssave) { vm->img[simg].rt = vm->rt; img_switch(vm, ssave); }
                        f.st[f.sp++] = swv;
                        break;
                    }
                    wet_ilv *scell = static_slot_k(vm, srt, srow, skey);
                    /* A static pre-initialised in the module's data, not by IL. */
                    if (scell && scell->kind == ILV_VOID) {
                        wet_ilv rvv;
                        if (static_rva_value(vm, srt, srow, &rvv)) *scell = rvv;
                    }
                    if (!scell) {
                        if (simg != ssave) { vm->img[simg].rt = vm->rt; img_switch(vm, ssave); }
                        ok = 0;
                        break;
                    }
                    wet_ilv sv2 = copy_val(vm, srt, *scell);
                    if (sv2.kind == ILV_VOID) sv2.kind = (uint8_t)srt->fkind[srow];
                    if (trace_on())
                        fprintf(stderr, "[ldsfld] tok=0x%08X row=%u decl=%u kind=%d i=%lld d=%g\n", in.token,
                                srow, srt->fdecl[srow], (int)sv2.kind, (long long)sv2.i, sv2.d);
                    if (simg != ssave) { vm->img[simg].rt = vm->rt; img_switch(vm, ssave); }
                    f.st[f.sp++] = sv2;
                    break;
                }
            }
            case 0x80: {                                                       /* stsfld */
                int stok = 1;
                uint64_t skey = 0;
                {
                    uint32_t srow = field_row_of_token(vm, rt, in.token, &stok, &skey);
                    if (!stok) { ok = 0; break; }
                    if (skey && !claim_static_inst(vm, rt, srow, skey)) { ok = 0; break; }
                    in.token = 0x04000000u | srow;
                }
                NEED(1);
                wet_ilv *cell = static_slot_k(vm, rt, in.token & 0x00FFFFFFu, skey);
                if (!cell) { ok = 0; break; }
                *cell = copy_val(vm, rt, f.st[--f.sp]);
                break;
            }
            case 0x7C: {                                                       /* ldflda */
                uint64_t skey = 0;
                { int fok1 = 1; uint32_t frow1 = field_row_of_token(vm, rt, in.token, &fok1, &skey);
                  if (!fok1) { ok = 0; break; }
                  if (skey) claim_static_inst(vm, rt, frow1, skey);
                  if (frow1 != (in.token & 0x00FFFFFFu)) in.token = 0x04000000u | frow1; }
                NEED(1);
                int slot = field_slot(vm, rt, in.token & 0x00FFFFFFu);
                if (slot < 0) { ok = 0; break; }
                wobj *o = NULL;
                wet_ilv *direct = NULL;
                if (!resolve_obj(vm, rt, &f.st[f.sp - 1], rt->fdecl[in.token & 0x00FFFFFFu], &o, &direct)) {
                    fail(vm, "NullReferenceException (ldflda on a null reference)");
                    ok = 0; break;
                }
                if (direct) { fail(vm, "ldflda through an address that is already the field"); ok = 0; break; }
                o = unbox_val(o);
                if (slot >= o->n) { fail(vm, "ldflda outside the object's field slots"); ok = 0; break; }
                f.st[f.sp - 1] = addr_of(&o->v[slot]);
                break;
            }
            case 0x7F: {                                                       /* ldsflda */
                int stok = 1;
                uint64_t skey = 0;
                {
                    uint32_t srow = field_row_of_token(vm, rt, in.token, &stok, &skey);
                    if (!stok) { ok = 0; break; }
                    if (skey && !claim_static_inst(vm, rt, srow, skey)) { ok = 0; break; }
                    in.token = 0x04000000u | srow;
                }
                wet_ilv *cell = static_slot_k(vm, rt, in.token & 0x00FFFFFFu, skey);
                if (!cell) { ok = 0; break; }
                f.st[f.sp++] = addr_of(cell);
                break;
            }
            case 0x8F: {                                                       /* ldelema */
                NEED(2);
                int64_t idx = as_i(&f.st[--f.sp]);
                wobj *arr = obj_of(&f.st[--f.sp]);
                if (!arr || arr->kind != WOBJ_ARR) {
                    /* a null array is NullReferenceException in the CLR, catchable */
                    int rz = raise_bcl(vm, rt, &f, "System.NullReferenceException", "",
                                       &pc, &esc);
                    if (rz < 0) { ok = 0; break; }
                    if (rz == 0) { ok = 3; break; }
                    continue;
                }
                if (idx < 0 || idx >= arr->n) {
                    int rr = raise_bcl(vm, rt, &f, "System.IndexOutOfRangeException",
                                       "Index was outside the bounds of the array.", &pc, &esc);
                    if (rr < 0) { ok = 0; break; }
                    if (rr == 0) { ok = 3; break; }
                    continue;
                }
                f.st[f.sp++] = addr_of(&arr->v[idx]);
                break;
            }
            case 0xC2:                                                        /* refanyval */
                fail(vm, "typed references (refanyval/mkrefany) are not modelled");
                ok = 0;
                break;
            /* ldind.* / stind.*: the pointee is the value, so these are a typed load/store. */
            /* ldind.i1 46, u1 47, i2 48, u2 49, i4 4A, u4 4B, i8 4C, i 4D, r4 4E, r8 4F, ref 50
             * (0x51 starts stind: getting one byte of that table wrong executes stind.i4 as
             * ldind and reports "unsupported opcode 0x54" from inside the callee.) */
            case 0x46: case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C:
            case 0x4D: case 0x4E: case 0x4F: case 0x50: {
                NEED(1);
                /* A raw pointer (`stackalloc`) addresses BYTES, so the load reads exactly the
                 * width the opcode names -- ldind.i1 of a byte written by stind.i1 has to see
                 * that byte and not the eight-byte slot a managed pointer would index. */
                if (f.st[f.sp - 1].kind == ILV_RAW) {
                    const unsigned char *q = (const unsigned char *)(intptr_t)f.st[f.sp - 1].i;
                    switch (op) {
                    case 0x46: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)*(const int8_t *)q, 0}; break;
                    case 0x47: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)*(const uint8_t *)q, 0}; break;
                    case 0x48: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)*(const int16_t *)q, 0}; break;
                    case 0x49: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)*(const uint16_t *)q, 0}; break;
                    case 0x4A: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)*(const int32_t *)q, 0}; break;
                    case 0x4B: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)*(const uint32_t *)q, 0}; break;
                    case 0x4C: case 0x4D: f.st[f.sp - 1] = (wet_ilv){ILV_I8, *(const int64_t *)q, 0}; break;
                    case 0x4E: { float fl; memcpy(&fl, q, sizeof fl);
                                 f.st[f.sp - 1] = (wet_ilv){ILV_R8, 0, (double)fl}; break; }
                    case 0x4F: { double dl; memcpy(&dl, q, sizeof dl);
                                 f.st[f.sp - 1] = (wet_ilv){ILV_R8, 0, dl}; break; }
                    default: { int64_t rp; memcpy(&rp, q, sizeof rp);
                               f.st[f.sp - 1] = (wet_ilv){ILV_I8, rp, 0}; break; }   /* ldind.ref */
                    }
                    break;
                }
                wet_ilv *cell = cell_of(&f.st[f.sp - 1]);
                if (!cell) { fail(vm, "ldind on a value that is not a managed pointer"); ok = 0; break; }
                int boff = (int)f.st[f.sp - 1].d;
                /* A cell whose kind is R8 keeps its PAYLOAD in the double, so the byte view of an
                 * 8-byte load is the double's bits, not the integer half of the cell. mscorlib's
                 * Double.IsNaN is exactly this: `ldarga.s 0; conv.u; ldind.i8; and; cgt.un`, and
                 * reading the cell's .i field made every NaN report as not-a-NaN. */
                if (cell->kind == ILV_R8 && (op == 0x4C || op == 0x4D)) {
                    int64_t bits = 0;
                    memcpy(&bits, &cell->d, sizeof bits);
                    f.st[f.sp - 1] = (wet_ilv){ILV_I8, bits, 0};
                    break;
                }
                wet_ilv v = *cell;
                if (boff) {
                    /* a byte view: read from the payload at that offset, in the opcode's width */
                    const unsigned char *q = (const unsigned char *)&cell->i + boff;
                    switch (op) {
                    case 0x46: v = (wet_ilv){ILV_I4, (int64_t)*(const int8_t *)q, 0}; break;
                    case 0x47: v = (wet_ilv){ILV_I4, (int64_t)*(const uint8_t *)q, 0}; break;
                    case 0x48: { int16_t w; memcpy(&w, q, 2); v = (wet_ilv){ILV_I4, (int64_t)w, 0}; break; }
                    case 0x49: { uint16_t w; memcpy(&w, q, 2); v = (wet_ilv){ILV_I4, (int64_t)w, 0}; break; }
                    case 0x4A: { int32_t w; memcpy(&w, q, 4); v = (wet_ilv){ILV_I4, (int64_t)w, 0}; break; }
                    case 0x4B: { uint32_t w; memcpy(&w, q, 4); v = (wet_ilv){ILV_I4, (int64_t)w, 0}; break; }
                    case 0x4C: case 0x4D: { int64_t w; memcpy(&w, q, 8); v = (wet_ilv){ILV_I8, w, 0}; break; }
                    case 0x4E: { float w; memcpy(&w, q, 4); v = (wet_ilv){ILV_R8, 0, (double)w}; break; }
                    case 0x4F: { double w; memcpy(&w, q, 8); v = (wet_ilv){ILV_R8, 0, w}; break; }
                    default: { int64_t w; memcpy(&w, q, 8); v = (wet_ilv){ILV_I8, w, 0}; break; }
                    }
                    f.st[f.sp - 1] = v;
                    break;
                }
                int64_t x = as_i(&v);
                switch (op) {
                case 0x46: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)(int8_t)x, 0}; break;
                case 0x47: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)(uint8_t)x, 0}; break;
                case 0x48: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)(int16_t)x, 0}; break;
                case 0x49: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)(uint16_t)x, 0}; break;
                case 0x4A: f.st[f.sp - 1] = (wet_ilv){ILV_I4, i4(x), 0}; break;
                case 0x4B: f.st[f.sp - 1] = (wet_ilv){ILV_I4, (int64_t)(uint32_t)x, 0}; break;
                case 0x4C: case 0x4D: f.st[f.sp - 1] = (wet_ilv){ILV_I8, x, 0}; break;
                case 0x4E: f.st[f.sp - 1] = (wet_ilv){ILV_R8, 0, (double)(float)as_d(&v)}; break;
                case 0x4F: f.st[f.sp - 1] = (wet_ilv){ILV_R8, 0, as_d(&v)}; break;
                default: f.st[f.sp - 1] = v; break;               /* ldind.ref */
                }
                break;
            }
            /* stind.ref 51, i1 52, i2 53, i4 54, i8 55, r4 56, r8 57, i DF */
            case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
            case 0xDF: {
                NEED(2);
                wet_ilv v = f.st[--f.sp];
                if (f.st[f.sp - 1].kind == ILV_RAW) {
                    unsigned char *q = (unsigned char *)(intptr_t)f.st[--f.sp].i;
                    int64_t x = as_i(&v);
                    switch (op) {
                    case 0x52: *(int8_t *)q = (int8_t)x; break;
                    case 0x53: { int16_t w2 = (int16_t)x; memcpy(q, &w2, sizeof w2); break; }
                    case 0x54: case 0xDF: { int32_t w4 = (int32_t)x; memcpy(q, &w4, sizeof w4); break; }
                    case 0x55: { int64_t w8 = x; memcpy(q, &w8, sizeof w8); break; }
                    case 0x56: { float f4 = (float)as_d(&v); memcpy(q, &f4, sizeof f4); break; }
                    case 0x57: { double f8 = as_d(&v); memcpy(q, &f8, sizeof f8); break; }
                    default: { int64_t rp = (int64_t)(intptr_t)(v.kind == ILV_RAW ? (void *)(intptr_t)v.i : (void *)0);
                               memcpy(q, &rp, sizeof rp); break; }                /* stind.ref */
                    }
                    break;
                }
                int soff = (int)f.st[f.sp - 1].d;
                wet_ilv *cell = cell_of(&f.st[--f.sp]);
                if (!cell) { fail(vm, "stind on a value that is not a managed pointer"); ok = 0; break; }
                if (soff) {
                    unsigned char *q = (unsigned char *)&cell->i + soff;
                    int64_t x = as_i(&v);
                    switch (op) {
                    case 0x52: *(int8_t *)q = (int8_t)x; break;
                    case 0x53: { int16_t w = (int16_t)x; memcpy(q, &w, 2); break; }
                    case 0x54: case 0xDF: { int32_t w = (int32_t)x; memcpy(q, &w, 4); break; }
                    case 0x55: { int64_t w = x; memcpy(q, &w, 8); break; }
                    case 0x56: { float w = (float)as_d(&v); memcpy(q, &w, 4); break; }
                    case 0x57: { double w = as_d(&v); memcpy(q, &w, 8); break; }
                    default: { int64_t w = x; memcpy(q, &w, 8); break; }
                    }
                    break;
                }
                int64_t x = as_i(&v);
                switch (op) {
                case 0x52: *cell = (wet_ilv){ILV_I4, (int64_t)(int8_t)x, 0}; break;
                case 0x53: *cell = (wet_ilv){ILV_I4, (int64_t)(int16_t)x, 0}; break;
                case 0x54: *cell = (wet_ilv){ILV_I4, i4(x), 0}; break;
                case 0x55: case 0xDF: *cell = (wet_ilv){ILV_I8, x, 0}; break;
                case 0x56: *cell = (wet_ilv){ILV_R8, 0, (double)(float)as_d(&v)}; break;
                case 0x57: *cell = (wet_ilv){ILV_R8, 0, as_d(&v)}; break;
                default: *cell = v; break;                        /* stind.ref */
                }
                break;
            }
            case 0x70: case 0x71: case 0x81: {                                 /* cpobj ldobj stobj */
                if (op == 0x70) {                                              /* cpobj */
                    NEED(2);
                    wet_ilv *dst = cell_of(&f.st[--f.sp]);
                    wet_ilv *src = cell_of(&f.st[--f.sp]);
                    if (!dst || !src) { fail(vm, "cpobj between non-pointers"); ok = 0; break; }
                    *dst = *src;
                    break;
                }
                if (op == 0x71) {                                              /* ldobj */
                    NEED(1);
                    wet_ilv *cell = cell_of(&f.st[f.sp - 1]);
                    if (!cell) { fail(vm, "ldobj on a value that is not a managed pointer"); ok = 0; break; }
                    f.st[f.sp - 1] = *cell;
                    break;
                }
                NEED(2);                                                        /* stobj */
                wet_ilv v = f.st[--f.sp];
                wet_ilv *cell = cell_of(&f.st[--f.sp]);
                if (!cell) { fail(vm, "stobj on a value that is not a managed pointer"); ok = 0; break; }
                *cell = v;
                break;
            }
            case 0x74: case 0x75: {                                            /* castclass, isinst */
                uint32_t tbl = (in.token >> 24) & 0xFF, r = in.token & 0x00FFFFFFu;
                if (getenv("WET_TRACE"))
                    fprintf(stderr, "[cast] op=0x%02X token=0x%08X tbl=0x%02X r=%u\n", op,
                            (unsigned)in.token, (unsigned)tbl, (unsigned)r);
                if (tbl != 0x02) {
                    /* isinst/castclass against a framework type. A BOXED PRIMITIVE knows exactly
                     * what it is -- `pri` -- so `o is int` after `object o = someInt;` is an
                     * exact answer, not a guess: compare the primitive the token names with the
                     * one inside the box. A null answers null either way. A box that is not a
                     * primitive, or an object whose type lives in another image, still has no
                     * answer here and is refused rather than approximated. */
                    NEED(1);
                    wet_ilv bv = f.st[f.sp - 1];
                    wobj *bo = obj_of(&bv);
                    int bfit = 0;
                    if (bo && bo->kind == WOBJ_BOX && bo->pri) {
                        /* The token may be a TypeSpec or a Var (`o is T`): wet_netmeta_token_name
                         * reads tables, and a chain of tables is not a name. type_name_of_token
                         * follows the generic binding to the type in flight, which is what the
                         * question is actually about. */
                        char bn[2 * WET_NET_NAME_MAX + 2];
                        if (type_name_of_token(vm, in.token, bn, sizeof bn) && bn[0]) {
                            /* `is Nullable<T>` asks about T: a box of a nullable IS a box of its
                             * inner value (II.9.5), so the primitive to compare is the one inside
                             * the angle brackets, not `Nullable`1` -- which has no primitive and
                             * answered False for every `o is int?` where the CLR answers True. */
                            char inner9[WET_NET_NAME_MAX];
                            inner9[0] = 0;
                            char *lt = strchr(bn, '<');
                            if (!lt) lt = strchr(bn, '[');   /* the type-name spelling */
                            if (lt) {
                                char close9 = (lt[0] == '<') ? '>' : ']';
                                char *gt = strrchr(lt, close9);
                                size_t n9 = gt ? (size_t)(gt - lt - 1) : strlen(lt + 1);
                                if (n9 >= sizeof inner9) n9 = sizeof inner9 - 1;
                                memcpy(inner9, lt + 1, n9);
                                inner9[n9] = 0;
                                *lt = 0;
                            }
                            if (getenv("WET_TRACE"))
                                fprintf(stderr, "[isinst] tok=0x%08X bn='%s' inner='%s' pri=%u\n",
                                        (unsigned)in.token, bn, inner9, (unsigned)bo->pri);
                            if (!strcmp(bn, "System.Object")) bfit = 1;
                            else if (!strcmp(bn, "System.Nullable`1")) {
                                /* The name of a generic instantiation is the GENERIC's name; its
                                 * argument lives in the TypeSpec blob, not in the spelling. Ask
                                 * the same helper `box Nullable<T>` asks, so the two agree. */
                                uint32_t it9 = 0;
                                int8_t ii9 = 0;
                                int nsp9 = nullable_spec(vm, in.token, &it9, &ii9);
                                if (getenv("WET_TRACE"))
                                    fprintf(stderr, "[isinst] nullable_spec=%d inner_tok=0x%08X\n",
                                            nsp9, (unsigned)it9);
                                if (nsp9 && (it9 >> 24) == 0xFFu) {
                                    /* the inner argument IS a primitive element type (0xFF000008
                                     * is ELEMENT_TYPE_I4), not a token naming one */
                                    bfit = (pri_of_elem((uint8_t)(it9 & 0xFF)) == (int)bo->pri);
                                } else if (nsp9 && it9) {
                                    char inn2[2 * WET_NET_NAME_MAX + 2];
                                    int sv9 = vm->cur;
                                    int sw9 = (ii9 != sv9);
                                    if (sw9) { vm->img[sv9].rt = vm->rt; if (!img_switch(vm, ii9)) sw9 = 0; }
                                    if (type_name_of_token(vm, it9, inn2, sizeof inn2)) {
                                        char *lt3 = strchr(inn2, '<');
                                        if (lt3) *lt3 = 0;
                                        bfit = (prim_of_name(inn2) == (int)bo->pri);
                                    }
                                    if (sw9) { vm->img[ii9].rt = vm->rt; img_switch(vm, sv9); }
                                }
                            } else bfit = (prim_of_name(bn) == (int)bo->pri);
                        }
                    } else if (!bo && as_i(&bv) == 0) {
                        /* a null reference (ldnull pushes a zero, not an ILV_REF): isinst gives
                         * null and castclass gives null. */
                        bfit = 0;
                    } else if (!bo && bv.kind != ILV_REF) {
                        fail(vm, "castclass of a non-reference value");
                        ok = 0;
                        break;
                    } else if (bo && (bo->kind == WOBJ_DELEGATE || dl_is_list(bo))) {
                        /* A delegate cast back to its own delegate type: `Action both = a + b;`
                         * is `Delegate.Combine` followed by `castclass Action`. Every delegate
                         * this runtime builds came from `newobj <TDelegate>::.ctor`, so the class
                         * the cast names derives from MulticastDelegate -- asked of the metadata
                         * rather than assumed from the name. */
                        char fq[2 * WET_NET_NAME_MAX + 2];
                        fq[0] = 0;
                        if (tbl == 0x01) {
                            char ns3[WET_NET_NAME_MAX], nm3[WET_NET_NAME_MAX];
                            if (wet_netmeta_typeref_name(vm->buf, vm->len, r, ns3, sizeof ns3, nm3,
                                                         sizeof nm3))
                                snprintf(fq, sizeof fq, "%s%s%s", ns3, ns3[0] ? "." : "", nm3);
                        } else if (tbl == 0x02) {
                            wet_netmeta_token_name(vm->buf, vm->len, in.token, fq, sizeof fq);
                        } else if (tbl == 0x1B) {
                            /* A delegate used in a cast is written as a TypeSpec row: `12 <coded>`
                             * for `Action`, or `15 12 <coded> <argc> <arg>*` for `Action<int>`. */
                            const uint8_t *sb = NULL;
                            size_t sl = 0;
                            if (wet_netmeta_typespec_blob(vm->buf, vm->len, r, &sb, &sl) && sl >= 2) {
                                size_t so = 0;
                                if (sb[so] == 0x15) so++;
                                uint8_t sform = sb[so++];
                                if (sform == 0x11 || sform == 0x12) {
                                    uint32_t coded3 = 0;
                                    size_t so2 = so;
                                    /* compressed TypeDefOrRef: 2-bit tag in the LOW bits */
                                    if (so2 < sl) {
                                        uint8_t b0 = sb[so2];
                                        if ((b0 & 0x80) == 0) { coded3 = b0; so2 += 1; }
                                        else if ((b0 & 0xC0) == 0x80 && so2 + 1 < sl) {
                                            coded3 = (uint32_t)((b0 & 0x3F) << 8) | sb[so2 + 1];
                                            so2 += 2;
                                        } else if (so2 + 3 < sl) {
                                            coded3 = (uint32_t)((b0 & 0x1F) << 24) |
                                                     ((uint32_t)sb[so2 + 1] << 16) |
                                                     ((uint32_t)sb[so2 + 2] << 8) | sb[so2 + 3];
                                            so2 += 4;
                                        }
                                    }
                                    uint32_t ck = coded3 & 3u, cr = coded3 >> 2;
                                    if (ck == 1) {
                                        char ns3[WET_NET_NAME_MAX], nm3[WET_NET_NAME_MAX];
                                        if (wet_netmeta_typeref_name(vm->buf, vm->len, cr, ns3,
                                                                     sizeof ns3, nm3, sizeof nm3))
                                            snprintf(fq, sizeof fq, "%s%s%s", ns3,
                                                     ns3[0] ? "." : "", nm3);
                                    } else if (ck == 0) {
                                        wet_netmeta_token_name(vm->buf, vm->len,
                                                               0x02000000u | cr, fq, sizeof fq);
                                    }
                                }
                            }
                        }
                        if (!strcmp(fq, "System.Delegate") || !strcmp(fq, "System.MulticastDelegate"))
                            bfit = 1;
                        else if (fq[0]) {
                            const char *dot = strrchr(fq, '.');
                            char ns4[WET_NET_NAME_MAX] = "", nm4[WET_NET_NAME_MAX];
                            if (dot) {
                                size_t nl = (size_t)(dot - fq);
                                if (nl >= sizeof ns4) nl = sizeof ns4 - 1;
                                memcpy(ns4, fq, nl);
                                ns4[nl] = 0;
                                snprintf(nm4, sizeof nm4, "%s", dot + 1);
                            } else snprintf(nm4, sizeof nm4, "%s", fq);
                            uint32_t dr3 = 0;
                            int dim3 = vm->cur;
                            if (type_row_of_name(vm, ns4, nm4, &dr3, &dim3, NULL, 0))
                                bfit = type_derives_from(vm, dim3, dr3, "System.MulticastDelegate");
                        }
                        if (!bfit) {
                            char dw2[300];
                            snprintf(dw2, sizeof dw2,
                                     "castclass/isinst of a delegate to a type that is not a "
                                     "delegate type (token 0x%08X name '%s')",
                                     (unsigned)in.token, fq);
                            fail(vm, dw2);
                            ok = 0;
                            break;
                        }
                    } else if (bo && bo->type_row) {
                        int vf = -1;
                        /* An ordinary object cast to a framework type: ask the metadata. The
                         * object's own type row names it, its base chain names what it extends,
                         * and its InterfaceImpl rows name what it implements -- so
                         * `(ICollection<T>)list` inside mscorlib's own List<T> copy constructor
                         * has an answer, and `(IDisposable)somethingElse` still does not. */
                        char fq2[2 * WET_NET_NAME_MAX + 2];
                        /* A TypeSpec target such as `Iterator`1<!0>` prints only the BARE name from
                         * its blob, and `obj_fits_name` compares FULL names -- so a generic base
                         * cast never matched and `isinst Iterator`1<TSource>` inside
                         * Enumerable.Where refused on a List. Resolve the spec to its TypeDef row
                         * and read the name out of the metadata instead: that carries the
                         * namespace. */
                        if ((in.token >> 24) == 0x1B) {
                            uint32_t tr2 = 0;
                            int ti2 = (int)vm->cur;
                            if (open_type_of_token(vm, in.token, &tr2, &ti2) && tr2) {
                                int save2 = vm->cur;
                                if (ti2 >= 0 && ti2 < vm->nimg && img_switch(vm, ti2))
                                    wet_netmeta_token_name(vm->buf, vm->len, 0x02000000u | tr2, fq2,
                                                           sizeof fq2);
                                if (save2 != vm->cur) img_switch(vm, save2);
                            } else {
                                fq2[0] = 0;
                                /* A cast to `TSource[]` -- SZARRAY (0x1D) of a generic parameter.
                                 * The element cannot be compared yet, but one answer needs no
                                 * element at all: something that is not an array is not an array of
                                 * anything. That is what `source is TSource[]` inside
                                 * Enumerable.Where asks about a List, and the CLR answers false. */
                                const uint8_t *sb5 = NULL;
                                size_t sl5 = 0;
                                if (wet_netmeta_typespec_blob(vm->buf, vm->len,
                                                              in.token & 0x00FFFFFFu, &sb5, &sl5) &&
                                    sl5 >= 1 && sb5[0] == 0x1D && bo->kind != WOBJ_ARR) {
                                    if (op == 0x75) {
                                        wet_ilv nv;
                                        memset(&nv, 0, sizeof nv);
                                        nv.kind = ILV_REF;
                                        f.st[f.sp - 1] = nv;
                                        break;
                                    }
                                    fail(vm, "castclass of a non-array to an array type");
                                    ok = 0;
                                    break;
                                }
                            }
                        } else if (!type_name_of_token(vm, in.token, fq2, sizeof fq2)) fq2[0] = 0;
                        vf = -1;
                        if (fq2[0]) {
                            char *lt = strchr(fq2, '<');
                            if (lt) *lt = 0;
                            /* A generic instantiation is not answered by its open name: its
                             * arguments and their variance decide. -1 means this is not such a
                             * question, and the name walk answers it as it always did. */
                            vf = variance_fits(vm, bo, in.token);
                            if (vf >= 0) bfit = vf;
                            else if (obj_fits_name(vm, bo, fq2)) bfit = 1;
                        }
                        /* The target NAME resolved and the object's own base chain and
                         * InterfaceImpl rows answered NO. That is not an approximation, it is the
                         * answer: `isinst` pushes null and the branch around it decides, which is
                         * exactly what `if (source is Iterator<TSource> iterator)` in
                         * Enumerable.Where needs when the source is a List. `castclass` keeps
                         * throwing, because a wrong castclass is a real program error. */
                        if (!bfit && fq2[0] && op == 0x75) {
                            wet_ilv nv;
                            memset(&nv, 0, sizeof nv);
                            nv.kind = ILV_REF;
                            f.st[f.sp - 1] = nv;
                            break;
                        }
                        if (!bfit) {
                            /* A definite NO from the variance rule is an InvalidCastException,
                             * catchable like the reference's; only an ANSWERLESS case refuses. */
                            if (vf == 0 && op == 0x74) {
                                int rzc = raise_bcl(vm, rt, &f, "System.InvalidCastException", "",
                                                    &pc, &esc);
                                if (rzc < 0) { ok = 0; break; }
                                if (rzc == 0) { ok = 3; break; }
                                continue;
                            }
                            char dw3[400];
                            char own3[128] = "?";
                            if (bo->type_row && bo->img == (uint8_t)vm->cur)
                                wet_netmeta_token_name(vm->buf, vm->len,
                                                       0x02000000u | bo->type_row, own3,
                                                       sizeof own3);
                            snprintf(dw3, sizeof dw3,
                                     "castclass/isinst: object kind=%d ek=0x%02X type='%s' img=%u "
                                     "row=%u -> '%s' (token 0x%08X)",
                                     (int)bo->kind, (unsigned)bo->ek, own3, (unsigned)bo->img,
                                     (unsigned)bo->type_row, fq2, (unsigned)in.token);
                            fail(vm, dw3);
                            ok = 0;
                            break;
                        }
                    } else if (bo && bo->kind == WOBJ_ARR) {
                        /* An ARRAY cast to an array type: `Array.Reverse` asks `array as
                         * object[]` to pick its fast path, and a string[] IS an object[] by
                         * covariance while an int[] is not. The element kind is the only thing
                         * an array here records, so that is what answers. */
                        uint32_t tbl4 = (in.token >> 24) & 0xFF, r4 = in.token & 0x00FFFFFFu;
                        const uint8_t *sb4 = NULL;
                        size_t sl4 = 0;
                        int aok = 0;
                        /* aok says the array DOES fit; ano4 says a comparison was made and it
                         * does NOT. The difference matters: an answerless cast must refuse, and
                         * a definite no is the CLR's own answer (null for isinst, an
                         * InvalidCastException for castclass). */
                        int ano4 = 0;
                        uint32_t et4 = 0;                 /* the target's element token, for the message */
                        if (tbl4 == 0x1B && bo->rank <= 1 &&
                            typespec_blob_any(vm, r4, &sb4, &sl4) &&
                            sl4 >= 3 && sb4[0] == 0x15) {
                            /* GENERICINST: `T[] as ICollection<T>` and its siblings. The class is
                             * a full type (0x11|0x12 then the coded token), the argument after
                             * it. */
                            size_t og = 1;
                            int8_t form4 = 0;
                            /* decode_type_arg takes the 0x11/0x12 form byte itself. */
                            uint32_t cl4 = decode_type_arg(vm, sb4, sl4, &og, &form4);
                            /* GENERICINST writes the ARGUMENT COUNT before the arguments, and this
                             * blob is `15 12 80A9 01 1E 00`: class, count=1, then `1E 00` (MVAR 0).
                             * Reading at the count byte decoded the count itself as the argument and
                             * answered 0, so every `T[] as IEnumerable<T>` refused as if the element
                             * type were unknown. */
                            if (og < sl4) og++;
                            int varidx4 = (og + 1 < sl4 && (sb4[og] == 0x13 || sb4[og] == 0x1E))
                                              ? sb4[og + 1] : -1;    /* VAR or MVAR */
                            uint32_t ar4 = decode_type_arg(vm, sb4, sl4, &og, &form4);
                            /* `IEnumerable<T>` writes its argument as a type VARIABLE, and a
                             * variable has no token: decode_type_arg answers 0, have_arg became
                             * false, and the cast refused as though the element were unknown. The
                             * marker array_fits_iface already understands says "a variable, look up
                             * the binding in flight"; the index travels in varidx4. */
                            if (!ar4 && varidx4 >= 0) ar4 = 0xFF00001Eu;
                            char cn4[2 * WET_NET_NAME_MAX + 2];
                            if (cl4 && name_across_images(vm, cl4, cn4, sizeof cn4)) {
                                int fit = array_fits_iface(vm, cn4, ar4, ar4 != 0, bo->ek, varidx4);
                                if (fit < 0 && !strncmp(cn4, "System.Collections.", 18) &&
                                    !strstr(cn4, "Generic"))
                                    fit = 1;                    /* the erased interfaces */
                                if (fit < 0 && strcmp(cn4, "System.Array") &&
                                    strcmp(cn4, "System.Object")) {
                                    /* A CLASS target settles it: an array is an instance of its
                                     * interfaces plus System.Array/System.Object and of nothing else,
                                     * so `arr is Iterator`1<int>` is null and `(Iterator`1<int>)arr`
                                     * fails -- without comparing element kinds at all. */
                                    int an4 = 0;
                                    if (type_kind_across_images(vm, cl4, &an4) == 0) fit = 0;
                                }
                                if (fit > 0) { aok = 1; }
                                else if (fit == 0) ano4 = 1;    /* a comparison was made, and it fails */
                            }
                        } else if (tbl4 == 0x1B && bo->rank <= 1 &&
                            typespec_blob_any(vm, r4, &sb4, &sl4) &&
                            sl4 >= 2 && sb4[0] == 0x1D) {
                            size_t o4 = 1;
                            int8_t ei4 = 0;
                            et4 = decode_type_arg(vm, sb4, sl4, &o4, &ei4);
                            char en4[2 * WET_NET_NAME_MAX + 2];
                            /* `arr is T[]` inside a generic method: the element is a type
                             * VARIABLE, so no name can be compared. The array RECORDED the element
                             * token it was built with, and two identical element tokens are the
                             * same array type whatever the binding turns out to be. Comparing
                             * names alone refused this cast, which is what mscorlib's
                             * `ICollection<T>.CopyTo` asks of its own array. */
                            if (et4 && bo->etok > 0 && (uint32_t)bo->etok == et4 &&
                                bo->eimg == (uint8_t)vm->cur)
                                aok = 1;
                            /* The element the TARGET names fixes the kind of slot the array
                             * must have been built with: references hold REF, everything
                             * narrower than 8 bytes is widened into I4, Int64/UInt64 into I8,
                             * Single/Double into R8. (Single is stored widened, so it is R8
                             * here and not I4 -- an array of Single and an array of Int32 are
                             * different answers.) */
                            int want4 = -1;
                            if (et4 && (et4 >> 24) == 0xFFu) {
                                uint8_t pe4 = (uint8_t)(et4 & 0xFF);
                                if (pe4 == 0x0E || pe4 == 0x1C) want4 = ILV_REF;
                                else if (pe4 == 0x0A || pe4 == 0x0B) want4 = ILV_I8;
                                else if (pe4 == 0x0C || pe4 == 0x0D) want4 = ILV_R8;
                                else if (pe4 == 0x02 || pe4 == 0x03 || pe4 == 0x04 ||
                                         pe4 == 0x05 || pe4 == 0x06 || pe4 == 0x07 ||
                                         pe4 == 0x08 || pe4 == 0x09 || pe4 == 0x18 ||
                                         pe4 == 0x19) want4 = ILV_I4;
                            } else if (et4 && type_name_of_token(vm, et4, en4, sizeof en4)) {
                                if (!strcmp(en4, "System.Object") || !strcmp(en4, "System.String"))
                                    want4 = ILV_REF;
                                else if (!strcmp(en4, "System.Int32") ||
                                         !strcmp(en4, "System.Boolean") ||
                                         !strcmp(en4, "System.Char"))
                                    want4 = ILV_I4;
                                else if (!strcmp(en4, "System.Int64")) want4 = ILV_I8;
                                else if (!strcmp(en4, "System.Double") ||
                                         !strcmp(en4, "System.Single"))
                                    want4 = ILV_R8;
                            }
                            if (want4 >= 0) {
                                /* WHICH element fixed the expectation: a VAR that was never
                                 * substituted cannot tell `TKey[]` from `long[]`, and answering
                                 * "no" on that basis is what dict.cs paid for. */
                                if (getenv("WET_TRACE"))
                                    fprintf(stderr, "[want] et4=0x%08X want4=%d ek=%d etok=%ld "
                                            "method=%u pc=%u\n", (unsigned)et4, want4, (int)bo->ek,
                                            (long)bo->etok, (unsigned)vm->mrow, (unsigned)pc);
                                if ((int)bo->ek == want4) aok = 1;
                                else ano4 = 1;      /* a comparison was made, and it fails */
                            }
                        }
                        /* WHY a cast decided, not just what it decided: `ano4` means "a
                         * comparison ran and it failed", and the difference between that and
                         * "nothing could be compared" is the whole bug class in this branch --
                         * `keys is TKey[]` inside KeyCollection.CopyTo is answered NO by a
                         * comparison whose element is an unbound type VARIABLE. */
                        if ((ano4 || aok) && getenv("WET_TRACE"))
                            fprintf(stderr, "[ano] token=0x%08X method=%u img=%d pc=%u kind=%d "
                                    "row=%u arrimg=%u ek=%d blob0=0x%02X sl=%u ano=%d aok=%d\n",
                                    (unsigned)in.token, (unsigned)vm->mrow, (int)vm->mimg,
                                    (unsigned)pc, (int)bo->kind, (unsigned)bo->type_row,
                                    (unsigned)bo->img, (int)bo->ek,
                                    (unsigned)(sb4 && sl4 ? sb4[0] : 0), (unsigned)sl4, (int)ano4,
                                    (int)aok);
                        if (!aok && ano4) break;    /* the comparison said no: that IS the answer */
                        if (aok) {
                            bfit = 1;
                            break;
                        }
                        {
                            char d4[320];
                            char own4[2 * WET_NET_NAME_MAX + 2];
                            type_name_of_token(vm, in.token, own4, sizeof own4);
                            snprintf(d4, sizeof d4,
                                     "castclass/isinst of an array to '%s' (token 0x%08X): an "
                                     "array here records only its element kind (ek=0x%02X), and "
                                     "that kind is not the one this target names [blob0=0x%02X "
                                     "etok=0x%08X eimg=%u et4=0x%08X]",
                                     own4, (unsigned)in.token, (unsigned)bo->ek,
                                     (unsigned)(sb4 ? sb4[0] : 0), (unsigned)bo->etok,
                                     (unsigned)bo->eimg, (unsigned)et4);
                            fail(vm, d4);
                            }                     ok = 0;
                        break;
                    } else if (bo) {
                        /* The branches above cover a boxed primitive, a delegate, a list and an
                         * array. A STRING (`object o = "text"; o as string`) and any other object
                         * whose target is a TypeRef fell through to a refusal here, because the
                         * name-resolution chain that would have answered belongs to the branch
                         * this one is the fallback for. Ask the target token for its name and ask
                         * the OBJECT whether it fits: the same question, one level down. */
                        char nw6[2 * WET_NET_NAME_MAX + 2] = "";
                        int fit6 = 0;
                        if (type_name_of_token(vm, in.token, nw6, sizeof nw6) && nw6[0]) {
                            char *lt6 = strchr(nw6, '<');
                            if (lt6) *lt6 = 0;
                            fit6 = obj_fits_name(vm, bo, nw6);
                        }
                        if (fit6) { bfit = 1; }
                        else if (op == 0x75 && nw6[0]) {
                            /* `isinst` to a name that resolved: null is the answer, and the
                             * branch around it decides. */
                            wet_ilv nv6;
                            memset(&nv6, 0, sizeof nv6);
                            nv6.kind = ILV_REF;
                            f.st[f.sp - 1] = nv6;
                            break;
                        } else {
                            char dw5[400];
                            snprintf(dw5, sizeof dw5,
                                     "castclass/isinst: kind=%d ek=0x%02X rank=%u n=%d row=%u "
                                     "img=%u token=0x%08X target='%s'",
                                     (int)bo->kind, (unsigned)bo->ek, (unsigned)bo->rank,
                                     (int)bo->n, (unsigned)bo->type_row, (unsigned)bo->img,
                                     (unsigned)in.token, nw6[0] ? nw6 : "?");
                            fail(vm, dw5);
                            ok = 0;
                            break;
                        }
                    }
                    if (op == 0x74) f.st[f.sp - 1] = bv;
                    else if (!bfit) { f.st[f.sp - 1].kind = ILV_REF; f.st[f.sp - 1].i = 0;
                                      f.st[f.sp - 1].d = 0; }
                    break;
                }
                NEED(1);
                wet_ilv v = f.st[f.sp - 1];
                wobj *o = obj_of(&v);
                int fits = o && o->img == (uint8_t)vm->cur && is_a(rt, o->type_row, r);
                /* A type token is a System.Type at runtime -- RuntimeType in .NET Framework --
                 * whatever type it DESCRIBES. Without this, mscorlib's own
                 * `(RuntimeType)typeof(TKey)` inside EqualityComparer.CreateComparer raised an
                 * InvalidCastException on a token that was exactly the right object. */
                /* The comparer this runtime hands out has no TypeDef row of its own, but its
                 * identity is exactly the interfaces it implements: IComparer, IComparer<T>,
                 * IEqualityComparer<T>, and the Comparer<T> base. Without this a `(IComparer<T>)`
                 * cast -- or the `comparer == null` test after it in mscorlib's List.Sort -- saw
                 * null, so the sort fell back to Comparer<T>.Default and asked for a culture. */
                if (o && !fits && o->kind == WOBJ_CMP && r && r <= rt->ntypes &&
                    strstr(rt->types[r - 1].name, "Comparer"))
                    fits = 1;
                if (o && o->ek == 0xFF && !fits && r && r <= rt->ntypes) {
                    const char *cn = rt->types[r - 1].name;
                    if (!strcmp(cn, "RuntimeType") || !strcmp(cn, "Type") ||
                        !strcmp(cn, "Object") || !strcmp(cn, "MemberInfo"))
                        fits = 1;
                }
                if (op == 0x74) {
                    if (!o && v.kind != ILV_REF) { fail(vm, "castclass of a non-reference value"); ok = 0; break; }
                    if (o && !fits) {
                        /* The CLR raises this CATCHABLY: `try { (IIn<object>)aString; }` must see
                         * an InvalidCastException, and a refusal is not one. The same call the
                         * unbox.any path makes. */
                        int rz = raise_bcl(vm, rt, &f, "System.InvalidCastException", "", &pc,
                                           &esc);
                        if (rz < 0) { ok = 0; break; }
                        if (rz == 0) { ok = 3; break; }
                        continue;
                    }
                    f.st[f.sp - 1] = v;                                        /* null stays null */
                } else {
                    if (fits) f.st[f.sp - 1] = v;
                    else { f.st[f.sp - 1].kind = ILV_REF; f.st[f.sp - 1].i = 0; f.st[f.sp - 1].d = 0; }
                }
                break;
            }
            case 0x8C: {                                                       /* box */
                NEED(1);
                wet_ilv v = f.st[--f.sp];
                uint32_t tbl = (in.token >> 24) & 0xFF, r = in.token & 0x00FFFFFFu;
                /* `box !0` on a binding of `int?` must reach the Nullable path, and the binding is
                 * the only place the instantiation is written down: the token in the IL names the
                 * VARIABLE. */
                uint32_t boxtok = in.token;
                if (tbl == 0x02 && !rt->isval[r]) { f.st[f.sp++] = v; break; }   /* boxing a ref is identity */
                {
                    /* The target may be a TYPE PARAMETER whose binding this frame does not record
                     * (`box !0` inside a method of `Foo<T>`). Then the VALUE is the only witness,
                     * and a struct whose type IS System.Nullable`1 boxes by the nullable rule:
                     * no value is a null reference, a value boxes as the value. Only used when
                     * the token itself is not a nullable TypeSpec, so nothing that already worked
                     * changes hands. */
                    uint32_t nt0 = 0;
                    int8_t ni0 = 0;
                    wobj *vst = obj_of(&v);
                    if (vst && vst->kind == WOBJ_VAL && vst->n >= 2 &&
                        !nullable_spec(vm, in.token, &nt0, &ni0)) {
                        char vnm[2 * WET_NET_NAME_MAX + 2];
                        vnm[0] = 0;
                        if (type_full_in(vm, (int)vst->img, vst->type_row, vnm, sizeof vnm) &&
                            strstr(vnm, "Nullable`1")) {
                            if (!as_i(&vst->v[0])) {
                                wet_ilv nn0;
                                memset(&nn0, 0, sizeof nn0);
                                nn0.kind = ILV_REF;
                                f.st[f.sp++] = nn0;
                                break;
                            }
                            wet_ilv in0 = copy_val(vm, rt, vst->v[1]);
                            if (in0.kind == ILV_REF) {
                                f.st[f.sp++] = in0;
                                break;
                            }
                            wobj *ib0 = obj_new(vm, rt, WOBJ_BOX, 0, 1, (uint8_t)in0.kind);
                            if (!ib0) { fail(vm, "out of memory"); ok = 0; break; }
                            uint32_t ot0[4];
                            int8_t oi0[4];
                            int on0 = objgen_of(vst, ot0, oi0);
                            if (on0 > 0) {
                                if ((ot0[0] >> 24) == 0xFFu)
                                    ib0->pri = (uint8_t)pri_of_elem((uint8_t)(ot0[0] & 0xFF));
                                else {
                                    char inm0[WET_NET_NAME_MAX];
                                    if (type_name_of_token(vm, ot0[0], inm0, sizeof inm0))
                                        ib0->pri = (uint8_t)prim_of_name(inm0);
                                }
                            }
                            ib0->v[0] = in0;
                            f.st[f.sp++] = ref_of(ib0);
                            break;
                        }
                    }
                }
                /* `box !!T` on a REFERENCE argument is identity too: the binding names the
                 * instantiation, and a generic parameter bound to string/object must not grow a
                 * box around the reference. Without this `E<string>("alpha","alpha")` compared a
                 * boxed string with a string and answered False -- a wrong value, not a refusal,
                 * and the same mistake made EqualityComparer<string>.Default.Equals disagree with
                 * String.Equals on identical literals. */
                if (tbl == 0x1B) {
                    const uint8_t *tbx = NULL;
                    size_t tbnx = 0, ox = 0;
                    int8_t imx = (int8_t)vm->cur;
                    if (wet_netmeta_typespec_blob(vm->buf, vm->len, r, &tbx, &tbnx) && tbnx > 0) {
                        uint32_t tx = decode_type_arg(vm, tbx, tbnx, &ox, &imx);
                        /* A VAR/MVAR blob decodes to an ELEMENT code (`0xFF000013`), not to zero, so
                         * the substitution used to be skipped for exactly the case it exists for. */
                        if ((tbx[0] == 0x13 || tbx[0] == 0x1E) &&
                            (!tx || ((tx >> 24) == 0xFFu &&
                                     ((tx & 0xFF) == 0x13 || (tx & 0xFF) == 0x1E))) &&
                            vm->ntarg > 0) {
                            /* `box !0` inside a generic method: the parameter's binding is the
                             * only thing that says whether a box is needed at all. Without the
                             * substitution `EqualityComparer<int>.Default.Equals(5,5)` boxed the
                             * second 5 anyway and answered False. Only a PRIMITIVE binding is
                             * taken from here -- it answers exactly one question, "is this a
                             * reference or a scalar", and a named value type keeps the boxing
                             * path it had, so the enum boxes in another image still lay out the
                             * way the rest of the interpreter expects. */
                            size_t ov2 = 1;
                            uint32_t vi = 0;
                            /* ANY binding, not only a primitive one: `box !T` where T is a
                             * program-declared CLASS is identity too, and taking only 0xFF
                             * bindings meant `t[0] == null` on a `T[]` boxed the null into a real
                             * object -- every such comparison answered False, and printing the
                             * element printed the type's ToString where the CLR prints nothing. */
                            if (rd_cu(tbx, tbnx, &ov2, &vi)) {
                                for (int fq = vm->ntarg - 1; fq >= 0; fq--) {
                                    if (vi < (uint32_t)vm->targ[fq].n && vm->targ[fq].t[vi]) {
                                        tx = vm->targ[fq].t[vi];
                                        break;
                                    }
                                }
                            }
                        }
                        {
                            uint32_t nt1 = 0;
                            int8_t ni1 = 0;
                            if (tx && nullable_spec(vm, tx, &nt1, &ni1)) boxtok = tx;
                        }
                        if ((tx >> 24) == 0xFFu) {
                            uint8_t pe = (uint8_t)(tx & 0xFF);
                            if (pe == 0x0E || pe == 0x1C || pe == 0x14 || pe == 0x1D) {
                                f.st[f.sp++] = v;                     /* a reference: no box */
                                break;
                            }
                        } else if ((tx >> 24) == 0x02u || (tx >> 24) == 0x01u) {
                            /* A binding that names a TYPE: the metadata says whether boxing is
                             * the identity here, not the shape of the token. */
                            uint32_t tr9 = (tx >> 24) == 0x02u ? (tx & 0xFFFFFFu) : 0;
                            int ti9 = (int)vm->cur;
                            if ((tx >> 24) == 0x01u) type_row_any(vm, tx, &tr9, &ti9);
                            wet_rt *tr9rt = rt_for(vm, ti9);
                            if (tr9 && tr9rt && tr9 <= (uint32_t)tr9rt->ntypes &&
                                !tr9rt->isval[tr9]) {
                                f.st[f.sp++] = v;                     /* a reference: no box */
                                break;
                            }
                        }
                    }
                }
                /* `box Nullable<T>`: the value decides. A nullable with no value is a null
                 * reference; one with a value boxes the INNER value, which is why
                 * `object o = a; o is int` is true and `o.GetHashCode()` is Int32's. */
                {
                    uint32_t inner_tok = 0;
                    int8_t inner_img = 0;
                    if (nullable_spec(vm, boxtok, &inner_tok, &inner_img)) {
                        wet_ilv nv = v;
                        if (nv.kind == ILV_ADDR) {
                            wet_ilv *cp = cell_of(&nv);
                            if (cp) nv = *cp;
                        }
                        wobj *st = obj_of(&nv);
                        if (!st && nv.kind == ILV_REF && as_i(&nv) == 0) {
                            /* a null reference IS a nullable with no value: it boxes to null */
                            f.st[f.sp].kind = ILV_REF;
                            f.st[f.sp].i = 0;
                            f.st[f.sp].d = 0;
                            f.sp++;
                            break;
                        }
                        if (!st || st->kind != WOBJ_VAL || st->n < 2) {
                            fail(vm, "box Nullable<T>: the value is not a nullable this "
                                     "interpreter laid out");
                            ok = 0;
                            break;
                        }
                        if (!as_i(&st->v[0])) {          /* hasValue == false: a null reference */
                            /* A NULL REFERENCE, not an I4 0. The comment said "null reference" and
                             * the code pushed a zero-valued int, which only looked right while a
                             * reference slot could hold a raw value: `object n = (int?)null` then
                             * printed `0` where the CLR prints nothing, and once a value written
                             * into a reference array is boxed the wrong shape became visible. */
                            f.st[f.sp].kind = ILV_REF;
                            f.st[f.sp].i = 0;
                            f.st[f.sp].d = 0;
                            f.sp++;
                            break;
                        }
                        wet_ilv inner = copy_val(vm, rt, st->v[1]);
                        if (inner.kind == ILV_REF) {      /* Nullable<string>: the string itself */
                            f.st[f.sp++] = inner;
                            break;
                        }
                        wobj *ib = obj_new(vm, rt, WOBJ_BOX, 0, 1, (uint8_t)inner.kind);
                        if (!ib) { fail(vm, "out of memory"); ok = 0; break; }
                        /* The boxed value's PRIMITIVE is what `o is int` and `o is int?` read.
                         * Only a generic-parameter inner token was recognised here, so `int?` --
                         * whose TypeSpec names Int32 by TypeRef/TypeDef row -- boxed with pri 0,
                         * and `object o = (int?)0; o is int?` answered False where the CLR answers
                         * True. A box of a nullable IS a box of its inner value: say which. */
                        if ((inner_tok >> 24) == 0xFFu) {
                            ib->pri = (uint8_t)pri_of_elem((uint8_t)(inner_tok & 0xFF));
                        } else if (inner_tok) {
                            char inm[2 * WET_NET_NAME_MAX + 2];
                            int save9 = vm->cur;
                            int sw = (inner_img != save9);
                            if (sw) { vm->img[save9].rt = vm->rt; if (!img_switch(vm, inner_img)) sw = 0; }
                            if (type_name_of_token(vm, inner_tok, inm, sizeof inm)) {
                                char *lt = strchr(inm, '<');
                                if (lt) *lt = 0;
                                ib->pri = (uint8_t)prim_of_name(inm);
                            }
                            if (sw) { vm->img[inner_img].rt = vm->rt; img_switch(vm, save9); }
                        }
                        /* A box of a nullable is a box OF ITS INNER VALUE, so its TYPE is the
                         * inner type. Left at row 0 the box printed as nothing: `byte? foo = 0;
                         * var res = foo - e;` where res is `E?` refused with "no type row and no
                         * known formatting" where the CLR prints the member name "V". */
                        if (inner_tok && (inner_tok >> 24) != 0xFFu) {
                            uint32_t irow9 = 0;
                            int iimg9 = inner_img;
                            if (inner_tok >> 24 == 0x02u) irow9 = inner_tok & 0x00FFFFFFu;
                            else type_row_any(vm, inner_tok, &irow9, &iimg9);
                            if (irow9) { ib->type_row = irow9; ib->img = (uint8_t)iimg9; }
                        }
                        ib->v[0] = inner;
                        f.st[f.sp++] = ref_of(ib);
                        break;
                    }
                }
                uint32_t brow = 0;
                int bimg = (int)vm->cur;
                if (tbl == 0x02) { brow = r; }
                else if (tbl == 0x01) type_row_any(vm, in.token, &brow, &bimg);
                else if (tbl == 0x1B) open_type_of_token(vm, in.token, &brow, &bimg);
                /* `box` of a GENERIC INSTANTIATION names the type through a TypeSpec, not a TypeDef:
                 * `box List<T>+Enumerator<!0>` is how every interface implementation of
                 * `GetEnumerator` returns its enumerator. Leaving the box untyped (row 0) made it
                 * read as a STRING -- row 0 is a string in this runtime -- so `foreach` over an
                 * `IEnumerable<T>` died in `MoveNext` and `Sum` spun forever. */
                wobj *b = obj_new(vm, rt, WOBJ_BOX, brow, 1, (uint8_t)v.kind);
                if (!b) { fail(vm, "out of memory"); ok = 0; break; }
                if (getenv("WET_TRACE"))
                    fprintf(stderr, "[box] tok=0x%08X brow=%u kind=%d\n", (unsigned)in.token,
                            brow, (int)v.kind);
                if (brow) b->img = (uint8_t)bimg;
                if (tbl != 0x02) {                  /* a CLI primitive: remember which one */
                    char nm[WET_NET_NAME_MAX];
                    if (wet_netmeta_token_name(vm->buf, vm->len, in.token, nm, sizeof nm))
                        b->pri = (uint8_t)prim_of_name(nm);
                    /* `box !!T` names no primitive itself: the TypeSpec is a generic parameter and
                     * the binding in flight says which primitive is inside. Without this a boxed
                     * argument carried pri 0, so `3.Equals(3)` compared a typed box against an
                     * untyped one and answered False. */
                    else if (tbl == 0x1B) {
                        const uint8_t *tb2 = NULL;
                        size_t tbn2 = 0, o2 = 0;
                        int8_t im2 = (int8_t)vm->cur;
                        if (wet_netmeta_typespec_blob(vm->buf, vm->len, r, &tb2, &tbn2) && tbn2 > 0) {
                            uint32_t t2 = decode_type_arg(vm, tb2, tbn2, &o2, &im2);
                            if ((t2 >> 24) == 0xFFu)
                                b->pri = (uint8_t)pri_of_elem((uint8_t)(t2 & 0xFF));
                            else if ((t2 >> 24) == 0x02u) {
                                /* A named value type from the binding: `box !0` on the program's
                                 * own `Color` must produce a box whose type is Color in the
                                 * PROGRAM's image, or `Enum.CompareTo` cannot tell it from a box
                                 * of another enum and refuses -- and a refused sort is a wrong
                                 * answer where the CLR has one. */
                                b->type_row = t2 & 0x00FFFFFFu;
                                b->img = (uint8_t)im2;
                            }
                        }
                    }
                }
                b->v[0] = copy_val(vm, rt, v);      /* a boxed struct is isolated from its source */
                f.st[f.sp++] = ref_of(b);
                break;
            }
            case 0x79:                                                         /* unbox */
                fail(vm, "unbox yields a managed pointer, which is not modelled (unbox.any is)");
                ok = 0;
                break;
            case 0xA5: {                                                       /* unbox.any */
                NEED(1);
                wet_ilv uv = f.st[f.sp - 1];
                wobj *b = obj_of(&uv);
                /* `unbox.any` is TWO instructions in one: on a value type it is `unbox` + `ldobj`,
                 * and on a REFERENCE type (II.9.4 -- it is what `(T)o` compiles to for a generic T)
                 * it is `castclass`. Treating it as "must be a box" refused every `(T)o` where T
                 * turned out to be a class, which is most of them. */
                {
                    /* ECMA-335 III.4.33: `unbox.any Nullable<T>` takes a box of T (the result has
                     * HasValue true and that value) or a null (HasValue false). It is a special
                     * case in the CLI, not a cast. Without it `(bool?)boxedTrue` came out as a
                     * bare bool, and every lifted operator then read the missing hasValue slot
                     * as garbage -- gtest-605's `(Boolean?)l & (Boolean?)r` answered null. */
                    uint32_t ntok = 0;
                    int8_t nimg = 0;
                    if (nullable_spec(vm, in.token, &ntok, &nimg)) {
                        if (b && b->kind == WOBJ_VAL) break;      /* already the struct */
                        uint32_t nrow = 0;
                        int nri = -1;
                        char nwhy[160];
                        if (!type_row_of_name(vm, "System", "Nullable`1", &nrow, &nri, nwhy,
                                              sizeof nwhy)) {
                            fail(vm, nwhy);
                            ok = 0;
                            break;
                        }
                        int save11 = (int)vm->cur;
                        vm->img[save11].rt = vm->rt;
                        int sw11 = (nri != save11);
                        if (sw11 && !img_switch(vm, nri)) {
                            fail(vm, "unbox.any: cannot switch to the image that defines "
                                     "Nullable`1");
                            ok = 0;
                            break;
                        }
                        wet_rt *rt11 = rt_get(vm);
                        if (!rt11) rt11 = rt;
                        wobj *nv = obj_new(vm, rt11, WOBJ_VAL, nrow, 2, 0);
                        if (!nv) {
                            if (sw11) { vm->img[nri].rt = vm->rt; img_switch(vm, save11); }
                            fail(vm, "out of memory");
                            ok = 0;
                            break;
                        }
                        nv->gin = (int16_t)objgen_record(&ntok, &nimg, 1);
                        nv->v[0].kind = ILV_I4;
                        nv->v[0].i = b ? 1 : 0;
                        nv->v[0].d = 0;
                        if (b) {
                            nv->v[1] = (b->kind == WOBJ_BOX && b->n > 0)
                                           ? copy_val(vm, rt11, b->v[0])
                                           : ref_of(b);
                        } else {
                            nv->v[1].kind = ILV_I4;
                            nv->v[1].i = 0;
                            nv->v[1].d = 0;
                        }
                        if (sw11) {
                            vm->img[nri].rt = vm->rt;
                            img_switch(vm, save11);
                        }
                        f.st[f.sp - 1] = ref_of(nv);
                        break;
                    }
                }
                char tn[2 * WET_NET_NAME_MAX + 2];
                tn[0] = 0;
                int named = type_name_of_token(vm, in.token, tn, sizeof tn) && tn[0];
                if (named) {
                    char *lt = strchr(tn, '<');
                    if (lt) *lt = 0;
                }
                int tprim = named ? prim_of_name(tn) : 0;
                if (b && b->kind == WOBJ_BOX) {
                    /* A box of the target value type: the value. A box asked for as `object` (or as
                     * an interface its type implements) is the box itself -- it IS a reference. */
                    if (!tprim || tprim == (int)b->pri || !b->pri) {
                        f.st[f.sp - 1] = copy_val(vm, rt, b->v[0]);
                        break;
                    }
                }
                if (!named) {
                    fail(vm, "unbox.any: the target type's name is not in any loaded image's "
                             "metadata, so neither the value-type nor the cast reading can be chosen");
                    ok = 0;
                    break;
                }
                if (b && obj_fits_name(vm, b, tn)) break;              /* castclass: same reference */
                if (!b && !tprim && as_i(&uv) == 0) break;             /* null to a class: null */
                /* The CLR raises here, catchably: a null to a value type is NullReference, a
                 * reference that is not of the type is InvalidCast. */
                const char *exn = (!b && as_i(&uv) == 0) ? "System.NullReferenceException"
                                                         : "System.InvalidCastException";
                int rz = raise_bcl(vm, rt, &f, exn, "", &pc, &esc);
                if (rz < 0) { ok = 0; break; }
                if (rz == 0) { ok = 3; break; }
                continue;
            }
            case 0x8D: {                                                       /* newarr */
                NEED(1);
                int64_t len = as_i(&f.st[--f.sp]);
                if (len < 0) { fail(vm, "newarr with a negative length"); ok = 0; break; }
                if (len > 1000000) { fail(vm, "newarr with an implausible length"); ok = 0; break; }
                /* `new T[n]` inside a generic type names its element as a VARIABLE, and csc wraps
                 * it in a TypeSpec as often as it emits the bare VAR token: mscorlib's
                 * Dictionary.Initialize allocates `new TKey[3]` with `newarr 0x1B0000E6`, and
                 * TypeSpec 230 is exactly `13 00`. Neither form names a storage kind by itself, so
                 * the binding is resolved BEFORE the object exists -- otherwise `new TKey[3]` is an
                 * ILV_REF array, `keys is TKey[]` compares REF with I4 and answers no, and printing
                 * a key reads an int slot as a reference. */
                uint32_t etok_eff = in.token;
                int eimg_eff = vm->cur;
                {
                    const uint8_t *eb = NULL;
                    size_t el = 0;
                    uint32_t vtok = in.token;
                    if ((vtok >> 24) == 0x1B &&
                        wet_netmeta_typespec_blob(vm->buf, vm->len, vtok & 0x00FFFFFFu, &eb, &el) &&
                        el == 2 && (eb[0] == 0x13 || eb[0] == 0x1E))
                        vtok = ((eb[0] == 0x13) ? 0x13000000u : 0x1E000000u) | eb[1];
                    uint8_t vt = (uint8_t)(vtok >> 24);
                    if (vt == 0x13 || vt == 0x1E) {
                        uint32_t vi = vtok & 0x00FFFFFFu;
                        int nfr = (vt == 0x13) ? vm->ntarg : vm->ngbind;
                        for (int fr = nfr - 1; fr >= 0; fr--) {
                            const int32_t *tn = (vt == 0x13) ? vm->targ[fr].t : vm->gbind[fr].t;
                            const int8_t *ti = (vt == 0x13) ? vm->targ[fr].img : vm->gbind[fr].img;
                            int nn = (vt == 0x13) ? vm->targ[fr].n : vm->gbind[fr].n;
                            if (vi >= (uint32_t)nn) continue;
                            uint32_t tk3 = (uint32_t)tn[vi];
                            uint8_t tb3 = (uint8_t)(tk3 >> 24);
                            /* A bound argument is often a PRIMITIVE marker (0xFF000008 for
                             * Int32) rather than a TypeDef row: Dictionary<int,string>'s `TKey`
                             * binds that way, and rejecting it left `new TKey[3]` an ILV_REF array. */
                            if (tb3 == 0x01 || tb3 == 0x02 || tb3 == 0xFF) {
                                etok_eff = tk3;
                                eimg_eff = (tb3 == 0xFF) ? vm->cur : ti[vi];
                                break;
                            }
                        }
                    }
                }
                /* A row number means nothing in another image's tables, so read the kind in the
                 * image the BINDING named and come back. */
                int save_cur = vm->cur;
                if (eimg_eff >= 0 && eimg_eff < vm->nimg && eimg_eff != vm->cur) img_switch(vm, eimg_eff);
                uint8_t ek;
                uint8_t esz;
                if ((etok_eff >> 24) == 0xFFu) {
                    /* A bound generic argument arrives as a PRIMITIVE marker, and the marker's low
                     * byte is the ECMA-335 element type: 0x08 is I4, not a reference. Reading it
                     * through that table is what makes `new TKey[3]` (TKey=Int32) an ILV_I4 array
                     * instead of an ILV_REF one. */
                    uint8_t pe = (uint8_t)(etok_eff & 0xFF);
                    esz = 4;
                    switch (pe) {
                    case 0x02: case 0x04: case 0x05: case 0x06: ek = ILV_I4; esz = (pe == 0x02 || pe == 0x05 || pe == 0x06) ? 1 : (pe == 0x04 ? 2 : 2); break;
                    case 0x03: case 0x07: case 0x08: case 0x09: case 0x18: case 0x19: ek = ILV_I4; esz = (pe == 0x03 || pe == 0x07) ? 2 : 4; break;
                    case 0x0A: case 0x0B: ek = ILV_I8; esz = 8; break;
                    case 0x0C: case 0x0D: ek = ILV_R8; esz = 8; break;
                    default: ek = ILV_REF; esz = 8; break;
                    }
                } else {
                    ek = elem_kind(vm, etok_eff);
                    esz = elem_size(vm, etok_eff);
                }
                if (vm->cur != save_cur) img_switch(vm, save_cur);
                if (getenv("WET_TRACE"))
                    fprintf(stderr, "[newarr] tok=0x%08X eff=0x%08X ek=%d esz=%d len=%ld ntarg=%d "
                            "ngbind=%d method=%u pc=%u\n", (unsigned)in.token, (unsigned)etok_eff,
                            (int)ek, (int)esz, (long)len, vm->ntarg, vm->ngbind, (unsigned)vm->mrow,
                            (unsigned)pc);
                wobj *arr = obj_new(vm, rt, WOBJ_ARR, 0, (int32_t)len, ek);
                /* The element's TOKEN is the only thing that knows `int[]` from `bool[]` -- both
                 * are ek ILV_I4 and esz 4. `Console.WriteLine(new int[3])` answers
                 * "System.Int32[]", and without the token there is no way to say it. */
                if (arr) {
                    arr->esz = esz;
                    arr->etok = (int32_t)etok_eff;
                    arr->eimg = (uint8_t)vm->cur;
                }
                if (!arr) { fail(vm, "out of memory"); ok = 0; break; }
                for (int64_t i = 0; i < len; i++) {
                    arr->v[i].kind = (ek == ILV_REF) ? ILV_REF : (wet_ilv_kind)ek;
                    arr->v[i].i = 0;
                    arr->v[i].d = 0;
                }
                f.st[f.sp++] = ref_of(arr);
                break;
            }
            case 0x8E: {                                                       /* ldlen */
                NEED(1);
                wobj *arr = obj_of(&f.st[f.sp - 1]);
                if (!arr || arr->kind != WOBJ_ARR) {
                    /* a null array is NullReferenceException in the CLR, catchable */
                    int rz = raise_bcl(vm, rt, &f, "System.NullReferenceException", "",
                                       &pc, &esc);
                    if (rz < 0) { ok = 0; break; }
                    if (rz == 0) { ok = 3; break; }
                    continue;
                }
                f.st[f.sp - 1].kind = ILV_I4;
                f.st[f.sp - 1].i = arr->n;
                f.st[f.sp - 1].d = 0;
                break;
            }
            case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95:
            case 0x96: case 0x97: case 0x98: case 0x99: case 0x9A: case 0xA3: {
                NEED(2);                                                       /* ldelem.* */
                int64_t idx = as_i(&f.st[--f.sp]);
                wobj *arr = obj_of(&f.st[--f.sp]);
                if (!arr || arr->kind != WOBJ_ARR) {
                    /* a null array is NullReferenceException in the CLR, catchable */
                    int rz = raise_bcl(vm, rt, &f, "System.NullReferenceException", "",
                                       &pc, &esc);
                    if (rz < 0) { ok = 0; break; }
                    if (rz == 0) { ok = 3; break; }
                    continue;
                }
                /* A bounds violation is a MANAGED exception: `try { a[5] } catch
                 * (IndexOutOfRangeException)` in C# must catch it. It used to be a VM refusal,
                 * so the catch clause never ran and the probe reported an error where the CLR
                 * returned a value. */
                if (idx < 0 || idx >= arr->n) {
                    int rr = raise_bcl(vm, rt, &f, "System.IndexOutOfRangeException",
                                       "Index was outside the bounds of the array.", &pc, &esc);
                    if (rr < 0) { ok = 0; break; }
                    if (rr == 0) { ok = 3; break; }
                    continue;
                }
                wet_ilv v = arr->v[idx];
                /* `{ Blue, Red, Green }` does not store Red: the compiler knows a fresh array is
                 * zeroed. An unwritten slot is a ZERO OF THE ELEMENT TYPE, not "nothing" and not
                 * a null reference. */
                if (v.kind == ILV_VOID && (arr->ek == ILV_I4 || arr->ek == ILV_I8 || arr->ek == ILV_R8)) {
                    v.kind = (uint8_t)arr->ek;
                    v.i = 0;
                    v.d = 0;
                }
                int64_t x = as_i(&v);
                switch (op) {
                case 0x90: push_i4(&f, (int64_t)(int8_t)x); break;
                case 0x91: push_i4(&f, (int64_t)(uint8_t)x); break;
                case 0x92: push_i4(&f, (int64_t)(int16_t)x); break;
                case 0x93: push_i4(&f, (int64_t)(uint16_t)x); break;
                case 0x94: push_i4(&f, x); break;
                case 0x95: push_i4(&f, (int64_t)(uint32_t)x); break;
                case 0x96: case 0x97: push_i8(&f, x); break;
                case 0x98: push_r8(&f, (double)(float)as_d(&v)); break;
                case 0x99: push_r8(&f, as_d(&v)); break;
                default: f.st[f.sp++] = v; break;                          /* ref, ldelem (type) */
                }
                break;
            }
            case 0x9B: case 0x9C: case 0x9D: case 0x9E: case 0x9F: case 0xA0:
            case 0xA1: case 0xA2: case 0xA4: {                                 /* stelem.* */
                NEED(3);
                wet_ilv v = f.st[--f.sp];
                int64_t idx = as_i(&f.st[--f.sp]);
                wobj *arr = obj_of(&f.st[--f.sp]);
                if (!arr || arr->kind != WOBJ_ARR) {
                    /* a null array is NullReferenceException in the CLR, catchable */
                    int rz = raise_bcl(vm, rt, &f, "System.NullReferenceException", "",
                                       &pc, &esc);
                    if (rz < 0) { ok = 0; break; }
                    if (rz == 0) { ok = 3; break; }
                    continue;
                }
                if (idx < 0 || idx >= arr->n) {
                    int rr = raise_bcl(vm, rt, &f, "System.IndexOutOfRangeException",
                                       "Index was outside the bounds of the array.", &pc, &esc);
                    if (rr < 0) { ok = 0; break; }
                    if (rr == 0) { ok = 3; break; }
                    continue;
                }
                if (arr->ek == ILV_R8) { v.kind = ILV_R8; v.d = as_d(&v); v.i = 0; }
                else if (arr->ek == ILV_I8) { v.kind = ILV_I8; v.i = as_i(&v); v.d = 0; }
                else if (arr->ek == ILV_I4) { v.kind = ILV_I4; v.i = i4(as_i(&v)); v.d = 0; }
                else if (arr->ek == ILV_REF && v.kind != ILV_REF) {
                    /* Storing a VALUE into a reference-slotted array BOXES it, exactly as the
                     * reference's Array.SetValue does: `object[] a = new object[3]; a[0] = 5;` holds
                     * a boxed Int32 and reading it back as an int unboxes. Stored raw, the slot was
                     * an I4 that every reader treated as a reference -- dict.cs printed its keys as
                     * `\u0003,\u0005,\t`. */
                    uint8_t pt = (v.kind == ILV_I4) ? 0x08 : (v.kind == ILV_I8) ? 0x0A
                               : (v.kind == ILV_R8) ? 0x0D : 0;
                    if (pt) {
                        wobj *bx = obj_new(vm, rt, WOBJ_BOX, 0, 1, (uint8_t)v.kind);
                        if (!bx) { fail(vm, "out of memory"); ok = 0; break; }
                        bx->v[0] = v;
                        bx->pri = (uint8_t)pri_of_elem(pt);
                        v = ref_of(bx);
                    }
                }
                /* NOTHING IS NORMALISED HERE. `newarr !T` cannot name the element's kind (the
                 * token is a TypeSpec), so such an array is marked ILV_REF and stores whatever it
                 * is given -- which is exactly right: `Queue<int>`'s backing array holds ILV_I4
                 * values, and boxing them on the way in would be a different model. A zero-valued
                 * I4 written here must stay an I4: turning it into a null reference made
                 * `Queue<int>.Dequeue()` answer null for the element 0 and print nothing. */
                arr->v[idx] = v;
                break;
            }
            case 0xD0: {                                                       /* ldtoken */
                /* A Field token's handle is the token itself: the only consumer modelled is
                 * RuntimeHelpers.InitializeArray, which reads the FieldRVA through it. A type or
                 * method handle would need a handle object the VM does not have. */
                {
                    uint32_t tk = (in.token >> 24) & 0xFF, tr = in.token & 0x00FFFFFFu;
                    if (tk == 0x04) { push_i4(&f, (int64_t)in.token); break; }
                    uint32_t trow = 0;
                    int timg = vm->cur;
                    char why2[200];
                    why2[0] = 0;
                    if (tk == 0x02) {                                  /* TypeDef: this image */
                        trow = tr;
                    } else if (tk == 0x01) {                           /* TypeRef: its own image */
                        if (!type_row_of_typeref(vm, tr, &trow, &timg, why2, sizeof why2)) {
                            if (!why2[0])
                                snprintf(why2, sizeof why2, "ldtoken of a TypeRef that names no "
                                         "type in any loaded image");
                            fail(vm, why2);
                            ok = 0;
                            break;
                        }
                    } else if (tk == 0x1B) {
                        /* A TypeSpec handle. `GENERICINST` (0x15) names its open type plus
                         * arguments: the open type's row is what this runtime stores, and the
                         * token is MARKED so get_FullName refuses instead of printing the open
                         * name where the CLR prints an assembly-qualified argument list. */
                        const uint8_t *sb2 = NULL;
                        size_t sn2 = 0;
                        wet_netmeta_typespec_blob(vm->buf, vm->len, tr, &sb2, &sn2);
                        /* ELEMENT_TYPE_VAR (0x13) is `!T`, the enclosing TYPE's parameter, and
                         * ELEMENT_TYPE_MVAR (0x1E) is `!!T`, the enclosing METHOD's. `typeof(T)`
                         * in a generic method is an MVAR, and taking only VAR refused it with
                         * "not a generic instantiation". */
                        if (sn2 >= 2 && (sb2[0] == 0x13 || sb2[0] == 0x1E)) {
                            /* `typeof(T)` inside a generic method. The instantiation in flight
                             * already bound the argument (the same binding `constrained.` uses):
                             * 0x02xxxxxx is a TypeDef row of THIS image, 0xFFxxxxee a primitive. */
                            uint32_t idx2 = sb2[1];
                            uint32_t tk2 = 0;
                            int okbind = 0;
                            int bimg2 = vm->cur;
                            int mvar2 = (sb2[0] == 0x1E);
                            /* The METHOD's arguments win when a method frame is in flight: the
                             * type-binding stack holds the innermost generic type (a nested
                             * `Q<A,B>` pushes its own), which is NOT the declaring type of every
                             * method running inside it. Preferring the type stack there named
                             * `!0` of `C<X,Y>::bar` after the nested `Q<float,string>`, and printed
                             * float where the CLR prints int -- measured on gtest-203. */
                            /* More than one generic type instantiation in flight (`C<int,
                             * string>::bar` reached through a nested `Q<float,string>`) means the
                             * type-binding stack's top is NOT necessarily the running method's
                             * declaring type -- and nothing here records which one it is. Naming
                             * the wrong argument is the forbidden failure, so this refuses. */
                            /* `!T` (VAR) means the TYPE's argument -- the targ frame, whose owner
                             * is now tracked. `!!T` (MVAR) means the METHOD's own -- the gbind
                             * frame. Reading targ for both answered Int32 for a `!!0` bound to
                             * float (measured on gtest-203). */
                            int meth_ok2 = vm->ntarg > 0 && (int)idx2 < vm->targ[vm->ntarg - 1].n;
                            int near_ok2 = vm->ngbind > 0 && (int)idx2 < vm->gbind[vm->ngbind - 1].n;
                            if (mvar2 && near_ok2) {
                                tk2 = vm->gbind[vm->ngbind - 1].t[idx2];
                                okbind = 1;
                            } else if (!mvar2 && meth_ok2) {
                                tk2 = vm->targ[vm->ntarg - 1].t[idx2];
                                bimg2 = vm->targ[vm->ntarg - 1].img[idx2];
                                okbind = 1;
                            } else if (meth_ok2) {
                                tk2 = vm->targ[vm->ntarg - 1].t[idx2];
                                bimg2 = vm->targ[vm->ntarg - 1].img[idx2];
                                okbind = 1;
                            } else if (near_ok2) {
                                tk2 = vm->gbind[vm->ngbind - 1].t[idx2];
                                okbind = 1;
                            }
                            if (!okbind) {
                                /* The real obstacle, named: a MethodSpec call binds its !!T's, but
                                 * a method reached through a generic TYPE's instantiation
                                 * (`Dictionary`2::Add`) does not carry `!0` into the call, so
                                 * `typeof(TKey)` has no argument to name here. */
                                fail(vm, "ldtoken of a type parameter with no binding in flight: "
                                         "this runtime resolves a generic type's methods by name but "
                                         "does not carry that type's ARGUMENTS into the call, so "
                                         "!T has no type to name");
                                ok = 0;
                                break;
                            }
                            uint32_t brow = 0;
                            int bimg = bimg2;
                            int bplain = 1;
                            if ((tk2 >> 24) == 0x02) {
                                brow = tk2 & 0xFFFFFFu;
                            } else if ((tk2 >> 24) == 0xFF) {
                                static const struct { uint8_t e; const char *ns, *nm; } prim[] = {
                                    {0x02, "System", "Boolean"}, {0x03, "System", "Char"},
                                    {0x04, "System", "SByte"},   {0x05, "System", "Byte"},
                                    {0x06, "System", "Int16"},   {0x07, "System", "UInt16"},
                                    {0x08, "System", "Int32"},   {0x09, "System", "UInt32"},
                                    {0x0A, "System", "Int64"},   {0x0B, "System", "UInt64"},
                                    {0x0C, "System", "Single"},  {0x0D, "System", "Double"},
                                    {0x0E, "System", "String"},  {0x1C, "System", "Object"},
                                };
                                uint8_t pe = (uint8_t)(tk2 & 0xFF);
                                const char *pns = NULL, *pnm = NULL;
                                for (size_t pi = 0; pi < sizeof prim / sizeof prim[0]; pi++)
                                    if (prim[pi].e == pe) { pns = prim[pi].ns; pnm = prim[pi].nm; }
                                if (!pns || !type_row_of_name(vm, pns, pnm, &brow, &bimg, why2,
                                                              sizeof why2)) {
                                    if (!why2[0])
                                        snprintf(why2, sizeof why2, "ldtoken !T for primitive "
                                                 "element 0x%02X, which has no TypeDef here", pe);
                                    fail(vm, why2);
                                    ok = 0;
                                    break;
                                }
                            } else if ((tk2 >> 24) == 0xF0u) {
                                /* The binding is a whole INSTANTIATION -- `Foo<Bar<int>>` binds a
                                 * generic record (0xF0|index into g_grec), which has no token of
                                 * its own. `typeof(T)` still has to answer with that closed type,
                                 * and mk_type_token_inst is the maker for a handle that carries
                                 * its arguments. */
                                int gi2 = (int)(tk2 & 0x00FFFFFFu);
                                if (gi2 < 0 || gi2 >= g_ngrec) {
                                    fail(vm, "ldtoken !T: a generic record index past the table");
                                    ok = 0;
                                    break;
                                }
                                wobj *ttg = mk_type_token_inst(vm, rt, g_grec[gi2].klass,
                                                               g_grec[gi2].kimg, g_grec[gi2].a,
                                                               g_grec[gi2].aimg, g_grec[gi2].n);
                                if (!ttg) { fail(vm, "out of memory"); ok = 0; break; }
                                f.st[f.sp++] = ref_of(ttg);
                                break;
                            } else {
                                snprintf(why2, sizeof why2, "ldtoken !T: the bound argument is not a "
                                         "type this runtime can name (encoding 0x%02X)",
                                         (unsigned)(tk2 >> 24));
                                fail(vm, why2);
                                ok = 0;
                                break;
                            }
                            wobj *tt4 = mk_type_token(vm, rt, brow, bimg);
                            if (!tt4) { fail(vm, "out of memory"); ok = 0; break; }
                            if (!bplain) tt4->pri = 1;
                            f.st[f.sp++] = ref_of(tt4);
                            break;
                        }
                        if (sn2 >= 2 && sb2[0] == 0x1D) {
                            /* `ldtoken int32[]`: an SZARRAY TypeSpec. The element is what the
                             * handle needs -- the array's own name is the element's name plus
                             * "[]" -- so the marker records the element type and says with pri 2
                             * that it is the array of it. */
                            size_t eo = 1;
                            int8_t ei2 = 0;
                            uint32_t el = decode_type_arg(vm, sb2, sn2, &eo, &ei2);
                            if (!el) {
                                fail(vm, "ldtoken of an array whose element type cannot be named");
                                ok = 0;
                                break;
                            }
                            uint32_t erow = 0;
                            int eimg = (int)vm->cur;
                            int gotel = 0;
                            if ((el >> 24) == 0x02u) { erow = el & 0x00FFFFFFu; gotel = 1; }
                            else if ((el >> 24) == 0x01u) {
                                char ew[160];
                                ew[0] = 0;
                                gotel = type_row_of_typeref(vm, el & 0x00FFFFFFu, &erow, &eimg,
                                                            ew, sizeof ew);
                            } else if ((el >> 24) == 0xFFu) {
                                static const struct { uint8_t e; const char *nm; } eprim[] = {
                                    {0x02, "Boolean"}, {0x03, "Char"}, {0x04, "SByte"},
                                    {0x05, "Byte"}, {0x06, "Int16"}, {0x07, "UInt16"},
                                    {0x08, "Int32"}, {0x09, "UInt32"}, {0x0A, "Int64"},
                                    {0x0B, "UInt64"}, {0x0C, "Single"}, {0x0D, "Double"},
                                    {0x0E, "String"}, {0x1C, "Object"},
                                };
                                const char *enm = NULL;
                                for (size_t q2 = 0; q2 < sizeof eprim / sizeof eprim[0]; q2++)
                                    if (eprim[q2].e == (uint8_t)(el & 0xFF)) enm = eprim[q2].nm;
                                char ewhy[160];
                                ewhy[0] = 0;
                                if (enm)
                                    gotel = type_row_of_name(vm, "System", enm, &erow, &eimg,
                                                             ewhy, sizeof ewhy);
                            }
                            if (!gotel) {
                                fail(vm, "ldtoken of an array whose element type cannot be named");
                                ok = 0;
                                break;
                            }
                            wobj *tt5 = mk_type_token(vm, rt, erow, eimg);
                            if (!tt5) { fail(vm, "out of memory"); ok = 0; break; }
                            tt5->pri = 2;
                            f.st[f.sp++] = ref_of(tt5);
                            break;
                        }
                        if (sn2 < 2 || sb2[0] != 0x15) {
                            if (getenv("WET_TRACE")) {
                                fprintf(stderr, "[ldtoken] typespec %u bytes=", tr);
                                for (size_t i = 0; i < sn2 && i < 8; i++)
                                    fprintf(stderr, "%02X ", sb2[i]);
                                fprintf(stderr, "\n");
                            }
                            snprintf(why2, sizeof why2, "ldtoken of a TypeSpec that is not a generic "
                                     "instantiation: array and byref type handles are not modelled");
                            fail(vm, why2);
                            ok = 0;
                            break;
                        }
                        size_t so2 = 2;
                        uint32_t c2 = 0;
                        int gok2 = 0;
                        if (rd_cu(sb2, sn2, &so2, &c2)) {
                            if ((c2 & 3) == 0) {              /* the open type is a TypeDef here */
                                trow = c2 >> 2;
                                timg = vm->cur;
                                gok2 = 1;
                            } else if ((c2 & 3) == 1) {
                                gok2 = type_row_of_typeref(vm, c2 >> 2, &trow, &timg, why2,
                                                           sizeof why2);
                            } else {
                                snprintf(why2, sizeof why2, "ldtoken of a generic instantiation "
                                         "whose open type is itself a TypeSpec (nested): this "
                                         "runtime stores one row per open type and cannot name it");
                            }
                        }
                        if (!gok2) {
                            if (!why2[0])
                                snprintf(why2, sizeof why2, "ldtoken of a generic instantiation whose "
                                         "open type is not a TypeRef this runtime can resolve");
                            fail(vm, why2);
                            ok = 0;
                            break;
                        }
                        /* ...and its ARGUMENTS, which `IsAssignableFrom` compares: a token that
                         * only knew the open type could not tell `IEquatable<int32>` from
                         * `IEquatable<string>`. */
                        uint32_t gargs[4];
                        int8_t gimgs[4];
                        int gn = 0;
                        {
                            uint32_t argc2 = 0;
                            if (rd_cu(sb2, sn2, &so2, &argc2)) {
                                for (uint32_t ai = 0; ai < argc2 && ai < 4; ai++) {
                                    int8_t aimg2 = 0;
                                    gargs[ai] = decode_type_arg(vm, sb2, sn2, &so2, &aimg2);
                                    gimgs[ai] = aimg2;
                                }
                                gn = (int)(argc2 < 4 ? argc2 : 4);
                            }
                        }
                        wobj *tt3 = mk_type_token_inst(vm, rt, trow, timg, gargs, gimgs, gn);
                        if (!tt3) { fail(vm, "out of memory"); ok = 0; break; }
                        f.st[f.sp++] = ref_of(tt3);
                        break;
                    } else {
                        snprintf(why2, sizeof why2,
                                 "ldtoken of a token kind 0x%02X: only Field, TypeDef, TypeRef and "
                                 "generic-instantiation TypeSpec handles are modelled", tk);
                        fail(vm, why2);
                        ok = 0;
                        break;
                    }
                    wobj *tt2 = mk_type_token(vm, rt, trow, timg);
                    if (!tt2) { fail(vm, "out of memory"); ok = 0; break; }
                    f.st[f.sp++] = ref_of(tt2);
                    break;
                }
            }
            case 0x76: {                                                      /* conv.r.un */
                /* III.1.5: the integer on the stack is read as UNSIGNED and becomes F. A
                 * positive value converts the same either way; a "negative" int32 -- the
                 * top bit set, which C# writes as `(uint)x` -- is 4294967295, not -1. */
                NEED(1);
                wet_ilv v = f.st[--f.sp];
                double d;
                if (v.kind == ILV_I8) d = (double)(uint64_t)as_i(&v);
                else if (v.kind == ILV_I4) d = (double)(uint32_t)(uint64_t)as_i(&v);
                else d = as_d(&v);                  /* already floating: identity */
                f.st[f.sp++] = (wet_ilv){ILV_R8, 0, d};
                break;
            }
            case 0xC6:                                                        /* mkrefany */
                fail(vm, "typed references (mkrefany) are not modelled");
                ok = 0;
                break;
            default:
                snprintf(g_msg, sizeof g_msg, "unsupported opcode 0x%02X at il offset %u", op, pc);
                fail(vm, g_msg);
                ok = 0;
                break;
            }
        } else {
            switch (op) {
            case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: {           /* ceq cgt cgt.un clt clt.un */
                NEED(2);
                wet_ilv b = f.st[--f.sp], a = f.st[--f.sp];
                int take;
                if (is_real(&a) || is_real(&b)) {
                    double x = as_d(&a), y = as_d(&b);
                    take = (op == 0x01) ? (x == y) : (op == 0x02) ? (x > y)
                         : (op == 0x03) ? (x > y) : (x < y);
                } else {
                    int64_t x = as_i(&a), y = as_i(&b);
                    int wide = (a.kind == ILV_I8 || b.kind == ILV_I8);
                    if (!wide) { x = i4(x); y = i4(y); }
                    if (op == 0x01) take = (x == y);
                    else if (op == 0x02) take = (x > y);
                    else if (op == 0x03) take = ((uint64_t)x > (uint64_t)y);
                    else if (op == 0x04) take = (x < y);
                    else take = ((uint64_t)x < (uint64_t)y);
                }
                push_i4(&f, take ? 1 : 0);
                break;
            }
            case 0x09: f.st[f.sp++] = copy_val(vm, rt, f.arg[(int)in.imm]); break;   /* ldarg  */
            case 0x0A: f.st[f.sp++] = addr_of(&f.arg[(int)in.imm]); break;     /* ldarga */
            case 0x0B: NEED(1); f.arg[(int)in.imm] = copy_val(vm, rt, f.st[--f.sp]); break; /* starg */
            case 0x0C: f.st[f.sp++] = copy_val(vm, rt, f.loc[(int)in.imm]); break;   /* ldloc  */
            case 0x0D: f.st[f.sp++] = addr_of(&f.loc[(int)in.imm]); break;     /* ldloca */
            case 0x0E: NEED(1); f.loc[(int)in.imm] = copy_val(vm, rt, f.st[--f.sp]); break; /* stloc */
            case 0x15: {                                                      /* initobj */
                /* CIL: initobj takes the ADDRESS of the destination (III.4.9), so this zeroes
                 * through the pointer. For a struct the destination slot gets a fresh zeroed
                 * wobj, which is what makes the following ldfld/ldflda meaningful. */
                NEED(1);
                wet_ilv *cell = cell_of(&f.st[f.sp - 1]);
                f.sp--;
                if (!cell) { fail(vm, "initobj on a value that is not a managed pointer"); ok = 0; break; }
                /* The token may be a TYPEREF into another image: `default(Guid)` is
                 * `ldloca; initobj [mscorlib]System.Guid`, and reading only the 0x02 TypeDef form
                 * left the local holding an I4 zero, so the value type was a plain integer and the
                 * following `constrained.` call found a null where it expected a struct. */
                uint32_t t = 0;
                int timg2 = (int)vm->cur;
                int got2 = type_row_any(vm, in.token, &t, &timg2);
                if (!got2 && (in.token >> 24) == 0x1B) {
                    /* A TYPESPEC destination: `initobj IEnumerator<!1>` clears a generic field
                     * whose type is only known through a generic instantiation. Resolving the
                     * spec names the real type, and a reference type's default is null. */
                    uint32_t t3 = 0;
                    int i3 = (int)vm->cur;
                    if (open_type_of_token(vm, in.token, &t3, &i3)) {
                        t = t3;
                        timg2 = i3;
                        got2 = 1;
                    }
                }
                if (!got2 && (in.token >> 24) == 0x1B && vm->ntarg > 0) {
                    /* `initobj !T` written as a TYPESPEC whose blob is just `13 00` (VAR 0) --
                     * which is how `t[i] = default(T)` inside a generic type is emitted. The
                     * open_type resolver answers 0 for a variable (it is not a type), so the
                     * destination got an ILV_I4 zero and every `T[]` element read as 0 rather
                     * than null: `Console.WriteLine(o)` on it printed "0". */
                    const uint8_t *tb5 = NULL;
                    size_t tn5 = 0;
                    if (wet_netmeta_typespec_blob(vm->buf, vm->len, in.token & 0xFFFFFFu, &tb5, &tn5) &&
                        tn5 > 0 && (tb5[0] == 0x13 || tb5[0] == 0x1E)) {
                        size_t ov5 = 1;
                        uint32_t vi5 = 0;
                        if (rd_cu(tb5, tn5, &ov5, &vi5)) {
                            for (int fq5 = vm->ntarg - 1; fq5 >= 0 && !got2; fq5--) {
                                if (vi5 < (uint32_t)vm->targ[fq5].n && vm->targ[fq5].t[vi5]) {
                                    uint32_t tk5 = vm->targ[fq5].t[vi5];
                                    if ((tk5 >> 24) == 0x01 || (tk5 >> 24) == 0x02) {
                                        t = tk5; timg2 = (int)vm->cur; got2 = 1;
                                    } else if ((tk5 >> 24) == 0xFF) {
                                        *cell = (wet_ilv){ILV_I4, 0, 0};
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
                if (!got2 && ((in.token >> 24) == 0x13 || (in.token >> 24) == 0x1E)) {
                    /* `initobj !T` -- `default(T)` inside a generic type. The token names the
                     * VARIABLE, and only the binding says whether the default is null or a zeroed
                     * struct. Without this the slot received an ILV_I4 zero, so `t[i] = default(T)`
                     * over a `T[]` left every element reading as non-null: `new Foo<X>(2)` printed
                     * an X instance where the CLR prints NULL. */
                    uint32_t vi4 = in.token & 0x00FFFFFFu;
                    for (int fr4 = 0; fr4 < vm->ntarg && !got2; fr4++) {
                        if (vi4 >= (uint32_t)vm->targ[fr4].n) continue;
                        uint32_t tk4 = vm->targ[fr4].t[vi4];
                        uint32_t tb4 = (tk4 >> 24) & 0xFF;
                        if (tb4 == 0x01 || tb4 == 0x02) {
                            t = tk4; timg2 = (int)vm->cur; got2 = 1;
                        }
                    }
                }
                if (got2 && t >= 1) {
                    wet_rt *trt = rt_for(vm, timg2);
                    if (trt && t <= (uint32_t)trt->ntypes && trt->isval[t]) {
                        int32_t n = trt->ninst[t];
                        wobj *z = obj_new(vm, trt, WOBJ_VAL, t, n > 0 ? n : 1, 0);
                        if (!z) { fail(vm, "out of memory"); ok = 0; break; }
                        z->img = (uint8_t)timg2;
                        *cell = ref_of(z);
                        break;
                    }
                }
                /* A NULL REFERENCE, not an I4 0: the comment already said so, and an I4 zero in a
                 * reference slot is what made `t[i] = default(T)` over `T[]` read as non-null once a
                 * value stored into a reference array is boxed. */
                *cell = (wet_ilv){ILV_REF, 0, 0};
                break;
            }
            case 0x1C: {                                                      /* sizeof   */
                uint32_t t = in.token & 0x00FFFFFFu;
                if (((in.token >> 24) & 0xFF) != 0x02) {
                    fail(vm, "sizeof of a type outside this assembly");
                    ok = 0; break;
                }
                wet_layout L;
                memset(&L, 0, sizeof L);
                if (!wet_layout_type(vm->buf, vm->len, t, &L) || L.refused) {
                    snprintf(g_msg, sizeof g_msg, "sizeof: %s",
                             L.refused ? L.why : "no layout");
                    fail(vm, g_msg);
                    ok = 0; break;
                }
                push_i4(&f, L.size);
                break;
            }
            case 0x1E:                                                        /* readonly. */
                /* A marker: it constrains what the JIT may do with a byref, not what the
                 * value is, so a byte-copying interpreter has nothing to enforce. */
                break;
            case 0x12: case 0x13:                                             /* unaligned. volatile. */
                /* Markers with no effect in a single-threaded interpreter: `unaligned.` is a
                 * hint to the JIT, and `volatile.` constrains memory ordering that one
                 * thread cannot observe. Recorded rather than silently ignored. */
                break;
            case 0x14:                                                        /* tail. */
                /* Treated as a normal call: the result is the same, but a tail-recursive
                 * loop will hit the call-depth limit instead of running in constant stack. */
                break;
            case 0x1A: {                                                      /* rethrow  */
                if (!f.has_cur_exc) { fail(vm, "rethrow outside a catch handler"); ok = 0; break; }
                uint32_t npc = pc;
                int h = eh_throw(vm, rt, &f, pc, f.cur_exc, &npc);
                if (h < 0) { ok = 0; break; }
                if (h == 0) { esc = f.cur_exc; ok = 3; break; }
                pc = npc;
                continue;
            }
            case 0x06:                                                        /* ldftn */
                /* The same value as ldvirtftn -- the token -- plus one bit that says which one it
                 * was. `ldftn` names a SLOT: `base.Foo` compiles to `ldftn X::Foo`, and the
                 * delegate it builds must run X::Foo even when the receiver's runtime type
                 * overrides it. Without the bit the two are indistinguishable at `newobj`, and
                 * the invoke path resolves every delegate through the receiver's chain -- which
                 * answers the override and turns `base.Foo` into a silent wrong value (test-283
                 * returned 0 where the reference answers 1). */
                push_i4(&f, (int64_t)((uint32_t)in.token | 0x80000000u));
                break;
            case 0x07:                                                        /* ldvirtftn */
                /* The same VALUE as ldftn -- the token -- and the difference is a promise: ldvirtftn
                 * says the slot is virtual, so the call must go to the receiver's runtime type. A
                 * delegate built from it holds (target, token), and this runtime resolves the token
                 * on the receiver's chain at INVOKE time, so `G g = new G(b.F);` where b holds a D
                 * prints D. A reader that bound the token statically would print B -- this is
                 * measured, not assumed. */
                push_i4(&f, (int64_t)in.token);
                break;
            case 0x16:                                                        /* constrained. */
                constrained_tok = in.token;
                break;
            case 0x0F: {                                                      /* localloc */
                NEED(1);
                int64_t nb = as_i(&f.st[--f.sp]);
                if (nb < 0 || nb > (1 << 24)) { fail(vm, "localloc of an implausible size"); ok = 0; break; }
                if (vm->nraw >= (int)(sizeof vm->raw / sizeof vm->raw[0])) {
                    fail(vm, "more live stackalloc buffers than this runtime tracks (64)");
                    ok = 0;
                    break;
                }
                void *q = calloc((size_t)nb + 1, 1);
                if (!q) { fail(vm, "out of memory in localloc"); ok = 0; break; }
                vm->raw[vm->nraw++] = q;
                f.st[f.sp].kind = ILV_RAW;
                f.st[f.sp].i = (int64_t)(intptr_t)q;
                f.st[f.sp].d = 0;
                f.sp++;
                break;
            }
            default:
                snprintf(g_msg, sizeof g_msg, "unsupported prefixed opcode FE%02X at il offset %u",
                         op, pc);
                fail(vm, g_msg);
                ok = 0;
                break;
            }
        }
#undef NEED
        if (ok == 1) pc = next;
        if (ok == 2) { ok = 1; break; }
    }

    if (ok == 0 && getenv("WET_TRACE"))
        fprintf(stderr, "[stop] method row=%u at il offset %u: %s\n", row, pc,
                vm->error ? vm->error : "(no reason)");
    vm->depth--;
    if (ok == 3) {
        if (trace_on()) fprintf(stderr, "[esc] row=%u at il_%04X depth=%d\n", row, pc, vm->depth);
        vm->exc_escaped = 1;
        vm->exc_value = esc;
        return 2;
    }
    if (ok != 1 && ok != 2 && !vm->error) { fail(vm, "run failed"); return 0; }
    /* a body may also end by falling off the end; CIL requires ret, so treat that as an
     * error rather than inventing a value */
    if (!have_ret) { fail(vm, "body ended without ret"); return 0; }
    if (result) *result = ret;
    return 1;
}

void wet_ilvm_free(wet_ilvm *vm) {
    if (!vm || !vm->rt) return;
    wet_rt *rt = (wet_rt *)vm->rt;
    /* The comparer singletons are process-wide (the CLR's are too, per instantiation) but their
     * objects live on THIS runtime's heap, so the cache cannot outlive it. */
    g_ndefcmp = 0;
    g_ordinal_cmp = NULL;
    /* The intern pool holds OBJECT POINTERS into this runtime's heap, and it is process-wide:
     * after a free, the next runtime that interns the same text handed back a dangling pointer
     * from the previous one -- which read as "ToString on an object whose type row is not in any
     * loaded image's metadata" for a program that had just run correctly on its own. A host that
     * runs several assemblies in one process (tools/runmain --batch, a REPL) sees this on the
     * second program. */
    for (int i = 0; i < g_nintern; i++) g_intern[i] = NULL;
    g_nintern = 0;
    memset(g_defcmp, 0, sizeof g_defcmp);
    for (int i = 0; i < rt->nheap; i++) {
        free(rt->heap[i]->dims);
        free(rt->heap[i]);
    }
    free(rt->heap);
    if (rt->statics) {
        for (uint32_t t = 0; t <= rt->ntypes; t++) free(rt->statics[t]);
        free(rt->statics);
    }
    free(rt->finst);
    for (int i = 0; i < rt->nsblk; i++) free(rt->sblk[i].cells);
    free(rt->sblk);
    free(rt->types);
    free(rt->ext);
    free(rt->ninst);
    free(rt->nstat);
    free(rt->bslot);
    free(rt->fslot);
    free(rt->fdecl);
    free(rt->fstatic);
    free(rt->isval);
    free(rt);
    vm->rt = NULL;
}

int wet_ilvm_call(wet_ilvm *vm, uint32_t method_row, const wet_ilv *args, int nargs,
                  wet_ilv *result) {
    if (!vm || !vm->buf) return 0;
    if (vm->budget <= 0) vm->budget = 100000;
    return run(vm, method_row, args, nargs, result);
}
