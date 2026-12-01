/* res_probe: prints what the .resources reader sees inside an assembly, step by step. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "wet_netmeta.h"

static uint8_t *slurp(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)sz);
    if (!b) { fclose(f); return NULL; }
    size_t got = fread(b, 1, (size_t)sz, f);
    fclose(f);
    *n = got;
    return b;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: res_probe <assembly> <key>\n"); return 2; }
    size_t n = 0;
    uint8_t *b = slurp(argv[1], &n);
    if (!b) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    uint32_t rva = 0, size = 0;
    int has = wet_netmeta_resources(b, n, &rva, &size);
    printf("resources: has=%d rva=0x%X size=%u\n", has, rva, size);

    char out[4096];
    int r = wet_netmeta_resource_string(b, n, argv[2], out, sizeof out);
    printf("lookup '%s': r=%d%s%s\n", argv[2], r, r == 1 ? " value=" : "", r == 1 ? out : "");

    /* a few known keys, to separate "the key is not there" from "the stream is unreadable" */
    const char *keys[] = { "Arg_ParamName_Name", "Arg_ArgumentException", "Arg_OutOfRange_NeedNonNegNum",
                           "InvalidOperation_EmptyStack", "Arg_ResourceFileUnsupportedVersion" };
    for (int i = 0; i < 5; i++) {
        int rr = wet_netmeta_resource_string(b, n, keys[i], out, sizeof out);
        printf("  %-40s r=%d %s\n", keys[i], rr, rr == 1 ? out : "");
    }
    free(b);
    return 0;
}
