/* wet_sig.c -- metadata signature blobs (ECMA-335 II.23.2).
 *
 * The BLOB heap holds every signature as a compressed binary encoding: a calling
 * convention byte, compressed counts, then a recursive Type grammar. Decoding it is what
 * lets a reader say what a method takes and returns, and what a body's locals are.
 */
#include "wet_sig.h"

#include <stdio.h>
#include <string.h>

/* ELEMENT_TYPE_* (II.23.1.16) */
enum {
    ET_END = 0x00, ET_VOID = 0x01, ET_BOOLEAN = 0x02, ET_CHAR = 0x03, ET_I1 = 0x04,
    ET_U1 = 0x05, ET_I2 = 0x06, ET_U2 = 0x07, ET_I4 = 0x08, ET_U4 = 0x09, ET_I8 = 0x0A,
    ET_U8 = 0x0B, ET_R4 = 0x0C, ET_R8 = 0x0D, ET_STRING = 0x0E, ET_PTR = 0x0F,
    ET_BYREF = 0x10, ET_VALUETYPE = 0x11, ET_CLASS = 0x12, ET_VAR = 0x13, ET_ARRAY = 0x14,
    ET_GENERICINST = 0x15, ET_TYPEDBYREF = 0x16, ET_I = 0x18, ET_U = 0x19, ET_FNPTR = 0x1B,
    ET_OBJECT = 0x1C, ET_SZARRAY = 0x1D, ET_MVAR = 0x1E, ET_CMOD_REQD = 0x1F,
    ET_CMOD_OPT = 0x20, ET_SENTINEL = 0x41, ET_PINNED = 0x45
};

static const char *prim_name(uint8_t e) {
    switch (e) {
    case ET_VOID: return "void";
    case ET_BOOLEAN: return "bool";
    case ET_CHAR: return "char";
    case ET_I1: return "int8";
    case ET_U1: return "uint8";
    case ET_I2: return "int16";
    case ET_U2: return "uint16";
    case ET_I4: return "int32";
    case ET_U4: return "uint32";
    case ET_I8: return "int64";
    case ET_U8: return "uint64";
    case ET_R4: return "float32";
    case ET_R8: return "float64";
    case ET_STRING: return "string";
    case ET_TYPEDBYREF: return "typedref";
    case ET_I: return "intptr";
    case ET_U: return "uintptr";
    case ET_OBJECT: return "object";
    default: return NULL;
    }
}

int wet_sig_compressed(wet_sig *r, uint32_t *out) {
    if (!r || r->err) return 0;
    if (r->i >= r->n) { r->err = 1; return 0; }
    uint8_t b = r->p[r->i];
    if ((b & 0x80) == 0) {
        *out = b;
        r->i += 1;
        return 1;
    }
    if ((b & 0xC0) == 0x80) {
        if (r->i + 2 > r->n) { r->err = 1; return 0; }
        *out = ((uint32_t)(b & 0x3F) << 8) | r->p[r->i + 1];
        r->i += 2;
        return 1;
    }
    if ((b & 0xE0) == 0xC0) {
        if (r->i + 4 > r->n) { r->err = 1; return 0; }
        *out = ((uint32_t)(b & 0x1F) << 24) | ((uint32_t)r->p[r->i + 1] << 16) |
               ((uint32_t)r->p[r->i + 2] << 8) | (uint32_t)r->p[r->i + 3];
        r->i += 4;
        return 1;
    }
    r->err = 2;
    return 0;
}

/* TypeDefOrRef inside a signature is a COMPRESSED value with two tag bits, not a raw
 * 4-byte metadata token (II.23.2.8). Reading it as 4 bytes desynchronised every signature
 * that mentioned a named type -- 12,523 of 26,489 in mscorlib. */
static int rd_typedeforref(wet_sig *r, uint32_t *tag, uint32_t *index) {
    uint32_t v = 0;
    if (!wet_sig_compressed(r, &v)) return 0;
    *tag = v & 3;
    *index = v >> 2;
    return 1;
}

