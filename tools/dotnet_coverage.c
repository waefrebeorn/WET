/* dotnet_coverage.c -- what actually blocks executing this assembly, ranked.
 *
 * Check counts are not progress. This reports the real gap: of every method body in the
 * assembly, how many use only the opcodes the interpreter implements, and -- for the rest --
 * which opcodes block them, counted by how many bodies each one appears in. That turns
 * "the framework is incomplete" into an ordered work list measured on real code.
 */
#include "wet_cil.h"
#include "wet_netmeta.h"
#include "wet_ilvm.h"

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
 * as supported but missing in wet_ilvm.c would make this report flatter than reality. */
static int implemented(uint8_t prefix, uint8_t op) {
    if (prefix == 0xFE) {
        switch (op) {
        case 0x01: case 0x02: case 0x03: case 0x04: case 0x05:
        case 0x09: case 0x0C: case 0x0E:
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
    return 0;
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

    /* blockers[0x10000] would be 64k counters; the opcode space is 256 + 256 */
    static unsigned int blocker[2][256];
    unsigned int bodies = 0, runnable = 0, total_insns = 0;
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
            int clean = 1;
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
                off += (uint32_t)sz;
            }
            if (clean) runnable++;
            else {
                for (int r = 0; r < 2; r++)
                    for (int o = 0; o < 256; o++)
                        if (seen[r][o]) blocker[r][o]++;
            }
        }
    }

    printf("%s\n", path);
    printf("bodies=%u runnable_without_object_model=%u (%.2f%%) instructions=%u\n", bodies,
           runnable, bodies ? 100.0 * runnable / bodies : 0.0, total_insns);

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
    free(types);
    free(buf);
    return 0;
}
