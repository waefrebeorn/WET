/* wet_clilayout.c -- managed size and alignment of types (ECMA-335 I.8.6.1.2).
 *
 * (Named clilayout because wet_layout.c is the widget layout system.)
 *
 * Two grammars matter here and they are different:
 *   - a FIELD signature is 0x06 followed by a Type (II.23.2.4);
 *   - a TypeDef's layout comes from its instance fields, read in declaration order.
 * Sizes are the CLI's, not the platform ABI's: a reference is 8 bytes because this is a
 * 64-bit target, and a struct's size is its fields at natural alignment, rounded up.
 */
#include "wet_clilayout.h"

#include "wet_netmeta.h"
#include "wet_sig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ELEMENT_TYPE_* (II.23.1.16) */
enum {
    ET_VOID = 0x01, ET_BOOLEAN = 0x02, ET_CHAR = 0x03, ET_I1 = 0x04, ET_U1 = 0x05,
    ET_I2 = 0x06, ET_U2 = 0x07, ET_I4 = 0x08, ET_U4 = 0x09, ET_I8 = 0x0A, ET_U8 = 0x0B,
    ET_R4 = 0x0C, ET_R8 = 0x0D, ET_STRING = 0x0E, ET_PTR = 0x0F, ET_BYREF = 0x10,
    ET_VALUETYPE = 0x11, ET_CLASS = 0x12, ET_VAR = 0x13, ET_ARRAY = 0x14,
    ET_GENERICINST = 0x15, ET_TYPEDBYREF = 0x16, ET_I = 0x18, ET_U = 0x19, ET_FNPTR = 0x1B,
    ET_OBJECT = 0x1C, ET_SZARRAY = 0x1D, ET_MVAR = 0x1E, ET_CMOD_REQD = 0x1F,
    ET_CMOD_OPT = 0x20, ET_SENTINEL = 0x41, ET_PINNED = 0x45
};

#define REF_SIZE 8

static void refuse(wet_layout *o, const char *why) {
    o->refused = 1;
    o->size = 0;
    o->align = 1;
    snprintf(o->why, sizeof o->why, "%s", why);
}

static int align_up(int off, int align) {
    if (align <= 1) return off;
    return (off + align - 1) / align * align;
}

static int prim(uint8_t e, int *size, int *align) {
    switch (e) {
    case ET_BOOLEAN: case ET_I1: case ET_U1: *size = 1; *align = 1; return 1;
    case ET_CHAR:    case ET_I2: case ET_U2: *size = 2; *align = 2; return 1;
    case ET_I4:      case ET_U4: case ET_R4: *size = 4; *align = 4; return 1;
    case ET_I8:      case ET_U8: case ET_R8: *size = 8; *align = 8; return 1;
    case ET_I:       case ET_U:              *size = 8; *align = 8; return 1;
    default: return 0;
    }
}

static int one_type(const uint8_t **pp, const uint8_t *end, const uint8_t *buf, size_t len,
                    wet_layout *out, int depth);

