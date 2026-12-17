/* wet_ilvm_core.c -- the interpreter's runtime core: the per-image method cache, field
 * layout and inherited-slot resolution, the explicit-layout scalar accessors, and the
 * process-wide string interning pool, plus the small runtime helpers they share (refusals,
 * the WET_* switch cache, the ILV scalar accessors, the image/rt accessors the layout code
 * switches through).
 *
 * wet_ilvm.c keeps the interpreter loop, the BCL type implementations and the reflection
 * surface; this file holds the machinery those call into. Every type it works with (wet_ilvm,
 * wet_rt, wobj, wet_ilv, wet_netmeta_*) is opaque/defined in wet_ilvm_internal.h, so the module
 * is self-contained apart from that header and wet_clilayout.h (wet_layout_is_value_type).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wet_ilvm_internal.h"
#include "wet_clilayout.h"

/* The first refusal wins, and it is COPIED. Storing the caller's pointer looked harmless and
 * was not: `char why[320]` is a stack local in the resolver, and by the time the caller printed
 * the message that frame held a decompressed assembly image -- the run reported
 * "REFUSED: Pf<0x1f>\x8b" instead of the reason. A refusal that cannot outlive its own frame is
 * not a refusal. */

void fail(wet_ilvm *vm, const char *msg) {
    /* A refusal the FRAMEWORK catches is invisible in the transcript: the binder turns it into an
     * error record and the program goes on (or, worse, asks for a resource string). Printing it under
     * the trace is the only way to see the first thing that actually went wrong. */
    if (wet_tr() && !vm->error)
        fprintf(stderr, "[fail] %.200s (method=%u img=%d)\n", msg ? msg : "",
                (unsigned)vm->mrow, (int)vm->mimg);
    if (vm->error) return;
    char *b = vm->errbuf;
    size_t cap = sizeof vm->errbuf;
    if (msg >= b && msg < b + cap) { vm->error = msg; return; }
    snprintf(b, cap, "%s", msg ? msg : "");
    vm->error = b;
}
int is_real(const wet_ilv *v) { return v->kind == ILV_R8; }
double as_d(const wet_ilv *v) { return (v->kind == ILV_R8) ? v->d : (double)v->i; }
int64_t as_i(const wet_ilv *v) { return (v->kind == ILV_R8) ? (int64_t)v->d : v->i; }
/* The methods of a type, all of them. The fixed 256 that every lookup used to pass was not a
 * resource limit, it was a silent edit of the type: System.Convert declares 317 methods, so
 * `ToInt32(string,int)` was never a candidate and the call reported "the method could not be
 * resolved" while the overload sat in the metadata. The stack buffer covers nearly every type and
 * the heap only a span larger than it -- a heap allocation per call measured 2x slower on a
 * call-heavy program, which is why the small case stays on the stack. The caller frees `*out`
 * when it is not `small`. */

/* Method tables are IMMUTABLE once an image is loaded, and the dispatch path asks for the same
 * type's table over and over (measured: 311k methods_of() calls for 142k dispatches in the first
 * 1.8 s of zts9, each re-parsing every MethodDef row of the type and re-copying every name). The
 * table is cached per (image, TypeDef row) and handed out shared; methods_release() is a no-op for
 * a cached table, so the existing "free it if it is not the stack buffer" call sites stay correct.
 * The magic header is what makes release safe: a stack buffer has no header, a cached table does. */
#define WET_MC_MAGIC 0x4D455448u   /* 'METH' */
typedef struct { uint32_t magic; int span; } meth_hdr;
typedef struct { uint64_t key; wet_netmeta_method *ms; int n; const uint8_t *buf; size_t len; } meth_ent;
static meth_ent *g_mc;
static int g_mc_n, g_mc_cap;

static void meth_cache_grow(void) {
    int nc = g_mc_cap ? g_mc_cap * 2 : 1024;
    meth_ent *na = (meth_ent *)calloc((size_t)nc, sizeof *na);
    if (!na) return;
    for (int i = 0; i < g_mc_cap; i++) {
        if (!g_mc[i].key) continue;
        int slot = (int)((g_mc[i].key * 11400714819323198485ull) & (uint64_t)(nc - 1));
        while (na[slot].key) slot = (slot + 1) & (nc - 1);
        na[slot] = g_mc[i];
    }
    free(g_mc);
    g_mc = na;
    g_mc_cap = nc;
}

