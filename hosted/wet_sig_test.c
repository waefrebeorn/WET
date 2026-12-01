/* wet_sig_test.c -- decode every signature in a real assembly and cross-check it.
 *
 * Signatures are where a metadata reader stops describing layout and starts describing
 * meaning. The cross-check that makes this more than a smoke test: ECMA-335 II.22 says the
 * Param table has one row per parameter, so for every method the signature's ParamCount
 * must equal the number of Param rows its ParamList range owns. Those two numbers come
 * from completely different places -- one from the #Blob heap, one from a table range -- so
 * agreement is real evidence rather than a tautology.
 */
#include "wet_netmeta.h"
#include "wet_sig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0, checks = 0;
static void ck(int cond, const char *what) {
    checks++;
    if (!cond) { fails++; printf("  FAIL %s\n", what); }
    else printf("  ok   %s\n", what);
}

static uint8_t *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return NULL; }
    uint8_t *b = (uint8_t *)malloc((size_t)n);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1]
                                  : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
    size_t len = 0;
    uint8_t *buf = slurp(path, &len);
    printf("=== wet_sig: %s\n", path);
    if (!buf) { printf("  FAIL cannot read the file\n=== wet_sig: 0 pass, 1 fail ===\n"); return 1; }

    wet_netmeta m;
    if (!wet_netmeta_parse(buf, len, &m)) {
        printf("  FAIL metadata: %s\n=== wet_sig: 0 pass, 1 fail ===\n", m.why);
        free(buf);
        return 1;
    }

    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *types = (wet_netmeta_type *)calloc((size_t)cap, sizeof *types);
    if (!types) { free(buf); return 1; }
    int nt = wet_netmeta_types(buf, len, types, cap);

    uint32_t sigs = 0, sig_bad = 0, mismatch = 0, generic = 0, varargs = 0;
    uint64_t total_params = 0;
    uint32_t local_sigs = 0, local_bad = 0, locals_total = 0, max_locals = 0;
    char first_bad[192], first_mismatch[192];
    first_bad[0] = first_mismatch[0] = 0;

    for (int i = 0; i < nt; i++) {
        if (!types[i].methods_last) continue;
        wet_netmeta_method ms[64];
        int nm = wet_netmeta_methods(buf, len, &types[i], ms, 64);
        for (int k = 0; k < nm; k++) {
            const uint8_t *blob = NULL;
            size_t blen = 0;
            if (!wet_netmeta_blob(buf, len, ms[k].sig_idx, &blob, &blen)) {
                sig_bad++;
                if (!first_bad[0])
                    snprintf(first_bad, sizeof first_bad, "%s.%s: signature blob missing",
                             types[i].name, ms[k].name);
                continue;
            }
            wet_sig_method sg;
            if (!wet_sig_parse_method(blob, blen, &sg)) {
                sig_bad++;
                if (!first_bad[0])
                    snprintf(first_bad, sizeof first_bad, "%s.%s: decode failed (%zu bytes)",
                             types[i].name, ms[k].name, blen);
                continue;
            }
            sigs++;
            total_params += sg.nparams;
            if (sg.cc & 0x10) generic++;
            if ((sg.cc & 0x0F) == 0x05) varargs++;

            uint32_t np = (ms[k].param_last >= ms[k].param_first && ms[k].param_first)
                              ? ms[k].param_last - ms[k].param_first + 1
                              : 0;
            /* A Param row with Sequence 0 describes the RETURN VALUE, so a method can own
             * one more row than it has parameters (II.22). */
            uint32_t seq0 = 1;
            if (np && wet_netmeta_param_sequence(buf, len, ms[k].param_first, &seq0) && seq0 == 0)
                np--;
            if (np != sg.nparams) {
                mismatch++;
                if (!first_mismatch[0])
                    snprintf(first_mismatch, sizeof first_mismatch,
                             "%s.%s: signature says %u params, Param table owns %u",
                             types[i].name, ms[k].name, sg.nparams, np);
            }
        }
    }

    printf("  signatures=%u params=%llu generic=%u varargs=%u decode_failures=%u count_mismatches=%u\n",
           sigs, (unsigned long long)total_params, generic, varargs, sig_bad, mismatch);
    if (first_bad[0]) printf("  first decode failure: %s\n", first_bad);
    if (first_mismatch[0]) printf("  first count mismatch: %s\n", first_mismatch);

    ck(sig_bad == 0, "every method signature decodes");
    ck(sigs > 20000, "more than 20,000 signatures were decoded");
    ck(mismatch == 0, "ParamCount matches the Param rows the method owns, for every method");
    ck(generic > 0, "the generic calling convention occurs");
    {
        /* mscorlib has no vararg methods, so the vararg path is exercised directly */
        const uint8_t va[] = {0x05, 0x01, 0x01, 0x08};   /* VARARG, 1 param, void, int32 */
        wet_sig_method sg;
        int ok = wet_sig_parse_method(va, sizeof va, &sg);
        ck(ok && (sg.cc & 0x0F) == 0x05 && sg.nparams == 1 && !strcmp(sg.ret, "void") &&
               !strcmp(sg.params[0], "int32"),
           "a vararg signature decodes (cc 0x05)");
        (void)varargs;
    }

    /* local variable signatures, through StandAloneSig */
    for (int i = 0; i < nt; i++) {
        if (!types[i].methods_last) continue;
        wet_netmeta_method ms[64];
        int nm = wet_netmeta_methods(buf, len, &types[i], ms, 64);
        for (int k = 0; k < nm; k++) {
            if (!ms[k].rva) continue;
            /* locals_tok is a metadata token: 0x11 << 24 | row */
            (void)0;
        }
    }

    /* walk bodies again to reach LocalVarSigTok, which lives in the fat header */
    uint32_t fat_bodies = 0;
    for (int i = 0; i < nt; i++) {
        if (!types[i].methods_last) continue;
        wet_netmeta_method ms[64];
        int nm = wet_netmeta_methods(buf, len, &types[i], ms, 64);
        for (int k = 0; k < nm; k++) {
            if (!ms[k].rva) continue;
            size_t off = 0;
            if (!wet_netmeta_rva_to_off(buf, len, ms[k].rva, &off)) continue;
            if (off + 12 > len) continue;
            uint32_t first = buf[off];
            if ((first & 3) != 3) continue;          /* fat only */
            fat_bodies++;
            uint32_t tok = (uint32_t)buf[off + 8] | ((uint32_t)buf[off + 9] << 8) |
                           ((uint32_t)buf[off + 10] << 16) | ((uint32_t)buf[off + 11] << 24);
            if (!tok) continue;
            uint32_t row = tok & 0x00FFFFFFu;
            const uint8_t *blob = NULL;
            size_t blen = 0;
            if (!wet_netmeta_standalonesig_blob(buf, len, row, &blob, &blen)) {
                local_bad++;
                continue;
            }
            wet_sig_locals lv;
            int nloc = wet_sig_parse_locals(blob, blen, &lv);
            if (nloc < 0) { local_bad++; continue; }
            local_sigs++;
            locals_total += (uint32_t)nloc;
            if ((uint32_t)nloc > max_locals) max_locals = (uint32_t)nloc;
        }
    }
    printf("  fat_bodies=%u local_sigs=%u locals=%u max_locals=%u local_failures=%u\n", fat_bodies,
           local_sigs, locals_total, max_locals, local_bad);
    ck(local_bad == 0, "every LocalVarSig decodes");
    ck(local_sigs > 3000, "more than 3,000 local variable signatures were decoded");

    /* compressed integer encoding: the one place a decoder silently reads garbage */
    {
        const uint8_t two[] = {0x80, 0x2A};             /* 42 in two bytes  */
        const uint8_t four[] = {0xC0, 0x00, 0x01, 0x00}; /* 256 in four bytes */
        const uint8_t one[] = {0x7F};                    /* 127 in one byte   */
        wet_sig r = {one, sizeof one, 0, 0};
        uint32_t v = 0;
        int ok1 = wet_sig_compressed(&r, &v) && v == 127 && r.i == 1;
        wet_sig r2 = {two, sizeof two, 0, 0};
        int ok2 = wet_sig_compressed(&r2, &v) && v == 42 && r2.i == 2;
        wet_sig r3 = {four, sizeof four, 0, 0};
        int ok3 = wet_sig_compressed(&r3, &v) && v == 256 && r3.i == 4;
        wet_sig r4 = {four, 2, 0, 0};
        int ok4 = !wet_sig_compressed(&r4, &v) && r4.err == 1;
        ck(ok1 && ok2 && ok3, "compressed integers decode in 1, 2 and 4 bytes");
        ck(ok4, "a truncated compressed integer is refused");
    }

    /* a known shape: System.Object::.ctor takes nothing and returns void */
    {
        int found = 0;
        for (int i = 0; i < nt && !found; i++) {
            if (strcmp(types[i].name, "Object") || strcmp(types[i].ns, "System")) continue;
            wet_netmeta_method ms[64];
            int nm = wet_netmeta_methods(buf, len, &types[i], ms, 64);
            for (int k = 0; k < nm && !found; k++) {
                if (strcmp(ms[k].name, ".ctor")) continue;
                const uint8_t *blob = NULL;
                size_t blen = 0;
                wet_sig_method sg;
                if (!wet_netmeta_blob(buf, len, ms[k].sig_idx, &blob, &blen)) break;
                if (!wet_sig_parse_method(blob, blen, &sg)) break;
                printf("  System.Object::.ctor -> %s with %u param(s)\n", sg.ret, sg.nparams);
                ck(sg.nparams == 0 && !strcmp(sg.ret, "void"),
                   "System.Object::.ctor is a void method with no parameters");
                found = 1;
            }
        }
        ck(found, "System.Object::.ctor was located");
    }

    free(types);
    free(buf);
    printf("=== wet_sig: %d pass, %d fail ===\n", checks - fails, fails);
    return fails ? 1 : 0;
}