static int type_def_layout(const uint8_t *buf, size_t len, uint32_t row, wet_layout *out,
                           int depth) {
    wet_netmeta m;
    wet_netmeta_type t;
    memset(&m, 0, sizeof m);
    if (!wet_netmeta_parse(buf, len, &m)) { refuse(out, "metadata did not parse"); return 0; }
    int cap = (int)m.nrows_typedef + 4;
    wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
    if (!ts) { refuse(out, "out of memory"); return 0; }
    int nt = wet_netmeta_types(buf, len, ts, cap);
    int found = 0;
    for (int i = 0; i < nt; i++)
        if (ts[i].row == row) { t = ts[i]; found = 1; break; }
    free(ts);
    if (!found) { refuse(out, "no such TypeDef row"); return 0; }

    memset(out, 0, sizeof *out);
    if (!wet_layout_is_value_type(buf, len, row)) {
        out->size = REF_SIZE;
        out->align = REF_SIZE;
        out->is_value = 0;
        return 1;
    }

    wet_netmeta_field fields[64];
    int nf = wet_netmeta_fields(buf, len, &t, fields, 64);
    if (nf < 0) { refuse(out, "field rows did not read"); return 0; }

    /* An explicit struct's field offsets exist only in the FieldLayout table, and a union is
     * meaningless without them -- laying Variant and BINDPTR out in declaration order gave 160
     * and 24 bytes where the CLR says 24 and 8. */
    int kind = wet_netmeta_layout_kind(buf, len, row);
    uint32_t pack = 0, class_size = 0;
    int have_class_layout = 0;
    wet_netmeta_class_layout(buf, len, row, &pack, &class_size, &have_class_layout);

    int off = 0, align = 1, used = 0, extent = 0;
    for (int i = 0; i < nf; i++) {
        if (fields[i].flags & 0x0010) continue;            /* static  */
        if (fields[i].flags & 0x0040) continue;            /* literal */
        const uint8_t *blob = NULL;
        size_t bloblen = 0;
        if (!wet_netmeta_blob(buf, len, fields[i].sig_idx, &blob, &bloblen) || bloblen < 2) {
            refuse(out, "a field signature blob is missing");
            return 0;
        }
        const uint8_t *p = blob + 1, *e = blob + bloblen;   /* skip FIELD (0x06) */
        wet_layout f;
        memset(&f, 0, sizeof f);
        if (!one_type(&p, e, buf, len, &f, depth + 1)) { *out = f; return 0; }
        if (f.refused) { *out = f; return 0; }
        /* bool and char are 1 and 2 bytes managed but 4 marshalled. The managed size is
         * still well defined (ECMA-335 I.8.6.1.2), so the layout is computed; the flag is what
         * stops a test comparing it against Marshal.SizeOf, which answers the other question. */
        if (f.size == 1 || f.size == 2) out->marshal_differs = 1;

        uint32_t explicit_off = 0;
        int have_off = 0;
        wet_netmeta_field_layout_offset(buf, len, fields[i].row, &explicit_off, &have_off);
        int fa = f.align;
        if (pack && pack < (uint32_t)fa) fa = (int)pack;
        if (have_off) {
            off = (int)explicit_off;
        } else if (kind == 2) {
            /* Only an EXPLICIT layout needs every offset from FieldLayout. A sequential
             * struct with a ClassLayout row (Pack=4) lays out in declaration order --
             * refusing it there measured on test-740's TValue. */
            refuse(out, "explicit layout with no FieldLayout row for a field");
            return 0;
        } else {
            off = align_up(off, fa);
        }
        off += f.size;                     /* the next sequential field starts after this one */
        if (off > extent) extent = off;
        if (fa > align) align = fa;
        used++;
    }
    if (!used) {
        /* An empty value type still OCCUPIES one byte (ECMA-335 I.8.6.1.2 managed layout:
         * `struct SS {}` measures 1, and `stackalloc SS[10]` walks it by that stride --
         * measured on test-339, which refused here). */
        out->size = 1;
        out->align = 1;
        out->is_value = 1;
        out->refused = 0;
        return 1;
    }
    out->size = align_up(extent, align);
    if (class_size && (int)class_size > out->size) out->size = (int)class_size;
    out->align = align;
    out->is_value = 1;
    out->refused = 0;
    return 1;
}

/* Advance past one type in a signature blob WITHOUT measuring it. A pointer, byref or
 * array field is one reference whatever its element is, so the element's LAYOUT is never
 * asked for -- only its bytes are walked over. Measuring it recursed forever on
 * `struct Foo { Bar* b; } struct Bar { Foo f; }`: Foo's layout asked Bar's size, Bar
 * asked Foo's, and the depth guard refused `sizeof(Foo)` (measured on test-756). */
