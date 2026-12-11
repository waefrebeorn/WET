/* wet_netmeta.c -- an ECMA-335 metadata reader.
 *
 * This is the first piece of "sense B" in docs/net-parity.md: not a WPF-shaped UI
 * framework, but the actual .NET substrate. It opens a managed PE file, walks the CLI
 * header to the metadata root (ECMA-335 II.24.2.1), parses the #~ table stream
 * (II.24.2.6) and resolves rows out of TypeDef (0x02) and MethodDef (0x06).
 *
 * Table layouts are transcribed from ECMA-335 Partition II, clause 22. A row size is
 * the sum of its column sizes; a heap index is 2 or 4 bytes per the HeapSizes byte, and
 * a table index is 2 or 4 bytes according to whether the largest referenced table has
 * 65536 or more rows (II.24.2.6).
 *
 * Every read is bounds-checked. A malformed file returns 0 with a reason in `why`.
 */
#include "wet_netmeta.h"
#include "wet_sig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- little-endian reads, all bounds checked ------------------------------------ */

static int rd_u8(const uint8_t *b, size_t n, size_t o, uint32_t *v) {
    if (o + 1 > n) return 0;
    *v = b[o];
    return 1;
}
static int rd_u16(const uint8_t *b, size_t n, size_t o, uint32_t *v) {
    if (o + 2 > n) return 0;
    *v = (uint32_t)b[o] | ((uint32_t)b[o + 1] << 8);
    return 1;
}
static int rd_u32(const uint8_t *b, size_t n, size_t o, uint32_t *v) {
    if (o + 4 > n) return 0;
    *v = (uint32_t)b[o] | ((uint32_t)b[o + 1] << 8) | ((uint32_t)b[o + 2] << 16) |
         ((uint32_t)b[o + 3] << 24);
    return 1;
}
static int rd_u64(const uint8_t *b, size_t n, size_t o, uint64_t *v) {
    uint32_t lo, hi;
    if (!rd_u32(b, n, o, &lo) || !rd_u32(b, n, o + 4, &hi)) return 0;
    *v = (uint64_t)lo | ((uint64_t)hi << 32);
    return 1;
}

/* ---- coded index descriptors ---------------------------------------------------- */

typedef struct {
    uint8_t bits;
    uint8_t ntables;
    uint8_t tables[8];
} wet_coded;

enum {
    T_MODULE = 0x00, T_TYPEREF = 0x01, T_TYPEDEF = 0x02, T_FIELDPTR = 0x03, T_FIELD = 0x04,
    T_METHODPTR = 0x05, T_METHODDEF = 0x06, T_PARAMPTR = 0x07, T_PARAM = 0x08,
    T_INTERFACEIMPL = 0x09, T_MEMBERREF = 0x0A, T_CONSTANT = 0x0B, T_CUSTOMATTRIBUTE = 0x0C,
    T_FIELDMARSHAL = 0x0D, T_DECLSECURITY = 0x0E, T_CLASSLAYOUT = 0x0F, T_FIELDLAYOUT = 0x10,
    T_STANDALONESIG = 0x11, T_EVENTMAP = 0x12, T_EVENTPTR = 0x13, T_EVENT = 0x14,
    T_PROPERTYMAP = 0x15, T_PROPERTYPTR = 0x16, T_PROPERTY = 0x17, T_METHODSEMANTICS = 0x18,
    T_METHODIMPL = 0x19, T_MODULEREF = 0x1A, T_TYPESPEC = 0x1B, T_IMPLMAP = 0x1C,
    T_FIELD_RVA = 0x1D, T_ENCLOG = 0x1E, T_ENCMAP = 0x1F, T_ASSEMBLY = 0x20,
    T_ASSEMBLYPROCESSOR = 0x21, T_ASSEMBLYOS = 0x22, T_ASSEMBLYREF = 0x23,
    T_ASSEMBLYREFPROCESSOR = 0x24, T_ASSEMBLYREFOS = 0x25, T_FILE = 0x26,
    T_EXPORTEDTYPE = 0x27, T_MANIFESTRESOURCE = 0x28, T_NESTEDCLASS = 0x29,
    T_GENERICPARAM = 0x2A, T_METHODSPEC = 0x2B, T_GENERICPARAMCONSTRAINT = 0x2C
};

static const wet_coded CODED_TYPEREF_OR_DEF = {2, 3, {T_TYPEDEF, T_TYPEREF, T_TYPESPEC}};
static const wet_coded CODED_HASCONSTANT = {2, 3, {T_FIELD, T_PARAM, T_PROPERTY}};
static const wet_coded CODED_HASFIELDMARSHAL = {1, 2, {T_FIELD, T_PARAM}};
static const wet_coded CODED_HASDECLSECURITY = {2, 3, {T_TYPEDEF, T_METHODDEF, T_ASSEMBLY}};
static const wet_coded CODED_MEMBERREFPARENT = {3, 4, {T_TYPEDEF, T_TYPEREF, T_MODULE, T_METHODDEF}};
static const wet_coded CODED_HASSEMANTICS = {1, 2, {T_EVENT, T_PROPERTY}};
static const wet_coded CODED_METHODDEF_OR_REF = {1, 2, {T_METHODDEF, T_MEMBERREF}};
static const wet_coded CODED_MEMBERFORWARDED = {1, 2, {T_FIELD, T_METHODDEF}};
static const wet_coded CODED_IMPLEMENTATION = {2, 3, {T_FILE, T_ASSEMBLYREF, T_EXPORTEDTYPE}};
static const wet_coded CODED_CUSTOMATTRIBUTETYPE = {3, 2, {T_METHODDEF, T_MEMBERREF}};
static const wet_coded CODED_TYPEORMETHODDEF = {1, 2, {T_TYPEDEF, T_METHODDEF}};
/* ResolutionScope is its own coded index (II.24.2.6): 2 tag bits over Module, ModuleRef,
 * AssemblyRef, TypeRef. Reusing MemberRefParent's width here is wrong -- it has 3 tag
 * bits, so with enough MemberRef rows it becomes 4 bytes and shifts every TypeRef name. */
static const wet_coded CODED_RESOLUTIONSCOPE = {2, 4, {T_MODULE, T_MODULEREF, T_ASSEMBLYREF, T_TYPEREF}};

/* HasCustomAttribute has 22 candidate tables (II.22). Only its WIDTH matters here, so
 * the list is truncated to the first eight and the width rule is applied over all 22
 * separately in hca_wid(). */
static const uint8_t HCA_TABLES[22] = {
    T_METHODDEF, T_FIELD,  T_TYPEREF,     T_TYPEDEF,   T_PARAM,      T_INTERFACEIMPL,
    T_MEMBERREF, T_MODULE, T_DECLSECURITY, T_PROPERTY, T_EVENT,      T_STANDALONESIG,
    T_MODULEREF, T_TYPESPEC, T_ASSEMBLY,  T_ASSEMBLYREF, T_FILE,    T_EXPORTEDTYPE,
    T_MANIFESTRESOURCE, T_GENERICPARAM,   T_GENERICPARAMCONSTRAINT, T_METHODSPEC};

/* ---- table parsing -------------------------------------------------------------- */

typedef struct {
    uint32_t nrows[64];
    size_t rowsize[64];
    size_t off[64];
    int wide_str, wide_guid, wide_blob;
    const uint8_t *str, *blob, *guid, *us;
    size_t strsz, blobsz, guidsz, ussz;
} deftables;

static size_t idxsz(const deftables *d, int t) {
    return (t >= 0 && d->nrows[t] >= 0x10000u) ? 4u : 2u;
}
/* A coded index is 2 bytes only if the largest row count among the tables it can
 * reference, SHIFTED LEFT BY ITS TAG BITS, still fits in 16 bits (II.24.2.6). Checking
 * the row count alone is wrong and was worth 105,584 bytes of drift on mscorlib: for
 * HasCustomAttribute (5 tag bits) the max table is Param with 38,810 rows, and
 * 38810 << 5 = 1,241,920, so every CustomAttribute row is 12 bytes, not 8. */
static size_t coded_wid(uint32_t maxrows, uint8_t bits) {
    return ((uint64_t)maxrows << bits) >= 0x10000u ? 4u : 2u;
}
static uint32_t max_rows(const deftables *d, const uint8_t *tables, int ntables) {
    uint32_t mx = 0;
    for (int i = 0; i < ntables; i++)
        if (d->nrows[tables[i]] > mx) mx = d->nrows[tables[i]];
    return mx;
}
static size_t codedsz(const deftables *d, const wet_coded *c) {
    return coded_wid(max_rows(d, c->tables, c->ntables), c->bits);
}
static size_t hca_wid(const deftables *d) {
    return coded_wid(max_rows(d, HCA_TABLES, 22), 5);
}

typedef struct { size_t total; } cols;
static void c_u1(cols *c, uint32_t n) { c->total += 1 * n; }
static void c_u2(cols *c, uint32_t n) { c->total += 2 * n; }
static void c_u4(cols *c, uint32_t n) { c->total += 4 * n; }
static void c_str(cols *c, const deftables *d, uint32_t n) { c->total += (d->wide_str ? 4u : 2u) * n; }
static void c_guid(cols *c, const deftables *d, uint32_t n) { c->total += (d->wide_guid ? 4u : 2u) * n; }
static void c_blob(cols *c, const deftables *d, uint32_t n) { c->total += (d->wide_blob ? 4u : 2u) * n; }
static void c_tab(cols *c, const deftables *d, int t, uint32_t n) { c->total += idxsz(d, t) * n; }
static void c_coded(cols *c, const deftables *d, const wet_coded *cd, uint32_t n) {
    c->total += codedsz(d, cd) * n;
}

static void table_rowsizes(deftables *d) {
    for (int t = 0; t < 64; t++) {
        cols c = {0};
        switch (t) {
        case T_MODULE: c_u2(&c,1); c_str(&c,d,1); c_guid(&c,d,1); c_guid(&c,d,1); c_guid(&c,d,1); break;
        case T_TYPEREF: c_coded(&c,d,&CODED_TYPEREF_OR_DEF,1); c_str(&c,d,1); c_str(&c,d,1); break;
        case T_TYPEDEF: c_u4(&c,1); c_str(&c,d,1); c_str(&c,d,1);
                        c_coded(&c,d,&CODED_TYPEREF_OR_DEF,1);
                        c_tab(&c,d,T_FIELD,1); c_tab(&c,d,T_METHODDEF,1); break;
        case T_FIELDPTR: c_tab(&c,d,T_FIELD,1); break;
        case T_FIELD: c_u2(&c,1); c_str(&c,d,1); c_blob(&c,d,1); break;
        case T_METHODPTR: c_tab(&c,d,T_METHODDEF,1); break;
        case T_METHODDEF: c_u4(&c,1); c_u2(&c,1); c_u2(&c,1); c_str(&c,d,1); c_blob(&c,d,1);
                          c_tab(&c,d,T_PARAM,1); break;
        case T_PARAMPTR: c_tab(&c,d,T_PARAM,1); break;
        case T_PARAM: c_u2(&c,1); c_u2(&c,1); c_str(&c,d,1); break; /* ECMA-335 II.22.33: Flags, Sequence, Name ONLY -- there is no Owner column; ownership is the MethodDef.ParamList range (measured on csc images: 6-byte rows parse perfectly, 8-byte rows are garbage) */
        case T_INTERFACEIMPL: c_tab(&c,d,T_TYPEDEF,1); c_coded(&c,d,&CODED_TYPEREF_OR_DEF,1); break;
        case T_MEMBERREF: c_coded(&c,d,&CODED_MEMBERREFPARENT,1); c_str(&c,d,1); c_blob(&c,d,1); break;
        case T_CONSTANT: c_u1(&c,1); c_u1(&c,1); c_coded(&c,d,&CODED_HASCONSTANT,1);
                         c_blob(&c,d,1); break;
        case T_CUSTOMATTRIBUTE: c.total += hca_wid(d) + codedsz(d,&CODED_CUSTOMATTRIBUTETYPE);
                                c_blob(&c,d,1); break;
        case T_FIELDMARSHAL: c_coded(&c,d,&CODED_HASFIELDMARSHAL,1); c_blob(&c,d,1); break;
        case T_DECLSECURITY: c_u2(&c,1); c_coded(&c,d,&CODED_HASDECLSECURITY,1); c_blob(&c,d,1); break;
        case T_CLASSLAYOUT: c_u2(&c,1); c_u4(&c,1); c_tab(&c,d,T_TYPEDEF,1); break;
        case T_FIELDLAYOUT: c_u4(&c,1); c_tab(&c,d,T_FIELD,1); break;
        case T_STANDALONESIG: c_blob(&c,d,1); break;
        case T_EVENTMAP: c_tab(&c,d,T_TYPEDEF,1); c_tab(&c,d,T_EVENT,1); break;
        case T_EVENTPTR: c_tab(&c,d,T_EVENT,1); break;
        case T_EVENT: c_u2(&c,1); c_str(&c,d,1); c_coded(&c,d,&CODED_TYPEREF_OR_DEF,1); break;
        case T_PROPERTYMAP: c_tab(&c,d,T_TYPEDEF,1); c_tab(&c,d,T_PROPERTY,1); break;
        case T_PROPERTYPTR: c_tab(&c,d,T_PROPERTY,1); break;
        case T_PROPERTY: c_u2(&c,1); c_str(&c,d,1); c_blob(&c,d,1); break;
        case T_METHODSEMANTICS: c_u2(&c,1); c_tab(&c,d,T_METHODDEF,1);
                                c_coded(&c,d,&CODED_HASSEMANTICS,1); break;
        case T_METHODIMPL: c_tab(&c,d,T_TYPEDEF,1); c_coded(&c,d,&CODED_METHODDEF_OR_REF,1);
                           c_coded(&c,d,&CODED_METHODDEF_OR_REF,1); break;
        case T_MODULEREF: c_str(&c,d,1); break;
        case T_TYPESPEC: c_blob(&c,d,1); break;
        case T_IMPLMAP: c_u2(&c,1); c_coded(&c,d,&CODED_MEMBERFORWARDED,1); c_str(&c,d,1);
                        c_tab(&c,d,T_MODULEREF,1); break;
        case T_FIELD_RVA: c_u4(&c,1); c_tab(&c,d,T_FIELD,1); break;
        case T_ENCLOG: c_u4(&c,1); c_u4(&c,1); break;
        case T_ENCMAP: c_u4(&c,1); break;
        case T_ASSEMBLY: c_u4(&c,1); c_u2(&c,1); c_u2(&c,1); c_u2(&c,1); c_u2(&c,1);
                         c_u4(&c,1); c_blob(&c,d,1); c_str(&c,d,1); c_str(&c,d,1); break;
        case T_ASSEMBLYPROCESSOR: c_u4(&c,1); break;
        case T_ASSEMBLYOS: c_u4(&c,1); c_u4(&c,1); c_u4(&c,1); break;
        case T_ASSEMBLYREF: c_u2(&c,1); c_u2(&c,1); c_u2(&c,1); c_u2(&c,1); c_u4(&c,1);
                            c_blob(&c,d,1); c_str(&c,d,1); c_str(&c,d,1); c_blob(&c,d,1); break;
        case T_ASSEMBLYREFPROCESSOR: c_u4(&c,1); c_tab(&c,d,T_ASSEMBLYREF,1); break;
        case T_ASSEMBLYREFOS: c_u4(&c,1); c_u4(&c,1); c_u4(&c,1); c_tab(&c,d,T_ASSEMBLYREF,1); break;
        case T_FILE: c_u4(&c,1); c_str(&c,d,1); c_blob(&c,d,1); break;
        case T_EXPORTEDTYPE: c_u4(&c,1); c_u4(&c,1); c_str(&c,d,1); c_str(&c,d,1);
                             c_coded(&c,d,&CODED_IMPLEMENTATION,1); break;
        case T_MANIFESTRESOURCE: c_u4(&c,1); c_u4(&c,1); c_str(&c,d,1);
                                 c_coded(&c,d,&CODED_IMPLEMENTATION,1); break;
        case T_NESTEDCLASS: c_tab(&c,d,T_TYPEDEF,1); c_tab(&c,d,T_TYPEDEF,1); break;
        case T_GENERICPARAM: c_u2(&c,1); c_u2(&c,1); c_coded(&c,d,&CODED_TYPEORMETHODDEF,1);
                             c_str(&c,d,1); break;
        case T_METHODSPEC: c_coded(&c,d,&CODED_METHODDEF_OR_REF,1); c_blob(&c,d,1); break;
        case T_GENERICPARAMCONSTRAINT: c_tab(&c,d,T_GENERICPARAM,1);
                                       c_coded(&c,d,&CODED_TYPEREF_OR_DEF,1); break;
        default: c.total = 0; break;
        }
        d->rowsize[t] = c.total;
    }
}

/* ---- PE + CLI header ------------------------------------------------------------ */

typedef struct { uint32_t va, vsize, rawptr, rawsize; } pesec;

static int rva_to_off(const pesec *secs, int nsec, uint32_t rva, size_t filesz, size_t *out) {
    for (int i = 0; i < nsec; i++) {
        const pesec *s = &secs[i];
        uint32_t span = s->vsize ? s->vsize : s->rawsize;
        if (rva >= s->va && rva < s->va + span) {
            size_t o = (size_t)s->rawptr + (rva - s->va);
            if (o < filesz) { *out = o; return 1; }
            return 0;
        }
    }
    if (rva < filesz) { *out = rva; return 1; }
    return 0;
}

typedef struct {
    deftables d;
    const uint8_t *tbl;
    size_t tblsz;
    const uint8_t *buf;
    size_t len;
    uint16_t machine;
    uint32_t nstreams;
} netimg;

static int net_parse(const uint8_t *b, size_t n, netimg *img, const char **why);

/* ---- the parse cache -------------------------------------------------------------
 * net_parse() walks the DOS/COFF/CLI headers and the whole table stream: 31 row counts, every
 * row size, every heap offset. Every accessor used to do that again, so one field lookup inside a
 * loop re-parsed the assembly and 500 interpreted calls re-parsed mscorlib 500 times. Measured
 * with WET_TRACE: 140,106 cache hits for a 20,000-call benchmark, 1 parse.
 *
 * Entries are validated by buffer address, length and the first 64 bytes: address and length
 * alone collide when a caller frees one image and loads another at the same address, and a stale
 * table offset would then point into unrelated bytes.
 */
typedef struct {
    const uint8_t *buf;
    size_t len;
    uint8_t head[64];
    netimg img;
} netcache_ent;
/* Entries are allocated INDIVIDUALLY and never move: net_load hands out &entry->img and
 * nested_of caches that pointer, so a realloc of a flat array would dangle both. The pointer
 * array grows; a forgotten entry is reused in place. Capacity is memory, not a count a
 * program can exhaust (binder priming + every Expression.Compile synth image). */
static netcache_ent **g_netcache;
static int g_netcache_n, g_netcache_cap;
unsigned long g_net_parses, g_net_hits;
/* Last-hit shortcut: consecutive metadata calls overwhelmingly name the same image (a dispatch
 * walk loops over one type's methods in one image), and the linear scan below costs a 64-byte
 * memcmp per cached image per call -- with every synth bind image ever minted still cached, that
 * scan alone was a measurable slice of the binder preload. The entry pointer is stable (entries
 * never move) and a forgotten slot is reused in place with buf overwritten, so the buf+len check
 * makes a stale hit impossible; reset_caches drops it anyway. */
static netcache_ent *g_net_last;
static const uint8_t *g_net_last_buf;
static size_t g_net_last_len;

/* A 64-byte memcmp, not a 256-byte hash: the hash cost as much as the parse it was meant to
 * avoid, which is why the first version of this cache measured no faster than no cache. */
static int net_same_head(const uint8_t *b, size_t n, const uint8_t *head) {
    size_t k = n < 64 ? n : 64;
    return memcmp(b, head, k) == 0;
}

/* Returns a POINTER into the cache, never a copy: netimg is ~1.5 KB of row counts, row sizes
 * and offsets, and copying it out on every accessor call was 210 MB of memcpy behind a
 * 20,000-call benchmark. A caller that needs a private copy can memcpy one.
 */
static const netimg *net_load(const uint8_t *b, size_t n, const char **why) {
#ifdef NET_NO_CACHE
    /* The A/B control: same code path, cache skipped. Kept so the speed claim can be
     * re-measured on another machine instead of trusted. */
    static netimg scratch;
    return net_parse(b, n, &scratch, why) ? &scratch : NULL;
#endif
    if (g_net_last && g_net_last->buf == b && g_net_last_len == n &&
        net_same_head(b, n, g_net_last->head)) {
        g_net_hits++;
        return &g_net_last->img;
    }
    int dead = -1;
    for (int i = 0; i < g_netcache_n; i++) {
        if (!g_netcache[i]->buf) { if (dead < 0) dead = i; continue; }
        if (g_netcache[i]->buf == b && g_netcache[i]->len == n &&
            net_same_head(b, n, g_netcache[i]->head)) {
            g_net_hits++;
            g_net_last = g_netcache[i];
            g_net_last_buf = b;
            g_net_last_len = n;
            return &g_netcache[i]->img;
        }
    }
    int slot = dead;
    if (slot < 0) {
        if (g_netcache_n >= g_netcache_cap) {
            int nc = g_netcache_cap ? g_netcache_cap * 2 : 64;
            netcache_ent **na = (netcache_ent **)realloc(g_netcache, (size_t)nc * sizeof *na);
            if (!na) { *why = "out of memory"; return NULL; }
            g_netcache = na;
            g_netcache_cap = nc;
        }
        slot = g_netcache_n++;
        g_netcache[slot] = (netcache_ent *)calloc(1, sizeof(netcache_ent));
        if (!g_netcache[slot]) { *why = "out of memory"; return NULL; }
    }
    g_net_parses++;
    if (!net_parse(b, n, &g_netcache[slot]->img, why)) { g_netcache[slot]->buf = NULL; return NULL; }
    g_netcache[slot]->buf = b;
    g_netcache[slot]->len = n;
    memcpy(g_netcache[slot]->head, b, n < 64 ? n : 64);
    g_net_last = g_netcache[slot];
    g_net_last_buf = b;
    g_net_last_len = n;
    return &g_netcache[slot]->img;
}

/* Drop the cache entry for a buffer the caller is about to free. The cache is keyed by address,
 * length and the first 64 bytes -- and a .NET image's first 64 bytes are its DOS header, which is
 * the same for every program csc emits. A long-running host that loads program after program at a
 * reused address would therefore hit a STALE entry, and with the fixed eight slots it would run
 * out of them and report "no Program.Main()" for a program that is perfectly readable. Forgetting
 * the image when it is freed closes both: the entry cannot outlive the bytes it describes. */
void wet_netmeta_cache_forget(const uint8_t *buf) {
    /* The slot is MARKED DEAD, not removed: net_load hands out POINTERS into this array, and
     * swapping the last entry into the hole moved an image a live pointer was watching -- which
     * answered "type row is not in any loaded image's metadata" for a program that had just run
     * fine. A dead slot is skipped on lookup and reused first. */
    for (int i = 0; i < g_netcache_n; i++)
        if (g_netcache[i]->buf == buf) { g_netcache[i]->buf = NULL; return; }
}