int wet_sig_type(wet_sig *r, char *dst, size_t cap, int depth) {
    if (!r || r->err || !dst || cap == 0) return 0;
    if (depth > 24) { r->err = 2; dst[0] = 0; return 0; }
    if (r->i >= r->n) { r->err = 1; dst[0] = 0; return 0; }

    uint8_t e = r->p[r->i++];

    /* prefixes: a modifier token or PINNED precedes the type it applies to */
    if (e == ET_CMOD_REQD || e == ET_CMOD_OPT) {
        uint32_t tag, idx;
        if (!rd_typedeforref(r, &tag, &idx)) { dst[0] = 0; return 0; }
        return wet_sig_type(r, dst, cap, depth + 1);
    }
    if (e == ET_PINNED) return wet_sig_type(r, dst, cap, depth + 1);
    if (e == ET_SENTINEL) return wet_sig_type(r, dst, cap, depth + 1);

    const char *pn = prim_name(e);
    if (pn) { snprintf(dst, cap, "%s", pn); return 1; }

    switch (e) {
    case ET_PTR:
    case ET_BYREF: {
        char inner[WET_SIG_NAME_MAX];
        if (!wet_sig_type(r, inner, sizeof inner, depth + 1)) { dst[0] = 0; return 0; }
        snprintf(dst, cap, "%s%s", inner, (e == ET_PTR) ? "*" : "&");
        return 1;
    }
    case ET_SZARRAY: {
        char inner[WET_SIG_NAME_MAX];
        if (!wet_sig_type(r, inner, sizeof inner, depth + 1)) { dst[0] = 0; return 0; }
        snprintf(dst, cap, "%s[]", inner);
        return 1;
    }
    case ET_ARRAY: {
        char inner[WET_SIG_NAME_MAX];
        if (!wet_sig_type(r, inner, sizeof inner, depth + 1)) { dst[0] = 0; return 0; }
        uint32_t rank = 0, nsizes = 0, nlo = 0;
        if (!wet_sig_compressed(r, &rank) || !wet_sig_compressed(r, &nsizes) ||
            !wet_sig_compressed(r, &nlo)) { dst[0] = 0; return 0; }
        for (uint32_t i = 0; i < nsizes; i++) { uint32_t d; if (!wet_sig_compressed(r, &d)) { dst[0] = 0; return 0; } }
        for (uint32_t i = 0; i < nlo; i++) { uint32_t d; if (!wet_sig_compressed(r, &d)) { dst[0] = 0; return 0; } }
        snprintf(dst, cap, "%s[%u]", inner, rank ? rank : 1);
        return 1;
    }
    case ET_CLASS:
    case ET_VALUETYPE: {
        uint32_t tag = 0, idx = 0;
        if (!rd_typedeforref(r, &tag, &idx)) { dst[0] = 0; return 0; }
        /* resolved only to the table it names: turning the index into a type name needs the
         * TypeDef/TypeRef rows, which is a separate step and must not be guessed here */
        static const char *tab[4] = {"type", "ref", "spec", "?"};
        snprintf(dst, cap, "%s %s#%u", (e == ET_CLASS) ? "class" : "valuetype", tab[tag & 3],
                 idx);
        return 1;
    }
    case ET_VAR:
    case ET_MVAR: {
        uint32_t idx = 0;
        if (!wet_sig_compressed(r, &idx)) { dst[0] = 0; return 0; }
        snprintf(dst, cap, "%s%u", (e == ET_VAR) ? "!" : "!!", idx);
        return 1;
    }
    case ET_GENERICINST: {
        uint8_t kind = 0;
        if (r->i >= r->n) { r->err = 1; dst[0] = 0; return 0; }
        kind = r->p[r->i++];
        if (kind != ET_CLASS && kind != ET_VALUETYPE) { r->err = 2; dst[0] = 0; return 0; }
        uint32_t tag = 0, idx = 0, nargs = 0;
        if (!rd_typedeforref(r, &tag, &idx) || !wet_sig_compressed(r, &nargs)) {
            dst[0] = 0;
            return 0;
        }
        char acc[WET_SIG_NAME_MAX * 2];
        /* Keep the table tag, exactly as the plain CLASS/VALUETYPE spelling above does: without
         * it the rendered row is a bare `class#1233<...>` and no reader can tell a TypeDef row
         * from a TypeRef or TypeSpec row of the same number in the same image. */
        static const char *tab9[4] = {"type", "ref", "spec", "?"};
        snprintf(acc, sizeof acc, "%s %s#%u<", (kind == ET_CLASS) ? "class" : "valuetype",
                 tab9[tag & 3], idx);
        for (uint32_t i = 0; i < nargs && i < 8; i++) {
            char one[WET_SIG_NAME_MAX];
            if (!wet_sig_type(r, one, sizeof one, depth + 1)) { dst[0] = 0; return 0; }
            snprintf(acc + strlen(acc), sizeof acc - strlen(acc), "%s%s", i ? "," : "", one);
        }
        snprintf(dst, cap, "%s>", acc);
        return 1;
    }
    case ET_FNPTR: {
        /* a nested MethodDefSig */
        wet_sig_method inner;
        uint8_t cc = 0;
        if (r->i >= r->n) { r->err = 1; dst[0] = 0; return 0; }
        cc = r->p[r->i++];
        (void)cc;
        uint32_t np = 0;
        if (!wet_sig_compressed(r, &np)) { dst[0] = 0; return 0; }
        char ret[WET_SIG_NAME_MAX];
        if (!wet_sig_type(r, ret, sizeof ret, depth + 1)) { dst[0] = 0; return 0; }
        char acc[WET_SIG_NAME_MAX * 2];
        snprintf(acc, sizeof acc, "fnptr %s(", ret);
        for (uint32_t i = 0; i < np && i < 8; i++) {
            char one[WET_SIG_NAME_MAX];
            if (!wet_sig_type(r, one, sizeof one, depth + 1)) { dst[0] = 0; return 0; }
            snprintf(acc + strlen(acc), sizeof acc - strlen(acc), "%s%s", i ? "," : "", one);
        }
        snprintf(dst, cap, "%s)", acc);
        (void)inner;
        return 1;
    }
    default:
        r->err = 2;
        snprintf(dst, cap, "?0x%02x", e);
        return 0;
    }
}

