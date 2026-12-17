/* dotnet_coverage.c -- what actually blocks executing this assembly, ranked.
 *
 * Check counts are not progress. This reports the real gap: of every method body in the
 * assembly, how many use only the opcodes the interpreter implements, and -- for the rest --
 * which opcodes block them, counted by how many bodies each one appears in. That turns
 * "the framework is incomplete" into an ordered work list measured on real code.
 */
#include "wet_cil.h"
#include "wet_netmeta.h"
#include "wet_sig.h"
#include "wet_ilvm_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return NULL; }
    unsigned char *b = (unsigned char *)malloc((size_t)n);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}

/* Mirrors the interpreter's implemented set. Keep the two in step: an opcode counted here
 * as supported but missing in wet_ilvm.c would make this report flatter than reality.
 *
 * The object-model opcodes below are implemented for REFERENCE types with primitive and
 * reference fields. A body that needs struct storage still fails at run time (the
 * interpreter refuses it by name), which is why the second number this tool prints --
 * bodies whose calls are all in-assembly IL bodies -- is reported next to this one. */
static int implemented(uint8_t prefix, uint8_t op) {
    if (prefix == 0xFE) {
        switch (op) {
        case 0x01: case 0x02: case 0x03: case 0x04: case 0x05:
        case 0x09: case 0x0C: case 0x0E: case 0x0A: case 0x0D:   /* ldarga/ldloca */
        case 0x12: case 0x13: case 0x14:      /* unaligned. volatile. tail. -- markers */
        case 0x1E:                            /* readonly. -- marker */
        case 0x15: case 0x1C:                 /* initobj, sizeof -- value-type storage */
        case 0x1A:                            /* rethrow */
            return 1;
        default: return 0;
        }
    }
    if (prefix) return 0;
    if (op == 0x00 || op == 0x01 || op == 0x14 || op == 0x15) return 1;
    if (op >= 0x02 && op <= 0x13) return 1;
    if (op >= 0x16 && op <= 0x23) return 1;
    if (op == 0x25 || op == 0x26 || op == 0x28 || op == 0x2A) return 1;
    if (op >= 0x2B && op <= 0x45) return 1;
    if (op >= 0x58 && op <= 0x6E) return 1;
    if (op == 0xD1 || op == 0xD2 || op == 0xD3 || op == 0xE0) return 1;
    /* object model: callvirt, ldstr, newobj, castclass/isinst, field access, boxing,
     * arrays, and unbox.any */
    if (op == 0x6F || op == 0x72 || op == 0x73 || op == 0x74 || op == 0x75) return 1;
    if (op == 0x7B || op == 0x7D || op == 0x7E || op == 0x80) return 1;
    if (op == 0x8C || op == 0x8D || op == 0x8E) return 1;
    /* exception handling: throw, endfinally, leave / leave.s */
    if (op == 0x7A || op == 0xDC || op == 0xDD || op == 0xDE) return 1;
    /* managed pointers: addresses, indirection, and the copy forms */
    if (op == 0x0F || op == 0x12) return 1;                 /* ldarga.s, ldloca.s */
    if (op >= 0x46 && op <= 0x57) return 1;                 /* ldind.*, stind.ref/i1..r8 */
    if (op == 0xDF) return 1;                               /* stind.i */
    if (op == 0x7C || op == 0x7F || op == 0x8F) return 1;   /* ldflda, ldsflda, ldelema */
    if (op == 0x70 || op == 0x71 || op == 0x81) return 1;   /* cpobj, ldobj, stobj */
    if (op >= 0x90 && op <= 0xA5) return 1;
    return 0;
}

/* A call can only run when its target is a MethodDef row in THIS image with an IL body.
 * A MemberRef (another assembly, or a generic instantiation) and an abstract/native body
 * are both boundaries, so they are counted separately from the opcode set. `body` is a
 * per-run bitmap, built once: resolving each call through the metadata would make this
 * quadratic over 23k bodies. */
static int call_closed(const unsigned char *body, uint32_t nrows_methoddef, uint32_t token) {
    uint32_t table = (token >> 24) & 0xFF, row = token & 0x00FFFFFFu;
    if (table != 0x06 || !body || row == 0 || row > nrows_methoddef) return 0;
    return body[row] != 0;
}

/* ---- intrinsics: the table the interpreter supplies for InternalCall methods. It is mirrored
 * here on purpose -- a coverage number that disagrees with what the interpreter resolves is
 * worse than no number. Keep the two lists identical. */