/* The uncached parse: the original loader, unchanged. net_load() wraps it. */
static int net_parse(const uint8_t *b, size_t n, netimg *img, const char **why) {
    /* `why` is optional everywhere else in this file (net_load(buf, len, NULL) is used by
     * wet_netmeta_field_name and friends), so the reason string must not be written through a
     * NULL pointer: doing so segfaulted the FIRST parse of an image, which is exactly the call a
     * tool makes and the interpreter never does (it always parses with a real buffer first). */
    static const char *nowhy;
    if (!why) why = &nowhy;

    if (!b || n < 0x40) { *why = "file too small for a PE image"; return 0; }
    memset(img, 0, sizeof *img);
    img->buf = b; img->len = n;

    uint32_t lfanew = 0;
    if (!rd_u32(b, n, 0x3c, &lfanew) || (size_t)lfanew + 24 > n) { *why = "no DOS header"; return 0; }
    if (b[lfanew] != 'P' || b[lfanew + 1] != 'E' || b[lfanew + 2] || b[lfanew + 3]) {
        *why = "not a PE image"; return 0;
    }
    size_t coff = (size_t)lfanew + 4;
    uint32_t mach = 0, nsec = 0, optsz = 0;
    if (!rd_u16(b, n, coff, &mach) || !rd_u16(b, n, coff + 2, &nsec) ||
        !rd_u16(b, n, coff + 16, &optsz)) { *why = "truncated COFF header"; return 0; }
    img->machine = (uint16_t)mach;
    if (nsec == 0 || nsec > 96) { *why = "implausible section count"; return 0; }

    size_t opt = coff + 20;
    uint32_t magic = 0;
    if (!rd_u16(b, n, opt, &magic)) { *why = "no optional header"; return 0; }
    size_t dirbase;
    if (magic == 0x10b) dirbase = opt + 96;
    else if (magic == 0x20b) dirbase = opt + 112;
    else { *why = "unknown optional header magic"; return 0; }

    uint32_t cli_rva = 0, cli_sz = 0;
    if (!rd_u32(b, n, dirbase + 14 * 8, &cli_rva) || !rd_u32(b, n, dirbase + 14 * 8 + 4, &cli_sz)) {
        *why = "no data directories"; return 0;
    }
    if (!cli_rva || !cli_sz) { *why = "no CLI header (not a managed image)"; return 0; }

    pesec secs[96];
    size_t st = opt + optsz;
    for (uint32_t i = 0; i < nsec; i++) {
        size_t so = st + (size_t)i * 40;
        if (!rd_u32(b, n, so + 8, &secs[i].vsize) || !rd_u32(b, n, so + 12, &secs[i].va) ||
            !rd_u32(b, n, so + 16, &secs[i].rawsize) || !rd_u32(b, n, so + 20, &secs[i].rawptr)) {
            *why = "truncated section table"; return 0;
        }
    }
    size_t cli = 0;
    if (!rva_to_off(secs, (int)nsec, cli_rva, n, &cli)) { *why = "CLI header outside image"; return 0; }

    uint32_t meta_rva = 0, meta_sz = 0;
    if (!rd_u32(b, n, cli + 8, &meta_rva) || !rd_u32(b, n, cli + 12, &meta_sz)) {
        *why = "truncated CLI header"; return 0;
    }
    if (!meta_rva || !meta_sz) { *why = "no metadata directory"; return 0; }
    size_t md = 0;
    if (!rva_to_off(secs, (int)nsec, meta_rva, n, &md)) { *why = "metadata outside image"; return 0; }

    uint32_t sig = 0;
    if (!rd_u32(b, n, md, &sig) || sig != 0x424A5342u) { *why = "bad metadata signature"; return 0; }
    uint32_t ver_len = 0;
    if (!rd_u32(b, n, md + 12, &ver_len)) { *why = "truncated metadata root"; return 0; }
    size_t p = md + 16 + ((ver_len + 3u) & ~3u);
    uint32_t streams = 0;
    if (!rd_u16(b, n, p + 2, &streams)) { *why = "truncated stream count"; return 0; }
    p += 4;
    img->nstreams = streams;

    for (uint32_t i = 0; i < streams && i < 32; i++) {
        uint32_t off = 0, sz = 0;
        if (!rd_u32(b, n, p, &off) || !rd_u32(b, n, p + 4, &sz)) {
            *why = "truncated stream header"; return 0;
        }
        const char *name = (const char *)(b + p + 8);
        size_t namelen = 0;
        while (p + 8 + namelen < n && name[namelen]) namelen++;
        if (p + 8 + namelen >= n) { *why = "unterminated stream name"; return 0; }
        size_t hdr = 8 + ((namelen + 1 + 3u) & ~3u);
        /* Stream offsets are relative to the METADATA ROOT, not the file (II.24.2.1).
         * Reading them as file offsets pointed the table stream at the DOS stub, which
         * parsed "DOS mode.\r\n" as a Valid mask and produced row counts in the
         * billions. */
        size_t base = md + off;
        if (base + sz > n) { *why = "stream outside metadata root"; return 0; }
        if (!strcmp(name, "#~") || !strcmp(name, "#-")) {
            img->tbl = b + base; img->tblsz = sz;
        } else if (!strcmp(name, "#Strings")) {
            img->d.str = b + base; img->d.strsz = sz;
        } else if (!strcmp(name, "#Blob")) {
            img->d.blob = b + base; img->d.blobsz = sz;
        } else if (!strcmp(name, "#GUID")) {
            img->d.guid = b + base; img->d.guidsz = sz;
        } else if (!strcmp(name, "#US")) {
            img->d.us = b + base; img->d.ussz = sz;
        }
        p += hdr;
    }
    if (!img->tbl) { *why = "no #~ table stream"; return 0; }
    if (!img->d.str) { img->d.str = (const uint8_t *)""; img->d.strsz = 0; }

    const uint8_t *tbl = img->tbl;
    size_t tblsz = img->tblsz;
    uint32_t heap = 0;
    uint64_t valid = 0;
    if (!rd_u8(tbl, tblsz, 6, &heap) || !rd_u64(tbl, tblsz, 8, &valid)) {
        *why = "truncated table header"; return 0;
    }
    img->d.wide_str = (heap & 0x01) != 0;
    img->d.wide_guid = (heap & 0x02) != 0;
    img->d.wide_blob = (heap & 0x04) != 0;

    size_t rp = 24;
    for (int t = 0; t < 64; t++) {
        if (!(valid & ((uint64_t)1 << t))) continue;
        uint32_t rows = 0;
        if (!rd_u32(tbl, tblsz, rp, &rows)) { *why = "truncated row counts"; return 0; }
        img->d.nrows[t] = rows;
        rp += 4;
    }
    if (heap & 0x40) rp += 4;

    table_rowsizes(&img->d);
    size_t cursor = rp;
    for (int t = 0; t < 64; t++) {
        if (!img->d.nrows[t]) continue;
        img->d.off[t] = cursor;
        if (getenv("WET_TBLDBG")) fprintf(stderr, "[tbl] t=0x%02x rows=%u rowsize=%zu off=%zu\n", t, img->d.nrows[t], img->d.rowsize[t], cursor);
        cursor += (size_t)img->d.nrows[t] * img->d.rowsize[t];
        if (cursor > tblsz) { *why = "table rows overflow the stream"; return 0; }
    }
    if (getenv("WET_TBLDBG")) fprintf(stderr, "[tbl] end cursor=%zu tblsz=%zu slack=%zd\n", cursor, tblsz, (ptrdiff_t)tblsz - (ptrdiff_t)cursor);
    *why = "ok";
    return 1;
}

/* ---- heap + row readers --------------------------------------------------------- */

static const char *heap_str(const netimg *img, uint32_t idx) {
    const deftables *d = &img->d;
    if (!d->str || idx >= d->strsz) return "";
    const char *s = (const char *)(d->str + idx);
    size_t maxn = d->strsz - idx;
    for (size_t i = 0; i < maxn; i++)
        if (!s[i]) return s;
    return "";
}

static uint32_t rd_idx(const uint8_t *tbl, size_t sz, size_t o, int wide, int *ok) {
    uint32_t v = 0;
    if (wide) { *ok = rd_u32(tbl, sz, o, &v); return v; }
    uint32_t t = 0;
    *ok = rd_u16(tbl, sz, o, &t);
    return t;
}

static void copy_name(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (!src) { dst[0] = 0; return; }
    while (src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

/* ---- public API ----------------------------------------------------------------- */

int wet_netmeta_blob(const uint8_t *buf, size_t len, uint32_t idx, const uint8_t **out,
                     size_t *outlen) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!out || !outlen || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->blob || idx == 0 || idx >= d->blobsz) return 0;
    {
        const uint8_t *p = d->blob + idx;
        size_t left = d->blobsz - idx;
        uint32_t lenv = 0;
        size_t used = 0;
        uint8_t b0 = p[0];
        if ((b0 & 0x80) == 0) { lenv = b0; used = 1; }
        else if ((b0 & 0xC0) == 0x80 && left >= 2) {
            lenv = ((uint32_t)(b0 & 0x3F) << 8) | p[1]; used = 2;
        } else if ((b0 & 0xE0) == 0xC0 && left >= 4) {
            lenv = ((uint32_t)(b0 & 0x1F) << 24) | ((uint32_t)p[1] << 16) |
                   ((uint32_t)p[2] << 8) | p[3];
            used = 4;
        } else return 0;
        if (used + lenv > left) return 0;
        *out = p + used;
        *outlen = lenv;
        return 1;
    }
}

int wet_netmeta_method_sig_blob(const uint8_t *buf, size_t len, uint32_t token,
                                const uint8_t **out, size_t *outlen) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!token || !out || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    uint32_t table = (token >> 24) & 0xFF, row = token & 0x00FFFFFFu;
    /* A generic instantiation is called through a MethodSpec (0x2B) token: its Method
     * column is a coded MethodDefOrRef, so resolve through it. 836 bodies failed to
     * verify until this indirection existed. */
    if (table == 0x2B) {
        if (!row || row > d->nrows[T_METHODSPEC] || !d->rowsize[T_METHODSPEC]) return 0;
        size_t mo = d->off[T_METHODSPEC] + (size_t)(row - 1) * d->rowsize[T_METHODSPEC];
        int okm = 1;
        uint32_t coded = rd_idx(img->tbl, img->tblsz, mo,
                                codedsz(d, &CODED_METHODDEF_OR_REF) == 4, &okm);
        if (!okm) return 0;
        uint32_t inner = (coded & 1) ? 0x0A000000u : 0x06000000u;
        return wet_netmeta_method_sig_blob(buf, len, inner | (coded >> 1), out, outlen);
    }
    size_t o = 0;
    if (table == 0x06 && row && row <= d->nrows[T_METHODDEF] && d->rowsize[T_METHODDEF])
        o = d->off[T_METHODDEF] + (size_t)(row - 1) * d->rowsize[T_METHODDEF];  /* +8+str */
    else if (table == 0x0A && row && row <= d->nrows[T_MEMBERREF] && d->rowsize[T_MEMBERREF])
        o = d->off[T_MEMBERREF] + (size_t)(row - 1) * d->rowsize[T_MEMBERREF];  /* +coded+str */
    else return 0;
    size_t strwid = d->wide_str ? 4u : 2u;
    size_t blobwid = d->wide_blob ? 4u : 2u;
    size_t skip;
    if (table == 0x06) skip = 8 + strwid;                   /* RVA ImplFlags Flags Name */
    else skip = codedsz(d, &CODED_MEMBERREFPARENT) + strwid; /* Class Name */
    int ok = 1;
    uint32_t idx = rd_idx(img->tbl, img->tblsz, o + skip, blobwid == 4, &ok);
    if (!ok) return 0;
    return wet_netmeta_blob(buf, len, idx, out, outlen);
}

int wet_netmeta_methodspec(const uint8_t *buf, size_t len, uint32_t row,
                           uint32_t *method_tok, const uint8_t **inst, size_t *instlen) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!row || !method_tok || !inst || !instlen) return 0;
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (row > d->nrows[T_METHODSPEC] || !d->rowsize[T_METHODSPEC]) return 0;
    size_t o = d->off[T_METHODSPEC] + (size_t)(row - 1) * d->rowsize[T_METHODSPEC];
    int wide = codedsz(d, &CODED_METHODDEF_OR_REF) == 4;
    int ok = 1;
    uint32_t coded = rd_idx(img->tbl, img->tblsz, o, wide, &ok);
    if (!ok) return 0;
    /* MethodDefOrRef: tag 0 is MethodDef (0x06), tag 1 is MemberRef (0x0A). */
    *method_tok = ((coded & 1) ? 0x0A000000u : 0x06000000u) | (coded >> 1);
    uint32_t bidx = rd_idx(img->tbl, img->tblsz, o + (wide ? 4 : 2), d->wide_blob, &ok);
    if (!ok) return 0;
    return wet_netmeta_blob(buf, len, bidx, inst, instlen);
}

int wet_netmeta_methodimpl_body(const uint8_t *buf, size_t len, uint32_t class_row,
                                uint32_t decl_tok, uint32_t *body_tok) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!class_row || !body_tok) return 0;
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_METHODIMPL] || !d->rowsize[T_METHODIMPL]) return 0;
    size_t rowsz = d->rowsize[T_METHODIMPL];
    int wclass = codedsz(d, &CODED_TYPEREF_OR_DEF) == 4;
    int wdecl  = codedsz(d, &CODED_METHODDEF_OR_REF) == 4;
    for (uint32_t r = 1; r <= d->nrows[T_METHODIMPL]; r++) {
        size_t o = d->off[T_METHODIMPL] + (size_t)(r - 1) * rowsz;
        int ok = 1;
        uint32_t cls = rd_idx(img->tbl, img->tblsz, o, wclass, &ok);
        if (!ok) return 0;
        uint32_t decl = rd_idx(img->tbl, img->tblsz, o + (wclass ? 4 : 2), wdecl, &ok);
        if (!ok) return 0;
        /* Class is a TypeDefOrRef; tag 0 is a TypeDef in this image. */
        if ((cls & 3u) != 0 || (cls >> 2) != class_row) continue;
        /* MethodDeclaration: tag 0 is a MethodDef (0x06), tag 1 a MemberRef (0x0A). */
        uint32_t dtype = (decl & 1u) ? 0x0A000000u : 0x06000000u;
        if ((dtype | (decl >> 2)) != decl_tok) continue;
        uint32_t body = rd_idx(img->tbl, img->tblsz, o + (wclass ? 4 : 2) + (wdecl ? 4 : 2),
                               wdecl, &ok);
        if (!ok) return 0;
        *body_tok = ((body & 1u) ? 0x0A000000u : 0x06000000u) | (body >> 2);
        return 1;
    }
    return 0;
}


/* Where a TypeRef lives: the ResolutionScope coded index (tags 0=Module, 1=ModuleRef,
 * 2=AssemblyRef, 3=TypeRef) says which assembly must be loaded before that type can be named at
 * all. Returns 1 and the assembly's name when the scope is an AssemblyRef, 0 when the type is
 * defined in this module or nested, -1 on a malformed row. The CLR loads the named assembly on
 * demand; a runtime that looks only at the images it was handed can only refuse. */
/* The Assembly table's own name (row 0x20): [HashAlgId(4)][Major(2)][Minor(2)][Build(2)][Rev(2)]
 * [Flags(4)][PublicKey(blob)][Name(string)]...  -- one row at most. Used to answer "is the assembly
 * a TypeRef asks for already loaded", which is the only question that keeps on-demand loading from
 * loading a second copy of mscorlib. */
/* The ModuleDef row's Name (Generation u16, then the string column -- II.22.30). Exactly one
 * row by construction. */
int wet_netmeta_module_name(const uint8_t *buf, size_t len, char *out, size_t cap) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!out || !cap || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_MODULE] || !d->rowsize[T_MODULE]) return 0;
    size_t o = d->off[T_MODULE];
    int ok = 1;
    uint32_t idx = rd_idx(img->tbl, img->tblsz, o + 2, d->wide_str, &ok);
    if (!ok) return 0;
    const char *s2 = wet_netmeta_heap_string(buf, len, idx);
    if (!s2) return 0;
    snprintf(out, cap, "%s", s2);
    return 1;
}

int wet_netmeta_assembly_name(const uint8_t *buf, size_t len, char *out, size_t cap) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!out || !cap || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_ASSEMBLY] || !d->rowsize[T_ASSEMBLY]) return 0;
    size_t o = d->off[T_ASSEMBLY];
    size_t nameoff = o + 16 + (size_t)(d->wide_blob ? 4 : 2);
    int ok = 1;
    uint32_t idx = rd_idx(img->tbl, img->tblsz, nameoff, d->wide_str, &ok);
    if (!ok) return 0;
    const char *s2 = wet_netmeta_heap_string(buf, len, idx);
    if (!s2) return 0;
    snprintf(out, cap, "%s", s2);
    return 1;
}

/* The assembly's PUBLIC KEY blob, straight out of its own Assembly row: [HashAlgId(4)][Major(2)]
 * [Minor(2)][Build(2)][Rev(2)][Flags(4)][PublicKey(blob)][Name(str)]...  -- the same column the
 * display name's PublicKeyToken is hashed from. An assembly with no key has a zero blob index, and
 * the CLR's Assembly.GetPublicKey answers null for it; 0 is returned here with *n = 0 and the caller
 * says null, which is the same answer without inventing a zero-length key. */
/* The assembly's four version numbers, in the order its Assembly row stores them (Major, Minor,
 * Build, Revision -- each a u16 right behind HashAlgId(4)). They are the numbers `Assembly.GetName()`
 * reports, and the ones RuntimeAssembly's GetVersion native writes through its ref arguments. */
/* The assembly's CULTURE from its own Assembly row (the string column right behind Name). A zero
 * index means "neutral", which RuntimeAssembly.GetLocale answers as an EMPTY string -- not null. */
/* The assembly's HashAlgId (the Assembly row's first column, a u32). RuntimeAssembly.GetHashAlgorithm
 * answers it as an AssemblyHashAlgorithm; the value is the metadata's own, not a default. */
/* The metadata STREAM version, which is NOT the metadata ROOT's version. ECMA-335 II.24.2.x puts the
 * table stream's own MajorVersion/MinorVersion at bytes 4 and 5 of the #~ stream (behind the 4-byte
 * Reserved), and RuntimeHandles.MDStreamVersion packs them as (major << 16) | minor. Measured on the
 * fixture itself: the root says 1.1 while #~ says 2.0, and the CLR answers 0x00020000 -- reading the
 * root would answer 0x00010001, a wrong value with a plausible shape. */
/* PortableExecutableKinds + ImageFileMachine, the way the CLR's PE reader answers them (CoreCLR's
 * PEReaderExtensions.GetPEKind is the same algorithm): ILOnly (1) when the CLI header's
 * COMIMAGE_FLAGS_ILONLY is set, Required32Bit (2) when 32BITREQUIRED is, PE32Plus (4) when the
 * optional header magic is 0x20B, Preferred32Bit (0x10) when 32BITPREFERRED is and the image is not
 * PE32+; the machine is the COFF FileHeader's own Machine field. Values are the enum's, not guesses:
 * NotAPortableExecutableImage 0, ILOnly 1, Required32Bit 2, PE32Plus 4, Unmanaged32Bit 8,
 * Preferred32Bit 16. */
int wet_netmeta_pe_kind(const uint8_t *buf, size_t len, uint32_t *kind, uint32_t *machine) {
    uint32_t pe = 0, magic = 0, cli_rva = 0, cor = 0;
    uint32_t mach = 0;
    size_t cli = 0;
    if (!rd_u32(buf, len, 0x3C, &pe)) return 0;
    if (!rd_u16(buf, len, pe + 4, &mach)) return 0;
    if (!rd_u16(buf, len, pe + 24, &magic)) return 0;
    size_t dirbase = (size_t)pe + 24 + (magic == 0x20b ? 112u : 96u);
    if (!rd_u32(buf, len, dirbase + 14 * 8, &cli_rva)) return 0;
    if (cli_rva && wet_netmeta_rva_to_off(buf, len, cli_rva, &cli) &&
        rd_u32(buf, len, cli + 16, &cor)) {
        uint32_t k = 0;
        if (cor & 0x00000001u) k |= 0x1u;                 /* ILOnly */
        if (cor & 0x00000002u) k |= 0x2u;                 /* Required32Bit */
        if (magic == 0x20b) k |= 0x4u;                    /* PE32Plus */
        else if (cor & 0x00020000u) k |= 0x10u;           /* Preferred32Bit */
        if (kind) *kind = k;
        if (machine) *machine = mach;
        return 1;
    }
    /* No CLI header: the CLR answers NotAPortableExecutableImage and the COFF machine. */
    if (kind) *kind = 0;
    if (machine) *machine = mach;
    return 1;
}

int wet_netmeta_mdstream_version(const uint8_t *buf, size_t len, uint32_t *ver) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why)) || !img->tbl || img->tblsz < 6) return 0;
    if (ver) *ver = ((uint32_t)img->tbl[4] << 16) | (uint32_t)img->tbl[5];
    return 1;
}

/* The assembly's Flags column (u32 behind the four version numbers): AssemblyNameFlags. */
int wet_netmeta_assembly_flags(const uint8_t *buf, size_t len, uint32_t *fl) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_ASSEMBLY] || !d->rowsize[T_ASSEMBLY]) return 0;
    uint32_t v = 0;
    /* Flags is the column behind HashAlgId(4) and the four u16 version numbers: +12, read from the
     * TABLE STREAM the offsets are relative to. */
    if (!rd_u32(img->tbl, img->tblsz, d->off[T_ASSEMBLY] + 12, &v)) return 0;
    if (fl) *fl = v;
    return 1;
}

int wet_netmeta_assembly_hashalg(const uint8_t *buf, size_t len, uint32_t *alg) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_ASSEMBLY] || !d->rowsize[T_ASSEMBLY]) return 0;
    uint32_t v = 0;
    if (!rd_u32(img->tbl, img->tblsz, d->off[T_ASSEMBLY], &v)) return 0;
    if (alg) *alg = v;
    return 1;
}

int wet_netmeta_assembly_culture(const uint8_t *buf, size_t len, char *out, size_t cap) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!out || !cap || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_ASSEMBLY] || !d->rowsize[T_ASSEMBLY]) return 0;
    size_t o = d->off[T_ASSEMBLY] + 16;
    size_t blobwid = d->wide_blob ? 4u : 2u;
    size_t strwid = d->wide_str ? 4u : 2u;
    int ok = 0;
    (void)rd_idx(img->tbl, img->tblsz, o + blobwid, d->wide_str, &ok);   /* Name */
    if (!ok) return 0;
    uint32_t cidx = rd_idx(img->tbl, img->tblsz, o + blobwid + strwid, d->wide_str, &ok);
    if (!ok) return 0;
    if (!cidx) { out[0] = 0; return 1; }
    const char *cs = heap_str(img, cidx);
    if (!cs) return 0;
    copy_name(out, cap, cs);
    return 1;
}

int wet_netmeta_assembly_versions(const uint8_t *buf, size_t len, uint16_t *maj, uint16_t *min,
                                  uint16_t *bld, uint16_t *rev) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_ASSEMBLY] || !d->rowsize[T_ASSEMBLY]) return 0;
    size_t o = d->off[T_ASSEMBLY] + 4;
    uint32_t v = 0;
    /* `d->off[]` is relative to the TABLE STREAM (img->tbl), not to the file: reading it off `buf`
     * gave the bytes of whatever sat 860 bytes earlier and a version of 0.0.0.0 for an assembly that
     * says "7.0" -- measured against the row at file offset 1208 (`03 80 00 00 07 00 00 00`). */
    if (!rd_u32(img->tbl, img->tblsz, o, &v)) return 0;  /* Major | Minor << 16 */
    if (maj) *maj = (uint16_t)(v & 0xFFFFu);
    if (min) *min = (uint16_t)(v >> 16);
    if (!rd_u32(img->tbl, img->tblsz, o + 4, &v)) return 0; /* Build | Revision << 16 */
    if (bld) *bld = (uint16_t)(v & 0xFFFFu);
    if (rev) *rev = (uint16_t)(v >> 16);
    return 1;
}

int wet_netmeta_assembly_publickey(const uint8_t *buf, size_t len, uint8_t *out, size_t cap,
                                   size_t *n) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (n) *n = 0;
    if (!out || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_ASSEMBLY] || !d->rowsize[T_ASSEMBLY]) return 0;
    size_t o = d->off[T_ASSEMBLY];
    int ok = 0;
    uint32_t idx = rd_idx(img->tbl, img->tblsz, o + 16, d->wide_blob, &ok);
    if (!ok || !idx) return 0;
    const uint8_t *bp = NULL;
    size_t bl = 0;
    if (!wet_netmeta_blob(buf, len, idx, &bp, &bl) || !bp || !bl) return 0;
    if (cap < bl) return 0;
    memcpy(out, bp, bl);
    if (n) *n = bl;
    return 1;
}

/* SHA-1 (FIPS 180-1). The only thing this runtime needs it for is the assembly display name:
 * PublicKeyToken is the LAST EIGHT BYTES of SHA1(PublicKey), reversed, in lowercase hex. It is
 * written out here because the alternative -- printing "null" for a strong-named assembly -- is a
 * wrong value, and the token is what exception messages and AssemblyName comparisons key on. */
typedef struct { uint32_t h[5]; uint64_t nbits; uint8_t buf[64]; size_t have; } sha1_ctx;

static uint32_t rol32(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }

static void sha1_block(sha1_ctx *c, const uint8_t *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) |
               ((uint32_t)p[4 * i + 2] << 8) | (uint32_t)p[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)      { f = (b & cc) | ((~b) & d);            k = 0x5A827999u; }
        else if (i < 40) { f = b ^ cc ^ d;                       k = 0x6ED9EBA1u; }
        else if (i < 60) { f = (b & cc) | (b & d) | (cc & d);    k = 0x8F1BBCDCu; }
        else             { f = b ^ cc ^ d;                       k = 0xCA62C1D6u; }
        uint32_t tmp = rol32(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = rol32(b, 30); b = a; a = tmp;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}

static void sha1_init(sha1_ctx *c) {
    c->h[0] = 0x67452301u; c->h[1] = 0xEFCDAB89u; c->h[2] = 0x98BADCFEu;
    c->h[3] = 0x10325476u; c->h[4] = 0xC3D2E1F0u;
    c->nbits = 0; c->have = 0;
}

