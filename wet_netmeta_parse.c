/* wet_netmeta_parse.c -- the uncached ECMA-335 PE/metadata parser.
 *
 * The original net_parse() from wet_netmeta.c, relocated verbatim. It walks the DOS/COFF/CLI
 * headers to the metadata root and the #~ table stream and fills a netimg. wet_netmeta.c keeps
 * the parse cache (net_load), the accessors and wet_netmeta_reset_caches. The index-width
 * helpers (idxsz/codedsz/hca_wid) are shared with the accessors, so they carry external
 * linkage here and are declared in wet_netmeta_internal.h; coded_wid/max_rows, the column
 * accumulator and table_rowsizes are parser-only and stay static.
 */
#include "wet_netmeta_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- little-endian reads, all bounds checked ------------------------------------ */

int rd_u8(const uint8_t *b, size_t n, size_t o, uint32_t *v) {
    if (o + 1 > n) return 0;
    *v = b[o];
    return 1;
}
int rd_u16(const uint8_t *b, size_t n, size_t o, uint32_t *v) {
    if (o + 2 > n) return 0;
    *v = (uint32_t)b[o] | ((uint32_t)b[o + 1] << 8);
    return 1;
}
int rd_u32(const uint8_t *b, size_t n, size_t o, uint32_t *v) {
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

/* ---- table layout: shared index widths, parser-only row sizes ------------------- */

size_t idxsz(const deftables *d, int t) {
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
size_t codedsz(const deftables *d, const wet_coded *c) {
    return coded_wid(max_rows(d, c->tables, c->ntables), c->bits);
}
size_t hca_wid(const deftables *d) {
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

/* ---- PE + CLI header: map an RVA through the section table ---------------------- */

int rva_to_off(const pesec *secs, int nsec, uint32_t rva, size_t filesz, size_t *out) {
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


/* The uncached parse: the original loader, unchanged. net_load() wraps it. */
int net_parse(const uint8_t *b, size_t n, netimg *img, const char **why) {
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