static int skip_type(const uint8_t **pp, const uint8_t *end, int depth) {
    const uint8_t *p = *pp;
    if (depth > 32 || p >= end) return 0;
    uint8_t e = *p++;
    while (e == ET_CMOD_REQD || e == ET_CMOD_OPT || e == ET_PINNED || e == ET_SENTINEL) {
        if (e == ET_CMOD_REQD || e == ET_CMOD_OPT) {
            wet_sig s = {p, (size_t)(end - p), 0, 0};
            uint32_t v = 0;
            if (!wet_sig_compressed(&s, &v)) return 0;
            p += s.i;
        }
        if (p >= end) return 0;
        e = *p++;
    }
    int sz, al;
    if (prim(e, &sz, &al)) { *pp = p; return 1; }
    wet_sig s = {p, (size_t)(end - p), 0, 0};
    uint32_t v = 0;
    switch (e) {
    case ET_STRING: case ET_OBJECT: case ET_I: case ET_U: case ET_TYPEDBYREF: case ET_VOID:
        *pp = p;
        return 1;
    case ET_VALUETYPE: case ET_CLASS: case ET_VAR: case ET_MVAR:
        if (!wet_sig_compressed(&s, &v)) return 0;
        *pp = p + s.i;
        return 1;
    case ET_GENERICINST:
        if (!wet_sig_compressed(&s, &v)) return 0;
        p += s.i;
        if (!skip_type(&p, end, depth + 1)) return 0;
        {
            wet_sig s2 = {p, (size_t)(end - p), 0, 0};
            uint32_t argc = 0;
            if (!wet_sig_compressed(&s2, &argc)) return 0;
            p += s2.i;
            for (uint32_t i = 0; i < argc; i++)
                if (!skip_type(&p, end, depth + 1)) return 0;
        }
        *pp = p;
        return 1;
    case ET_PTR: case ET_BYREF: case ET_SZARRAY:
        if (!skip_type(&p, end, depth + 1)) return 0;
        *pp = p;
        return 1;
    case ET_ARRAY: {
        if (!skip_type(&p, end, depth + 1)) return 0;
        wet_sig s2 = {p, (size_t)(end - p), 0, 0};
        uint32_t rank = 0, ns = 0, nl = 0;
        if (!wet_sig_compressed(&s2, &rank) || !wet_sig_compressed(&s2, &ns) ||
            !wet_sig_compressed(&s2, &nl)) return 0;
        p += s2.i;
        for (uint32_t i = 0; i < ns + nl; i++) {
            wet_sig s3 = {p, (size_t)(end - p), 0, 0};
            uint32_t d = 0;
            if (!wet_sig_compressed(&s3, &d)) return 0;
            p += s3.i;
        }
        *pp = p;
        return 1;
    }
    case ET_FNPTR: {
        /* MethodSig: calling-convention byte, param count, return, params. */
        if (p >= end) return 0;
        p++;
        wet_sig s2 = {p, (size_t)(end - p), 0, 0};
        uint32_t np9 = 0;
        if (!wet_sig_compressed(&s2, &np9)) return 0;
        p += s2.i;
        if (!skip_type(&p, end, depth + 1)) return 0;
        for (uint32_t i = 0; i < np9; i++)
            if (!skip_type(&p, end, depth + 1)) return 0;
        *pp = p;
        return 1;
    }
    default:
        return 0;
    }
}