static void sha1_update(sha1_ctx *c, const uint8_t *p, size_t n) {
    c->nbits += (uint64_t)n * 8;
    while (n) {
        size_t take = 64 - c->have;
        if (take > n) take = n;
        memcpy(c->buf + c->have, p, take);
        c->have += take; p += take; n -= take;
        if (c->have == 64) { sha1_block(c, c->buf); c->have = 0; }
    }
}

static void sha1_final(sha1_ctx *c, uint8_t out[20]) {
    uint64_t bits = c->nbits;
    uint8_t pad = 0x80;
    sha1_update(c, &pad, 1);
    uint8_t z = 0;
    while (c->have != 56) sha1_update(c, &z, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_update(c, len, 8);
    for (int i = 0; i < 5; i++) {
        out[4 * i] = (uint8_t)(c->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(c->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(c->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)c->h[i];
    }
}

int wet_netmeta_assembly_fullname(const uint8_t *buf, size_t len, char *out, size_t cap) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!out || !cap || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_ASSEMBLY] || !d->rowsize[T_ASSEMBLY]) return 0;
    size_t o = d->off[T_ASSEMBLY];
    int ok = 1;
    uint32_t major = rd_idx(img->tbl, img->tblsz, o + 4, 0, &ok);
    uint32_t minor = rd_idx(img->tbl, img->tblsz, o + 6, 0, &ok);
    uint32_t build = rd_idx(img->tbl, img->tblsz, o + 8, 0, &ok);
    uint32_t rev   = rd_idx(img->tbl, img->tblsz, o + 10, 0, &ok);
    if (!ok) return 0;
    size_t ws = d->wide_str ? 4 : 2;
    uint32_t pk = rd_idx(img->tbl, img->tblsz, o + 16, d->wide_blob, &ok);
    if (!ok) return 0;
    char token[17];
    snprintf(token, sizeof token, "null");
    if (pk) {
        const uint8_t *kb = NULL;
        size_t kn = 0;
        if (!wet_netmeta_blob(buf, len, pk, &kb, &kn) || !kn) return 0;
        sha1_ctx sc;
        uint8_t dg[20];
        sha1_init(&sc);
        sha1_update(&sc, kb, kn);
        sha1_final(&sc, dg);
        static const char *hexd = "0123456789abcdef";
        for (int i2 = 0; i2 < 8; i2++) {
            uint8_t b2 = dg[19 - i2];
            token[2 * i2] = hexd[b2 >> 4];
            token[2 * i2 + 1] = hexd[b2 & 15u];
        }
        token[16] = 0;
    }
    uint32_t nidx = rd_idx(img->tbl, img->tblsz, o + 16 + (d->wide_blob ? 4u : 2u), d->wide_str, &ok);
    uint32_t cidx = rd_idx(img->tbl, img->tblsz, o + 16 + (d->wide_blob ? 4u : 2u) + ws, d->wide_str, &ok);
    if (!ok) return 0;
    const char *nm = wet_netmeta_heap_string(buf, len, nidx);
    if (!nm) return 0;
    const char *cul = cidx ? wet_netmeta_heap_string(buf, len, cidx) : NULL;
    snprintf(out, cap, "%s, Version=%u.%u.%u.%u, Culture=%s, PublicKeyToken=%s",
             nm, major, minor, build, rev, (cul && cul[0]) ? cul : "neutral", token);
    return 1;
}

int wet_netmeta_typeref_asm(const uint8_t *buf, size_t len, uint32_t row, char *out, size_t cap) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return -1;
    const deftables *d = &img->d;
    if (!row || row > d->nrows[T_TYPEREF] || !d->rowsize[T_TYPEREF]) return -1;
    size_t rs = d->rowsize[T_TYPEREF];
    size_t rswid = codedsz(d, &CODED_RESOLUTIONSCOPE);
    size_t o = d->off[T_TYPEREF] + (size_t)(row - 1) * rs;
    int ok = 1;
    uint32_t scope = rd_idx(img->tbl, img->tblsz, o, 0, &ok);
    if (!ok) return -1;
    unsigned tag = scope & 0x3u;
    uint32_t rid = scope >> 2;
    if (tag != 2u || !rid || rid > d->nrows[T_ASSEMBLYREF] || !d->rowsize[T_ASSEMBLYREF]) return 0;
    size_t arow = d->off[T_ASSEMBLYREF] + (size_t)(rid - 1) * d->rowsize[T_ASSEMBLYREF];
    size_t nameoff = arow + 12 + (size_t)(d->wide_blob ? 4 : 2);
    uint32_t idx = rd_idx(img->tbl, img->tblsz, nameoff, d->wide_str, &ok);
    if (!ok) return -1;
    const char *s = wet_netmeta_heap_string(buf, len, idx);
    if (!s) return -1;
    snprintf(out, cap, "%s", s);
    return 1;
}

int wet_netmeta_asmrefs(const uint8_t *buf, size_t len, char names[][WET_NET_NAME_MAX], int cap) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!names || cap <= 0 || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_ASSEMBLYREF] || !d->rowsize[T_ASSEMBLYREF]) return 0;
    size_t rowsz = d->rowsize[T_ASSEMBLYREF];
    int wblob = d->wide_blob, n = 0;
    for (uint32_t r = 1; r <= d->nrows[T_ASSEMBLYREF] && n < cap; r++) {
        size_t o = d->off[T_ASSEMBLYREF] + (size_t)(r - 1) * rowsz;
        /* AssemblyRef has NO HashAlgId (that is Assembly, 0x20): Major(2) Minor(2) Build(2)
         * Revision(2) Flags(4) PublicKeyOrToken(blob) Name(string) Culture(string). */
        size_t nameoff = o + 12 + (size_t)(wblob ? 4 : 2);
        int ok = 1;
        uint32_t idx = rd_idx(img->tbl, img->tblsz, nameoff, d->wide_str, &ok);
        if (!ok) return n;
        const char *s = wet_netmeta_heap_string(buf, len, idx);
        if (!s) continue;
        snprintf(names[n], WET_NET_NAME_MAX, "%s", s);
        n++;
    }
    return n;
}

int wet_netmeta_generic_params(const uint8_t *buf, size_t len, int kind, uint32_t owner_row,
                               wet_netmeta_gparam *out, int cap) {
    const char *why = "ok";
    const netimg *img = NULL;
    if (!owner_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_GENERICPARAM] || !d->rowsize[T_GENERICPARAM]) return 0;
    size_t rs = d->rowsize[T_GENERICPARAM];
    int wown = codedsz(d, &CODED_TYPEORMETHODDEF) == 4;
    /* The table is read in full and sorted by Number: the rows are grouped by Owner and written in
     * Number order by every compiler seen so far, and neither is guaranteed. */
    wet_netmeta_gparam tmp[32];
    int n = 0;
    for (uint32_t r = 1; r <= d->nrows[T_GENERICPARAM] && n < 32; r++) {
        size_t o = d->off[T_GENERICPARAM] + (size_t)(r - 1) * rs;
        int ok = 1;
        uint32_t own = rd_idx(img->tbl, img->tblsz, o + 4, wown, &ok);
        if (!ok) break;
        /* Owner is a TypeOrMethodDef coded index: ONE tag bit, so the tag says which table and
         * `own >> 1` is the row. Reading two bits reported the wrong owner for every parameter. */
        if ((int)(own & 1u) != kind || (own >> 1) != owner_row) continue;
        uint16_t number = (uint16_t)((uint32_t)img->tbl[o] | ((uint32_t)img->tbl[o + 1] << 8));
        uint16_t flags = (uint16_t)((uint32_t)img->tbl[o + 2] | ((uint32_t)img->tbl[o + 3] << 8));
        size_t noff = o + 4 + (wown ? 4u : 2u);
        if (noff + 2 > img->tblsz) break;
        /* Name is a #Strings index: 4 bytes when the heap exceeds 64K (System.Core's
         * "TRet" sits at 135308; reading 2 bytes gave a mid-heap fragment). */
        uint32_t sidx = rd_idx(img->tbl, img->tblsz, noff, d->wide_str, &ok);
        if (!ok) break;
        copy_name(tmp[n].name, WET_NET_NAME_MAX, heap_str(img, sidx));
        tmp[n].row = r;
        tmp[n].number = number;
        tmp[n].flags = flags;
        n++;
    }
    for (int i = 1; i < n; i++) {
        wet_netmeta_gparam g = tmp[i];
        int j = i - 1;
        while (j >= 0 && tmp[j].number > g.number) { tmp[j + 1] = tmp[j]; j--; }
        tmp[j + 1] = g;
    }
    for (int i = 0; i < n && i < cap; i++) out[i] = tmp[i];
    return n;
}

int wet_netmeta_generic_param_row(const uint8_t *buf, size_t len, uint32_t gparam_row,
                                  int *kind, uint32_t *owner_row, uint16_t *number) {
    const char *why = "ok";
    const netimg *img = NULL;
    if (!gparam_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_GENERICPARAM] || !d->rowsize[T_GENERICPARAM]) return 0;
    if (gparam_row > d->nrows[T_GENERICPARAM]) return 0;
    size_t o = d->off[T_GENERICPARAM] + (size_t)(gparam_row - 1) * d->rowsize[T_GENERICPARAM];
    int wown = codedsz(d, &CODED_TYPEORMETHODDEF) == 4;
    int ok = 1;
    uint32_t own = rd_idx(img->tbl, img->tblsz, o + 4, wown, &ok);
    if (!ok) return 0;
    if (kind) *kind = (int)(own & 1u);
    if (owner_row) *owner_row = own >> 1;
    if (number) *number = (uint16_t)((uint32_t)img->tbl[o] | ((uint32_t)img->tbl[o + 1] << 8));
    return 1;
}

int wet_netmeta_param_owner(const uint8_t *buf, size_t len, uint32_t param_row, uint32_t *method_row,
                            int *seq) {
    const char *why = "ok";
    const netimg *img = NULL;
    if (!param_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_METHODDEF] || !d->rowsize[T_METHODDEF]) return 0;
    if (param_row > d->nrows[T_PARAM]) return 0;
    /* ECMA-335 II.22.33: a Param row is `Flags(2) Sequence(2) Name(String)` -- THREE columns.
     * There is no Owner column (measured byte-by-byte on csc images: 6-byte rows name their
     * parameters perfectly; an earlier "fix" read a phantom Owner at o+6 -- the next row's
     * Flags -- and attributed Invoke's second parameter to method 2, refusing seven programs
     * in get_ParameterType). Ownership is the MethodDef.ParamList range containing the row:
     * the method with the largest ParamList <= param_row, later methods winning ties (a tie
     * group is zero-parameter methods plus the one whose range starts there). */
    {
        size_t o = d->off[T_PARAM] + (size_t)(param_row - 1) * d->rowsize[T_PARAM];
        uint32_t sq = 0;
        if (rd_u16(img->tbl, img->tblsz, o + 2, &sq) && seq) *seq = (int)sq;
    }
    size_t rs = d->rowsize[T_METHODDEF];
    int widx = codedsz(d, &CODED_TYPEREF_OR_DEF);   /* unused; index sizes are constant here */
    (void)widx;
    uint32_t best = 0, best_start = 0;
    for (uint32_t r = 1; r <= d->nrows[T_METHODDEF]; r++) {
        size_t o = d->off[T_METHODDEF] + (size_t)(r - 1) * rs;
        /* RVA(4) ImplFlags(2) Flags(2) Name(#Strings) Signature(#Blob) ParamList(#Param).
         * The two index columns are FOUR bytes when their heap is large -- mscorlib's are, so the
         * ParamList sat at o+16 and this read o+12 (inside the Signature index) instead. Every
         * owner it produced was a number read out of a blob offset. */
        size_t pc = o + 4 + 2 + 2 + (d->wide_str ? 4u : 2u) + (d->wide_blob ? 4u : 2u);
        if (pc + 2 > img->tblsz) break;
        int ok3 = 1;
        uint32_t plist = rd_idx(img->tbl, img->tblsz, pc, (d->nrows[T_PARAM] >= 65536u) ? 1 : 0, &ok3);
        if (!ok3) continue;
        if (!plist) continue;
        if (plist <= param_row && plist >= best_start) {
            best = r;
            best_start = plist;
        }
    }
    if (!best) return 0;
    size_t prs = d->rowsize[T_PARAM];
    size_t po = d->off[T_PARAM] + (size_t)(param_row - 1) * prs;
    if (po + 4 > img->tblsz) return 0;
    int sq = (int)((uint32_t)img->tbl[po + 2] | ((uint32_t)img->tbl[po + 3] << 8));
    if (method_row) *method_row = best;
    if (seq) *seq = sq;
    return 1;
}

int wet_netmeta_gparam_row(const uint8_t *buf, size_t len, uint32_t row, wet_netmeta_gparam *out) {
    const char *why = "ok";
    const netimg *img = NULL;
    if (!row || !out || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (row > d->nrows[T_GENERICPARAM] || !d->rowsize[T_GENERICPARAM]) return 0;
    size_t rs = d->rowsize[T_GENERICPARAM];
    size_t o = d->off[T_GENERICPARAM] + (size_t)(row - 1) * rs;
    int wown = codedsz(d, &CODED_TYPEORMETHODDEF) == 4;
    if (o + 4 > img->tblsz) return 0;
    out->row = row;
    out->number = (uint16_t)((uint32_t)img->tbl[o] | ((uint32_t)img->tbl[o + 1] << 8));
    out->flags = (uint16_t)((uint32_t)img->tbl[o + 2] | ((uint32_t)img->tbl[o + 3] << 8));
    size_t noff = o + 4 + (wown ? 4u : 2u);
    if (noff + 2 > img->tblsz) return 0;
    uint32_t sidx = (uint32_t)img->tbl[noff] | ((uint32_t)img->tbl[noff + 1] << 8);
    copy_name(out->name, WET_NET_NAME_MAX, heap_str(img, sidx));
    return 1;
}

/* The owner of a GenericParam row: *kind 0 = TypeDef, 1 = MethodDef (the TypeOrMethodDef coded
 * index in the row's Owner column), *owner_row its row in that table. What Type.DeclaringMethod
 * and DeclaringType answer for a generic-parameter Type object. */
int wet_netmeta_gparam_owner(const uint8_t *buf, size_t len, uint32_t row, int *kind,
                             uint32_t *owner_row) {
    const char *why = "ok";
    const netimg *img = NULL;
    if (!row || !kind || !owner_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (row > d->nrows[T_GENERICPARAM] || !d->rowsize[T_GENERICPARAM]) return 0;
    size_t rs = d->rowsize[T_GENERICPARAM];
    size_t o = d->off[T_GENERICPARAM] + (size_t)(row - 1) * rs;
    int wown = codedsz(d, &CODED_TYPEORMETHODDEF) == 4;
    if (o + 4 + (wown ? 4u : 2u) > img->tblsz) return 0;
    uint32_t coded = (uint32_t)img->tbl[o + 4] | ((uint32_t)img->tbl[o + 5] << 8);
    if (wown) coded |= ((uint32_t)img->tbl[o + 6] << 16) | ((uint32_t)img->tbl[o + 7] << 24);
    /* TypeOrMethodDef carries ONE tag bit (0 = TypeDef, 1 = MethodDef): `own >> 1` is the row.
     * Reading two bits here reported kind=2/owner=row/2 for every odd-rowed owner. */
    *kind = (int)(coded & 1u);
    *owner_row = coded >> 1;
    return *owner_row != 0;
}

int wet_netmeta_generic_constraints(const uint8_t *buf, size_t len, uint32_t gpr,
                                    uint32_t *toks, int cap) {
    const char *why = "ok";
    const netimg *img = NULL;
    if (!gpr || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_GENERICPARAMCONSTRAINT] || !d->rowsize[T_GENERICPARAMCONSTRAINT]) return 0;
    size_t rs = d->rowsize[T_GENERICPARAMCONSTRAINT];
    int wc = codedsz(d, &CODED_TYPEREF_OR_DEF) == 4;
    int n = 0;
    for (uint32_t r = 1; r <= d->nrows[T_GENERICPARAMCONSTRAINT]; r++) {
        size_t o = d->off[T_GENERICPARAMCONSTRAINT] + (size_t)(r - 1) * rs;
        int ok = 1;
        uint32_t own = rd_idx(img->tbl, img->tblsz, o, 0, &ok);   /* GenericParam: 2-byte index */
        if (!ok) break;
        if (own != gpr) continue;
        uint32_t cxd = rd_idx(img->tbl, img->tblsz, o + 2, wc, &ok);
        if (!ok) break;
        /* TypeDefOrRef: TWO tag bits (0=TypeDef, 1=TypeRef, 2=TypeSpec). */
        uint32_t tag = cxd & 3u, row = cxd >> 2;
        uint32_t tok = 0;
        if (tag == 0) tok = 0x02000000u | row;
        else if (tag == 1) tok = 0x01000000u | row;
        else if (tag == 2) tok = 0x1B000000u | row;
        if (!tok) continue;
        if (n < cap) toks[n] = tok;
        n++;
    }
    return n;
}

int wet_netmeta_type_generic_params(const uint8_t *buf, size_t len, uint32_t typedef_row) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!typedef_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_GENERICPARAM] || !d->rowsize[T_GENERICPARAM]) return 0;
    size_t rowsz = d->rowsize[T_GENERICPARAM];
    int wown = codedsz(d, &CODED_TYPEORMETHODDEF) == 4;
    int n = 0;
    for (uint32_t r = 1; r <= d->nrows[T_GENERICPARAM]; r++) {
        size_t o = d->off[T_GENERICPARAM] + (size_t)(r - 1) * rowsz;
        int ok = 1;
        uint32_t own = rd_idx(img->tbl, img->tblsz, o + 4, wown, &ok);
        if (!ok) return n;
        /* Owner is TypeOrMethodDef: ONE tag bit over two tables, so the row is own >> 1. Reading
         * it as a 2-bit tag (own >> 2) reported the wrong owner for every parameter: `Foo`1<>
         * answered 2 and `Foo`1+Bar`1` answered none, and the count is what IsGenericType and the
         * open type's parameter list are built from. */
        if ((own & 1u) == 0 && (own >> 1) == typedef_row) n++;
    }
    return n;
}

/* One TypeDef row's OWN generic parameter names, in Number order. */
static int own_generic_names(const netimg *img, uint32_t row,
                             char names[][WET_NET_NAME_MAX], int cap) {
    const deftables *d = &img->d;
    if (!row || !d->nrows[T_GENERICPARAM] || !d->rowsize[T_GENERICPARAM]) return 0;
    size_t rs = d->rowsize[T_GENERICPARAM];
    int wown = codedsz(d, &CODED_TYPEORMETHODDEF) == 4;
    uint32_t num[32];
    const char *nm[32];
    int n = 0;
    for (uint32_t r = 1; r <= d->nrows[T_GENERICPARAM] && n < 32; r++) {
        size_t o = d->off[T_GENERICPARAM] + (size_t)(r - 1) * rs;
        int ok = 1;
        uint32_t own = rd_idx(img->tbl, img->tblsz, o + 4, wown, &ok);
        if (!ok) break;
        if ((own & 1u) || (own >> 1) != row) continue;          /* tag 1 is a MethodDef's list */
        uint32_t number = (uint32_t)img->tbl[o] | ((uint32_t)img->tbl[o + 1] << 8);
        size_t noff = o + 4 + (wown ? 4u : 2u);
        if (noff + 2 > img->tblsz) break;
        uint32_t sidx = rd_idx(img->tbl, img->tblsz, noff, d->wide_str, &ok);
        if (!ok) break;
        num[n] = number;
        nm[n] = heap_str(img, sidx);
        n++;
    }
    /* Number order, not row order: the rows are ordered by Owner then Number in every image the
     * C# compiler writes, and that is an accident of one writer, not a rule of the format. */
    for (int i = 1; i < n; i++) {
        uint32_t kn = num[i];
        const char *ks = nm[i];
        int j = i - 1;
        while (j >= 0 && num[j] > kn) { num[j + 1] = num[j]; nm[j + 1] = nm[j]; j--; }
        num[j + 1] = kn;
        nm[j + 1] = ks;
    }
    for (int i = 0; i < n && i < cap; i++) copy_name(names[i], WET_NET_NAME_MAX, nm[i]);
    return n;
}

int wet_netmeta_open_type_args(const uint8_t *buf, size_t len, uint32_t typedef_row,
                               char *out, size_t cap) {
    const char *why = "ok";
    const netimg *img = NULL;
    if (!out || cap < 2) return 0;
    out[0] = 0;
    if (!typedef_row || !(img = net_load(buf, len, &why))) return 0;
    /* The row's OWN list, and nothing else: csc already writes the enclosing type's parameters at
     * the FRONT of a nested type's GenericParam list (Foo`1+Bar`1 declares T and U), which is why
     * the CLR prints "Foo`1+Bar`1[T,U]" for a type whose name says arity one. Walking the
     * NestedClass chain as well printed "T,T,U" -- the same parameter twice. */
    char names[8][WET_NET_NAME_MAX];
    int total = own_generic_names(img, typedef_row, names, 8);
    size_t used = 0;
    for (int i = 0; i < total; i++) {
        if (used + strlen(names[i]) + 2 >= cap) break;
        used += (size_t)snprintf(out + used, cap - used, "%s%s", i ? "," : "", names[i]);
    }
    return total;
}

int wet_netmeta_type_param_flags(const uint8_t *buf, size_t len, uint32_t typedef_row, int index) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!typedef_row || index < 0 || !(img = net_load(buf, len, &why))) return -1;
    const deftables *d = &img->d;
    if (!d->nrows[T_GENERICPARAM] || !d->rowsize[T_GENERICPARAM]) return -1;
    size_t rowsz = d->rowsize[T_GENERICPARAM];
    int wown = codedsz(d, &CODED_TYPEORMETHODDEF) == 4;
    for (uint32_t r = 1; r <= d->nrows[T_GENERICPARAM]; r++) {
        size_t o = d->off[T_GENERICPARAM] + (size_t)(r - 1) * rowsz;
        int ok = 1;
        uint32_t own = rd_idx(img->tbl, img->tblsz, o + 4, wown, &ok);
        if (!ok) return -1;
        if ((own & 1u) || (own >> 1) != typedef_row) continue;   /* tag 1 is a MethodDef's list */
        if (o + 4 > img->tblsz) return -1;
        uint32_t number = (uint32_t)img->tbl[o] | ((uint32_t)img->tbl[o + 1] << 8);
        if ((int)number != index) continue;
        /* Number(2) Flags(2) Owner(coded) Name(string) -- II.22.20. */
        return (int)((uint32_t)img->tbl[o + 2] | ((uint32_t)img->tbl[o + 3] << 8));
    }
    return -1;
}

int wet_netmeta_interfaces(const uint8_t *buf, size_t len, uint32_t class_row,
                           uint32_t *toks, int cap) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!class_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_INTERFACEIMPL] || !d->rowsize[T_INTERFACEIMPL]) return 0;
    size_t rowsz = d->rowsize[T_INTERFACEIMPL];
    /* The Class column is a plain TypeDef index, NOT a coded one (II.22.23). Reading it as
     * TypeDefOrRef shifted every row right by its own 2-bit tag: the types that appeared to
     * declare interfaces were the ones whose row number happened to be the 4x of another, and
     * `List`1` -- the one that matters -- reported none at all. */
    int wclass = idxsz(d, T_TYPEDEF) == 4;
    int wiface = codedsz(d, &CODED_TYPEREF_OR_DEF) == 4;
    int n = 0;
    for (uint32_t r = 1; r <= d->nrows[T_INTERFACEIMPL]; r++) {
        size_t o = d->off[T_INTERFACEIMPL] + (size_t)(r - 1) * rowsz;
        int ok = 1;
        uint32_t cls = rd_idx(img->tbl, img->tblsz, o, wclass, &ok);
        if (!ok) return n;
        if (cls != class_row) continue;
        uint32_t iface = rd_idx(img->tbl, img->tblsz, o + (wclass ? 4 : 2), wiface, &ok);
        if (!ok) return n;
        /* TypeDefOrRefOrSpec: tag 0 a TypeDef here, 1 a TypeRef, 2 a TypeSpec. */
        uint32_t tag = iface & 3u, idx = iface >> 2;
        uint32_t kind = (tag == 0) ? 0x02u : (tag == 1) ? 0x01u : 0x1Bu;
        if (toks && n < cap) toks[n] = (kind << 24) | (idx & 0x00FFFFFFu);
        n++;
    }
    return n;
}

