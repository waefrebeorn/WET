#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wet_netmeta.h"

static unsigned char *slurp(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)sz);
    if (!b || fread(b, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); return NULL; }
    fclose(f);
    *n = (size_t)sz;
    return b;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s <asm> <TypeName> [FieldName]\n", argv[0]); return 2; }
    size_t n = 0;
    unsigned char *buf = slurp(argv[1], &n);
    if (!buf) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    static wet_netmeta_type ts[8192];
    int nt = wet_netmeta_types(buf, n, ts, 8192);
    for (int i = 0; i < nt; i++) {
        char fq[512];
        if (ts[i].ns[0]) snprintf(fq, sizeof fq, "%s.%s", ts[i].ns, ts[i].name);
        else snprintf(fq, sizeof fq, "%s", ts[i].name);
        if (strcmp(fq, argv[2]) && strcmp(ts[i].name, argv[2])) continue;
        static wet_netmeta_field fs[512];
        int nf = wet_netmeta_fields(buf, n, &ts[i], fs, 512);
        printf("type %s fields=%d\n", fq, nf);
        for (int j = 0; j < nf; j++) {
            if (argc >= 4 && strcmp(fs[j].name, argv[3])) continue;
            unsigned char native = 0;
            uint32_t sc = 0;
            int found = 0;
            if (!wet_netmeta_field_marshal(buf, n, fs[j].row, &native, &sc, &found)) {
                printf("  %s row=%u MARSHAL READ FAILED\n", fs[j].name, fs[j].row);
                continue;
            }
            printf("  %s row=%u flags=0x%08X marshal=%s native=0x%02X size_const=%u\n",
                   fs[j].name, fs[j].row, fs[j].flags, found ? "yes" : "no", native, sc);
        }
        return 0;
    }
    fprintf(stderr, "type %s not found\n", argv[2]);
    return 1;
}