static const struct { const char *type, *method; int nargs; } g_intrin[] = {
    {"System.String", "get_Length", 0},  {"System.String", "get_Chars", 1},
    {"System.String", "Concat", 2},      {"System.String", "op_Equality", 2},
    {"System.String", "op_Inequality", 2}, {"System.String", "Equals", 2},
    {"System.String", "GetHashCode", 0}, {"System.String", "Substring", 1},
    {"System.String", "Substring", 2},
};

static int intrin_known(const char *type, const char *method, int nargs) {
    for (size_t i = 0; i < sizeof g_intrin / sizeof g_intrin[0]; i++)
        if (!strcmp(g_intrin[i].type, type) && !strcmp(g_intrin[i].method, method) &&
            g_intrin[i].nargs == nargs)
            return 1;
    return 0;
}

/* 1 when the intrinsic table covers this MemberRef: the parent type name plus the method name
 * and the declared parameter count are all the table needs. */
static int call_intrinsic(const unsigned char *buf, size_t len, uint32_t token) {
    if (((token >> 24) & 0xFF) != 0x0A) return 0;
    uint32_t class_tok = 0, sig_idx = 0;
    char nm[WET_NET_NAME_MAX];
    if (!wet_netmeta_memberref(buf, len, token & 0x00FFFFFFu, &class_tok, nm, sizeof nm, &sig_idx))
        return 0;
    const uint8_t *blob = NULL;
    size_t blen = 0;
    wet_sig_method sg;
    if (!wet_netmeta_blob(buf, len, sig_idx, &blob, &blen) || !wet_sig_parse_method(blob, blen, &sg))
        return 0;
    char tns[WET_NET_NAME_MAX], tnm[WET_NET_NAME_MAX];
    if (((class_tok >> 24) & 0xFF) == 0x01) {
        if (!wet_netmeta_typeref_name(buf, len, class_tok & 0x00FFFFFFu, tns, sizeof tns, tnm,
                                      sizeof tnm))
            return 0;
    } else if (((class_tok >> 24) & 0xFF) == 0x02) {
        if (!wet_netmeta_token_name(buf, len, class_tok, tns, sizeof tns)) return 0;
        char *dot = strrchr(tns, '.');
        if (dot) { snprintf(tnm, sizeof tnm, "%s", dot + 1); *dot = 0; }
        else { snprintf(tnm, sizeof tnm, "%s", tns); tns[0] = 0; }
    } else {
        return 0;
    }
    char full[WET_NET_NAME_MAX * 2];
    if (tns[0]) snprintf(full, sizeof full, "%s.%s", tns, tnm);
    else snprintf(full, sizeof full, "%s", tnm);
    /* a string's virtual override lands here as `callvirt object::GetHashCode()` */
    if (!strcmp(full, "System.Object") && !strcmp(nm, "GetHashCode"))
        snprintf(full, sizeof full, "System.String");
    return intrin_known(full, nm, (int)sg.nparams);
}

/* ---- the second image ------------------------------------------------------------
 * With mscorlib registered as a reference image, a `call` through a MemberRef stops being
 * external the moment the named type and method exist there with an IL body. That is a
 * different question from `call_closed`, so it gets its own number and its own name.
 */
static char **g_refidx;
static int g_nrefidx;

static int ref_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void ref_index_build(const unsigned char *rbuf, size_t rlen) {
    wet_netmeta rm;
    if (!wet_netmeta_parse(rbuf, rlen, &rm)) return;
    int cap = (int)rm.nrows_typedef + 8;
    wet_netmeta_type *rt = (wet_netmeta_type *)calloc((size_t)cap, sizeof *rt);
    if (!rt) return;
    int nt = wet_netmeta_types(rbuf, rlen, rt, cap);
    int max = (int)rm.nrows_methoddef + 1;
    g_refidx = (char **)calloc((size_t)max, sizeof *g_refidx);
    if (!g_refidx) { free(rt); return; }
    for (int i = 0; i < nt && g_nrefidx < max; i++) {
        wet_netmeta_method ms[256];
        int nm = wet_netmeta_methods(rbuf, rlen, &rt[i], ms, 256);
        for (int k = 0; k < nm && g_nrefidx < max; k++) {
            if (!ms[k].rva) continue;
            char one[WET_NET_NAME_MAX * 2 + WET_NET_NAME_MAX + 2];
            snprintf(one, sizeof one, "%s.%s|%s", rt[i].ns, rt[i].name, ms[k].name);
            g_refidx[g_nrefidx] = strdup(one);
            if (g_refidx[g_nrefidx]) g_nrefidx++;
        }
    }
    qsort(g_refidx, (size_t)g_nrefidx, sizeof *g_refidx, ref_cmp);
    {
        int nulls = 0, firstnull = -1;
        for (int i = 0; i < g_nrefidx; i++)
            if (!g_refidx[i]) { nulls++; if (firstnull < 0) firstnull = i; }
        if (getenv("WET_TRACE"))
            fprintf(stderr, "[refidx] max=%d built=%d nulls=%d first_null=%d first='%s'\n", max,
                    g_nrefidx, nulls, firstnull, g_nrefidx ? g_refidx[0] : "");
    }
    free(rt);
}

