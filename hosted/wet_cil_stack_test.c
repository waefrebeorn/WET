/* wet_cil_stack_test.c -- abstract-verify the evaluation stack of every body in mscorlib.
 *
 * Decoding proves the instruction stream is well formed. This proves the CODE is
 * well-typed in the one way that is checkable without running it: from offset 0, along
 * every path, the evaluation stack never goes negative, every merge point agrees on its
 * depth, and the body ends at depth 0.
 *
 * Stack effects are constants for all but five opcodes. call/callvirt/calli/newobj take
 * their pop count from the callee's SIGNATURE, and ret pops this method's own return
 * value -- so this slice is only possible because the previous one decodes signatures.
 */
#include "wet_cil.h"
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

typedef struct { const uint8_t *buf; size_t len; } ctx;

/* Resolve a method token to its stack effect from its signature. */
static int callee_effect(uint32_t token, uint32_t *pop, uint32_t *push, void *ud) {
    ctx *c = (ctx *)ud;
    const uint8_t *blob = NULL;
    size_t blen = 0;
    if (!wet_netmeta_method_sig_blob(c->buf, c->len, token, &blob, &blen)) return 0;
    wet_sig_method sg;
    if (!wet_sig_parse_method(blob, blen, &sg)) return 0;
    *pop = sg.nparams + ((sg.cc & 0x20) ? 1u : 0u);      /* HASTHIS passes `this` */
    *push = strcmp(sg.ret, "void") ? 1u : 0u;
    return 1;
}

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1]
                                  : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
    size_t len = 0;
    uint8_t *buf = slurp(path, &len);
    printf("=== wet_cil_stack: %s\n", path);
    if (!buf) { printf("  FAIL cannot read the file\n=== wet_cil_stack: 0 pass, 1 fail ===\n"); return 1; }

    wet_netmeta m;
    if (!wet_netmeta_parse(buf, len, &m)) {
        printf("  FAIL metadata: %s\n=== wet_cil_stack: 0 pass, 1 fail ===\n", m.why);
        free(buf);
        return 1;
    }
    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *types = (wet_netmeta_type *)calloc((size_t)cap, sizeof *types);
    if (!types) { free(buf); return 1; }
    int nt = wet_netmeta_types(buf, len, types, cap);

    ctx c = {buf, len};
    uint32_t bodies = 0, verified = 0, failed = 0;
    char first_bad[200];
    first_bad[0] = 0;
    uint32_t first_bad_off = 0;
    uint32_t resolve_fail = 0;
    uint32_t clauses = 0, eh_bodies = 0, eh_bad_range = 0, eh_flag_mismatch = 0;
    uint32_t by_kind[4] = {0, 0, 0, 0};

    for (int i = 0; i < nt; i++) {
        if (!types[i].methods_last) continue;
        wet_netmeta_method ms[64];
        int nm = wet_netmeta_methods(buf, len, &types[i], ms, 64);
        for (int k = 0; k < nm; k++) {
            if (!ms[k].rva) continue;
            wet_cil_body body;
            if (!wet_cil_body_info(buf, len, ms[k].rva, &body)) continue;
            bodies++;

            /* does this method return a value? that is what `ret` pops */
            const uint8_t *blob = NULL;
            size_t blen = 0;
            int returns_value = 0;
            if (wet_netmeta_blob(buf, len, ms[k].sig_idx, &blob, &blen)) {
                wet_sig_method sg;
                if (wet_sig_parse_method(blob, blen, &sg)) returns_value = strcmp(sg.ret, "void") != 0;
            }

            /* independent cross-check: the fat header's own "more sections" flag must
             * agree with whether a clause table was found */
            uint32_t hflags = 0;
            if (body.fat && body.code_off >= 12) {
                hflags = ((uint32_t)buf[body.code_off - 12] |
                          ((uint32_t)buf[body.code_off - 11] << 8)) & 0x0FFF;
            }
            wet_cil_eh eh[32];
            int neh = wet_cil_eh_parse(buf, len, &body, eh, 32);
            if ((hflags & 0x08) && neh <= 0) eh_flag_mismatch++;
            if (!(hflags & 0x08) && neh > 0) eh_flag_mismatch++;
            if (neh > 0) eh_bodies++;
            for (int e = 0; e < neh; e++) {
                clauses++;
                by_kind[eh[e].kind]++;
                if (eh[e].try_off + eh[e].try_len > body.code_size) eh_bad_range++;
                if (eh[e].handler_off + eh[e].handler_len > body.code_size) eh_bad_range++;
            }

            uint32_t bad = 0;
            if (wet_cil_verify_stack_eh(buf, len, &body, returns_value, callee_effect, &c, eh, neh,
                                        &bad)) {
                verified++;
            } else {
                failed++;
                if (!first_bad[0]) {
                    snprintf(first_bad, sizeof first_bad, "%s.%s rva=%u size=%u off=%u",
                             types[i].name, ms[k].name, ms[k].rva, body.code_size, bad);
                    first_bad_off = bad;
                }
            }
        }
    }

    printf("  bodies=%u verified=%u failed=%u (first failure: %s)\n", bodies, verified, failed,
           first_bad[0] ? first_bad : "none");
    printf("  eh_bodies=%u clauses=%u catch=%u filter=%u finally=%u fault=%u bad_ranges=%u\n",
           eh_bodies, clauses, by_kind[0], by_kind[1], by_kind[2], by_kind[3], eh_bad_range);
    (void)first_bad_off;
    (void)resolve_fail;

    ck(bodies > 20000, "more than 20,000 bodies were checked");
    ck(failed == 0, "every body verifies, handler entries seeded: stack never negative, merges agree, ends at 0");
    ck(clauses > 1500, "more than 1,500 exception clauses were parsed");
    ck(by_kind[0] > 0 && by_kind[2] > 0, "both catch and finally clauses occur");
    ck(eh_bad_range == 0, "every clause's try and handler range lies inside the body");
    ck(eh_flag_mismatch == 0,
       "the header's 'more sections' flag agrees with whether a clause table was found");

    /* a deliberately broken body must be REFUSED, or the verifier proves nothing */
    {
        /* ldstr "x"; ret   -- but the method returns void, so ret leaves a value behind */
        uint8_t fake[64];
        memset(fake, 0, sizeof fake);
        /* build a tiny body: header + instructions */
        uint8_t code[] = {0x16, 0x17, 0x58, 0x2A};   /* ldc.i4.0 ldc.i4.1 add ret */
        size_t n = sizeof code;
        fake[0] = (uint8_t)((n << 2) | 2);           /* tiny header */
        memcpy(fake + 1, code, n);
        wet_cil_body b;
        /* the body lives in our own buffer, so use the same rva-less path: fake a buffer
           whose byte 0 is the header and point the wings at it */
        b.ok = 1; b.fat = 0; b.code_size = (uint32_t)n; b.code_off = 1; b.maxstack = 8;
        uint32_t bad = 0;
        ck(!wet_cil_verify_stack(fake, sizeof fake, &b, 0, callee_effect, &c, &bad),
           "a body that returns a value from a void method is refused");

        uint8_t code2[] = {0x16, 0x2A};              /* ldc.i4.0 ret (void: drops nothing) */
        memcpy(fake, code2, sizeof code2);
        fake[0] = (uint8_t)((sizeof code2 << 2) | 2);
        memcpy(fake + 1, code2, sizeof code2);
        b.code_size = (uint32_t)sizeof code2;
        ck(!wet_cil_verify_stack(fake, sizeof fake, &b, 0, callee_effect, &c, &bad),
           "a body that leaves a value on the stack at ret is refused");

        uint8_t code3[] = {0x2A};                    /* ret, void: correct */
        fake[0] = (uint8_t)((sizeof code3 << 2) | 2);
        memcpy(fake + 1, code3, sizeof code3);
        b.code_size = (uint32_t)sizeof code3;
        ck(wet_cil_verify_stack(fake, sizeof fake, &b, 0, callee_effect, &c, &bad),
           "a minimal void body verifies");
    }

    free(types);
    free(buf);
    printf("=== wet_cil_stack: %d pass, %d fail ===\n", checks - fails, fails);
    return fails ? 1 : 0;
}