int wet_netmeta_typespec_blob(const uint8_t *buf, size_t len, uint32_t row,
                              const uint8_t **out, size_t *outlen) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!row || !out || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (row > d->nrows[T_TYPESPEC] || !d->rowsize[T_TYPESPEC]) return 0;
    size_t o = d->off[T_TYPESPEC] + (size_t)(row - 1) * d->rowsize[T_TYPESPEC];
    int ok = 1;
    uint32_t idx = rd_idx(img->tbl, img->tblsz, o, d->wide_blob, &ok);
    if (!ok) return 0;
    return wet_netmeta_blob(buf, len, idx, out, outlen);
}

/* A Param row's NAME (`II.22.20 <flags> <sequence> <name>`). `GetParameters()[0].Name` is
 * "value", "a", "args" -- and with no accessor every reflection test that asks for a parameter's
 * name refused at GetMethod before it could ask. */
/* ---- properties: PropertyMap 0x15, Property 0x17, MethodSemantics 0x18 (II.22.34) ---------- */

int wet_netmeta_prop_type_name(const uint8_t *buf, size_t len, uint32_t blobidx, char *out,
                               size_t cap) {
    const uint8_t *p = NULL;
    size_t n = 0;
    if (out && cap) out[0] = 0;
    if (!out || cap < 2 || !wet_netmeta_blob(buf, len, blobidx, &p, &n) || !p || n < 2) return 0;
    /* PropertySig (II.23.2.5) is [callconv][ParamCount][TYPE][index params...]: the TYPE comes
     * before the index parameters, which is the one way it differs from a MethodDefSig. */
    wet_sig r;
    r.p = p;
    r.n = n;
    r.i = 1;                 /* skip the calling-convention byte */
    r.err = 0;
    uint32_t cnt = 0;
    if (!wet_sig_compressed(&r, &cnt)) return 0;
    return wet_sig_type(&r, out, cap, 0) ? 1 : 0;
}

int wet_netmeta_prop_at(const uint8_t *buf, size_t len, uint32_t prow, wet_netmeta_prop *out) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!out || !prow) return 0;
    memset(out, 0, sizeof *out);
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (prow > d->nrows[T_PROPERTY] || !d->rowsize[T_PROPERTY]) return 0;
    size_t o = d->off[T_PROPERTY] + (size_t)(prow - 1) * d->rowsize[T_PROPERTY];
    int ok = 1;
    uint32_t fl = 0;
    if (!rd_u16(img->tbl, img->tblsz, o, &fl)) return 0;
    uint32_t sidx = rd_idx(img->tbl, img->tblsz, o + 2, d->wide_str, &ok);
    uint32_t bidx = rd_idx(img->tbl, img->tblsz, o + 2 + (d->wide_str ? 4u : 2u), d->wide_blob,
                           &ok);
    if (!ok) return 0;
    out->row = prow;
    out->flags = fl;
    out->blob = bidx;
    const char *nm = wet_netmeta_heap_string(buf, len, sidx);
    if (nm) snprintf(out->name, sizeof out->name, "%s", nm);
    size_t wmeth = idxsz(d, T_METHODDEF), wassoc = codedsz(d, &CODED_HASSEMANTICS);
    for (uint32_t m = 1; m <= d->nrows[T_METHODSEMANTICS]; m++) {
        size_t mo = d->off[T_METHODSEMANTICS] + (size_t)(m - 1) * d->rowsize[T_METHODSEMANTICS];
        int ok2 = 1;
        uint32_t sem = 0;
        if (!rd_u16(img->tbl, img->tblsz, mo, &sem)) return 0;
        uint32_t meth = rd_idx(img->tbl, img->tblsz, mo + 2, wmeth == 4, &ok2);
        uint32_t assoc = rd_idx(img->tbl, img->tblsz, mo + 2 + wmeth, wassoc == 4, &ok2);
        if (!ok2) return 0;
        if ((assoc & 1u) != 1u || (assoc >> 1) != prow) continue;
        if (sem & 1u) out->setter = meth;
        if (sem & 2u) out->getter = meth;
    }
    return 1;
}

int wet_netmeta_props_of_type(const uint8_t *buf, size_t len, uint32_t typedef_row,
                              wet_netmeta_prop *out, int cap, int *n_out) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (n_out) *n_out = 0;
    if (!typedef_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_PROPERTYMAP] || !d->rowsize[T_PROPERTYMAP] || !d->rowsize[T_PROPERTY])
        return 1;                                  /* a type with no properties at all */
    size_t wpar = idxsz(d, T_TYPEDEF), wpl = idxsz(d, T_PROPERTY);
    uint32_t start = 0, end = 0;
    int found = 0;
    for (uint32_t r = 1; r <= d->nrows[T_PROPERTYMAP] && !found; r++) {
        size_t o = d->off[T_PROPERTYMAP] + (size_t)(r - 1) * d->rowsize[T_PROPERTYMAP];
        int ok = 1;
        uint32_t par = rd_idx(img->tbl, img->tblsz, o, wpar == 4, &ok);
        uint32_t pl = rd_idx(img->tbl, img->tblsz, o + wpar, wpl == 4, &ok);
        if (!ok) return 0;
        if (par != typedef_row) continue;
        start = pl;
        end = d->nrows[T_PROPERTY] + 1;             /* the run ends at the next map row... */
        if (r < d->nrows[T_PROPERTYMAP]) {
            int ok2 = 1;
            uint32_t pl2 = rd_idx(img->tbl, img->tblsz, o + d->rowsize[T_PROPERTYMAP] + wpar, wpl == 4,
                                  &ok2);
            if (ok2 && pl2 > pl) end = pl2;
        }
        found = 1;
    }
    if (!found) return 1;
    if (end > d->nrows[T_PROPERTY] + 1) end = d->nrows[T_PROPERTY] + 1;

    int n = 0;
    /* The getter/setter association is one pass over MethodSemantics for the whole run: its
     * Association column is a HasSemantics coded index whose ODD tag is Property. */
    for (uint32_t p = start; p < end && n < cap; p++) {
        size_t o = d->off[T_PROPERTY] + (size_t)(p - 1) * d->rowsize[T_PROPERTY];
        int ok = 1;
        uint32_t fl = 0;
        if (!rd_u16(img->tbl, img->tblsz, o, &fl)) return 0;
        uint32_t sidx = rd_idx(img->tbl, img->tblsz, o + 2, d->wide_str, &ok);
        uint32_t bidx = rd_idx(img->tbl, img->tblsz, o + 2 + (d->wide_str ? 4u : 2u),
                               d->wide_blob, &ok);
        if (!ok) return 0;
        wet_netmeta_prop *q = &out[n++];
        memset(q, 0, sizeof *q);
        q->row = p;
        q->flags = fl;
        q->blob = bidx;
        const char *nm = wet_netmeta_heap_string(buf, len, sidx);
        if (nm) snprintf(q->name, sizeof q->name, "%s", nm);
    }
    size_t wmeth = idxsz(d, T_METHODDEF), wassoc = codedsz(d, &CODED_HASSEMANTICS);
    for (uint32_t m = 1; m <= d->nrows[T_METHODSEMANTICS]; m++) {
        size_t o = d->off[T_METHODSEMANTICS] + (size_t)(m - 1) * d->rowsize[T_METHODSEMANTICS];
        int ok = 1;
        uint32_t sem = 0;
        if (!rd_u16(img->tbl, img->tblsz, o, &sem)) return 0;
        uint32_t meth = rd_idx(img->tbl, img->tblsz, o + 2, wmeth == 4, &ok);
        uint32_t assoc = rd_idx(img->tbl, img->tblsz, o + 2 + wmeth, wassoc == 4, &ok);
        if (!ok) return 0;
        if ((assoc & 1u) != 1u) continue;                      /* tag 1 = Property */
        uint32_t prow = assoc >> 1;
        if (prow < start || prow >= end) continue;
        for (int i = 0; i < n; i++) {
            if (out[i].row != prow) continue;
            if (sem & 1u) out[i].setter = meth;                 /* Setter 0x0001 */
            if (sem & 2u) out[i].getter = meth;                 /* Getter 0x0002 */
        }
    }
    if (n_out) *n_out = n;
    return 1;
}

/* ---- events: EventMap 0x12, Event 0x14, MethodSemantics 0x18 (II.22.12, II.22.14) ------------
 * The same shape as properties with two differences that are easy to get wrong: the HasSemantics
 * coded index carries tag 0 for an EVENT (tag 1 is a property), and the Event row's TypeDefOrRef
 * column is the DELEGATE the event carries, not the type that owns it -- so it is deliberately not
 * decoded here, because nothing that reads this table needs it yet and a half-read token is worse
 * than an absent one. `RuntimeType.GetEvents` reaches this table through mscorlib's member cache,
 * which needs the native metadata import this runtime does not have. */

static int event_fill(const uint8_t *buf, size_t len, const netimg *img, uint32_t erow,
                      wet_netmeta_event *q) {
    const deftables *d = &img->d;
    size_t o = d->off[T_EVENT] + (size_t)(erow - 1) * d->rowsize[T_EVENT];
    int ok = 1;
    uint32_t fl = 0;
    if (!rd_u16(img->tbl, img->tblsz, o, &fl)) return 0;
    uint32_t sidx = rd_idx(img->tbl, img->tblsz, o + 2, d->wide_str, &ok);
    if (!ok) return 0;
    memset(q, 0, sizeof *q);
    q->row = erow;
    q->flags = fl;
    const char *nm = wet_netmeta_heap_string(buf, len, sidx);
    if (nm) snprintf(q->name, sizeof q->name, "%s", nm);
    return 1;
}

/* One pass over MethodSemantics for the event rows in [first,last]: three bits, and the coded
 * index's LOW tag bit distinguishes an event (0) from a property (1). */
static int event_semantics(const netimg *img, uint32_t first, uint32_t last, wet_netmeta_event *out,
                           int n) {
    const deftables *d = &img->d;
    size_t wmeth = idxsz(d, T_METHODDEF), wassoc = codedsz(d, &CODED_HASSEMANTICS);
    for (uint32_t m = 1; m <= d->nrows[T_METHODSEMANTICS]; m++) {
        size_t o = d->off[T_METHODSEMANTICS] + (size_t)(m - 1) * d->rowsize[T_METHODSEMANTICS];
        int ok = 1;
        uint32_t sem = 0;
        if (!rd_u16(img->tbl, img->tblsz, o, &sem)) return 0;
        uint32_t meth = rd_idx(img->tbl, img->tblsz, o + 2, wmeth == 4, &ok);
        uint32_t assoc = rd_idx(img->tbl, img->tblsz, o + 2 + wmeth, wassoc == 4, &ok);
        if (!ok) return 0;
        if ((assoc & 1u) != 0u) continue;                      /* tag 1 = Property, not Event */
        uint32_t erow = assoc >> 1;
        if (erow < first || erow > last) continue;
        for (int i = 0; i < n; i++) {
            if (out[i].row != erow) continue;
            if (sem & 0x0008u) out[i].add = meth;               /* AddOn */
            if (sem & 0x0010u) out[i].rem = meth;               /* RemoveOn */
            if (sem & 0x0020u) out[i].fire = meth;              /* Fire */
        }
    }
    return 1;
}

int wet_netmeta_event_at(const uint8_t *buf, size_t len, uint32_t erow, wet_netmeta_event *out) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!out || !erow) return 0;
    memset(out, 0, sizeof *out);
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (erow > d->nrows[T_EVENT] || !d->rowsize[T_EVENT]) return 0;
    if (!event_fill(buf, len, img, erow, out)) return 0;
    return event_semantics(img, erow, erow, out, 1);
}

int wet_netmeta_events_of_type(const uint8_t *buf, size_t len, uint32_t typedef_row,
                               wet_netmeta_event *out, int cap, int *n_out) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (n_out) *n_out = 0;
    if (!typedef_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_EVENTMAP] || !d->rowsize[T_EVENTMAP] || !d->rowsize[T_EVENT])
        return 1;                                  /* a type with no events at all */
    size_t wpar = idxsz(d, T_TYPEDEF), wel = idxsz(d, T_EVENT);
    uint32_t start = 0, end = 0;
    int found = 0;
    for (uint32_t r = 1; r <= d->nrows[T_EVENTMAP] && !found; r++) {
        size_t o = d->off[T_EVENTMAP] + (size_t)(r - 1) * d->rowsize[T_EVENTMAP];
        int ok = 1;
        uint32_t par = rd_idx(img->tbl, img->tblsz, o, wpar == 4, &ok);
        uint32_t el = rd_idx(img->tbl, img->tblsz, o + wpar, wel == 4, &ok);
        if (!ok) return 0;
        if (par != typedef_row) continue;
        start = el;
        end = d->nrows[T_EVENT] + 1;               /* the run ends at the next map row, if any */
        if (r < d->nrows[T_EVENTMAP]) {
            int ok2 = 1;
            uint32_t el2 = rd_idx(img->tbl, img->tblsz, o + d->rowsize[T_EVENTMAP] + wpar, wel == 4, &ok2);
            if (ok2 && el2 > el) end = el2;
        }
        found = 1;
    }
    if (!found) return 1;
    if (end > d->nrows[T_EVENT] + 1) end = d->nrows[T_EVENT] + 1;
    int n = 0;
    for (uint32_t e = start; e < end && n < cap; e++) {
        if (!event_fill(buf, len, img, e, &out[n])) return 0;
        n++;
    }
    if (n && !event_semantics(img, start, end - 1, out, n)) return 0;
    if (n_out) *n_out = n;
    return 1;
}

int wet_netmeta_param_at(const uint8_t *buf, size_t len, uint32_t row, char *name, size_t cap,
                         uint32_t *flags, uint32_t *seq) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (name && cap) name[0] = 0;
    if (!row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (row > d->nrows[T_PARAM] || !d->rowsize[T_PARAM]) return 0;
    size_t o = d->off[T_PARAM] + (size_t)(row - 1) * d->rowsize[T_PARAM];
    uint32_t fl = 0, sq = 0;
    if (!rd_u16(img->tbl, img->tblsz, o, &fl) || !rd_u16(img->tbl, img->tblsz, o + 2, &sq)) return 0;
    if (flags) *flags = fl;
    if (seq) *seq = sq;
    if (name && cap) {
        int ok2 = 1;
        size_t strwid = d->wide_str ? 4u : 2u;
        /* Flags(2) Sequence(2) Name(str) -- two bytes before the name column. */
        uint32_t sidx = rd_idx(img->tbl, img->tblsz, o + 4, d->wide_str, &ok2);
        if (ok2) {
            const char *n = wet_netmeta_heap_string(buf, len, sidx);
            if (n) snprintf(name, cap, "%s", n);
        }
    }
    return 1;
}

int wet_netmeta_param_sequence(const uint8_t *buf, size_t len, uint32_t row, uint32_t *seq) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!row || !seq || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (row > d->nrows[T_PARAM] || !d->rowsize[T_PARAM]) return 0;
    size_t o = d->off[T_PARAM] + (size_t)(row - 1) * d->rowsize[T_PARAM];
    return rd_u16(img->tbl, img->tblsz, o + 2, seq);   /* Flags(2) Sequence(2) Name(str) */
}

int wet_netmeta_standalonesig_blob(const uint8_t *buf, size_t len, uint32_t row,
                                   const uint8_t **out, size_t *outlen) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (row > d->nrows[T_STANDALONESIG] || !d->rowsize[T_STANDALONESIG]) return 0;
    size_t o = d->off[T_STANDALONESIG] + (size_t)(row - 1) * d->rowsize[T_STANDALONESIG];
    int ok = 1;
    uint32_t idx = rd_idx(img->tbl, img->tblsz, o, d->wide_blob, &ok);
    if (!ok) return 0;
    return wet_netmeta_blob(buf, len, idx, out, outlen);
}

/* FieldRVA (table 0x1D) is the only place a field's initial data is described: one row per
 * field that has a blob in the image, keyed by Field row and not necessarily dense. A compiler
 * puts array initialisers here -- `new int[]{1,2,3,4}` is `ldtoken <blob field>` +
 * RuntimeHelpers.InitializeArray -- so without this lookup a program cannot build a literal
 * array at all. */
int wet_netmeta_field_rva(const uint8_t *buf, size_t len, uint32_t field_row, uint32_t *rva) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!rva || !field_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_FIELD_RVA] || !d->rowsize[T_FIELD_RVA]) return 0;
    size_t rs = d->rowsize[T_FIELD_RVA];
    int fwide = idxsz(d, T_FIELD) == 4;
    for (uint32_t row = 1; row <= d->nrows[T_FIELD_RVA]; row++) {
        size_t o = d->off[T_FIELD_RVA] + (size_t)(row - 1) * rs;
        int ok = 1;
        uint32_t fr = rd_idx(img->tbl, img->tblsz, o + 4, fwide, &ok);
        if (!ok) return 0;
        if (fr != field_row) continue;
        return rd_u32(img->tbl, img->tblsz, o, rva);
    }
    return 0;
}

/* The Signature blob of one FieldDef row. A field's type is not in its name and not in its
 * constant: it is in this blob, which is where `modreq`/`modopt` live too -- the only place a
 * FieldInfo can learn that it carries a modifier at all.
 * Field row: Flags (2 bytes), Name (string index), Signature (blob index).
 */
/* The NAME of one FieldDef row. Same table, different column: Flags (2), Name (string), Sig.
 * A FieldInfo that cannot answer its own name is not a FieldInfo, it is a row number. */
int wet_netmeta_field_name(const uint8_t *buf, size_t len, uint32_t field_row,
                           char *out, size_t outn) {
    const netimg *img = net_load(buf, len, NULL);
    if (!img || !field_row || !out || outn < 2) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_FIELD] || !d->rowsize[T_FIELD] || field_row > d->nrows[T_FIELD]) return 0;
    size_t rs = d->rowsize[T_FIELD];
    size_t o = d->off[T_FIELD] + (size_t)(field_row - 1) * rs;
    int ok = 1;
    uint32_t si = rd_idx(img->tbl, img->tblsz, o + 2, d->wide_str, &ok);
    if (!ok || !si || si >= d->strsz) return 0;
    const char *nm = (const char *)(d->str + si);
    size_t n = strnlen(nm, (size_t)(d->strsz - si));
    if (n + 1 > outn) return 0;
    memcpy(out, nm, n);
    out[n] = 0;
    return 1;
}


/* ---- ManifestResource rows (II.22.24) ------------------------------------------------------
 * Offset: where this resource's bytes sit inside the CLI header's Resources block. Flags: 1 =
 * Public, 2 = Private. Implementation: null for an EMBEDDED resource (the bytes are in this image);
 * a File/AssemblyRef/ExportedType coded index for one that lives outside it. Reading the table is
 * what lets the runtime tell those apart instead of treating every resource name as unreadable. */
int wet_netmeta_manifest_resource_count(const uint8_t *buf, size_t len) {
    const netimg *img = net_load(buf, len, NULL);
    if (!img) return 0;
    return (int)img->d.nrows[T_MANIFESTRESOURCE];
}

int wet_netmeta_manifest_resource(const uint8_t *buf, size_t len, uint32_t row,
                                  uint32_t *roff, uint32_t *flags, char *name, size_t cap,
                                  uint32_t *impl_tag, uint32_t *impl_row) {
    const netimg *img = net_load(buf, len, NULL);
    if (!img || !row) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_MANIFESTRESOURCE] || !d->rowsize[T_MANIFESTRESOURCE] ||
        row > d->nrows[T_MANIFESTRESOURCE]) return 0;
    size_t o = d->off[T_MANIFESTRESOURCE] + (size_t)(row - 1) * d->rowsize[T_MANIFESTRESOURCE];
    if (o + 8 > img->tblsz) return 0;
    int ok = 1;
    uint32_t off = rd_idx(img->tbl, img->tblsz, o, 1, &ok);
    uint32_t fl = ok ? rd_idx(img->tbl, img->tblsz, o + 4, 1, &ok) : 0;
    uint32_t si = ok ? rd_idx(img->tbl, img->tblsz, o + 8, d->wide_str, &ok) : 0;
    uint32_t coded = ok ? rd_idx(img->tbl, img->tblsz, o + 8 + (d->wide_str ? 4u : 2u),
                                 codedsz(d, &CODED_IMPLEMENTATION) == 4, &ok) : 0;
    if (!ok) return 0;
    if (roff) *roff = off;
    if (flags) *flags = fl;
    if (name && cap) {
        name[0] = 0;
        if (!si || si >= d->strsz) return 0;
        const char *nm = (const char *)(d->str + si);
        size_t n = strnlen(nm, (size_t)(d->strsz - si));
        if (n + 1 > cap) return 0;
        memcpy(name, nm, n);
        name[n] = 0;
    }
    if (impl_tag && impl_row) {
        /* tag 0 = File, 1 = AssemblyRef, 2 = ExportedType: all of them mean "not in this image". */
        *impl_tag = coded ? (coded & 3) : 0xFFu;
        *impl_row = coded >> 2;
    }
    return 1;
}

/* The row whose Name is exactly `name`, or 0. */
uint32_t wet_netmeta_manifest_resource_find(const uint8_t *buf, size_t len, const char *name) {
    int n = wet_netmeta_manifest_resource_count(buf, len);
    char one[256];
    for (int i = 1; i <= n; i++)
        if (wet_netmeta_manifest_resource(buf, len, (uint32_t)i, NULL, NULL, one, sizeof one,
                                          NULL, NULL) && !strcmp(one, name))
            return (uint32_t)i;
    return 0;
}

int wet_netmeta_field_sig_blob(const uint8_t *buf, size_t len, uint32_t field_row,
                               const uint8_t **out, size_t *outn) {
    const netimg *img = net_load(buf, len, NULL);
    if (!img || !field_row || !out || !outn) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_FIELD] || !d->rowsize[T_FIELD]) return 0;
    if (field_row > d->nrows[T_FIELD]) return 0;
    size_t rs = d->rowsize[T_FIELD];
    size_t o = d->off[T_FIELD] + (size_t)(field_row - 1) * rs;
    size_t so = o + 2 + (d->wide_str ? 4u : 2u);   /* column OFFSET, not a width flag */
    int bw = d->wide_blob ? 4 : 2;
    int ok = 1;
    uint32_t bi = rd_idx(img->tbl, img->tblsz, so, bw == 4, &ok);
    if (!ok) return 0;
    return wet_netmeta_blob(buf, len, bi, out, outn);
}

int wet_netmeta_rva_to_off(const uint8_t *buf, size_t len, uint32_t rva, size_t *out) {
    if (!buf || !out) return 0;
    uint32_t lfanew = 0, nsec = 0, optsz = 0, magic = 0;
    if (!rd_u32(buf, len, 0x3c, &lfanew)) return 0;
    size_t coff = (size_t)lfanew + 4;
    if (!rd_u16(buf, len, coff + 2, &nsec) || !rd_u16(buf, len, coff + 16, &optsz)) return 0;
    size_t opt = coff + 20;
    if (!rd_u16(buf, len, opt, &magic)) return 0;
    if (magic != 0x10b && magic != 0x20b) return 0;
    pesec secs[96];
    size_t st = opt + optsz;
    uint32_t n = nsec > 96 ? 96 : nsec;
    for (uint32_t i = 0; i < n; i++) {
        size_t so = st + (size_t)i * 40;
        (void)rd_u32(buf, len, so + 8, &secs[i].vsize);
        (void)rd_u32(buf, len, so + 12, &secs[i].va);
        (void)rd_u32(buf, len, so + 16, &secs[i].rawsize);
        (void)rd_u32(buf, len, so + 20, &secs[i].rawptr);
    }
    return rva_to_off(secs, (int)n, rva, len, out);
}

const char *wet_netmeta_heap_string(const uint8_t *buf, size_t len, uint32_t idx) {
    static char scratch[WET_NET_NAME_MAX];
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) { scratch[0] = 0; return scratch; }
    copy_name(scratch, sizeof scratch, heap_str(img, idx));
    return scratch;
}

