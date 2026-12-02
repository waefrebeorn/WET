#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wet_netmeta.h"
static uint8_t *slurp(const char *p, size_t *len) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n); if (fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
    fclose(f); *len = (size_t)n; return b;
}
int main(int argc, char **argv) {
    size_t len = 0; uint8_t *b = slurp(argv[1], &len);
    if (!b) { fprintf(stderr, "cannot read\n"); return 2; }
    wet_netmeta m; if (!wet_netmeta_parse(b, len, &m)) { fprintf(stderr, "not managed: %s\n", m.why); return 2; }
    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *ts = calloc((size_t)cap, sizeof *ts);
    int nt = wet_netmeta_types(b, len, ts, cap);
    for (int i = 0; i < nt; i++) {
        printf("type row %d '%s' methods %u..%u\n", i + 1, ts[i].name,
               (unsigned)ts[i].methods_first, (unsigned)ts[i].methods_last);
        wet_netmeta_method ms[256];
        int nm = wet_netmeta_methods(b, len, &ts[i], ms, 256);
        for (int k = 0; k < nm; k++)
            printf("   row=%u name='%s' rva=0x%08X nparams(blob)=?\n", (unsigned)ms[k].row, ms[k].name,
                   (unsigned)ms[k].rva);
    }
    return 0;
}