static int ref_has(const char *type, const char *method) {
    if (!g_refidx || !g_nrefidx) return 0;
    char key[WET_NET_NAME_MAX * 2 + WET_NET_NAME_MAX + 2];
    snprintf(key, sizeof key, "%s|%s", type, method);
    /* bsearch hands the comparator (key, element) and qsort hands it (element, element), so the
     * key argument must be a char** like every element -- passing &key made the comparator read
     * the first eight characters of the string as a pointer. */
    const char *kp = key;
    return bsearch(&kp, g_refidx, (size_t)g_nrefidx, sizeof *g_refidx, ref_cmp) != NULL;
}

/* 1 when this call token can be closed by the reference image: a MemberRef whose parent is a
 * TypeRef naming a type that has this method with an IL body there. */
static int call_two_image(const unsigned char *buf, size_t len, uint32_t token) {
    if (((token >> 24) & 0xFF) != 0x0A) return 0;
    uint32_t class_tok = 0, sig_idx = 0;
    char nm[WET_NET_NAME_MAX];
    if (!wet_netmeta_memberref(buf, len, token & 0x00FFFFFFu, &class_tok, nm, sizeof nm, &sig_idx))
        return 0;
    if (((class_tok >> 24) & 0xFF) != 0x01) return 0;
    char tns[WET_NET_NAME_MAX], tnm[WET_NET_NAME_MAX];
    if (!wet_netmeta_typeref_name(buf, len, class_tok & 0x00FFFFFFu, tns, sizeof tns, tnm,
                                  sizeof tnm))
        return 0;
    char full[WET_NET_NAME_MAX * 2];
    if (tns[0]) snprintf(full, sizeof full, "%s.%s", tns, tnm);
    else snprintf(full, sizeof full, "%s", tnm);
    return ref_has(full, nm);
}

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1]
                                  : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
    size_t len = 0;
    unsigned char *buf = slurp(path, &len);
    if (!buf) { printf("cannot read %s\n", path); return 1; }
    wet_netmeta m;
    if (!wet_netmeta_parse(buf, len, &m)) { printf("not managed: %s\n", m.why); free(buf); return 1; }

    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *types = (wet_netmeta_type *)calloc((size_t)cap, sizeof *types);
    if (!types) { free(buf); return 1; }
    int nt = wet_netmeta_types(buf, len, types, cap);

    /* which MethodDef rows have an IL body, for the call-closure count */
    unsigned char *bodybit = (unsigned char *)calloc((size_t)m.nrows_methoddef + 1, 1);
    if (!bodybit) { free(types); free(buf); return 1; }
    for (int i = 0; i < nt; i++) {
        if (!types[i].methods_last) continue;
        wet_netmeta_method ms[256];
        int nm = wet_netmeta_methods(buf, len, &types[i], ms, 256);
        for (int k = 0; k < nm; k++)
            if (ms[k].row <= m.nrows_methoddef) bodybit[ms[k].row] = ms[k].rva ? 1 : 0;
    }

    /* blockers[0x10000] would be 64k counters; the opcode space is 256 + 256 */
    /* the reference image: argv[2], or mscorlib when the target is not mscorlib itself */
    if (argc > 2) {
        size_t rlen = 0;
        unsigned char *rbuf = slurp(argv[2], &rlen);
        if (rbuf) { ref_index_build(rbuf, rlen); free(rbuf); }
    }

    static unsigned int blocker[2][256];
    unsigned int bodies = 0, runnable = 0, closed = 0, closed2 = 0, closed3 = 0, total_insns = 0;
    for (int i = 0; i < nt; i++) {
        if (!types[i].methods_last) continue;
        wet_netmeta_method ms[256];
        int nm = wet_netmeta_methods(buf, len, &types[i], ms, 256);
        for (int k = 0; k < nm; k++) {
            if (!ms[k].rva) continue;
            wet_cil_body body;
            if (!wet_cil_body_info(buf, len, ms[k].rva, &body)) continue;
            bodies++;
            uint32_t off = 0;
            int clean = 1, calls_closed = 1, calls_2img = 1, calls_any = 1;
            unsigned char seen[2][256];
            memset(seen, 0, sizeof seen);
            while (off < body.code_size) {
                wet_cil_ins in;
                int sz = wet_cil_decode(buf, len, &body, off, &in);
                if (sz <= 0) break;
                total_insns++;
                if (!implemented(in.prefix, in.op)) {
                    clean = 0;
                    int row = (in.prefix == 0xFE) ? 1 : 0;
                    seen[row][in.op] = 1;
                }
                if (in.kind == WET_CIL_TOKEN && !in.prefix &&
                    (in.op == 0x28 || in.op == 0x6F || in.op == 0x73)) {
                    if (!call_closed(bodybit, m.nrows_methoddef, in.token)) calls_closed = 0;
                    if (!call_closed(bodybit, m.nrows_methoddef, in.token) &&
                        !call_two_image(buf, len, in.token))
                        calls_2img = 0;
                    if (!call_closed(bodybit, m.nrows_methoddef, in.token) &&
                        !call_two_image(buf, len, in.token) &&
                        !call_intrinsic(buf, len, in.token))
                        calls_any = 0;
                }
                off += (uint32_t)sz;
            }
            if (clean) runnable++;
            if (clean && calls_closed) closed++;
            if (clean && calls_2img) closed2++;
            if (clean && calls_any) closed3++;
            else {
                for (int r = 0; r < 2; r++)
                    for (int o = 0; o < 256; o++)
                        if (seen[r][o]) blocker[r][o]++;
            }
        }
    }

    printf("%s\n", path);
    printf("bodies=%u opcode_clean=%u (%.2f%%) call_closed=%u (%.2f%%) instructions=%u\n",
           bodies, runnable, bodies ? 100.0 * runnable / bodies : 0.0, closed,
           bodies ? 100.0 * closed / bodies : 0.0, total_insns);
    printf("  opcode_clean  = every opcode in the body is one the interpreter implements\n");
    printf("  call_closed   = opcode_clean AND every call/callvirt/newobj target is a MethodDef\n");
    printf("                  with an IL body in this image (no MemberRef, no native body)\n");
    printf("bodies=%u call_2img=%u (%.2f%%)  -- call_closed OR the MemberRef names a type+method\n",
           bodies, closed2, bodies ? 100.0 * closed2 / bodies : 0.0);
    printf("   that exists with an IL body in the reference image (%s)\n",
           argc > 2 ? argv[2] : "(no reference image given)");
    printf("bodies=%u call_any=%u (%.2f%%)  -- call_2img OR the name is in the intrinsic table\n",
           bodies, closed3, bodies ? 100.0 * closed3 / bodies : 0.0);

    /* rank the blockers */
    typedef struct { int row, op; unsigned int n; } blk;
    blk list[512];
    int nb = 0;
    for (int r = 0; r < 2; r++)
        for (int o = 0; o < 256; o++)
            if (blocker[r][o]) { list[nb].row = r; list[nb].op = o; list[nb].n = blocker[r][o]; nb++; }
    for (int a = 0; a < nb; a++)
        for (int b = a + 1; b < nb; b++)
            if (list[b].n > list[a].n) { blk t = list[a]; list[a] = list[b]; list[b] = t; }

    printf("blocking opcodes (bodies blocked), top 12:\n");
    for (int a = 0; a < nb && a < 12; a++) {
        wet_cil_ins probe;
        memset(&probe, 0, sizeof probe);
        probe.prefix = list[a].row ? 0xFE : 0;
        probe.op = (uint8_t)list[a].op;
        printf("  %-16s %u\n", wet_cil_opname(&probe), list[a].n);
    }
    free(bodybit);
    free(types);
    free(buf);
    return 0;
}