int wet_netmeta_parse(const uint8_t *buf, size_t len, wet_netmeta *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) { out->why = why; out->ok = 0; return 0; }

    const deftables *d = &img->d;
    out->ok = 1;
    out->why = "ok";
    out->nrows_typedef = d->nrows[T_TYPEDEF];
    out->nrows_methoddef = d->nrows[T_METHODDEF];
    out->nrows_typeref = d->nrows[T_TYPEREF];
    out->nrows_field = d->nrows[T_FIELD];
    out->nrows_param = d->nrows[T_PARAM];
    out->nrows_memberref = d->nrows[T_MEMBERREF];
    out->nrows_assembly = d->nrows[T_ASSEMBLY];
    out->nrows_typespec = d->nrows[T_TYPESPEC];
    out->nrows_nestedclass = d->nrows[T_NESTEDCLASS];
    out->strings_size = (uint32_t)d->strsz;
    out->blob_size = (uint32_t)d->blobsz;
    int present = 0;
    for (int t = 0; t < 64; t++) if (d->nrows[t]) present++;
    out->ntables_present = (uint32_t)present;
    out->il_only = (img->machine != 0x14c);
    out->nstreams = img->nstreams;

    /* corflags: CLI header, offset 16 */
    uint32_t lfanew = 0;
    (void)rd_u32(buf, len, 0x3c, &lfanew);
    size_t coff = (size_t)lfanew + 4;
    uint32_t nsec = 0, optsz = 0;
    (void)rd_u16(buf, len, coff + 2, &nsec);
    (void)rd_u16(buf, len, coff + 16, &optsz);
    size_t opt = coff + 20;
    uint32_t magic = 0;
    (void)rd_u16(buf, len, opt, &magic);
    size_t dirbase = (magic == 0x20b) ? opt + 112 : opt + 96;
    uint32_t cli_rva = 0;
    (void)rd_u32(buf, len, dirbase + 14 * 8, &cli_rva);
    pesec secs[96];
    size_t st = opt + optsz;
    for (uint32_t i = 0; i < nsec && i < 96; i++) {
        size_t so = st + (size_t)i * 40;
        (void)rd_u32(buf, len, so + 8, &secs[i].vsize);
        (void)rd_u32(buf, len, so + 12, &secs[i].va);
        (void)rd_u32(buf, len, so + 16, &secs[i].rawsize);
        (void)rd_u32(buf, len, so + 20, &secs[i].rawptr);
    }
    size_t cli = 0;
    if (rva_to_off(secs, (int)nsec, cli_rva, len, &cli))
        (void)rd_u32(buf, len, cli + 16, &out->corflags);

    /* assembly name: Assembly row = HashAlgId(4) Major(2) Minor(2) Build(2) Rev(2)
     * Flags(4) PublicKey(blob) Name(str) Culture(str) */
    if (d->nrows[T_ASSEMBLY] && d->rowsize[T_ASSEMBLY]) {
        size_t o = d->off[T_ASSEMBLY];
        size_t blobwid = d->wide_blob ? 4u : 2u;
        int ok = 0;
        uint32_t nameidx = rd_idx(img->tbl, img->tblsz, o + 16 + blobwid, d->wide_str, &ok);
        if (ok) copy_name(out->assembly_name, sizeof out->assembly_name, heap_str(img, nameidx));
    }
    return 1;
}

/* ---- embedded managed resources (II.24.2.6, and the RuntimeResourceSet layout) -------
 * A .NET assembly can carry a .resources stream in the CLI header's Resources directory, and
 * mscorlib's holds the text of every BCL exception message. Reading it is what lets an
 * interpreter answer `new ArgumentOutOfRangeException("x").Message` with the CLR's own words
 * instead of refusing at Environment.GetResourceFromDefault.
 *
 * The layout implemented here is the one ResourceReader._ReadResources documents:
 *   magic 0xBEEFCACE, resMgrHeaderVersion, numBytesToSkip,
 *   [v>1: skip that many bytes | v<=1: two 7-bit-prefixed type names],
 *   version, numResources, numTypes, numTypes x 7-bit name,
 *   align to 8, numResources x int32 name hash, numResources x int32 name offset,
 *   int32 dataSectionOffset, then the name section.
 * A name entry is 7-bit length + UTF-8 name + int32 data offset; a value is a 7-bit type code
 * (1 = String) followed by 7-bit length + UTF-8.
 */
static int rd7(const uint8_t *b, size_t n, size_t *off, uint32_t *out) {
    uint32_t v = 0;
    int shift = 0;
    for (int i = 0; i < 5; i++) {
        if (*off >= n) return 0;
        uint8_t byte = b[(*off)++];
        v |= (uint32_t)(byte & 0x7F) << shift;
        if (!(byte & 0x80)) { *out = v; return 1; }
        shift += 7;
    }
    return 0;
}

static int rd32(const uint8_t *b, size_t n, size_t *off, int32_t *out) {
    if (*off + 4 > n) return 0;
    uint32_t v = (uint32_t)b[*off] | (uint32_t)b[*off + 1] << 8 | (uint32_t)b[*off + 2] << 16 |
                 (uint32_t)b[*off + 3] << 24;
    *off += 4;
    *out = (int32_t)v;
    return 1;
}

/* The Resources directory of the CLI header: II.24.2.3, entry 2 of the data directories, at
 * COR20 header offset 24 (rva) and 28 (size). */
int wet_netmeta_resources(const uint8_t *buf, size_t len, uint32_t *rva, uint32_t *size) {
    if (!buf || len < 0x40) return 0;
    uint32_t lfanew = 0;
    if (!rd_u32(buf, len, 0x3c, &lfanew)) return 0;
    size_t coff = (size_t)lfanew + 4;
    uint32_t nsec = 0, optsz = 0;
    if (!rd_u16(buf, len, coff + 2, &nsec) || !rd_u16(buf, len, coff + 16, &optsz)) return 0;
    size_t opt = coff + 20;
    uint32_t magic = 0;
    if (!rd_u16(buf, len, opt, &magic)) return 0;
    size_t dirbase = (magic == 0x20b) ? opt + 112 : opt + 96;
    uint32_t cli_rva = 0;
    if (!rd_u32(buf, len, dirbase + 14 * 8, &cli_rva) || !cli_rva) return 0;
    pesec secs[96];
    size_t st = opt + optsz;
    if (nsec > 96) nsec = 96;
    for (uint32_t i = 0; i < nsec; i++) {
        size_t so = st + (size_t)i * 40;
        if (!rd_u32(buf, len, so + 8, &secs[i].vsize) || !rd_u32(buf, len, so + 12, &secs[i].va) ||
            !rd_u32(buf, len, so + 16, &secs[i].rawsize) || !rd_u32(buf, len, so + 20, &secs[i].rawptr))
            return 0;
    }
    size_t cli = 0;
    if (!rva_to_off(secs, (int)nsec, cli_rva, len, &cli)) return 0;
    uint32_t rrva = 0, rsize = 0;
    if (!rd_u32(buf, len, cli + 24, &rrva) || !rd_u32(buf, len, cli + 28, &rsize)) return 0;
    *rva = rrva;
    *size = rsize;
    return rrva != 0 && rsize != 0;
}

/* One embedded resource's block: [int32 length][payload], parsed as the ResourceReader layout
 * documents. `base` is where the length sits and `size` is everything from there to the end of the
 * resources directory (the payload must fit inside it; the length says how much belongs to THIS
 * resource). */
static int res_stream_string(const uint8_t *buf, size_t len, size_t base, uint32_t size,
                             const char *key, char *out, size_t cap) {
    if (base + size > len) return -1;
    /* An embedded resource is stored as a length-prefixed blob: [int32 length][bytes]. The
     * directory points at the length, not at the payload -- reading the magic at the directory
     * offset found the length where 0xBEEFCACE should be, which is how this was caught. */
    int32_t plen = 0;
    {
        size_t o = base;
        if (!rd32(buf, base + size, &o, &plen) || plen <= 0) return -1;
        if ((size_t)plen > size - 4) return -1;
        base += 4;
        size = (uint32_t)plen;
    }
    size_t off = base, end = base + size;
    int32_t magicnum = 0, hdrver = 0, skip = 0;
    if (!rd32(buf, end, &off, &magicnum) || magicnum != (int32_t)0xBEEFCACEu) return -1;
    if (!rd32(buf, end, &off, &hdrver) || !rd32(buf, end, &off, &skip)) return -1;
    if (hdrver > 1) {
        off += (size_t)skip;
    } else {
        uint32_t sl = 0;
        if (!rd7(buf, end, &off, &sl)) return -1;
        off += sl;                                  /* reader type name */
        if (!rd7(buf, end, &off, &sl)) return -1;
        off += sl;                                  /* resource set type name */
    }
    int32_t version = 0, nres = 0, ntypes = 0;
    if (!rd32(buf, end, &off, &version) || !rd32(buf, end, &off, &nres) || !rd32(buf, end, &off, &ntypes))
        return -1;
    if (version != 1 && version != 2) return -1;
    if (nres < 0 || ntypes < 0 || nres > 1000000 || ntypes > 100000) return -1;
    for (int32_t i = 0; i < ntypes; i++) {
        uint32_t sl = 0;
        if (!rd7(buf, end, &off, &sl)) return -1;
        off += sl;
    }
    while ((off & 7) != 0) off++;                    /* name hashes are 8-byte aligned */
    off += (size_t)nres * 4;                         /* the hashes: not needed for a linear scan */
    size_t posoff = off;
    off += (size_t)nres * 4;                         /* name positions */
    int32_t dataoff = 0;
    if (!rd32(buf, end, &off, &dataoff)) return -1;
    if (dataoff < 0) return -1;
    size_t namebase = off;
    size_t keylen = strlen(key);
    for (int32_t i = 0; i < nres; i++) {
        size_t po = posoff + (size_t)i * 4;
        int32_t rel = 0;
        if (!rd32(buf, end, &po, &rel) || rel < 0) return -1;
        size_t no = namebase + (size_t)rel;
        uint32_t nl = 0;
        if (!rd7(buf, end, &no, &nl)) return -1;
        if (no + nl + 4 > end) return -1;
        /* Names are UTF-8 in a .resources written by the current writers, and UTF-16LE in an
         * older one -- mscorlib's own stream is UTF-16, which is why a UTF-8-only compare found
         * no key at all in a stream that parsed perfectly. Both are matched here: the
         * UTF-16 case is even length with a zero in every high byte. */
        int match = (nl == keylen) && !memcmp(buf + no, key, keylen);
        if (!match && (nl & 1) == 0 && nl == keylen * 2) {
            match = 1;
            for (size_t i = 0; i < keylen && match; i++)
                if (buf[no + i * 2] != (uint8_t)key[i] || buf[no + i * 2 + 1] != 0) match = 0;
        }
        no += nl;
        int32_t voff = 0;
        if (!rd32(buf, end, &no, &voff)) return -1;
        if (!match || voff < 0) continue;
        size_t vo = base + (size_t)dataoff + (size_t)voff;
        if (vo >= end) return -1;
        uint32_t code = 0;
        if (!rd7(buf, end, &vo, &code)) return -1;
        if (code != 1) return 0;                     /* 1 = ResourceTypeCode.String */
        uint32_t vl = 0;
        if (!rd7(buf, end, &vo, &vl)) return -1;
        if (vo + vl > end) return -1;
        /* Same two encodings on the value side. A UTF-16 value is stored as 2 bytes per
         * character; the keys above say "text", so a zero high byte in every position means
         * UTF-16 of ASCII, which is what a caller can take as UTF-8. */
        int utf16 = (vl & 1) == 0 && vl > 0;
        for (uint32_t i = 0; utf16 && i + 1 < vl; i += 2)
            if (buf[vo + i + 1] != 0 || buf[vo + i] >= 0x80) utf16 = 0;
        if (utf16) {
            size_t nch = vl / 2, copy = nch < cap - 1 ? nch : cap - 1;
            for (size_t i = 0; i < copy; i++) out[i] = (char)buf[vo + i * 2];
            out[copy] = 0;
        } else {
            size_t copy = vl < cap - 1 ? vl : cap - 1;
            memcpy(out, buf + vo, copy);
            out[copy] = 0;
        }
        return 1;
    }
    return 0;
}

/* Look `key` up in this image's embedded resources. An image can carry SEVERAL .resources
 * streams -- System.Core carries three: System.Core.resources, System.Linq.resources and
 * System.Linq.Expressions.resources -- and the CLI header's Resources directory only points at the
 * first. The ManifestResource table is what names the others and gives each one's offset, so the
 * lookup walks the table and parses each embedded block in turn. Returns 1 when found, 0 when no
 * embedded stream has the key, -1 when the streams are there but unreadable. */
int wet_netmeta_resource_string(const uint8_t *buf, size_t len, const char *key, char *out,
                                size_t cap) {
    uint32_t rva = 0, size = 0;
    /* A buffer that is not a PE at all is UNREADABLE (-1), not "key absent" (0): the two
     * answers drive different behaviour upstream, and collapsing them hides a broken
     * reader behind a missing key. A valid PE with no resources directory is absent (0).
     * MZ + e_lfanew -> "PE\0\0" is the cheapest honest PE test. */
    if (!buf || len < 0x40 || buf[0] != 'M' || buf[1] != 'Z') return -1;
    {
        uint32_t lf = 0;
        if (!rd_u32(buf, len, 0x3c, &lf) || lf + 4 > len || memcmp(buf + lf, "PE\0\0", 4) != 0)
            return -1;
    }
    /* No resources directory at all is not damage: it means this image has no resources, so no
     * key can be in it. Answering -1 here made EVERY assembly without resources look
     * unparseable, and since the scan visits the program image first, a key that is genuinely
     * absent everywhere was reported as a broken reader (measured on test-358). */
    if (!wet_netmeta_resources(buf, len, &rva, &size)) return 0;
    if (!rva || !size) return 0;
    size_t dirbase = 0;
    if (!wet_netmeta_rva_to_off(buf, len, rva, &dirbase)) return -1;
    int rows = wet_netmeta_manifest_resource_count(buf, len);
    int bad = 0, tried = 0;
    for (int i = 1; i <= rows; i++) {
        uint32_t roff = 0, itag = 0, irow = 0;
        if (!wet_netmeta_manifest_resource(buf, len, (uint32_t)i, &roff, NULL, NULL, 0, &itag,
                                           &irow))
            continue;
        if (itag != 0xFFu) continue;             /* File/AssemblyRef: the bytes are not in here */
        if (roff >= size) continue;
        /* Only a `.resources` stream can be unparseable in a way that must be reported: an
         * image's other embedded resources (mscorlib carries codepages.nlp) are simply not
         * resource sets, and treating them as damage turned every ABSENT key into "this reader
         * cannot parse", which is a wrong reason and hides the real answer (measured on
         * test-358 asking for Arg_OutOfMemoryException). */
        char rname[256];
        rname[0] = 0;
        wet_netmeta_manifest_resource(buf, len, (uint32_t)i, NULL, NULL, rname, sizeof rname,
                                      NULL, NULL);
        size_t rn = strlen(rname);
        int is_set = rn > 10 && strcmp(rname + rn - 10, ".resources") == 0;
        int r = res_stream_string(buf, len, dirbase + roff, size - roff, key, out, cap);
        tried++;
        if (r == 1) return 1;
        if (r < 0 && is_set) bad = 1;
    }
    if (!tried) return 0;                       /* a directory with nothing embedded in it */
    return bad ? -1 : 0;
}

/* One TypeDef row, by row number. wet_netmeta_types() walks them all, which is fine for a
 * program image and wasteful for mscorlib; an enum's own literal table needs exactly one row,
 * and reading 4,000 of them to find it would make `Color.Red.ToString()` cost more than the
 * program. FieldList and MethodList are ranges delimited by the NEXT row's first index, so the
 * last row ends at the table's end. */
static int type_row_fill(const netimg *img, const deftables *d, uint32_t row, wet_netmeta_type *t) {
    size_t rs = d->rowsize[T_TYPEDEF];
    size_t strwid = d->wide_str ? 4u : 2u;
    size_t codewid = codedsz(d, &CODED_TYPEREF_OR_DEF);
    size_t methwid = idxsz(d, T_METHODDEF);
    size_t fldwid = idxsz(d, T_FIELD);          /* FieldList sits before MethodList */
    size_t o = d->off[T_TYPEDEF] + (size_t)(row - 1) * rs;
    int ok = 1;
    uint32_t flags = 0;
    if (!rd_u32(img->tbl, img->tblsz, o, &flags)) return 0;
    uint32_t nameidx = rd_idx(img->tbl, img->tblsz, o + 4, d->wide_str, &ok);
    uint32_t nsidx = rd_idx(img->tbl, img->tblsz, o + 4 + strwid, d->wide_str, &ok);
    uint32_t first = rd_idx(img->tbl, img->tblsz, o + 4 + 2 * strwid + codewid + fldwid,
                            methwid == 4, &ok);
    if (!ok) return 0;
    /* Extends(coded) sits between Namespace and FieldList; FieldList is the column
     * right before MethodList, at the offset used for `first` above minus fldwid. */
    uint32_t ffirst = rd_idx(img->tbl, img->tblsz, o + 4 + 2 * strwid + codewid,
                             fldwid == 4, &ok);
    if (!ok) return 0;
    uint32_t fnextfirst, nextfirst;
    if (row < d->nrows[T_TYPEDEF]) {
        fnextfirst = rd_idx(img->tbl, img->tblsz, o + rs + 4 + 2 * strwid + codewid,
                            fldwid == 4, &ok);
        if (!ok) return 0;
        nextfirst = rd_idx(img->tbl, img->tblsz, o + rs + 4 + 2 * strwid + codewid + fldwid,
                           methwid == 4, &ok);
        if (!ok) return 0;
    } else {
        fnextfirst = d->nrows[T_FIELD] + 1;
        nextfirst = d->nrows[T_METHODDEF] + 1;
    }
    memset(t, 0, sizeof *t);
    t->row = row;
    t->flags = flags;
    copy_name(t->ns, sizeof t->ns, heap_str(img, nsidx));
    copy_name(t->name, sizeof t->name, heap_str(img, nameidx));
    t->methods_first = first;
    t->methods_last = (nextfirst > first) ? nextfirst - 1 : 0;
    t->fields_first = ffirst;
    t->fields_last = (fnextfirst > ffirst) ? fnextfirst - 1 : 0;
    return 1;
}

/* NestedClass -> enclosing TypeDef, built once per image.
 *
 * NestedClass is the only place a nested type's enclosing type is named, and reading it by
 * scanning the whole table is what `wet_netmeta_type_row` used to do -- ~1,000 rows of pointer
 * decoding for EVERY type row asked for. gdb put that scan (`type_row_fill` line, inside the
 * NestedClass loop) at the top of three samples of a 600,000-call program: 6.3 us a call. */
typedef struct {
    const netimg *img;
    uint32_t *encl;      /* [nrows_typedef + 1], 0 = not nested */
    uint32_t n;
} nested_cache;

static nested_cache *g_nested;
static int g_nested_n, g_nested_cap;

static uint32_t nested_of(const netimg *img, uint32_t row) {
    const deftables *d = &img->d;
    for (int i = 0; i < g_nested_n; i++)
        if (g_nested[i].img == img) {
            if (!g_nested[i].encl || row > g_nested[i].n) return 0;
            return g_nested[i].encl[row];
        }
    uint32_t n = d->nrows[T_TYPEDEF];
    uint32_t *encl = (uint32_t *)calloc((size_t)n + 1, sizeof *encl);
    if (!encl) return 0;
    if (d->nrows[T_NESTEDCLASS] && d->rowsize[T_NESTEDCLASS]) {
        size_t nrs = d->rowsize[T_NESTEDCLASS];
        size_t twid = idxsz(d, T_TYPEDEF);
        for (uint32_t r = 1; r <= d->nrows[T_NESTEDCLASS]; r++) {
            size_t o = d->off[T_NESTEDCLASS] + (size_t)(r - 1) * nrs;
            int ok = 1;
            uint32_t nested = rd_idx(img->tbl, img->tblsz, o, twid == 4, &ok);
            uint32_t enc = rd_idx(img->tbl, img->tblsz, o + twid, twid == 4, &ok);
            if (!ok) break;
            if (nested && nested <= n) encl[nested] = enc;
        }
    }
    /* Grow-only: evicting an image's table under binder priming made it rebuild the same
     * NestedClass scan repeatedly (one of the hot spots in the dtest-008 profile). Entries
     * die only at wet_netmeta_reset_caches. */
    if (g_nested_n >= g_nested_cap) {
        int nc = g_nested_cap ? g_nested_cap * 2 : 64;
        nested_cache *na = (nested_cache *)realloc(g_nested, (size_t)nc * sizeof *na);
        if (!na) { free(encl); return 0; }
        g_nested = na;
        g_nested_cap = nc;
    }
    int slot = g_nested_n++;
    g_nested[slot].img = img;
    g_nested[slot].encl = encl;
    g_nested[slot].n = n;
    return row <= n ? encl[row] : 0;
}

int wet_netmeta_type_row(const uint8_t *buf, size_t len, uint32_t row, wet_netmeta_type *out) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!out || !row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_TYPEDEF] || !d->rowsize[T_TYPEDEF]) return 0;
    if (row > d->nrows[T_TYPEDEF]) return 0;
    if (!type_row_fill(img, d, row, out)) return 0;
    /* NestedClass is the only place a nested type's enclosing type is named; nested_of keeps the
     * mapping for the image instead of rescanning it per row. */
    out->enclosing = nested_of(img, row);
    return 1;
}

int wet_netmeta_types(const uint8_t *buf, size_t len, wet_netmeta_type *out, int max) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!out || max <= 0 || !(img = net_load(buf, len, &why))) return -1;
    const deftables *d = &img->d;
    if (!d->nrows[T_TYPEDEF] || !d->rowsize[T_TYPEDEF]) return 0;

    int n = 0;
    for (uint32_t row = 1; row <= d->nrows[T_TYPEDEF] && n < max; row++) {
        if (!type_row_fill(img, d, row, &out[n])) return -1;
        n++;
    }

    /* NestedClass (0x29): NestedClass(tab), EnclosingClass(tab). Metadata gives a nested
     * type an EMPTY namespace and a bare name; the CLR's reflection instead reports the
     * enclosing namespace and an "Outer+Inner" name. That is why a flat name diff did not
     * match reflection -- this table is what closes it. */
    if (d->nrows[T_NESTEDCLASS] && d->rowsize[T_NESTEDCLASS]) {
        size_t nrs = d->rowsize[T_NESTEDCLASS];
        size_t twid = idxsz(d, T_TYPEDEF);
        for (uint32_t row = 1; row <= d->nrows[T_NESTEDCLASS]; row++) {
            size_t o = d->off[T_NESTEDCLASS] + (size_t)(row - 1) * nrs;
            int ok = 1;
            uint32_t nested = rd_idx(img->tbl, img->tblsz, o, twid == 4, &ok);
            uint32_t encl = rd_idx(img->tbl, img->tblsz, o + twid, twid == 4, &ok);
            if (!ok) break;
            if (nested >= 1 && nested <= (uint32_t)n && encl >= 1 && encl <= (uint32_t)n)
                out[nested - 1].enclosing = encl;
        }
    }
    return n;
}

/* The TypeDef table of one loaded image, filled ONCE per buffer.
 *
 * wet_netmeta_types() rebuilds every row on every call -- 3,360 rows for mscorlib, each one
 * reading strings and decoding coded indexes. That is fine for a tool that asks once and fatal
 * for a resolver that asks per call: measured with gdb on dtest-005, the sample sat in
 * `type_row_fill <- wet_netmeta_types <- find_in_image <- resolve_call` on the way to
 * `System.Object::Equals`, and dispatch took 14 of the programme's 30 seconds.
 *
 * Keyed by the buffer itself: a caller that reuses one buffer per assembly (which is what the
 * batch runner does, precisely so wet_netmeta's own parse cache pays off) gets the table for the
 * asking. */
typedef struct {
    const uint8_t *buf;
    size_t len;
    wet_netmeta_type *ts;
    int n;
    int *index;                   /* (ns,name) -> ts row slots+1, open addressing; built with the table */
    int index_n;                  /* power of two */
} wet_typecache;