int wet_sig_parse_method(const uint8_t *blob, size_t n, wet_sig_method *out) {
    if (!blob || !n || !out) return 0;
    memset(out, 0, sizeof *out);
    wet_sig r = {blob, n, 0, 0};
    if (r.i >= r.n) return 0;
    out->cc = blob[r.i++];
    if (out->cc & 0x10) {                        /* GENERIC: arity precedes the count */
        if (!wet_sig_compressed(&r, &out->generic_arity)) return 0;
    }
    if (!wet_sig_compressed(&r, &out->nparams)) return 0;
    if (!wet_sig_type(&r, out->ret, sizeof out->ret, 0)) return 0;
    {
        uint32_t total = out->nparams;
        int seen_vararg = 0;
        for (uint32_t i = 0; i < total; i++) {
            if (!seen_vararg && r.i < r.n && blob[r.i] == 0x41) {
                /* The VARARG sentinel (II.23.2.1): types before it are the fixed
                 * parameters (nparams as matched against a definition), types after
                 * it are the callsite's varargs. ParamCount includes both. */
                r.i++;
                seen_vararg = 1;
                out->nparams = i;
                out->vararg_n = total - i;
                continue;
            }
            char one[WET_SIG_NAME_MAX];
            if (!wet_sig_type(&r, one, sizeof one, 0)) return 0;
            if (!seen_vararg && i < 8) snprintf(out->params[i], sizeof out->params[0], "%s", one);
        }
        if (!seen_vararg) out->vararg_n = 0;
    }
    return r.err == 0;
}

int wet_sig_parse_locals(const uint8_t *blob, size_t n, wet_sig_locals *out) {
    if (!blob || !n || !out) return -1;
    memset(out, 0, sizeof *out);
    wet_sig r = {blob, n, 0, 0};
    if (r.i >= r.n) return -1;
    uint8_t cc = blob[r.i++];
    if (cc != 0x07) return -1;                   /* LOCAL_SIG */
    if (!wet_sig_compressed(&r, &out->count)) return -1;
    for (uint32_t i = 0; i < out->count; i++) {
        char one[WET_SIG_NAME_MAX];
        if (!wet_sig_type(&r, one, sizeof one, 0)) return -1;
        if (i < 16) snprintf(out->names[i], sizeof out->names[0], "%s", one);
    }
    return (int)out->count;
}