static int one_type(const uint8_t **pp, const uint8_t *end, const uint8_t *buf, size_t len,
                    wet_layout *out, int depth) {
    memset(out, 0, sizeof *out);
    const uint8_t *p = *pp;
    if (depth > 16) { refuse(out, "type nesting too deep"); return 0; }
    if (p >= end) { refuse(out, "signature ended early"); return 0; }
    uint8_t e = *p++;

    /* custom modifiers and pinned precede the type they decorate */
    while (e == ET_CMOD_REQD || e == ET_CMOD_OPT || e == ET_PINNED || e == ET_SENTINEL) {
        if (e == ET_CMOD_REQD || e == ET_CMOD_OPT) {
            wet_sig s = {p, (size_t)(end - p), 0, 0};
            uint32_t v = 0;
            if (!wet_sig_compressed(&s, &v)) { refuse(out, "modifier token failed"); return 0; }
            p += s.i;
        }
        if (p >= end) { refuse(out, "signature ended inside a modifier"); return 0; }
        e = *p++;
    }

    int size = 0, align = 0;
    if (prim(e, &size, &align)) {
        out->size = size;
        out->align = align;
        out->is_value = 1;
        *pp = p;
        return 1;
    }
    switch (e) {
    case ET_STRING: case ET_OBJECT: case ET_ARRAY: case ET_SZARRAY: case ET_CLASS:
    case ET_PTR: case ET_BYREF: case ET_FNPTR: {
        out->size = REF_SIZE;
        out->align = REF_SIZE;
        out->is_value = 0;
        wet_layout inner;
        if (e == ET_CLASS) {                             /* TypeDefOrRef: one coded index */
            wet_sig s = {p, (size_t)(end - p), 0, 0};
            uint32_t v = 0;
            if (!wet_sig_compressed(&s, &v)) { refuse(out, "class token failed"); return 0; }
            p += s.i;
        } else if (e == ET_SZARRAY || e == ET_BYREF || e == ET_PTR || e == ET_FNPTR) {
            if (!skip_type(&p, end, depth + 1)) { refuse(out, "signature ended inside a reference element"); return 0; }
        } else if (e == ET_ARRAY) {
            uint32_t rank = 0, ns = 0, nl = 0;
            if (!skip_type(&p, end, depth + 1)) { refuse(out, "signature ended inside an array element"); return 0; }
            wet_sig s2 = {p, (size_t)(end - p), 0, 0};
            if (!wet_sig_compressed(&s2, &rank) || !wet_sig_compressed(&s2, &ns) ||
                !wet_sig_compressed(&s2, &nl)) { refuse(out, "array shape failed"); return 0; }
            p += s2.i;
            for (uint32_t i = 0; i < ns + nl; i++) {
                wet_sig s3 = {p, (size_t)(end - p), 0, 0};
                uint32_t d = 0;
                if (!wet_sig_compressed(&s3, &d)) { refuse(out, "array bounds failed"); return 0; }
                p += s3.i;
            }
        }
        *pp = p;
        return 1;
    }
    case ET_VALUETYPE: {
        wet_sig s = {p, (size_t)(end - p), 0, 0};
        uint32_t v = 0;
        if (!wet_sig_compressed(&s, &v)) { refuse(out, "valuetype token failed"); return 0; }
        p += s.i;
        uint32_t tag = v & 3, row = v >> 2;
        if (tag != 0) {
            refuse(out, "a value type from another assembly (only TypeDef structs are laid out)");
            return 0;
        }
        if (!type_def_layout(buf, len, row, out, depth + 1)) return 0;
        *pp = p;
        return 1;
    }
    case ET_I: case ET_U:
        out->size = REF_SIZE;
        out->align = REF_SIZE;
        out->is_value = 1;
        *pp = p;
        return 1;
    case ET_GENERICINST: case ET_VAR: case ET_MVAR:
        refuse(out, "generic or generic-parameter type: size depends on instantiation");
        return 0;
    case ET_TYPEDBYREF:
        refuse(out, "typedref is not modelled");
        return 0;
    default:
        refuse(out, "unknown element type in a field signature");
        return 0;
    }
}

int wet_layout_is_value_type(const uint8_t *buf, size_t len, uint32_t row) {
    uint32_t ext = wet_netmeta_type_extends_token(buf, len, row);
    if (!ext) return 0;
    /* The base can be a TypeRef (another assembly) or a TypeDef in THIS one -- mscorlib
     * defines System.ValueType itself, which is why a TypeRef-only test finds zero value
     * types in the one assembly that has the most of them. */
    char full[256];
    if (!wet_netmeta_token_name(buf, len, ext, full, sizeof full)) return 0;
    return !strcmp(full, "System.ValueType") || !strcmp(full, "System.Enum");
}

int wet_layout_field(const uint8_t *buf, size_t len, uint32_t field_row, wet_layout *out) {
    wet_netmeta m;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!wet_netmeta_parse(buf, len, &m)) { refuse(out, "metadata did not parse"); return 0; }
    int cap = (int)m.nrows_typedef + 4;
    wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
    if (!ts) { refuse(out, "out of memory"); return 0; }
    int nt = wet_netmeta_types(buf, len, ts, cap);
    wet_netmeta_field f;
    int found = 0;
    for (int i = 0; i < nt && !found; i++) {
        wet_netmeta_field fs[64];
        int nf = wet_netmeta_fields(buf, len, &ts[i], fs, 64);
        for (int k = 0; k < nf; k++)
            if (fs[k].row == field_row) { f = fs[k]; found = 1; break; }
    }
    free(ts);
    if (!found) { refuse(out, "no such FieldDef row"); return 0; }
    const uint8_t *blob = NULL;
    size_t bloblen = 0;
    if (!wet_netmeta_blob(buf, len, f.sig_idx, &blob, &bloblen) || bloblen < 2) {
        refuse(out, "the field signature blob is missing");
        return 0;
    }
    if (blob[0] != 0x06) { refuse(out, "not a FIELD signature"); return 0; }
    const uint8_t *p = blob + 1, *e = blob + bloblen;
    return one_type(&p, e, buf, len, out, 0);
}

int wet_layout_type(const uint8_t *buf, size_t len, uint32_t row, wet_layout *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    return type_def_layout(buf, len, row, out, 0);
}