static uint32_t type_name_hash(const char *ns, const char *nm) {
    uint32_t h = 2166136261u;
    for (const char *p = ns; p && *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    h ^= 0x1fu; h *= 16777619u;
    for (const char *p = nm; p && *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    return h;
}
static void typecache_build_index(wet_typecache *e) {
    int sz = 16;
    while (sz < 2 * e->n + 16) sz <<= 1;
    e->index = (int *)calloc((size_t)sz, sizeof(int));
    e->index_n = e->index ? sz : 0;
    if (!e->index) return;
    for (int i = 0; i < e->n; i++) {
        uint32_t h = type_name_hash(e->ts[i].ns, e->ts[i].name) & (uint32_t)(sz - 1);
        while (e->index[h]) h = (h + 1) & (uint32_t)(sz - 1);
        e->index[h] = i + 1;
    }
}

static wet_typecache *g_typecache;
static int g_typecache_n, g_typecache_cap;

int wet_netmeta_types_cached(const uint8_t *buf, size_t len, const wet_netmeta_type **outunused) {
    (void)outunused;
    if (!buf) return -1;
    for (int i = 0; i < g_typecache_n; i++)
        if (g_typecache[i].buf == buf && g_typecache[i].len == len) return g_typecache[i].n;
    wet_netmeta m;
    if (!wet_netmeta_parse(buf, len, &m)) return -1;
    int cap = (int)m.nrows_typedef + 4;
    wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
    if (!ts) return -1;
    int n = wet_netmeta_types(buf, len, ts, cap);
    if (n < 0) { free(ts); return -1; }
    /* Grow-only (see nested_of): synth images churn through this cache during binder
     * priming, and round-robin eviction kept throwing away mscorlib's 3,360-row table for
     * them to rebuild -- measured in the dtest-008 profile. */
    if (g_typecache_n >= g_typecache_cap) {
        int nc = g_typecache_cap ? g_typecache_cap * 2 : 64;
        wet_typecache *na = (wet_typecache *)realloc(g_typecache, (size_t)nc * sizeof *na);
        if (!na) { free(ts); return -1; }
        g_typecache = na;
        g_typecache_cap = nc;
    }
    int slot = g_typecache_n++;
    g_typecache[slot].buf = buf;
    g_typecache[slot].len = len;
    g_typecache[slot].ts = ts;
    g_typecache[slot].n = n;
    g_typecache[slot].index = NULL;
    g_typecache[slot].index_n = 0;
    typecache_build_index(&g_typecache[slot]);
    return n;
}

/* Drop every cache keyed by a buffer or image POINTER. Called when the host adds an image: the
 * batch runner reuses addresses across programs, and a table kept across that boundary answered
 * the next program out of the last one's metadata. */
#define WET_NM_N 16384
typedef struct { const uint8_t *buf; uint32_t len; uint32_t tok; uint32_t kind; uint16_t slen; char name[192]; } wet_nm_ent;
static wet_nm_ent g_nm[WET_NM_N];
void wet_netmeta_reset_caches(void) {
    memset(g_nm, 0, sizeof g_nm);
    g_net_last = NULL;
    g_net_last_buf = NULL;
    g_net_last_len = 0;
    for (int i = 0; i < g_typecache_n; i++) {
        free(g_typecache[i].ts);
        free(g_typecache[i].index);
        g_typecache[i].index = NULL;
        g_typecache[i].index_n = 0;
        g_typecache[i].buf = NULL;
        g_typecache[i].len = 0;
        g_typecache[i].ts = NULL;
        g_typecache[i].n = 0;
    }
    g_typecache_n = 0;
    for (int i = 0; i < g_nested_n; i++) {
        free(g_nested[i].encl);
        g_nested[i].img = NULL;
        g_nested[i].encl = NULL;
        g_nested[i].n = 0;
    }
    g_nested_n = 0;
}

/* How many TypeDefs in this image carry (ns, name); *row_out gets the first one's row.
 * The per-image name index replaces a full table scan per lookup (binder priming resolves
 * the same names against every loaded image, millions of times). */
int wet_netmeta_find_type(const uint8_t *buf, size_t len, const char *ns, const char *nm, uint32_t *row_out) {
    if (wet_netmeta_types_cached(buf, len, NULL) < 0) return 0;
    for (int i = 0; i < g_typecache_n; i++) {
        wet_typecache *e = &g_typecache[i];
        if (e->buf != buf || e->len != len) continue;
        if (!e->index) return 0;
        uint32_t h = type_name_hash(ns, nm) & (uint32_t)(e->index_n - 1);
        int count = 0;
        while (e->index[h]) {
            const wet_netmeta_type *t = &e->ts[e->index[h] - 1];
            if (!strcmp(t->ns, ns) && !strcmp(t->name, nm)) {
                if (!count && row_out) *row_out = t->row;
                count++;
            }
            h = (h + 1) & (uint32_t)(e->index_n - 1);
        }
        return count;
    }
    return 0;
}

const wet_netmeta_type *wet_netmeta_types_get(const uint8_t *buf, size_t len) {
    if (wet_netmeta_types_cached(buf, len, NULL) < 0) return NULL;
    for (int i = 0; i < g_typecache_n; i++)
        if (g_typecache[i].buf == buf && g_typecache[i].len == len) return g_typecache[i].ts;
    return NULL;
}


/* A Field's constant (table 0x0B): Type(u1), Parent(HasConstant coded), Value(blob). An enum's
 * literal values live here and nowhere else -- a `[Flags]` enum's names are just static literal
 * fields, and `Color.Green.ToString()` cannot be answered without this table. Only integer
 * constants are read: an enum's underlying type is one of the integer primitives, and a float
 * or string constant would not be an enum literal. */
int wet_netmeta_field_constant(const uint8_t *buf, size_t len, uint32_t field_row, uint8_t *etype,
                               int64_t *value) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!field_row || !value || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_CONSTANT] || !d->rowsize[T_CONSTANT]) return 0;
    size_t rs = d->rowsize[T_CONSTANT];
    size_t pw = codedsz(d, &CODED_HASCONSTANT);
    int bw = d->wide_blob ? 4 : 2;
    for (uint32_t row = 1; row <= d->nrows[T_CONSTANT]; row++) {
        size_t o = d->off[T_CONSTANT] + (size_t)(row - 1) * rs;
        uint32_t ty32 = 0;
        if (!rd_u8(img->tbl, img->tblsz, o, &ty32)) return 0;
        uint8_t ty = (uint8_t)ty32;
        int ok = 1;
        /* Type occupies TWO bytes in the row (a byte of padding after the element type),
         * then Parent, then Value -- the same widths table_rowsizes() computes, which is why
         * the offsets agree: Constant rowsize here is 6 = 2 + 2 + 2. Reading Parent at o+1
         * found 0x0800 for Field row 2 and no constant ever matched its field. */
        uint32_t parent = rd_idx(img->tbl, img->tblsz, o + 2, pw == 4, &ok);
        if (!ok) return 0;
        if ((parent & 0x3u) != 0 || (parent >> 2) != field_row) continue;
        uint32_t bidx = rd_idx(img->tbl, img->tblsz, o + 2 + pw, bw == 4, &ok);
        if (!ok) return 0;
        const uint8_t *bp = NULL;
        size_t bn = 0;
        if (!wet_netmeta_blob(buf, len, bidx, &bp, &bn) || !bp || !bn) return 0;
        int64_t v = 0;
        switch (ty) {
        case 0x02: case 0x04: case 0x05:                     /* BOOLEAN, I1, U1 */
            if (bn < 1) return 0;
            v = (ty == 0x04) ? (int8_t)bp[0] : (int64_t)bp[0];
            break;
        case 0x03: case 0x06: case 0x07:                     /* CHAR, I2, U2 */
            if (bn < 2) return 0;
            v = (ty == 0x06) ? (int16_t)(bp[0] | (bp[1] << 8))
                             : (int64_t)(uint16_t)(bp[0] | (bp[1] << 8));
            break;
        case 0x08: case 0x09:                                /* I4, U4 */
            if (bn < 4) return 0;
            v = (ty == 0x08) ? (int32_t)((uint32_t)bp[0] | ((uint32_t)bp[1] << 8) |
                                         ((uint32_t)bp[2] << 16) | ((uint32_t)bp[3] << 24))
                             : (int64_t)((uint32_t)bp[0] | ((uint32_t)bp[1] << 8) |
                                         ((uint32_t)bp[2] << 16) | ((uint32_t)bp[3] << 24));
            break;
        case 0x0A: case 0x0B: {                              /* I8, U8 */
            if (bn < 8) return 0;
            uint64_t u = 0;
            for (int i = 7; i >= 0; i--) u = (u << 8) | bp[i];
            v = (int64_t)u;
            break;
        }
        default:
            return 0;                                        /* not an integer literal */
        }
        if (etype) *etype = ty;
        *value = v;
        return 1;
    }
    return 0;
}

/* A FIELD's constant, RAW: the element type plus the blob as stored. `wet_netmeta_field_constant`
 * above only decodes INTEGERS, so a `const string` or a `const double` field read through
 * reflection had nothing to answer with and fell through to the field's static storage -- which for
 * a literal is empty, so the call returned no value at all (measured as a stack underflow in
 * RtFieldInfo.UnsafeGetValue on the very next instruction). HasConstant tags (II.24.2.6): 0 Field,
 * 1 Param. */
int wet_netmeta_field_constant_raw(const uint8_t *buf, size_t len, uint32_t field_row, uint8_t *etype,
                                   const uint8_t **bp_out, size_t *bn_out) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!field_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_CONSTANT] || !d->rowsize[T_CONSTANT]) return 0;
    size_t rs = d->rowsize[T_CONSTANT];
    size_t pw = codedsz(d, &CODED_HASCONSTANT);
    int bw = d->wide_blob ? 4 : 2;
    for (uint32_t row = 1; row <= d->nrows[T_CONSTANT]; row++) {
        size_t o = d->off[T_CONSTANT] + (size_t)(row - 1) * rs;
        uint32_t ty32 = 0;
        if (!rd_u8(img->tbl, img->tblsz, o, &ty32)) return 0;
        int ok = 1;
        uint32_t parent = rd_idx(img->tbl, img->tblsz, o + 2, pw == 4, &ok);
        if (!ok) return 0;
        if ((parent & 0x3u) != 0u || (parent >> 2) != field_row) continue;
        uint32_t bidx = rd_idx(img->tbl, img->tblsz, o + 2 + pw, bw == 4, &ok);
        if (!ok) return 0;
        const uint8_t *bp = NULL;
        size_t bn = 0;
        if (!wet_netmeta_blob(buf, len, bidx, &bp, &bn) || !bp) return 0;
        if (etype) *etype = (uint8_t)ty32;
        if (bp_out) *bp_out = bp;
        if (bn_out) *bn_out = bn;
        return 1;
    }
    return 0;
}

/* A PARAMETER's constant (table 0x0B, HasConstant tag 1). `[Optional][DefaultParameterValue(1)]
 * int u` keeps its 1 here and nowhere else, so `ParameterInfo.DefaultValue` cannot be answered
 * without this read. The blob is returned as-is: the element type decides how to read it, and a
 * decimal constant is a CLASS tag whose blob is the 16 bytes of the value. */
int wet_netmeta_param_constant(const uint8_t *buf, size_t len, uint32_t param_row, uint8_t *etype,
                               const uint8_t **bp_out, size_t *bn_out) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!param_row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_CONSTANT] || !d->rowsize[T_CONSTANT]) return 0;
    size_t rs = d->rowsize[T_CONSTANT];
    size_t pw = codedsz(d, &CODED_HASCONSTANT);
    int bw = d->wide_blob ? 4 : 2;
    for (uint32_t row = 1; row <= d->nrows[T_CONSTANT]; row++) {
        size_t o = d->off[T_CONSTANT] + (size_t)(row - 1) * rs;
        uint32_t ty32 = 0;
        if (!rd_u8(img->tbl, img->tblsz, o, &ty32)) return 0;
        int ok = 1;
        uint32_t parent = rd_idx(img->tbl, img->tblsz, o + 2, pw == 4, &ok);
        if (!ok) return 0;
        /* HasConstant: tag 1 is Param (II.24.2.6). */
        if ((parent & 0x3u) != 1u || (parent >> 2) != param_row) continue;
        uint32_t bidx = rd_idx(img->tbl, img->tblsz, o + 2 + pw, bw == 4, &ok);
        if (!ok) return 0;
        const uint8_t *bp = NULL;
        size_t bn = 0;
        if (!wet_netmeta_blob(buf, len, bidx, &bp, &bn) || !bp) return 0;
        if (etype) *etype = (uint8_t)ty32;
        if (bp_out) *bp_out = bp;
        if (bn_out) *bn_out = bn;
        return 1;
    }
    return 0;
}


/* Does a TypeDef carry an attribute whose type has this full name? Only a MEMBERREF ctor can be
 * resolved by name here (a MethodDef ctor belongs to a type that would have to be looked up in
 * reverse); `[Flags]` comes from mscorlib and is always a MemberRef. */
/* Every CustomAttribute row whose parent is (tag, row), in row order.
 * `wet_netmeta_type_has_attr` answers a yes/no question about one attribute NAME -- all `[Flags]`
 * handling ever needed. Reflection needs INSTANCES: the constructor as a TOKEN, so the caller can
 * resolve it in the right image, and the value blob, which is where the arguments live.
 * HasCustomAttribute tags: 0 MethodDef, 1 Field, 3 TypeDef, 4 Param.
 */
int wet_netmeta_customattrs_of(const uint8_t *buf, size_t len, uint32_t parent_tag,
                               uint32_t parent_row, wet_netmeta_ca *out, int max) {
    const netimg *img = net_load(buf, len, NULL);
    if (!img || !parent_row || max < 0) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_CUSTOMATTRIBUTE] || !d->rowsize[T_CUSTOMATTRIBUTE]) return 0;
    size_t rs = d->rowsize[T_CUSTOMATTRIBUTE];
    size_t pw = hca_wid(d);
    size_t tw = codedsz(d, &CODED_CUSTOMATTRIBUTETYPE);
    int bw = d->wide_blob ? 4 : 2;
    int k = 0;
    for (uint32_t row = 1; row <= d->nrows[T_CUSTOMATTRIBUTE]; row++) {
        size_t o = d->off[T_CUSTOMATTRIBUTE] + (size_t)(row - 1) * rs;
        int ok = 1;
        uint32_t parent = rd_idx(img->tbl, img->tblsz, o, pw == 4, &ok);
        uint32_t ctor   = rd_idx(img->tbl, img->tblsz, o + pw, tw == 4, &ok);
        uint32_t bidx   = rd_idx(img->tbl, img->tblsz, o + pw + tw, bw == 4, &ok);
        if (!ok) return k;
        if ((parent & 0x1Fu) != (parent_tag & 0x1Fu) || (parent >> 5) != parent_row) continue;
        uint32_t tag = ctor & 0x7u, cr = ctor >> 3;      /* 2 MethodDef, 3 MemberRef */
        if (!cr || (tag != 2u && tag != 3u)) continue;
        if (k >= max) break;
        if (out) {
            out[k].row = row;
            out[k].ctor_tok = (tag == 2u ? 0x06000000u : 0x0A000000u) | cr;
            out[k].value_idx = bidx;
        }
        k++;
    }
    return k;
}

/* Every DeclarativeSecurity row naming one parent (II.22.11): Action u16, Parent coded
 * (HasDeclSecurity, 2 bits), PermissionSet blob index. The blob gathers all attributes of
 * that action; FX decodes it back into instances for GetCustomAttributes. */
int wet_netmeta_declsec_of(const uint8_t *buf, size_t len, uint32_t ds_tag,
                           uint32_t parent_row, wet_netmeta_declsec *out, int max) {
    const netimg *img = net_load(buf, len, NULL);
    if (!img || !parent_row || max < 0 || ds_tag > 2u) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_DECLSECURITY] || !d->rowsize[T_DECLSECURITY]) return 0;
    size_t rs = d->rowsize[T_DECLSECURITY];
    size_t pw = codedsz(d, &CODED_HASDECLSECURITY);
    int bw = d->wide_blob ? 4 : 2;
    int k = 0;
    for (uint32_t row = 1; row <= d->nrows[T_DECLSECURITY]; row++) {
        size_t o = d->off[T_DECLSECURITY] + (size_t)(row - 1) * rs;
        int ok = 1;
        uint32_t action = rd_idx(img->tbl, img->tblsz, o, 0, &ok) & 0xFFFFu;
        uint32_t parent = rd_idx(img->tbl, img->tblsz, o + 2, pw == 4, &ok);
        uint32_t bidx   = rd_idx(img->tbl, img->tblsz, o + 2 + pw, bw == 4, &ok);
        if (!ok) return k;
        if ((parent & 0x3u) != ds_tag || (parent >> 2) != parent_row) continue;
        if (k >= max) break;
        if (out) {
            out[k].row = row;
            out[k].action = (uint16_t)action;
            out[k].blob_idx = bidx;
        }
        k++;
    }
    return k;
}

/* ONE ImplMap row by forwarded METHOD (II.22.19). See wet_netmeta.h. */
int wet_netmeta_pinvoke_of(const uint8_t *buf, size_t len, uint32_t meth_row,
                           wet_netmeta_pinvoke *out) {
    const netimg *img = net_load(buf, len, NULL);
    if (!img || !meth_row || !out) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_IMPLMAP] || !d->rowsize[T_IMPLMAP]) return 0;
    size_t rs = d->rowsize[T_IMPLMAP];
    size_t mw = codedsz(d, &CODED_MEMBERFORWARDED);
    int sw = d->wide_str ? 4 : 2;
    size_t tw = d->nrows[T_MODULEREF] >= 65536 ? 4 : 2;
    for (uint32_t row = 1; row <= d->nrows[T_IMPLMAP]; row++) {
        size_t o = d->off[T_IMPLMAP] + (size_t)(row - 1) * rs;
        int ok = 1;
        uint32_t flags = rd_idx(img->tbl, img->tblsz, o, 0, &ok) & 0xFFFFu;
        uint32_t fwd = rd_idx(img->tbl, img->tblsz, o + 2, mw == 4, &ok);
        uint32_t iname = rd_idx(img->tbl, img->tblsz, o + 2 + mw, sw == 4, &ok);
        uint32_t scope = rd_idx(img->tbl, img->tblsz, o + 2 + mw + (size_t)sw, tw == 4, &ok);
        if (!ok) return 0;
        if ((fwd & 1u) != 1u || (fwd >> 1) != meth_row) continue;   /* tag 1 = MethodDef */
        out->flags = (uint16_t)flags;
        {
            const char *es9 = wet_netmeta_heap_string(buf, len, iname);
            snprintf(out->entry, sizeof out->entry, "%s", es9 ? es9 : "");
        }
        out->dll[0] = 0;
        if (scope >= 1 && scope <= d->nrows[T_MODULEREF] && d->rowsize[T_MODULEREF]) {
            size_t mo = d->off[T_MODULEREF] + (size_t)(scope - 1) * d->rowsize[T_MODULEREF];
            int ok2 = 1;
            uint32_t nm = rd_idx(img->tbl, img->tblsz, mo, sw == 4, &ok2);
            if (ok2) {
                const char *ds9 = wet_netmeta_heap_string(buf, len, nm);
                snprintf(out->dll, sizeof out->dll, "%s", ds9 ? ds9 : "");
            }
        }
        return 1;
    }
    return 0;
}

/* ONE CustomAttribute row by ROW NUMBER: the ctor token and the value blob index. The public
 * `MetadataImport.GetCustomAttributeProps(token, out ctorToken, out ConstArray)` asks about a row it
 * already holds a token for, so this is the by-row inverse of customattrs_of. */
/* The PARENT of one CustomAttribute row, decoded from the HasCustomAttribute coded index into a
 * metadata token: `(table << 24) | (row >> 5)`. tag -> table is the inverse of the 5-bit encoding
 * above (0 MethodDef, 1 Field, 2 TypeRef, 3 TypeDef, 4 Param, 6 MemberRef, 7 Module, 9 Property,
 * 10 Event, 13 TypeSpec, 14 Assembly); an unmapped tag answers 0, not a plausible wrong table. */
/* How many CustomAttribute rows this image has. A measurement aid: a token past the end must refuse,
 * and this is what says whether it is past the end of THIS image or of another one. */
uint32_t wet_netmeta_ca_rows(const uint8_t *buf, size_t len) {
    const netimg *img = net_load(buf, len, NULL);
    return img ? img->d.nrows[T_CUSTOMATTRIBUTE] : 0;
}

/* The PARENT of a member token -- what `MetadataImport.GetParentToken` actually means. Measured
 * from the caller, not assumed: `RuntimeCustomAttributeData..ctor` passes `caCtorToken` and asks for
 * the declaring type, and `RuntimeModule.ResolveMethod` passes a method token and asks for its type.
 * So this is NOT a CustomAttribute-row lookup (row 23960 is a MethodDef row in mscorlib, which has
 * 20891 CustomAttribute rows -- the out-of-range refusal that proved it).
 *   MethodDef 0x06 -> declaring TypeDef 0x02 (the TypeDef whose MethodList covers the row)
 *   MemberRef 0x0A -> its Class, decoded from MemberRefParent (0 TypeDef, 1 TypeRef, 2 ModuleRef,
 *                     3 MethodDef, 4 TypeSpec)
 *   MethodSpec 0x2B -> the method it instantiates (MethodDefOrRef)
 */
/* Is this a token of a row that EXISTS in this image? `MetadataImport.IsValidToken` is asked exactly
 * that, and the table id in the high byte is the metadata table number (II.22), which is the same
 * numbering the T_* enum uses, so no mapping is needed -- only a bounds check. */
int wet_netmeta_token_valid(const uint8_t *buf, size_t len, uint32_t tok) {
    const netimg *img = net_load(buf, len, NULL);
    if (!img || !tok) return 0;
    uint32_t table = tok >> 24, row = tok & 0x00FFFFFFu;
    if (table > 0x2Cu || !row) return 0;
    return row <= img->d.nrows[table];
}

int wet_netmeta_parent_of_token(const uint8_t *buf, size_t len, uint32_t tok, uint32_t *parent_tok) {
    if (!parent_tok || !tok) return 0;
    uint32_t table = tok >> 24, row = tok & 0x00FFFFFFu;
    if (!row) return 0;
    if (table == 0x06u) {
        const wet_netmeta_type *types = wet_netmeta_types_get(buf, len);
        if (!types) return 0;
        int nt = wet_netmeta_types_cached(buf, len, NULL);
        int ok = 0;
        for (int i = 0; i < nt; i++) {
            if (row < types[i].methods_first || row > types[i].methods_last) continue;
            *parent_tok = 0x02000000u | (uint32_t)(i + 1);
            ok = 1;
            break;
        }
        return ok;
    }
    if (table == 0x0Au) {
        uint32_t cls = 0, mrsig = 0;
        char mrname[256];
        /* name/cap/sig are REQUIRED by this reader: passing NULL/0 made every MemberRef look absent,
         * and `token 0x0A000004 has no parent` was the honest refusal that showed it. */
        int mok = wet_netmeta_memberref(buf, len, row, &cls, mrname, sizeof mrname, &mrsig);
        if (getenv("WET_MDDBG"))
            fprintf(stderr, "[mr] row=%u ok=%d cls=0x%08X name=%s nca=%u\n", row, mok, cls,
                    mok ? mrname : "?", wet_netmeta_ca_rows(buf, len));
        if (!mok) return 0;
        /* `class_tok` is ALREADY decoded as (table << 24) | row -- the API promises that -- so it is
         * the answer as it stands. Decoding it a second time as a coded index read tag 6 off
         * 0x01000006 and refused a MemberRef that had resolved perfectly (name=".ctor"). */
        *parent_tok = cls;
        return 1;
    }
    if (table == 0x2Bu) {
        uint32_t mt = 0;
        if (!wet_netmeta_methodspec(buf, len, row, &mt, NULL, NULL)) return 0;
        *parent_tok = mt;
        return 1;
    }
    if (table == 0x04u) {           /* FieldDef: declaring type by field range */
        const wet_netmeta_type *types = wet_netmeta_types_get(buf, len);
        if (!types) return 0;
        int nt = wet_netmeta_types_cached(buf, len, NULL);
        int ok = 0;
        for (int i = 0; i < nt; i++) {
            if (!types[i].fields_first || row < types[i].fields_first ||
                row > types[i].fields_last) continue;
            *parent_tok = 0x02000000u | (uint32_t)(i + 1);
            ok = 1;
            break;
        }
        return ok;
    }
    if (table == 0x17u) {           /* PropertyDef: declaring type via PropertyMap ranges */
        const wet_netmeta_type *types = wet_netmeta_types_get(buf, len);
        if (!types) return 0;
        int nt = wet_netmeta_types_cached(buf, len, NULL);
        int ok = 0;
        for (int i = 0; i < nt && !ok; i++) {
            wet_netmeta_prop prs[64];
            int npr = 0;
            if (!wet_netmeta_props_of_type(buf, len, (uint32_t)(i + 1), prs, 64, &npr)) continue;
            for (int q = 0; q < npr; q++)
                if (prs[q].row == row) { *parent_tok = 0x02000000u | (uint32_t)(i + 1); ok = 1; break; }
        }
        return ok;
    }
    if (table == 0x14u) {           /* EventDef: declaring type via EventMap ranges */
        const wet_netmeta_type *types = wet_netmeta_types_get(buf, len);
        if (!types) return 0;
        int nt = wet_netmeta_types_cached(buf, len, NULL);
        int ok = 0;
        for (int i = 0; i < nt && !ok; i++) {
            wet_netmeta_event evs[64];
            int nev = 0;
            if (!wet_netmeta_events_of_type(buf, len, (uint32_t)(i + 1), evs, 64, &nev)) continue;
            for (int q = 0; q < nev; q++)
                if (evs[q].row == row) { *parent_tok = 0x02000000u | (uint32_t)(i + 1); ok = 1; break; }
        }
        return ok;
    }
    return 0;
}

