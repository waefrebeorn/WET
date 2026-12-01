/* runmain.c -- run an assembly's entry point under the interpreter.
 *
 * The strongest parity test this repo has: a real program is compiled by csc, then run twice
 * -- once by the CLR, once here -- and the two stdouts compared byte for byte (make
 * program-check). Nothing about the expected output is written down by hand, which is what
 * makes it a measurement rather than an assertion.
 *
 * Usage: runmain <assembly.exe> [Program] [Main]
 */
#include "wet_ilvm.h"
#include "wet_netmeta.h"
#include "wet_sig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n <= 0) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *b = (uint8_t *)malloc((size_t)n);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}

int main(int argc, char **argv) {
    const char *asm_path = (argc > 1) ? argv[1] : "build/app.exe";
    const char *want_type = (argc > 2) ? argv[2] : "Program";
    const char *want_name = (argc > 3) ? argv[3] : "Main";
    /* mscorlib as a SECOND image: without it every `call` into the framework is an external
     * method with no body, which is the honest boundary for a one-image interpreter and a
     * useless one for a program that uses StringBuilder. */
    const char *ref_path = (argc > 4) ? argv[4]
                                      : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";

    size_t alen = 0;
    uint8_t *abuf = slurp(asm_path, &alen);
    if (!abuf) { fprintf(stderr, "cannot read %s\n", asm_path); return 2; }

    wet_netmeta m;
    if (!wet_netmeta_parse(abuf, alen, &m)) {
        fprintf(stderr, "not managed: %s\n", m.why);
        return 2;
    }
    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
    if (!ts) return 2;
    int nt = wet_netmeta_types(abuf, alen, ts, cap);

    uint32_t row = 0;
    for (int i = 0; i < nt && !row; i++) {
        if (strcmp(ts[i].name, want_type)) continue;
        wet_netmeta_method ms[256];
        int nm = wet_netmeta_methods(abuf, alen, &ts[i], ms, 256);
        for (int k = 0; k < nm; k++) {
            if (strcmp(ms[k].name, want_name)) continue;
            const uint8_t *blob = NULL;
            size_t blen = 0;
            wet_sig_method sm;
            memset(&sm, 0, sizeof sm);
            if (!wet_netmeta_blob(abuf, alen, ms[k].sig_idx, &blob, &blen)) continue;
            if (!wet_sig_parse_method(blob, blen, &sm)) continue;
            if (sm.nparams) continue;               /* an entry point takes none here */
            row = ms[k].row;
            break;
        }
    }
    free(ts);
    if (!row) {
        fprintf(stderr, "no %s.%s() in %s\n", want_type, want_name, asm_path);
        free(abuf);
        return 2;
    }

    size_t rlen = 0;
    uint8_t *rbuf = slurp(ref_path, &rlen);

    wet_ilvm vm;
    memset(&vm, 0, sizeof vm);
    vm.buf = abuf;
    vm.len = alen;
    if (rbuf) wet_ilvm_add_image(&vm, rbuf, rlen);
    /* A program, not a probe: the guard is generous. WET_BUDGET lowers it, which is how a hang
     * gets a location instead of a timeout. */
    vm.budget = 400000000;
    if (getenv("WET_BUDGET")) vm.budget = atoi(getenv("WET_BUDGET"));
    wet_ilv rv;
    memset(&rv, 0, sizeof rv);
    if (!wet_ilvm_call(&vm, row, NULL, 0, &rv)) {
        fprintf(stderr, "REFUSED: %s\n", vm.error ? vm.error : "(no reason)");
        wet_ilvm_free(&vm);
        free(abuf);
        free(rbuf);
        return 1;
    }
    wet_ilvm_free(&vm);
    free(abuf);
    free(rbuf);
    return 0;
}