void methods_release(void *p) {
    if (!p) return;
    meth_hdr *h = (meth_hdr *)p - 1;
    if (h->magic == WET_MC_MAGIC) return;    /* a cached table: shared, never freed by a caller */
    free(p);
}

int methods_of(wet_ilvm *vm, const wet_netmeta_type *ty, wet_netmeta_method *small,
                      wet_netmeta_method **out) { wet_g_prof[0]++;
    (void)small;
    /* The image is not `vm->cur`: callers pass a `ty` that belongs to ANOTHER image's runtime
     * (find_in_image switches back before asking). Derive it from the pointer, or a table cached
     * for one image's row N answers another image's row N -- measured as
     * "type 'System.RuntimeType' declares 0 method(s) of that name and arity". */
    int im9 = vm ? vm->cur : 0;
    { int found9 = img_of_types_ptr(vm, ty); if (found9 >= 0) im9 = found9; }
    /* The key must identify the whole RANGE, not just the row: dispatch also builds SYNTHETIC
     * wet_netmeta_type copies on the stack that carry a row but a different first/last, and
     * keying on the row alone made every one of them share a table (measured: zts9/zzgen243/
     * zzgen250/252/277 NullReferenceException). img:8 row:20 first:18 last:18. */
    static int mcoff = -1;
    if (mcoff < 0) mcoff = getenv("WET_NOMC") != NULL;
    uint64_t key = ((uint64_t)(uint32_t)(im9 + 1) << 56) |
                   ((uint64_t)(ty->row & 0xFFFFFu) << 36) |
                   ((uint64_t)(ty->methods_first & 0x3FFFFu) << 18) |
                   (uint64_t)(ty->methods_last & 0x3FFFFu);
    if (g_mc_cap && !mcoff) {
        int slot = (int)((key * 11400714819323198485ull) & (uint64_t)(g_mc_cap - 1));
        for (int probe = 0; probe < g_mc_cap; probe++) {
            meth_ent *e = &g_mc[(slot + probe) & (g_mc_cap - 1)];
            if (!e->key) break;
            /* A table is only valid for the buffer it was parsed FROM: callers hand methods_of a
             * `ty` from another image while a different image is current, and serving that entry
             * later gave a table of the right TYPE with the wrong names (measured with
             * WET_MCCHECK: same n, different rows). */
            if (e->key == key && e->buf == vm->buf && e->len == vm->len) {
                wet_g_prof[10]++;
                {   /* WET_MCCHECK: prove a cached table still matches the image bytes. */
                    static int chk = -1;
                    if (chk < 0) chk = getenv("WET_MCCHECK") != NULL;
                    if (chk) {
                        wet_netmeta_method tmp[256];
                        wet_netmeta_method *tp = tmp;
                        int span9 = (int)(ty->methods_last - ty->methods_first) + 8;
                        int tn = span9 <= 256 ? wet_netmeta_methods(vm->buf, vm->len, ty, tp, span9) : -1;
                        int bad = (tn < 0 || tn != e->n);
                        for (int q9 = 0; !bad && q9 < tn; q9++)
                            if (tp[q9].row != e->ms[q9].row || strcmp(tp[q9].name, e->ms[q9].name)) bad = 1;
                        if (bad) fprintf(stderr, "[mcheck] MISMATCH type=%s.%s row=%u first=%u last=%u cached_n=%d now_n=%d\n",
                                         ty->ns, ty->name, ty->row, ty->methods_first, ty->methods_last, e->n, tn);
                    }
                }
                *out = e->ms; return e->n;
            }
        }
        wet_g_prof[11]++;
    }
    int span = (int)(ty->methods_last - ty->methods_first) + 8;
    if (span < 8) span = 8;
    meth_hdr *h9 = (meth_hdr *)malloc(sizeof *h9 + (size_t)span * sizeof(wet_netmeta_method));
    if (!h9) { *out = NULL; return 0; }
    h9->magic = 0;
    h9->span = span;
    wet_netmeta_method *ms9 = (wet_netmeta_method *)(h9 + 1);
    int n9 = wet_netmeta_methods(vm->buf, vm->len, ty, ms9, span);
    if (n9 < 0) { free(h9); *out = NULL; return 0; }
    h9->magic = WET_MC_MAGIC;
    if (!g_mc_cap || g_mc_n * 10 > g_mc_cap * 7) meth_cache_grow();
    if (g_mc_cap) {
        int slot = (int)((key * 11400714819323198485ull) & (uint64_t)(g_mc_cap - 1));
        while (g_mc[slot].key && g_mc[slot].key != key) slot = (slot + 1) & (g_mc_cap - 1);
        if (!g_mc[slot].key) {
            g_mc[slot].key = key;
            g_mc[slot].ms = ms9;
            g_mc[slot].n = n9;
            g_mc[slot].buf = vm->buf;
            g_mc[slot].len = vm->len;
            g_mc_n++;
        }
    }
    *out = ms9;
    return n9;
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

/* getenv() is a search of the whole environment block on Windows, and these two flags are read
 * inside the dispatch path -- several times per call. Measured: dtest-005 resolved 21,273
 * dispatches in 30 seconds (about 1.4 ms each) with the environment consulted on every candidate.
 * Read once, here, and never again. */
/* Every WET_* debug switch goes through here: getenv() rescans the whole environment block on
 * Windows, and several of these were consulted per dispatch / per allocation / per scope decode.
 * One cached table, parsed on first use per name. (Value-carrying knobs -- WET_OP_TRACE,
 * WET_BUDGET, WET_TIMEOUT_MS -- keep plain getenv at their single parse sites.) */
int wet_env_flag(const char *name) {
    /* Pointer-keyed: every call site passes a string literal, so identity is the fast path and
     * a linear strcmp scan over the table (the old shape) taxed every IL instruction that
     * consulted a neighbouring switch. Content-equal aliases miss the pointer slot and fall
     * back to the scan, then cache under the caller's pointer. */
    static struct { const char *name; int val; } tab[256];
    static const char *last_name;
    static int last_val;
    if (name == last_name) return last_val;    /* hot switches repeat the same literal consecutively */
    unsigned slot = (unsigned)(((uintptr_t)name * 2654435761ull) >> 24) & 255u;
    for (int probe = 0; probe < 256; probe++) {
        int si = (int)((slot + probe) & 255u);
        if (tab[si].name == name) { last_name = name; last_val = tab[si].val; return tab[si].val; }
        if (!tab[si].name) {
            tab[si].name = name;
            tab[si].val = getenv(name) != NULL;
            last_name = name;
            last_val = tab[si].val;
            return tab[si].val;
        }
        if (!strcmp(tab[si].name, name)) { last_name = name; last_val = tab[si].val; return tab[si].val; }
    }
    last_name = name;
    last_val = getenv(name) != NULL;
    return last_val;
}
int wet_pdbg(void) { static int v = -1; if (v < 0) v = wet_env_flag("WET_PDBG") ? 1 : 0; return v; }
int wet_tr(void)  { static int v = -1; if (v < 0) v = wet_env_flag("WET_TRACE") ? 1 : 0; return v; }
int wet_pil(void) { static int v = -1; if (v < 0) v = wet_env_flag("WET_PREFER_IL") ? 1 : 0; return v; }
/* WET_IEQ7 guards probes on the constrained road, which runs once per virtual call: the getenv
 * itself must not be paid there. */
int ieq7_cached(void) { static int v = -1; if (v < 0) v = wet_env_flag("WET_IEQ7") ? 1 : 0; return v; }


/* ---- string interning ---------------------------------------------------------------
 * The CLR keeps one object per distinct string literal, so reference equality on literals holds
 * across methods and across repeated executions of the same ldstr. The pool is process-wide,
 * like the CLR's, rather than per-VM: two VMs in one process share literals there too.
 */
static wobj **g_intern;
static int g_intern_cap;
static int g_nintern;

wobj *intern_lookup(const uint16_t *u, int n) {
    for (int i = 0; i < g_nintern; i++) {
        wobj *o = g_intern[i];
        if (o->n != n) continue;
        int k = 0;
        while (k < n && (int)o->v[k].i == (int)u[k]) k++;
        if (k == n) return o;
    }
    return NULL;
}

void intern_add(wobj *o) {
    if (g_nintern >= g_intern_cap) {
        int nc = g_intern_cap ? g_intern_cap * 2 : 1024;
        wobj **na = (wobj **)realloc(g_intern, (size_t)nc * sizeof *na);
        if (!na) return;                    /* out of memory: the string still works, uninterned */
        g_intern = na;
        g_intern_cap = nc;
    }
    g_intern[g_nintern++] = o;
}







/* The ILV_* kind a field's declared type occupies on the evaluation stack. A field slot starts
 * zeroed, and a zeroed slot whose kind is ILV_VOID makes `call f()` look like it returned
 * nothing: `static int v; ... return v;` popped an empty stack. The type is in the field's own
 * signature, so read it once here rather than guessing at the point of use. */
int field_kind_of(wet_ilvm *vm, uint32_t sig_idx) {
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
    /* IntPtr/UIntPtr fields carry a VALUETYPE sig (or the native-int element), so they fell
     * through to ILV_REF: `IntPtr.Zero` loaded as a null reference, `box` pushed null, and
     * `(object)IntPtr.Zero is IntPtr` answered False (gtest-415). Storage is native int. */
    if (!strcmp(nm, "System.IntPtr") || !strcmp(nm, "System.UIntPtr") ||
        !strcmp(nm, "native int") || !strcmp(nm, "native uint") ||
        !strcmp(nm, "intptr") || !strcmp(nm, "uintptr")) return ILV_I8;
    if (!strcmp(nm, "float32") || !strcmp(nm, "float64")) return ILV_R8;
    if (!strcmp(nm, "bool") || !strcmp(nm, "char") || !strcmp(nm, "int8") ||
        !strcmp(nm, "uint8") || !strcmp(nm, "int16") || !strcmp(nm, "uint16") ||
        !strcmp(nm, "int32") || !strcmp(nm, "uint32"))
        return ILV_I4;
    if (!strncmp(nm, "valuetype", 9)) return ILV_VOID;   /* a struct's zero, left to its own code */
    return ILV_REF;                                      /* class, string, array, object */
}

/* A field's WIDTH in bytes, from its declared type. field_kind_of answers the ILV kind, and the
 * ILV kind is deliberately coarse -- every small integer is ILV_I4 -- which is exactly why it
 * cannot answer this: an explicit-layout struct overlaps fields of DIFFERENT widths at the same
 * offset (int a @0, byte b1 @0), and storing 4 bytes for b1 would erase a. */
int field_width_of(wet_ilvm *vm, uint32_t sig_idx) {
    const uint8_t *b = NULL;
    size_t n = 0;
    if (!sig_idx || !wet_netmeta_blob(vm->buf, vm->len, sig_idx, &b, &n) || n < 2) return 0;
    wet_sig r;
    memset(&r, 0, sizeof r);
    r.p = b; r.n = n; r.i = 1;
    char nm[WET_SIG_NAME_MAX];
    if (!wet_sig_type(&r, nm, sizeof nm, 0)) return 0;
    if (!strcmp(nm, "bool") || !strcmp(nm, "int8") || !strcmp(nm, "uint8")) return 1;
    if (!strcmp(nm, "char") || !strcmp(nm, "int16") || !strcmp(nm, "uint16")) return 2;
    if (!strcmp(nm, "int32") || !strcmp(nm, "uint32") || !strcmp(nm, "float32")) return 4;
    if (!strcmp(nm, "int64") || !strcmp(nm, "uint64") || !strcmp(nm, "float64") ||
        !strcmp(nm, "native int") || !strcmp(nm, "native uint")) return 8;
    return 0;                 /* a reference or a struct: not a scalar image of bytes */
}

/* Read a scalar of `w` bytes at `off` out of an explicit-layout struct and answer it as the
 * ILV kind the field's declaration implies. Little-endian, which is the only layout this
 * runtime claims. */
int xb_load(const wobj *o, uint32_t off, int w, uint8_t kind, wet_ilv *out) {
    if (!o->xb || w <= 0 || (uint64_t)off + (uint64_t)w > o->xn) return 0;
    uint64_t bits = 0;
    memcpy(&bits, o->xb + off, (size_t)w);
    memset(out, 0, sizeof *out);
    out->kind = kind;
    if (kind == ILV_R8) {
        double d = 0;
        if (w == 4) { float f2; uint32_t u = (uint32_t)bits; memcpy(&f2, &u, 4); d = f2; }
        else memcpy(&d, &bits, 8);
        out->d = d;
    } else if (kind == ILV_I8) {
        out->i = (int64_t)bits;
    } else {
        int64_t v = (int64_t)bits;
        if (w == 1) v = (int8_t)(uint8_t)bits;      /* sign-extend: these are the CLR's byte */
        else if (w == 2) v = (int16_t)(uint16_t)bits;
        else if (w == 4) v = (int32_t)(uint32_t)bits;
        out->i = v;
    }
    return 1;
}

int xb_store(wobj *o, uint32_t off, int w, const wet_ilv *v) {
    if (!o->xb || w <= 0 || (uint64_t)off + (uint64_t)w > o->xn) return 0;
    uint64_t bits = 0;
    if (v->kind == ILV_R8) {
        if (w == 4) { float f2 = (float)v->d; uint32_t u; memcpy(&u, &f2, 4); bits = u; }
        else memcpy(&bits, &v->d, 8);
    } else bits = (uint64_t)as_i(v);
    memcpy(o->xb + off, &bits, (size_t)w);
    return 1;
}

/* A TypeDef with ExplicitLayout (0x10) stores its fields as BYTES at FieldLayout offsets; every
 * other type keeps one slot per field. */
int is_explicit_layout(wet_ilvm *vm, uint32_t trow) {
    if (!trow) return 0;
    /* The per-image type table rt_build already filled carries the flags; reading the row
     * back through metadata per field access dominated binder-heavy sampling. */
    wet_rt *rt = rt_get(vm);
    if (rt && rt->types && trow <= (uint32_t)rt->ntypes)
        return (rt->types[trow - 1].flags & 0x10u) != 0;
    wet_netmeta_type ty;
    memset(&ty, 0, sizeof ty);
    if (!wet_netmeta_type_at(vm->buf, vm->len, trow, &ty)) return 0;
    return (ty.flags & 0x10u) != 0;            /* TypeAttributes.ExplicitLayout */
}

const char *g_rtb_why = "?";
int rt_build(wet_ilvm *vm, wet_rt *rt) {
    wet_netmeta m;
    if (!wet_netmeta_parse(vm->buf, vm->len, &m)) {
        g_rtb_why = "parse";
        return 0;
    }
    rt->ntypes = m.nrows_typedef;
    rt->nfields = m.nrows_field;
    rt->nmethods = m.nrows_methoddef;
    rt->mc = (rt_mc *)calloc((size_t)rt->nmethods + 1, sizeof(rt_mc));   /* NULL ok: caches are an optimisation, rt.caches null-check at every use */
    size_t nt = (size_t)rt->ntypes + 1, nf = (size_t)rt->nfields + 1;
    size_t nm2 = (size_t)rt->nmethods + 1;
    rt->types = (wet_netmeta_type *)calloc(nt, sizeof *rt->types);
    rt->ext = (uint32_t *)calloc(nt, sizeof *rt->ext);
    rt->ninst = (int32_t *)calloc(nt, sizeof *rt->ninst);
    rt->nstat = (int32_t *)calloc(nt, sizeof *rt->nstat);
    rt->bslot = (int32_t *)malloc(nt * sizeof *rt->bslot);
    rt->fslot = (int16_t *)calloc(nf, sizeof *rt->fslot);
    rt->fdecl = (uint32_t *)calloc(nf, sizeof *rt->fdecl);
    rt->mtype = (uint32_t *)calloc(nm2, sizeof *rt->mtype);
    rt->fstatic = (uint8_t *)calloc(nf, sizeof *rt->fstatic);
    rt->fkind = (uint8_t *)calloc(nf, sizeof *rt->fkind);
    rt->fsig = (uint32_t *)calloc(nf, sizeof *rt->fsig);
    rt->finst = (uint64_t *)calloc(nf, sizeof *rt->finst);
    rt->isval = (int8_t *)calloc(nt, sizeof *rt->isval);
    rt->cinited = (uint8_t *)calloc(nt, sizeof *rt->cinited);
    rt->cinit_busy = (uint8_t *)calloc(nt, sizeof *rt->cinit_busy);
    rt->statics = (wet_ilv **)calloc(nt, sizeof *rt->statics);
    if (!rt->types || !rt->ext || !rt->ninst || !rt->nstat || !rt->bslot || !rt->fslot ||
        !rt->fdecl || !rt->mtype || !rt->fstatic || !rt->fkind || !rt->finst || !rt->isval || !rt->statics ||
        !rt->cinited || !rt->cinit_busy) { g_rtb_why = "oom"; return 0; }
    for (size_t i = 0; i < nt; i++) rt->bslot[i] = -1;

    int got = wet_netmeta_types(vm->buf, vm->len, rt->types, (int)rt->ntypes);
    if (got <= 0) {
        g_rtb_why = "types";
        return 0;
    }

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
                rt->fsig[fs[k].row] = fs[k].sig_idx;
                rt->fdecl[fs[k].row] = row;
                rt->fstatic[fs[k].row] = (uint8_t)is_static;
                rt->fslot[fs[k].row] = (int16_t)(is_static ? stat++ : inst++);
            }
            ffirst += (uint32_t)n;
        }
        rt->ninst[row] = inst;
        rt->nstat[row] = stat;
        /* MethodDef -> declaring type, from the range the TypeDef already carries. */
        for (uint32_t mrow = rt->types[i].methods_first;
             mrow && mrow <= rt->types[i].methods_last && mrow <= rt->nmethods; mrow++)
            rt->mtype[mrow] = row;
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
        /* Walk rt->ext first: the metadata re-read per type (extends token + name lookup per
         * hop) dominated rt_build for mscorlib (measured: half the reflection-only probe's
         * whole second). The walk ends at System.Object (reference) or System.ValueType/Enum
         * (value); only a chain that leaves this image inconclusively (ext == 0 at a TypeRef /
         * TypeSpec base) pays the metadata walk. */
        uint32_t cur = t;
        int verdict = -1;
        for (int hop = 0; hop < 32 && cur && cur <= rt->ntypes; hop++) {
            const wet_netmeta_type *cy = &rt->types[cur - 1];
            if (!strcmp(cy->ns, "System")) {
                if (!strcmp(cy->name, "ValueType") || !strcmp(cy->name, "Enum")) { verdict = 1; break; }
                if (!strcmp(cy->name, "Object")) { verdict = 0; break; }
            }
            cur = rt->ext[cur];
        }
        rt->isval[t] = (int8_t)(verdict >= 0 ? verdict : wet_layout_is_value_type(vm->buf, vm->len, t));
    }
    return 1;
}