int wet_netmeta_cattr_parent(const uint8_t *buf, size_t len, uint32_t row, uint32_t *parent_tok) {
    const netimg *img = net_load(buf, len, NULL);
    if (!img || !row) return 0;
    const deftables *d = &img->d;
    if (row > d->nrows[T_CUSTOMATTRIBUTE] || !d->rowsize[T_CUSTOMATTRIBUTE]) return 0;
    size_t rs = d->rowsize[T_CUSTOMATTRIBUTE];
    size_t pw = hca_wid(d);
    size_t o = d->off[T_CUSTOMATTRIBUTE] + (size_t)(row - 1) * rs;
    int ok = 1;
    uint32_t parent = rd_idx(img->tbl, img->tblsz, o, pw == 4, &ok);
    if (!ok) return 0;
    uint32_t tag = parent & 0x1Fu, pr = parent >> 5;
    uint32_t table;
    switch (tag) {
    case 0: table = 0x06; break;
    case 1: table = 0x04; break;
    case 2: table = 0x01; break;
    case 3: table = 0x02; break;
    case 4: table = 0x08; break;
    case 5: table = 0x09; break;      /* InterfaceImpl */
    case 6: table = 0x0A; break;
    case 7: table = 0x00; break;
    case 8: table = 0x0E; break;      /* DeclSecurity  */
    case 9: table = 0x17; break;
    case 10: table = 0x14; break;
    case 11: table = 0x11; break;     /* StandAloneSig (0x11, not 0x0B: 0x0B is Constant) */
    case 12: table = 0x1A; break;     /* ModuleRef     */
    case 13: table = 0x1B; break;
    case 14: table = 0x20; break;
    case 15: table = 0x23; break;     /* AssemblyRef   */
    case 16: table = 0x26; break;     /* File          */
    case 17: table = 0x27; break;     /* ExportedType  */
    case 18: table = 0x28; break;     /* ManifestResource */
    case 19: table = 0x2A; break;     /* GenericParam  */
    case 20: table = 0x2C; break;     /* GenericParamConstraint */
    case 21: table = 0x2B; break;     /* MethodSpec    */
    default: return 0;
    }
    if (parent_tok) *parent_tok = (table << 24) | pr;
    return 1;
}

int wet_netmeta_cattr_at(const uint8_t *buf, size_t len, uint32_t row, uint32_t *ctor_tok,
                         uint32_t *value_idx) {
    const netimg *img = net_load(buf, len, NULL);
    if (!img || !row) return 0;
    const deftables *d = &img->d;
    if (row > d->nrows[T_CUSTOMATTRIBUTE] || !d->rowsize[T_CUSTOMATTRIBUTE]) return 0;
    size_t rs = d->rowsize[T_CUSTOMATTRIBUTE];
    size_t pw = hca_wid(d);
    size_t tw = codedsz(d, &CODED_CUSTOMATTRIBUTETYPE);
    int bw = d->wide_blob ? 4 : 2;
    size_t o = d->off[T_CUSTOMATTRIBUTE] + (size_t)(row - 1) * rs;
    int ok = 1;
    uint32_t ctor = rd_idx(img->tbl, img->tblsz, o + pw, tw == 4, &ok);
    uint32_t bidx = rd_idx(img->tbl, img->tblsz, o + pw + tw, bw == 4, &ok);
    if (!ok) return 0;
    uint32_t tag = ctor & 0x7u, cr = ctor >> 3;
    if (!cr || (tag != 2u && tag != 3u)) return 0;
    if (ctor_tok) *ctor_tok = (tag == 2u ? 0x06000000u : 0x0A000000u) | cr;
    if (value_idx) *value_idx = bidx;
    return 1;
}

int wet_netmeta_customattrs(const uint8_t *buf, size_t len, uint32_t typedef_row,
                            wet_netmeta_ca *out, int max) {
    return wet_netmeta_customattrs_of(buf, len, 3u, typedef_row, out, max);
}

/* The SAME walk, for ANY CustomAttribute parent. HasCustomAttribute tags (II.22): 0 MethodDef,
 * 1 Field, 2 TypeRef, 3 TypeDef, 4 Param, 5 InterfaceImpl, 6 MemberRef, 7 Module, 8 DeclSecurity,
 * 9 Property, 10 Event, 11 StandAloneSig, 12 ModuleRef, 13 TypeSpec, 14 Assembly, 15 AssemblyRef,
 * ... The tag is the low 5 bits of the parent index, so one loop answers every parent.
 *
 * Added for the ASSEMBLY (tag 14, row 1): `ManifestBasedResourceGroveler` asks whether the assembly
 * carries NeutralResourcesLanguageAttribute, and that question has to be answered from metadata, not
 * guessed -- the measured answer for these programs is "no attribute", and a runtime that says so
 * without looking would be guessing. */
/* Every CustomAttribute row whose parent is (tag, row), WITHOUT filtering by attribute name:
 * `MetadataImport.EnumCustomAttributes(ref result, int parentToken)` asks for the whole list and the
 * managed side resolves each ctor afterwards. Same row walk as parent_attr_blob, one fewer condition.
 * HasCustomAttribute is 5 tag bits; the CALLER maps a metadata table to its tag (II.22). */
int wet_netmeta_parent_attrs(const uint8_t *buf, size_t len, uint32_t parent_tag, uint32_t parent_row,
                             uint32_t *rows, int cap) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!parent_row || !rows || cap < 1 || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_CUSTOMATTRIBUTE] || !d->rowsize[T_CUSTOMATTRIBUTE]) return 0;
    size_t rs = d->rowsize[T_CUSTOMATTRIBUTE];
    size_t pw = hca_wid(d);
    int n = 0;
    for (uint32_t row = 1; row <= d->nrows[T_CUSTOMATTRIBUTE] && n < cap; row++) {
        size_t o = d->off[T_CUSTOMATTRIBUTE] + (size_t)(row - 1) * rs;
        int ok = 1;
        uint32_t parent = rd_idx(img->tbl, img->tblsz, o, pw == 4, &ok);
        if (!ok) break;
        if ((parent & 0x1Fu) != parent_tag || (parent >> 5) != parent_row) continue;
        rows[n++] = row;
    }
    return n;
}

int wet_netmeta_parent_attr_blob(const uint8_t *buf, size_t len, uint32_t parent_tag,
                                 uint32_t parent_row, const char *attr_name,
                                 uint32_t *value_idx) {
    if (value_idx) *value_idx = 0;
    const netimg *img = NULL;
    const char *why = "ok";
    if (!parent_row || !attr_name || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_CUSTOMATTRIBUTE] || !d->rowsize[T_CUSTOMATTRIBUTE]) return 0;
    size_t rs = d->rowsize[T_CUSTOMATTRIBUTE];
    size_t pw = hca_wid(d);
    size_t tw = codedsz(d, &CODED_CUSTOMATTRIBUTETYPE);
    for (uint32_t row = 1; row <= d->nrows[T_CUSTOMATTRIBUTE]; row++) {
        size_t o = d->off[T_CUSTOMATTRIBUTE] + (size_t)(row - 1) * rs;
        int ok = 1;
        uint32_t parent = rd_idx(img->tbl, img->tblsz, o, pw == 4, &ok);
        uint32_t ctor = rd_idx(img->tbl, img->tblsz, o + pw, tw == 4, &ok);
        if (!ok) return 0;
        /* The VALUE column is read only once a row is known to be the one wanted, and a row whose
         * value column cannot be read is skipped rather than ending the walk: reading it eagerly is
         * what made a malformed trailing row hide every later attribute (measured: dtest-007 went
         * SAME -> REFUSED when the read was unconditional). rd_idx's width argument is a FLAG
         * (nonzero = four bytes), not a byte count. */
        uint32_t bidx = 0;
        int vok = 1;
        /* HasCustomAttribute: 5 tag bits; the CALLER names the tag it wants. */
        if ((parent & 0x1Fu) != parent_tag || (parent >> 5) != parent_row) continue;
        bidx = rd_idx(img->tbl, img->tblsz, o + pw + tw, d->wide_blob != 0, &vok);
        if (!vok) continue;
        /* CustomAttributeType: 3 tag bits; tag 3 = MemberRef, tag 2 = MethodDef. */
        uint32_t tag = ctor & 0x7u, ctor_row = ctor >> 3;
        if (!ctor_row) continue;
        if (tag == 2) {
            /* A MethodDef ctor: the attribute is applied INSIDE the assembly that declares it,
             * which is how mscorlib marks its own `[Flags]` enums. Only MemberRef (tag 3) was
             * handled, so a framework enum's FlagsAttribute was invisible -- a combined
             * NumberStyles printed "3" while a program-declared flags enum printed "A, B". */
            uint32_t cap = d->nrows[T_TYPEDEF] + 4;
            wet_netmeta_type *ts = (wet_netmeta_type *)malloc((size_t)cap * sizeof *ts);
            if (!ts) return 0;
            int nt = wet_netmeta_types(buf, len, ts, (int)cap);
            int hit = 0;
            for (int i = 0; i < nt && !hit; i++) {
                if (!ts[i].methods_last) continue;
                if (ctor_row < ts[i].methods_first || ctor_row > ts[i].methods_last) continue;
                char tn2[2 * WET_NET_NAME_MAX + 2];
                snprintf(tn2, sizeof tn2, "%s%s%s", ts[i].ns, ts[i].ns[0] ? "." : "", ts[i].name);
                if (!strcmp(tn2, attr_name)) hit = 1;
            }
            free(ts);
            if (hit) return 1;
            continue;
        }
        if (tag != 3) continue;
        uint32_t ctok = 0, sig = 0;
        char nm[WET_NET_NAME_MAX];
        if (!wet_netmeta_memberref(buf, len, ctor_row, &ctok, nm, sizeof nm, &sig)) continue;
        char tn[WET_NET_NAME_MAX];
        if (!wet_netmeta_token_name(buf, len, ctok, tn, sizeof tn)) continue;
        if (!strcmp(tn, attr_name)) {
            if (value_idx) *value_idx = bidx;
            return 1;
        }
    }
    return 0;
}

int wet_netmeta_parent_has_attr(const uint8_t *buf, size_t len, uint32_t parent_tag,
                                uint32_t parent_row, const char *attr_name) {
    return wet_netmeta_parent_attr_blob(buf, len, parent_tag, parent_row, attr_name, NULL);
}

int wet_netmeta_type_has_attr(const uint8_t *buf, size_t len, uint32_t typedef_row,
                              const char *attr_name) {
    return wet_netmeta_parent_has_attr(buf, len, 3u, typedef_row, attr_name);
}

/* The assembly's ENTRY POINT, as the CLI states it: the Cor20 header's EntryPointToken (II.24.2.3,
 * at offset 0x14 of the CLI header), which is a MethodDef token for a managed image. A program does
 * not have to call its entry `Program.Main` -- Mono's compiler test suite alone contains forty
 * different entry classes -- and looking for a NAME is what made every one of them report "no
 * Program.Main()". The token says which method runs; the TypeDef whose MethodList covers that row
 * says who owns it.
 *
 * Returns 1 and fills the full type name and the method name, 0 when the image has no managed entry
 * point (a library, or a native entry), -1 when the headers cannot be read.
 */
static uint32_t rd_le32(const uint8_t *p);

int wet_netmeta_entry_point(const uint8_t *buf, size_t len, char *type_full, size_t tcap,
                            char *method, size_t mcap, uint32_t *method_row) {
    if (method_row) *method_row = 0;
    if (!buf || len < 0x40) return -1;
    uint32_t pe = rd_le32(buf + 0x3C);
    if (pe + 24 + 2 > len || buf[pe] != 'P' || buf[pe + 1] != 'E') return -1;
    size_t opt = (size_t)pe + 24;
    uint16_t magic = (uint16_t)(buf[opt] | (buf[opt + 1] << 8));
    size_t dd = opt + (magic == 0x20B ? 112 : 96);
    size_t cli_dir = dd + 14 * 8;
    if (cli_dir + 8 > len) return -1;
    uint32_t cli_rva = rd_le32(buf + cli_dir);
    if (!cli_rva) return 0;
    size_t cli_off = 0;
    if (!wet_netmeta_rva_to_off(buf, len, cli_rva, &cli_off)) return -1;
    if (cli_off + 0x18 > len) return -1;
    uint32_t ep = rd_le32(buf + cli_off + 0x14);
    if (getenv("WET_ENTRY_TRACE"))
        fprintf(stderr, "[ep] pe=0x%X magic=0x%X cli_rva=0x%X off=0x%X token=0x%08X\n", (unsigned)pe,
                (unsigned)magic, (unsigned)cli_rva, (unsigned)cli_off, (unsigned)ep);
    if ((ep >> 24) != 0x06u) return 0;                  /* not a MethodDef: IL-only image, native */
    uint32_t mrow = ep & 0x00FFFFFFu;
    const char *why = "ok";
    const netimg *img = net_load(buf, len, &why);
    if (!img || !img->d.nrows[T_TYPEDEF]) return -1;
    wet_netmeta_type *types = (wet_netmeta_type *)calloc(4096, sizeof *types);
    if (!types) return -1;
    int nt = wet_netmeta_types(buf, len, types, 4096);
    if (nt < 0) { free(types); return -1; }
    for (int i = 0; i < nt; i++) {
        /* methods_last is INCLUSIVE (TypeDef.MethodList of the NEXT type minus one): a type whose
         * entry point is its last method was skipped by `>=`, which is most classes. */
        if (mrow < types[i].methods_first || mrow > types[i].methods_last) continue;
        /* The row of this type in the TypeDef table is i+1 (wet_netmeta_types fills from row 1). */
        if (!wet_netmeta_token_name(buf, len, 0x02000000u | (uint32_t)(i + 1), type_full, tcap)) {
            free(types);
            return -1;
        }
        /* The method name by ROW, not by scanning a capped method list: a Tester class with
         * more than 64 test methods put its Main past the cap and the entry was missed
         * (dtest-006). */
        const char *nm9 = wet_netmeta_method_name_ptr(buf, len, mrow);
        if (nm9) {
            snprintf(method, mcap, "%s", nm9);
            if (method_row) *method_row = mrow;
            free(types);
            return method[0] ? 1 : 0;
        }
        break;
    }
    free(types);
    return 0;
}

/* The type's full name AS THE CLR SPELLS IT: namespace, then the enclosing types joined by '+'
 * (only the NestedClass table says which type encloses which), then the name -- which already
 * carries its arity (`List`1`). wet_netmeta_token_name answers the metadata's own view, where a
 * nested type's namespace is empty and its enclosing type is not part of the name; the two agree
 * for every top-level type and differ exactly where a program prints a nested type. */
/* One TypeDef row, and one MethodDef row, by number. A caller that holds a ROW (a delegate carries
 * the MethodDef it was built from; an override walk holds the base type's row) has no type to hand
 * to wet_netmeta_types, and reading the whole table to find one row is both slower and a different
 * question. */
int wet_netmeta_type_at(const uint8_t *buf, size_t len, uint32_t row, wet_netmeta_type *out) {
    const char *why = "ok";
    const netimg *img = NULL;
    if (!out || !row || !(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->nrows[T_TYPEDEF] || row > d->nrows[T_TYPEDEF]) return 0;
    memset(out, 0, sizeof *out);
    if (!type_row_fill(img, d, row, out)) return 0;
    if (d->nrows[T_NESTEDCLASS] && d->rowsize[T_NESTEDCLASS]) {
        size_t nrs = d->rowsize[T_NESTEDCLASS];
        size_t twid = idxsz(d, T_TYPEDEF);
        for (uint32_t i = 1; i <= d->nrows[T_NESTEDCLASS]; i++) {
            size_t o = d->off[T_NESTEDCLASS] + (size_t)(i - 1) * nrs;
            int ok = 1;
            uint32_t nested = rd_idx(img->tbl, img->tblsz, o, twid == 4, &ok);
            uint32_t encl = rd_idx(img->tbl, img->tblsz, o + twid, twid == 4, &ok);
            if (!ok) break;
            if (nested == row) { out->enclosing = encl; break; }
        }
    }
    return 1;
}

int wet_netmeta_method_at(const uint8_t *buf, size_t len, uint32_t row, wet_netmeta_method *out) {
    wet_netmeta_type t;
    memset(&t, 0, sizeof t);
    t.row = 0;
    t.methods_first = row;
    t.methods_last = row;
    return wet_netmeta_methods(buf, len, &t, out, 1) == 1;
}

/* A method's name as a host pointer into the image buffer (the #Strings heap entry,
 * NUL-terminated UTF-8): the EE's _GetUtf8Name hands MemberInfoCache exactly this pointer,
 * tied to the image bytes' lifetime. NULL when the row does not read. */
const char *wet_netmeta_method_name_ptr(const uint8_t *buf, size_t len, uint32_t row) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!row || !(img = net_load(buf, len, &why))) return NULL;
    const deftables *d = &img->d;
    if (!d->nrows[T_METHODDEF] || row > d->nrows[T_METHODDEF] || !d->rowsize[T_METHODDEF]) return NULL;
    size_t o = d->off[T_METHODDEF] + (size_t)(row - 1) * d->rowsize[T_METHODDEF];
    int ok = 1;
    uint32_t nameidx = rd_idx(img->tbl, img->tblsz, o + 8, d->wide_str, &ok);
    if (!ok) return NULL;
    return heap_str(img, nameidx);
}

/* Memo for token_name / type_full_name: both are pure functions of (buf, len, token|row)
 * over immutable image bytes, and the binder's symbol preload calls them millions of times
 * (type_full_name alone rescans every NestedClass row per call -- sampled hot in dtest-031's
 * LoadSymbols phase). Direct-mapped, overwrite on collision; cleared by
 * wet_netmeta_reset_caches at VM teardown, which is also when a freed buf's address could be
 * reused by another program's image. Only successful answers are stored, and only when the
 * rendered name fits: a truncated cache entry must never answer for a wider caller. */
static size_t wet_nm_slot(const uint8_t *buf, uint32_t len, uint32_t tok, uint32_t kind) {
    uint64_t h = (uint64_t)(uintptr_t)buf * (uint64_t)0x9E3779B97F4A7C15ull;
    h ^= (uint64_t)len * (uint64_t)0xC2B2AE3D27D4EB4Full;
    h ^= (uint64_t)(tok + kind * 0x9E3779B9u) * (uint64_t)0x165667B19E3779F9ull;
    h ^= h >> 29;
    return (size_t)(h & (WET_NM_N - 1));
}
static int wet_nm_get(const uint8_t *buf, uint32_t len, uint32_t tok, uint32_t kind, char *dst, size_t cap) {
    wet_nm_ent *e = &g_nm[wet_nm_slot(buf, len, tok, kind)];
    if (e->buf != buf || e->len != len || e->tok != tok || e->kind != kind) return 0;
    if ((size_t)e->slen + 1 > cap) return 0;
    memcpy(dst, e->name, (size_t)e->slen + 1);
    return 1;
}
static void wet_nm_put(const uint8_t *buf, uint32_t len, uint32_t tok, uint32_t kind, const char *src) {
    size_t sl = strlen(src);
    if (sl >= sizeof g_nm[0].name) return;
    wet_nm_ent *e = &g_nm[wet_nm_slot(buf, len, tok, kind)];
    e->buf = buf;
    e->len = len;
    e->tok = tok;
    e->kind = kind;
    e->slen = (uint16_t)sl;
    memcpy(e->name, src, sl + 1);
}

static int wet_netmeta_type_full_name_live(const uint8_t *buf, size_t len, uint32_t row, char *out, size_t cap) {
    if (!out || cap < 2 || !row) return 0;
    out[0] = 0;
    const char *why = "ok";
    const netimg *img = net_load(buf, len, &why);
    if (!img || !img->d.nrows[T_TYPEDEF] || row > img->d.nrows[T_TYPEDEF]) return 0;
    /* The enclosing row, from NestedClass: NestedClass(tab) then EnclosingClass(tab). */
    uint32_t encl = 0;
    const deftables *d = &img->d;
    if (d->nrows[T_NESTEDCLASS] && d->rowsize[T_NESTEDCLASS]) {
        size_t rs2 = d->rowsize[T_NESTEDCLASS];
        int twid = idxsz(d, T_TYPEDEF);
        for (uint32_t i = 0; i < d->nrows[T_NESTEDCLASS]; i++) {
            size_t o2 = d->off[T_NESTEDCLASS] + (size_t)i * rs2;
            int ok2 = 1;
            uint32_t nested = rd_idx(img->tbl, img->tblsz, o2, twid == 4, &ok2);
            if (!ok2) break;
            if (nested != row) continue;
            encl = rd_idx(img->tbl, img->tblsz, o2 + (size_t)twid, twid == 4, &ok2);
            break;
        }
    }
    char ns[WET_NET_NAME_MAX], nm[WET_NET_NAME_MAX];
    if (!wet_netmeta_token_name(buf, len, 0x02000000u | row, ns, sizeof ns)) return 0;
    /* token_name answers "Ns.Name" (or "Name"); split at the last dot that is not inside the name.
     * A nested type's own namespace is empty, so the dot is absent and ns keeps the whole string. */
    const char *dot = strrchr(ns, '.');
    if (dot) { snprintf(nm, sizeof nm, "%s", dot + 1); }
    else snprintf(nm, sizeof nm, "%s", ns);
    if (!encl) {
        if (dot) snprintf(out, cap, "%s", ns);
        else snprintf(out, cap, "%s", nm);
        return 1;
    }
    char outer[WET_NET_NAME_MAX * 2];
    if (!wet_netmeta_type_full_name(buf, len, encl, outer, sizeof outer)) return 0;
    snprintf(out, cap, "%s+%s", outer, nm);
    return 1;
}

int wet_netmeta_methods(const uint8_t *buf, size_t len, const wet_netmeta_type *type,
                        wet_netmeta_method *out, int max) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!type || !out || max <= 0 || !(img = net_load(buf, len, &why))) return -1;
    const deftables *d = &img->d;
    if (!d->nrows[T_METHODDEF] || !d->rowsize[T_METHODDEF]) return 0;
    size_t rs = d->rowsize[T_METHODDEF];
    int n = 0;
    uint32_t last = type->methods_last;
    if (last > d->nrows[T_METHODDEF]) last = d->nrows[T_METHODDEF];
    for (uint32_t row = type->methods_first; row && row <= last && n < max; row++) {
        size_t o = d->off[T_METHODDEF] + (size_t)(row - 1) * rs;
        int ok = 1;
        wet_netmeta_method *m = &out[n];
        memset(m, 0, sizeof *m);
        if (!rd_u32(img->tbl, img->tblsz, o, &m->rva)) return -1;
        (void)rd_u16(img->tbl, img->tblsz, o + 4, &m->impl_flags);
        (void)rd_u16(img->tbl, img->tblsz, o + 6, &m->flags);
        uint32_t nameidx = rd_idx(img->tbl, img->tblsz, o + 8, d->wide_str, &ok);
        if (!ok) return -1;
        /* ParamList: RVA(4) ImplFlags(2) Flags(2) Name(str) Signature(blob) ParamList(tab) */
        size_t strwid = d->wide_str ? 4u : 2u;
        size_t blobwid = d->wide_blob ? 4u : 2u;
        size_t pwid = idxsz(d, T_PARAM);
        uint32_t pfirst = rd_idx(img->tbl, img->tblsz, o + 8 + strwid + blobwid, pwid == 4, &ok);
        if (!ok) return -1;
        uint32_t pnext;
        if (row < d->nrows[T_METHODDEF]) {
            int ok2 = 1;
            pnext = rd_idx(img->tbl, img->tblsz, o + rs + 8 + strwid + blobwid, pwid == 4, &ok2);
            if (!ok2) return -1;
        } else {
            pnext = d->nrows[T_PARAM] + 1;
        }
        m->sig_idx = rd_idx(img->tbl, img->tblsz, o + 8 + strwid, d->wide_blob, &ok);
        if (!ok) return -1;
        m->param_first = pfirst;
        m->param_last = (pnext > pfirst) ? pnext - 1 : 0;
        m->row = row;
        copy_name(m->name, sizeof m->name, heap_str(img, nameidx));
        n++;
    }
    return n;
}

/* ---- the object model's half ---------------------------------------------------- */

int wet_netmeta_fields(const uint8_t *buf, size_t len, const wet_netmeta_type *type,
                       wet_netmeta_field *out, int max) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!type || !out || max <= 0 || !(img = net_load(buf, len, &why))) return -1;
    const deftables *d = &img->d;
    if (!d->nrows[T_FIELD] || !d->rowsize[T_FIELD]) return 0;
    size_t rs = d->rowsize[T_FIELD];
    size_t strwid = d->wide_str ? 4u : 2u;
    size_t blobwid = d->wide_blob ? 4u : 2u;
    int n = 0;
    uint32_t last = type->fields_last;
    if (last > d->nrows[T_FIELD]) last = d->nrows[T_FIELD];
    for (uint32_t row = type->fields_first; row && row <= last && n < max; row++) {
        size_t o = d->off[T_FIELD] + (size_t)(row - 1) * rs;
        wet_netmeta_field *f = &out[n];
        memset(f, 0, sizeof *f);
        uint32_t flags = 0;
        if (!rd_u16(img->tbl, img->tblsz, o, &flags)) return -1;
        int ok = 1;
        uint32_t nameidx = rd_idx(img->tbl, img->tblsz, o + 2, d->wide_str, &ok);
        f->sig_idx = rd_idx(img->tbl, img->tblsz, o + 2 + strwid, d->wide_blob, &ok);
        if (!ok) return -1;
        f->row = row;
        f->flags = flags;
        copy_name(f->name, sizeof f->name, heap_str(img, nameidx));
        (void)blobwid;
        n++;
    }
    return n;
}

