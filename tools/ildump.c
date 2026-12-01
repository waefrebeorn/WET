/* ildump: print the CIL of one method of an assembly, using WET's own decoder.
 * usage: ildump <assembly> <TypeName> <MethodName>
 * Read-only; it exists to make a disagreement name its instructions instead of its symptom. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wet_netmeta.h"
#include "wet_cil.h"

static int show(const wet_cil_ins *ins, void *ud) {
    (void)ud;
    if (ins->kind == WET_CIL_TOKEN)
        printf("  il_%04X  %-14s token=0x%08X\n", ins->offset, wet_cil_opname(ins), ins->token);
    else if (ins->kind == WET_CIL_SHORTBR || ins->kind == WET_CIL_BR)
        printf("  il_%04X  %-14s -> il_%04X\n", ins->offset, wet_cil_opname(ins), ins->target);
    else if (ins->kind == WET_CIL_NONE)
        printf("  il_%04X  %s\n", ins->offset, wet_cil_opname(ins));
    else
        printf("  il_%04X  %-14s %lld\n", ins->offset, wet_cil_opname(ins),
               (long long)ins->imm);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: %s <assembly> <Type> <Method>\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "short read\n"); return 2; }
    fclose(f);

    wet_netmeta_type types[256];
    int nt = wet_netmeta_types(buf, (size_t)n, types, 256);
    if (nt < 0) { fprintf(stderr, "metadata parse failed\n"); return 1; }
    for (int i = 0; i < nt; i++) {
        char name[WET_NET_NAME_MAX];
        snprintf(name, sizeof name, "%s", types[i].name);
        const char *dot = strrchr(name, '.');
        const char *shortname = dot ? dot + 1 : name;
        if (strcmp(name, argv[2]) && strcmp(shortname, argv[2])) continue;
        wet_netmeta_method ms[256];
        int nm = wet_netmeta_methods(buf, (size_t)n, &types[i], ms, 256);
        for (int k = 0; k < nm; k++) {
            if (strcmp(ms[k].name, argv[3])) continue;
            printf("%s::%s  row=%u rva=0x%X flags=0x%X\n", name, ms[k].name, ms[k].row,
                   ms[k].rva, ms[k].flags);
            wet_cil_body body;
            if (!wet_cil_body_info(buf, (size_t)n, ms[k].rva, &body)) {
                fprintf(stderr, "no body (abstract or extern)\n");
                return 1;
            }
            wet_cil_walk(buf, (size_t)n, &body, show, NULL);
            return 0;
        }
    }
    fprintf(stderr, "no method %s::%s\n", argv[2], argv[3]);
    return 1;
}
