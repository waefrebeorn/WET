/* probe_run.c -- run every probe named in a manifest and print its value.
 *
 * The manifest line format is "kind Type Method"; `kind` is documentation (own/bcl) and is
 * ignored here. Output is one line per probe:
 *
 *     Type.Method=<value>          the interpreter's answer
 *     Type.Method=ERR:<reason>     the interpreter refused, and why
 *
 * tools/probe_matrix.py compares this against what the CLR prints for the same methods, which
 * is the whole point: expected values are never written down by hand.
 */
#include "wet_ilvm_internal.h"
#include "wet_netmeta.h"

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
    const char *asm_path = (argc > 1) ? argv[1] : "build/objmodel.dll";
    const char *ref_path = (argc > 2) ? argv[2]
                                      : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
    const char *manifest = (argc > 3) ? argv[3] : "hosted/fixtures/probes.txt";

    size_t alen = 0, rlen = 0;
    uint8_t *abuf = slurp(asm_path, &alen);
    if (!abuf) { fprintf(stderr, "cannot read %s\n", asm_path); return 2; }
    uint8_t *rbuf = slurp(ref_path, &rlen);      /* optional: only for bcl probes */

    wet_netmeta m;
    if (!wet_netmeta_parse(abuf, alen, &m)) {
        fprintf(stderr, "not managed: %s\n", m.why);
        return 2;
    }
    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
    if (!ts) return 2;
    int nt = wet_netmeta_types(abuf, alen, ts, cap);

    wet_ilvm vm;
    memset(&vm, 0, sizeof vm);
    vm.buf = abuf;
    vm.len = alen;
    if (rbuf) wet_ilvm_add_image(&vm, rbuf, rlen);
    vm.budget = 4000000;

    FILE *mf = fopen(manifest, "r");
    if (!mf) { fprintf(stderr, "cannot read %s\n", manifest); return 2; }

    char line[256];
    int failures = 0;
    while (fgets(line, sizeof line, mf)) {
        char kind[32], type[128], name[128];
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "%31s %127s %127s", kind, type, name) != 3) continue;

        uint32_t row = 0;
        for (int i = 0; i < nt && !row; i++) {
            if (strcmp(ts[i].name, type)) continue;
            wet_netmeta_method ms[1024];
            int nm = wet_netmeta_methods(abuf, alen, &ts[i], ms, 1024);
            if (getenv("WET_TRACE"))
                fprintf(stderr, "[probe] %s span %u..%u nm=%d (%s)\n", type, ts[i].methods_first,
                        ts[i].methods_last, nm, name);
            for (int k = 0; k < nm; k++)
                if (!strcmp(ms[k].name, name)) { row = ms[k].row; break; }
        }
        if (!row) { printf("%s.%s=ERR:no such method in the fixture\n", type, name); failures++; continue; }

        wet_ilv rv;
        memset(&rv, 0, sizeof rv);
        vm.error = NULL;
        vm.depth = 0;
        vm.exc_escaped = 0;
        int r = wet_ilvm_call(&vm, row, NULL, 0, &rv);
        if (!r) {
            printf("%s.%s=ERR:%s\n", type, name, vm.error ? vm.error : "(no reason)");
            failures++;
        } else {
            printf("%s.%s=%lld\n", type, name, (long long)rv.i);
        }
    }
    fclose(mf);
    if (getenv("WET_TRACE")) {
        extern unsigned long g_net_parses, g_net_hits;
        fprintf(stderr, "[netmeta] parses=%lu cache_hits=%lu\n", g_net_parses, g_net_hits);
    }
    wet_ilvm_free(&vm);
    free(ts);
    free(abuf);
    free(rbuf);
    (void)argv;
    return failures ? 1 : 0;
}