uint32_t wet_netmeta_type_extends_tok(const uint8_t *buf, size_t len, uint32_t typedef_row) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!typedef_row || typedef_row > d->nrows[T_TYPEDEF] || !d->rowsize[T_TYPEDEF]) return 0;
    size_t rs = d->rowsize[T_TYPEDEF];
    size_t strwid = d->wide_str ? 4u : 2u;
    size_t codewid = codedsz(d, &CODED_TYPEREF_OR_DEF);
    size_t o = d->off[T_TYPEDEF] + (size_t)(typedef_row - 1) * rs + 4 + 2 * strwid;
    int ok = 1;
    return rd_idx(img->tbl, img->tblsz, o, codewid == 4, &ok);
}

uint32_t wet_netmeta_type_extends(const uint8_t *buf, size_t len, uint32_t typedef_row) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!typedef_row || typedef_row > d->nrows[T_TYPEDEF] || !d->rowsize[T_TYPEDEF]) return 0;
    size_t rs = d->rowsize[T_TYPEDEF];
    size_t strwid = d->wide_str ? 4u : 2u;
    size_t codewid = codedsz(d, &CODED_TYPEREF_OR_DEF);
    size_t o = d->off[T_TYPEDEF] + (size_t)(typedef_row - 1) * rs + 4 + 2 * strwid;
    int ok = 1;
    uint32_t raw = rd_idx(img->tbl, img->tblsz, o, codewid == 4, &ok);
    if (!ok) return 0;
    if ((raw & 3u) != 0u) return 0;         /* TypeRef/TypeSpec base lives elsewhere */
    return raw >> 2;
}


/* The base type's TypeDef row when the base is written as a GENERIC INSTANTIATION
 * (`class List<A> : Cons<A, List<A>>` -- the Extends column names a TypeSpec, so the plain
 * reader above answers 0 and the chain walk stops dead). The OPEN type is what a name-based
 * search along the chain needs, and it is inside the TypeSpec blob: [0x15][kind][coded][argc]. */
uint32_t wet_netmeta_type_extends_open(const uint8_t *buf, size_t len, uint32_t typedef_row) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!typedef_row || typedef_row > d->nrows[T_TYPEDEF] || !d->rowsize[T_TYPEDEF]) return 0;
    size_t rs = d->rowsize[T_TYPEDEF];
    size_t strwid = d->wide_str ? 4u : 2u;
    size_t codewid = codedsz(d, &CODED_TYPEREF_OR_DEF);
    size_t o = d->off[T_TYPEDEF] + (size_t)(typedef_row - 1) * rs + 4 + 2 * strwid;
    int ok = 1;
    uint32_t raw = rd_idx(img->tbl, img->tblsz, o, codewid == 4, &ok);
    if (!ok) return 0;
    uint32_t tag = raw & 3u;
    if (tag == 0u) return raw >> 2;
    if (tag != 2u) return 0;                       /* a TypeRef base lives in another image */
    uint32_t tsrow = raw >> 2;
    if (!tsrow || tsrow > d->nrows[T_TYPESPEC] || !d->rowsize[T_TYPESPEC]) return 0;
    size_t bsz = d->rowsize[T_TYPESPEC];
    size_t bo = d->off[T_TYPESPEC] + (size_t)(tsrow - 1) * bsz;
    uint32_t blobidx = rd_idx(img->tbl, img->tblsz, bo, d->wide_blob, &ok);
    if (!ok) return 0;
    const uint8_t *blobp = NULL;
    size_t blen = 0;
    if (!wet_netmeta_blob(buf, len, blobidx, &blobp, &blen) || blen < 3 || blobp[0] != 0x15)
        return 0;
    /* [0x15][CUSTOM/CLASS/VALUETYPE][compressed TypeDefOrRef][count][args...] */
    size_t q = 1;
    uint8_t e = blobp[q++];
    if (e != 0x11 && e != 0x12) return 0;
    uint32_t cen = 0;
    if (q >= blen) return 0;
    uint8_t b0 = blobp[q];
    if ((b0 & 0x80) == 0) { cen = b0; q += 1; }
    else if ((b0 & 0xC0) == 0x80 && q + 1 < blen) {
        cen = ((uint32_t)(b0 & 0x3F) << 8) | blobp[q + 1];
    } else return 0;
    if ((cen & 3u) != 0u) return 0;                /* the open generic is a TypeRef */
    return cen >> 2;
}

/* ---- layout tables (II.22.8 ClassLayout, II.22.16 FieldLayout) -------------------
 * A sequential struct's offsets are declaration order, so no table is needed -- but an
 * EXPLICIT struct's offsets exist nowhere else, and a union is meaningless without them.
 * Six mscorlib structs (Variant, BINDPTR, ELEMDESC, ...) were laid out at the wrong size
 * until these were read.
 */
static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static uint32_t rd_le16(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

/* TypeDef layout kind: 0 = auto, 1 = sequential, 2 = explicit (II.23.1.15 LayoutMask). */
int wet_netmeta_layout_kind(const uint8_t *buf, size_t len, uint32_t typedef_row) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!typedef_row || typedef_row > d->nrows[T_TYPEDEF] || !d->rowsize[T_TYPEDEF]) return 0;
    size_t o = d->off[T_TYPEDEF] + (size_t)(typedef_row - 1) * d->rowsize[T_TYPEDEF];
    uint32_t flags = rd_le32(img->tbl + o);
    switch (flags & 0x18u) {
    case 0x08u: return 1;
    case 0x10u: return 2;
    default: return 0;
    }
}

/* FieldLayout.Offset for a FieldDef, or found=0 when the table has no row for it. */
int wet_netmeta_field_layout_offset(const uint8_t *buf, size_t len, uint32_t field_row,
                                   uint32_t *off, int *found) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (found) *found = 0;
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->rowsize[T_FIELDLAYOUT]) return 1;              /* no explicit offsets at all */
    size_t rs = d->rowsize[T_FIELDLAYOUT];
    size_t fw = idxsz(d, T_FIELD);
    for (uint32_t r = 0; r < d->nrows[T_FIELDLAYOUT]; r++) {
        const uint8_t *row = img->tbl + d->off[T_FIELDLAYOUT] + (size_t)r * rs;
        uint32_t idx = (fw == 4) ? rd_le32(row + 4) : rd_le16(row + 4);
        if (idx != field_row) continue;
        if (off) *off = rd_le32(row);
        if (found) *found = 1;
        return 1;
    }
    return 1;
}

/* FieldMarshal (II.22.17: Parent, NativeType) for a FieldDef. The Parent is a HasFieldMarshal
 * coded index (1 tag bit over Field, Param); NativeType is a marshalling descriptor (II.23.4) --
 * a NativeIntrinsic byte, followed for an inline buffer by a compressed SizeConst. The two
 * intrinsics that matter here are ByValTStr (0x17) and ByValArray (0x1E); both put SizeConst in
 * the descriptor, which is why a field carrying one is not pointer-sized. */
static int rd_cu_m(const uint8_t *b, size_t n, size_t *o, uint32_t *v) {
    if (*o >= n) return 0;
    uint8_t x = b[(*o)++];
    if (!(x & 0x80)) { *v = x; return 1; }
    if ((x & 0xC0) == 0x80) {
        if (*o >= n) return 0;
        *v = ((uint32_t)(x & 0x3F) << 8) | b[(*o)++];
        return 1;
    }
    if ((x & 0xE0) == 0xC0) {
        if (*o + 2 >= n) return 0;
        *v = ((uint32_t)(x & 0x1F) << 16) | ((uint32_t)b[*o] << 8) | b[*o + 1];
        *o += 2;
        return 1;
    }
    return 0;
}

int wet_netmeta_field_marshal(const uint8_t *buf, size_t len, uint32_t field_row, uint8_t *native,
                              uint32_t *size_const, int *found) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (found) *found = 0;
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->rowsize[T_FIELDMARSHAL]) return 1;             /* no marshal descriptors at all */
    size_t rs = d->rowsize[T_FIELDMARSHAL];
    size_t pw = (d->nrows[T_FIELD] < 0x8000u && d->nrows[T_PARAM] < 0x8000u) ? 2 : 4;
    for (uint32_t r = 0; r < d->nrows[T_FIELDMARSHAL]; r++) {
        const uint8_t *row = img->tbl + d->off[T_FIELDMARSHAL] + (size_t)r * rs;
        uint32_t parent = (pw == 4) ? rd_le32(row) : rd_le16(row);
        if ((parent & 1u) != 0 || (parent >> 1) != field_row) continue;   /* tag 1 = Param */
        uint32_t bi = (pw == 4) ? rd_le32(row + 4) : rd_le16(row + 2);
        const uint8_t *b = NULL;
        size_t n = 0;
        if (!wet_netmeta_blob(buf, len, bi, &b, &n) || n < 1) return 1;
        if (native) *native = b[0];
        if (size_const) {
            uint32_t v = 0;
            size_t o = 1;
            *size_const = rd_cu_m(b, n, &o, &v) ? v : 0;
        }
        if (found) *found = 1;
        return 1;
    }
    return 1;
}

/* ClassLayout (PackingSize, ClassSize, Parent) for a TypeDef. */
int wet_netmeta_field_marshal_blob(const uint8_t *buf, size_t len, uint32_t field_row,
                                   const uint8_t **blob, size_t *blen, int *found) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (found) *found = 0;
    if (blob) *blob = NULL;
    if (blen) *blen = 0;
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->rowsize[T_FIELDMARSHAL]) return 1;
    size_t rs = d->rowsize[T_FIELDMARSHAL];
    size_t pw = (d->nrows[T_FIELD] < 0x8000u && d->nrows[T_PARAM] < 0x8000u) ? 2 : 4;
    for (uint32_t r = 0; r < d->nrows[T_FIELDMARSHAL]; r++) {
        const uint8_t *row = img->tbl + d->off[T_FIELDMARSHAL] + (size_t)r * rs;
        uint32_t parent = (pw == 4) ? rd_le32(row) : rd_le16(row);
        if ((parent & 1u) != 0 || (parent >> 1) != field_row) continue;
        uint32_t bi = (pw == 4) ? rd_le32(row + 4) : rd_le16(row + 2);
        const uint8_t *b = NULL;
        size_t n = 0;
        if (!wet_netmeta_blob(buf, len, bi, &b, &n)) return 1;
        if (blob) *blob = b;
        if (blen) *blen = n;
        if (found) *found = 1;
        return 1;
    }
    return 1;
}

/* ClassLayout (PackingSize, ClassSize, Parent) for a TypeDef. */
int wet_netmeta_fieldmarshal_for(const uint8_t *buf, size_t len, uint32_t coded_parent,
                                 const uint8_t **blob, size_t *blen, int *found) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (found) *found = 0;
    if (blob) *blob = NULL;
    if (blen) *blen = 0;
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->rowsize[T_FIELDMARSHAL]) return 1;
    size_t rs = d->rowsize[T_FIELDMARSHAL];
    size_t pw = (d->nrows[T_FIELD] < 0x8000u && d->nrows[T_PARAM] < 0x8000u) ? 2 : 4;
    for (uint32_t r = 0; r < d->nrows[T_FIELDMARSHAL]; r++) {
        const uint8_t *row = img->tbl + d->off[T_FIELDMARSHAL] + (size_t)r * rs;
        uint32_t parent = (pw == 4) ? rd_le32(row) : rd_le16(row);
        if (parent != coded_parent) continue;
        uint32_t bi = (pw == 4) ? rd_le32(row + 4) : rd_le16(row + 2);
        const uint8_t *b = NULL;
        size_t n = 0;
        if (!wet_netmeta_blob(buf, len, bi, &b, &n)) return 1;
        if (blob) *blob = b;
        if (blen) *blen = n;
        if (found) *found = 1;
        return 1;
    }
    return 1;
}

int wet_netmeta_class_layout(const uint8_t *buf, size_t len, uint32_t typedef_row,
                            uint32_t *packing, uint32_t *class_size, int *found) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (found) *found = 0;
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!d->rowsize[T_CLASSLAYOUT]) return 1;
    size_t rs = d->rowsize[T_CLASSLAYOUT];
    size_t pw = idxsz(d, T_TYPEDEF);
    for (uint32_t r = 0; r < d->nrows[T_CLASSLAYOUT]; r++) {
        const uint8_t *row = img->tbl + d->off[T_CLASSLAYOUT] + (size_t)r * rs;
        uint32_t parent = (pw == 4) ? rd_le32(row + 6) : rd_le16(row + 6);
        if (parent != typedef_row) continue;
        if (packing) *packing = rd_le16(row);
        if (class_size) *class_size = rd_le32(row + 2);
        if (found) *found = 1;
        return 1;
    }
    return 1;
}

/* The Extends coded index as a full token, so a caller can tell a base defined in this image
 * (0x02) from one that lives in another assembly (0x01) -- which is exactly how a value type
 * is recognised: it extends System.ValueType or System.Enum from outside. */
/* The TypeDef's own Flags column (II.22.1: Flags | Name | Namespace | Extends | FieldList |
 * MethodList). `RuntimeTypeHandle.GetAttributes` answers exactly this: CoreCLR's
 * RuntimeTypeHandle_GetAttributes (src/coreclr/vm/runtimehandles.cpp) returns
 * `typeHandle.GetMethodTable()->GetAttrClass()`, and Class::GetAttrClass (vm/class.h) returns
 * `m_dwAttrClass` -- the flags as loaded from the row, visibility bits included. A TypeDesc (an
 * array, pointer or byref -- no TypeDef row here) answers tdPublic (1), which is the `IsTypeDesc`
 * branch of that same function. */
uint32_t wet_netmeta_type_flags(const uint8_t *buf, size_t len, uint32_t typedef_row) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!typedef_row || typedef_row > d->nrows[T_TYPEDEF] || !d->rowsize[T_TYPEDEF]) return 1;
    size_t rs = d->rowsize[T_TYPEDEF];
    size_t o = d->off[T_TYPEDEF] + (size_t)(typedef_row - 1) * rs;
    uint32_t v = 0;
    if (!rd_u32(img->tbl, img->tblsz, o, &v)) return 0;
    return v;
}

uint32_t wet_netmeta_type_extends_token(const uint8_t *buf, size_t len, uint32_t typedef_row) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!typedef_row || typedef_row > d->nrows[T_TYPEDEF] || !d->rowsize[T_TYPEDEF]) return 0;
    size_t rs = d->rowsize[T_TYPEDEF];
    size_t strwid = d->wide_str ? 4u : 2u;
    size_t codewid = codedsz(d, &CODED_TYPEREF_OR_DEF);
    size_t o = d->off[T_TYPEDEF] + (size_t)(typedef_row - 1) * rs + 4 + 2 * strwid;
    int ok = 1;
    uint32_t raw = rd_idx(img->tbl, img->tblsz, o, codewid == 4, &ok);
    if (!ok) return 0;
    /* A NIL coded index is how a type says it has no base at all: System.Object's Extends is 0,
     * and 0's low two bits are TypeDef's tag, so without this the row came back as the token
     * 0x02000000 -- a "base" at TypeDef row 0, which is not a type. Measured: `typeof(object).BaseType`
     * was non-null and refused `get_FullName`, which is why Microsoft.CSharp's symbol table could not
     * find `System.Object` and every `dynamic` member access raised RuntimeBinderException. */
    if (!raw) return 0;
    static const uint8_t tab[4] = {0x02, 0x01, 0x1B, 0x00};   /* TypeDef, TypeRef, TypeSpec */
    uint32_t t = tab[raw & 3u];
    if (!t) return 0;
    return (t << 24) | (raw >> 2);
}

int wet_netmeta_typeref_name(const uint8_t *buf, size_t len, uint32_t row, char *ns,
                             size_t nscap, char *name, size_t cap) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!row || row > d->nrows[T_TYPEREF] || !d->rowsize[T_TYPEREF]) return 0;
    size_t rs = d->rowsize[T_TYPEREF];
    size_t strwid = d->wide_str ? 4u : 2u;
    size_t rswid = codedsz(d, &CODED_RESOLUTIONSCOPE);   /* ResolutionScope */
    size_t o = d->off[T_TYPEREF] + (size_t)(row - 1) * rs;
    int ok = 1;
    uint32_t nameidx = rd_idx(img->tbl, img->tblsz, o + rswid, d->wide_str, &ok);
    uint32_t nsidx = rd_idx(img->tbl, img->tblsz, o + rswid + strwid, d->wide_str, &ok);
    if (!ok) return 0;
    if (ns) copy_name(ns, nscap, heap_str(img, nsidx));
    if (name) copy_name(name, cap, heap_str(img, nameidx));
    return 1;
}

/* A TypeRef's ResolutionScope. A NESTED type is named by a TypeRef whose scope is ANOTHER
 * TypeRef -- that is how the assembly says which `ConfiguredTaskAwaiter` it means, and without it
 * the two nested types of that name (one inside the generic ConfiguredTaskAwaitable<TResult>, one
 * inside the non-generic ConfiguredTaskAwaitable) are indistinguishable, because a nested type's
 * own name carries no arity. Returns 0 when the scope is not a TypeRef (the type is top-level). */
int wet_netmeta_typeref_scope(const uint8_t *buf, size_t len, uint32_t row, uint32_t *table,
                              uint32_t *idx) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!row || row > d->nrows[T_TYPEREF] || !d->rowsize[T_TYPEREF]) return 0;
    size_t rs = d->rowsize[T_TYPEREF];
    size_t o = d->off[T_TYPEREF] + (size_t)(row - 1) * rs;
    int ok = 1;
    /* The ResolutionScope is a 2-bit CODED index: its width comes from the coded table sizes,
     * not the string-heap width (the two coincide only in small images -- System.Core's
     * TypeRef 444 (Dictionary.Enumerator) read a garbage enclosing row here). */
    uint32_t v = rd_idx(img->tbl, img->tblsz, o, codedsz(d, &CODED_RESOLUTIONSCOPE) == 4, &ok);
    if (!ok) return 0;
    /* ResolutionScope is {Module, ModuleRef, AssemblyRef, TypeRef} with two tag bits, so tag 3 is
     * the nested case: the value above 2 bits is the ENCLOSING TypeRef's row. */
    static const int tabs[4] = {T_MODULE, T_MODULEREF, T_ASSEMBLYREF, T_TYPEREF};
    if (table) *table = (uint32_t)tabs[v & 3u];
    if (idx) *idx = v >> 2;
    return (v & 3u) == 3u;
}

static int wet_netmeta_token_name_live(const uint8_t *buf, size_t len, uint32_t token, char *dst,
                           size_t cap) {
    uint32_t table = (token >> 24) & 0xFF, row = token & 0x00FFFFFFu;
    if (!dst || !cap) return 0;
    if (table == 0x02 || table == 0x01) {
        char ns[WET_NET_NAME_MAX], name[WET_NET_NAME_MAX];
        if (table == 0x01) {
            if (!wet_netmeta_typeref_name(buf, len, row, ns, sizeof ns, name, sizeof name)) return 0;
        } else {
            /* The CACHED table, not a fresh calloc + refill of every TypeDef row: rendering a token
             * is what the dynamic binder does constantly, and gdb on a `dynamic d = 1; d + 2;`
             * program put `type_row_fill <- wet_netmeta_types(max=3364) <- wet_netmeta_token_name <-
             * dispatch_method` at the top of every sample. */
            const wet_netmeta_type *types = wet_netmeta_types_get(buf, len);
            int nt = types ? wet_netmeta_types_cached(buf, len, NULL) : 0;
            int found = 0;
            for (int i = 0; i < nt; i++)
                if (types[i].row == row) {
                    copy_name(ns, sizeof ns, types[i].ns);
                    copy_name(name, sizeof name, types[i].name);
                    found = 1;
                    break;
                }
            if (!found) return 0;
        }
        if (ns[0]) snprintf(dst, cap, "%s.%s", ns, name);
        else snprintf(dst, cap, "%s", name);
        return 1;
    }
    snprintf(dst, cap, "token %08X", token);
    return 0;
}

int wet_netmeta_token_name(const uint8_t *buf, size_t len, uint32_t token, char *dst, size_t cap) {
    if (dst && cap >= 2 && wet_nm_get(buf, (uint32_t)len, token, 0, dst, cap)) return 1;
    int r = wet_netmeta_token_name_live(buf, len, token, dst, cap);
    if (r && dst && cap >= 2) wet_nm_put(buf, (uint32_t)len, token, 0, dst);
    return r;
}

int wet_netmeta_type_full_name(const uint8_t *buf, size_t len, uint32_t row, char *out, size_t cap) {
    if (out && cap >= 2 && wet_nm_get(buf, (uint32_t)len, row, 1, out, cap)) return 1;
    int r = wet_netmeta_type_full_name_live(buf, len, row, out, cap);
    if (r && out && cap >= 2) wet_nm_put(buf, (uint32_t)len, row, 1, out);
    return r;
}

int wet_netmeta_memberref(const uint8_t *buf, size_t len, uint32_t row, uint32_t *class_tok,
                          char *name, size_t cap, uint32_t *sig_idx) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return 0;
    const deftables *d = &img->d;
    if (!row || row > d->nrows[T_MEMBERREF] || !d->rowsize[T_MEMBERREF]) return 0;
    size_t rs = d->rowsize[T_MEMBERREF];
    size_t strwid = d->wide_str ? 4u : 2u;
    size_t cwid = codedsz(d, &CODED_MEMBERREFPARENT);
    size_t o = d->off[T_MEMBERREF] + (size_t)(row - 1) * rs;
    int ok = 1;
    uint32_t raw = rd_idx(img->tbl, img->tblsz, o, cwid == 4, &ok);
    uint32_t nameidx = rd_idx(img->tbl, img->tblsz, o + cwid, d->wide_str, &ok);
    uint32_t sigi = rd_idx(img->tbl, img->tblsz, o + cwid + strwid, d->wide_blob, &ok);
    if (!ok) return 0;
    if (class_tok) {
        /* MemberRefParent is FIVE tables wide, not four: 0 TypeDef, 1 TypeRef, 2 ModuleRef,
         * 3 MethodDef, 4 TypeSpec (II.24.2.6). Three bits of tag, five legal values.
         *
         * The table held four entries and the tag was used as an index without a bound check,
         * so a generic instantiation -- `newobj List<int>::.ctor`, whose parent IS a TypeSpec
         * -- read one entry past the end of the array. What came back happened to be 0x02, so
         * the parent decoded as "TypeDef row 1", which is <Module>, and the failure surfaced
         * far away as "no method with this name and arity on the runtime type chain" against a
         * type the IL never mentioned. */
        static const uint8_t tbl[5] = {0x02, 0x01, 0x1A, 0x06, 0x1B};
        uint32_t tag = raw & 7u;
        if (tag > 4) return 0;   /* invalid metadata: not a parent this decoder can name */
        *class_tok = ((uint32_t)tbl[tag] << 24) | (raw >> 3);
    }
    if (name && cap) copy_name(name, cap, heap_str(img, nameidx));
    if (sig_idx) *sig_idx = sigi;
    return 1;
}

int wet_netmeta_us_string(const uint8_t *buf, size_t len, uint32_t idx, uint16_t *dst,
                          int cap) {
    const netimg *img = NULL;
    const char *why = "ok";
    if (!(img = net_load(buf, len, &why))) return -1;
    const deftables *d = &img->d;
    if (!d->us || idx == 0 || idx >= d->ussz) return -1;
    const uint8_t *p = d->us + idx;
    size_t left = d->ussz - idx;
    uint32_t lenv = 0;
    size_t used = 0;
    uint8_t b0 = p[0];
    if ((b0 & 0x80) == 0) { lenv = b0; used = 1; }
    else if ((b0 & 0xC0) == 0x80 && left >= 2) { lenv = (uint32_t)(b0 & 0x3F) << 8 | p[1]; used = 2; }
    else if ((b0 & 0xE0) == 0xC0 && left >= 4) {
        lenv = (uint32_t)(b0 & 0x1F) << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        used = 4;
    } else return -1;
    if (lenv == 0 || used + lenv > left) return -1;
    /* the final byte is a flag, not character data (II.24.2.4) */
    size_t bytes = (size_t)lenv - 1;
    int nunits = (int)(bytes / 2);
    if (nunits > cap) nunits = cap;
    for (int i = 0; i < nunits; i++)
        dst[i] = (uint16_t)(p[used + i * 2] | ((uint16_t)p[used + i * 2 + 1] << 8));
    return nunits;
}