wet_rt *rt_get(wet_ilvm *vm) {
    if (vm->rt) return (wet_rt *)vm->rt;
    /* The slot is authoritative when vm->rt was dropped by a switch through a NULL slot:
     * rebuilding mscorlib's tables per lookup was measured at 281 builds / ~4GB in
     * dtest-035 (slot stores lost across intrinsic switch/restore pairs). */
    if (vm->cur >= 0 && vm->cur < vm->nimg && vm->img[vm->cur].rt &&
        ((wet_rt *)vm->img[vm->cur].rt)->for_buf == vm->buf) {
        vm->rt = vm->img[vm->cur].rt;
        return (wet_rt *)vm->rt;
    }
    wet_rt *rt = (wet_rt *)calloc(1, sizeof *rt);
    if (!rt) return NULL;
    if (!rt_build(vm, rt)) {
        if (wet_tr()) fprintf(stderr, "[rtbuild] build failed (%s) for image %d len=%zu\n", g_rtb_why, (int)vm->cur, vm->len);
        free(rt);
        return NULL;
    }
    rt->for_buf = vm->buf;
    vm->rt = rt;
    /* Cache into the slot NOW, not at the next img_switch: a build whose only reference
     * is vm->rt is lost if an img_switch to this same image runs first (it reloads
     * vm->rt from the still-NULL slot) -- measured: rt_build(mscorlib) ran 281 times in
     * dtest-035, ~4GB of leaked tables, because method_by_row's rt_for(cur) path built
     * through here and the slot stayed NULL across intrinsic calls that switch away and
     * back through paths that never stored it. */
    if (vm->cur >= 0 && vm->cur < vm->nimg && rt->for_buf == vm->img[vm->cur].buf)
        vm->img[vm->cur].rt = rt;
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
/* Read the trace flag ONCE. getenv() inside the TypeDef loop -- 3,356 rows per image per name
 * lookup -- cost 56x: gtest-etree-05 went 146ms -> 8,241ms when the trace was added. */
int ts_trace_on(void) {
    static int v = -1;
    if (v < 0) v = wet_env_flag("WET_TS") != NULL;
    return v;
}


int32_t own_slots(wet_ilvm *vm, uint32_t trow) {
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

int32_t base_slots(wet_ilvm *vm, wet_rt *rt, int img, uint32_t t) {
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
    if (wet_env_flag("WET_PDBG") && img == 3 && (t == 216 || t == 230 || t == 158))
        fprintf(stderr, "[bslot] t=%u total=%d ninst=%d tok=0x%08X\n", (unsigned)t, (int)total,
                (int)rt->ninst[t], (unsigned)tok);
    if (img != save) img_switch(vm, save);
    return total;
}

/* The (row, image) a TypeRef names. A name that matches more than one type in an image is
 * refused rather than guessed at -- nested types share their own name with their cousins. */
int type_row_of_name(wet_ilvm *vm, const char *tns, const char *tnm, uint32_t *row_out,
                    int *img_out, char *why, size_t whycap) { wet_g_prof[1]++;
    /* Per-image (ns,name) hash index: no image switch and no table scan per lookup. The
     * ambiguity rule is unchanged -- hits are counted across every loaded image and only a
     * unique hit answers. */
    int hits = 0;
    for (int k = 0; k < vm->nimg; k++) {
        if (vm->img[k].binder == 2) continue;   /* synthetic DynamicMethod image: its placeholder
                                                   * "System.Object" TypeDef must not make every
                                                   * real lookup ambiguous */
        uint32_t r = 0;
        int c = wet_netmeta_find_type(vm->img[k].buf, vm->img[k].len, tns, tnm, &r);
        if (!c) continue;
        hits += c;
        *row_out = r;
        *img_out = k;
        if (wet_tr())
            fprintf(stderr, "[typename] '%s.%s' hit img=%d row=%u\n", tns, tnm, k, r);
    }
    if (hits == 1) return 1;
    if (why && whycap)
        snprintf(why, whycap, hits ? "%s.%s names %d types: the type handle is ambiguous"
                                   : "%s.%s is not defined in any loaded image", tns, tnm, hits);
    return 0;
}

/* Drop the method cache. wet_ilvm_free calls this: cached tables own heap buffers built from
 * a VM's image bytes, and the next program in a batch must not inherit another program's
 * method rows (measured: a stale table answered a type with the right name and the wrong
 * methods). A cached table is shared, so every entry's buffer is freed here and the table
 * itself zeroed; a stack buffer has no magic header and is not ours to free. */
void methods_cache_reset(void) {
    for (int i = 0; i < g_mc_cap; i++) if (g_mc[i].key) free(g_mc[i].ms);
    if (g_mc) memset(g_mc, 0, (size_t)g_mc_cap * sizeof *g_mc);
    g_mc_n = 0;
}

/* The intern pool holds OBJECT POINTERS into the runtime's heap, and it is process-wide: after
 * a free, the next runtime that interned the same text must not get a dangling pointer back
 * (measured: "ToString on an object whose type row is not in any loaded image's metadata" on
 * the second program of a batch). The entries are NULLed, not freed -- the objects die with
 * the VM's heap. */
void intern_pool_reset(void) {
    for (int i = 0; i < g_nintern; i++) g_intern[i] = NULL;
    g_nintern = 0;
}
