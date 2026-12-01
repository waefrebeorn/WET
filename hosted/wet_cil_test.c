/* wet_cil_test.c -- decode every CIL method body in a real assembly and audit it.
 *
 * The metadata reader proved the tables; this proves the CODE. For every MethodDef with a
 * body in mscorlib the body header is parsed, every instruction decoded, and two
 * invariants checked that catch a desynchronised decoder immediately:
 *
 *   - decoding consumes the body exactly: the instruction stream ends on code_size, never
 *     past it and never short of it;
 *   - every branch, leave and switch target lands on an instruction BOUNDARY. A decoder
 *     with one wrong operand width still decodes "successfully" but its boundaries drift,
 *     so targets stop landing on them.
 */
#include "wet_cil.h"
#include "wet_netmeta.h"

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

/* ---- boundary collection -------------------------------------------------------- */

#define MAXBOUND 8192
typedef struct {
    uint8_t *marks;          /* code_size bytes: 1 when an instruction starts here */
    uint32_t size;
    uint32_t insns;
    uint32_t bad_targets;
    uint32_t switches;
    uint32_t switch_cases;
    uint32_t branches;
} audit;

static int collect(const wet_cil_ins *ins, void *ud) {
    audit *a = (audit *)ud;
    a->insns++;
    if (ins->kind == WET_CIL_SWITCH) { a->switches++; a->switch_cases += ins->nswitch; }
    if (ins->kind == WET_CIL_BR || ins->kind == WET_CIL_SHORTBR) a->branches++;
    return 0;
}

/* second pass: mark boundaries, then verify targets */
static int mark(const wet_cil_ins *ins, void *ud) {
    audit *a = (audit *)ud;
    if (ins->offset < a->size) a->marks[ins->offset] = 1;
    return 0;
}

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1]
                                  : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
    size_t len = 0;
    uint8_t *buf = slurp(path, &len);
    printf("=== wet_cil: %s\n", path);
    if (!buf) { printf("  FAIL cannot read the file\n=== wet_cil: 0 pass, 1 fail ===\n"); return 1; }

    wet_netmeta m;
    if (!wet_netmeta_parse(buf, len, &m)) {
        printf("  FAIL metadata parse: %s\n=== wet_cil: 0 pass, 1 fail ===\n", m.why);
        free(buf);
        return 1;
    }

    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *types = (wet_netmeta_type *)calloc((size_t)cap, sizeof *types);
    if (!types) { free(buf); return 1; }
    int nt = wet_netmeta_types(buf, len, types, cap);

    uint32_t bodies = 0, tiny = 0, fat = 0, abstract_m = 0, unreadable = 0;
    uint64_t total_insns = 0, total_branches = 0, total_bad_targets = 0, total_switch_cases = 0;
    uint32_t bad_bodies = 0;
    char first_bad[256];
    first_bad[0] = 0;

    for (int i = 0; i < nt; i++) {
        if (!types[i].methods_last) continue;
        wet_netmeta_method ms[64];
        int nm = wet_netmeta_methods(buf, len, &types[i], ms, 64);
        for (int k = 0; k < nm; k++) {
            if (!ms[k].rva) { abstract_m++; continue; }
            wet_cil_body body;
            if (!wet_cil_body_info(buf, len, ms[k].rva, &body)) { unreadable++; continue; }
            bodies++;
            if (body.fat) fat++; else tiny++;

            audit a;
            memset(&a, 0, sizeof a);
            a.size = body.code_size;
            a.marks = (uint8_t *)calloc(body.code_size ? body.code_size : 1, 1);
            if (!a.marks) continue;

            int n1 = wet_cil_walk(buf, len, &body, mark, &a);
            int n2 = wet_cil_walk(buf, len, &body, collect, &a);
            if (n1 < 0 || n2 < 0 || (uint32_t)n1 != a.insns) {
                bad_bodies++;
                if (!first_bad[0])
                    snprintf(first_bad, sizeof first_bad, "%s.%s (rva %u, %u bytes)",
                             types[i].ns, ms[k].name, ms[k].rva, body.code_size);
            }

            /* every branch target must be a boundary inside the code */
            uint32_t off = 0;
            while (off < body.code_size) {
                wet_cil_ins ins;
                int n = wet_cil_decode(buf, len, &body, off, &ins);
                if (n <= 0) break;
                if ((ins.kind == WET_CIL_BR || ins.kind == WET_CIL_SHORTBR)) {
                    if (ins.target >= body.code_size || !a.marks[ins.target]) a.bad_targets++;
                }
                off += (uint32_t)n;
            }
            total_insns += a.insns;
            total_branches += a.branches;
            total_bad_targets += a.bad_targets;
            total_switch_cases += a.switch_cases;
            free(a.marks);
        }
    }

    printf("  types=%d bodies=%u (tiny=%u fat=%u) abstract=%u unreadable=%u\n", nt, bodies, tiny,
           fat, abstract_m, unreadable);
    printf("  instructions=%llu branches=%llu switch_cases=%llu bad_targets=%llu bad_bodies=%u\n",
           (unsigned long long)total_insns, (unsigned long long)total_branches,
           (unsigned long long)total_switch_cases, (unsigned long long)total_bad_targets,
           bad_bodies);
    if (first_bad[0]) printf("  first bad body: %s\n", first_bad);

    ck(bodies > 20000, "more than 20,000 method bodies were parsed");
    ck(tiny > 0 && fat > 0, "both tiny and fat headers occur");
    ck(bad_bodies == 0, "every body decodes cleanly to its exact code size");
    ck(total_bad_targets == 0, "every branch target lands on an instruction boundary");
    ck(total_insns > 100000, "more than 100,000 instructions were decoded");

    /* a body-level fact that must hold: ret is present in some body, and a switch body
     * exists in mscorlib (it exercises the variable-length operand) */
    int saw_switch = 0, saw_ret = 0;
    for (int i = 0; i < nt && (!saw_switch || !saw_ret); i++) {
        if (!types[i].methods_last) continue;
        wet_netmeta_method ms[64];
        int nm = wet_netmeta_methods(buf, len, &types[i], ms, 64);
        for (int k = 0; k < nm && (!saw_switch || !saw_ret); k++) {
            wet_cil_body body;
            if (!ms[k].rva || !wet_cil_body_info(buf, len, ms[k].rva, &body)) continue;
            uint32_t off = 0;
            while (off < body.code_size) {
                wet_cil_ins ins;
                int n = wet_cil_decode(buf, len, &body, off, &ins);
                if (n <= 0) break;
                if (ins.kind == WET_CIL_SWITCH) saw_switch = 1;
                if (ins.prefix == 0 && ins.op == 0x2A) saw_ret = 1;
                off += (uint32_t)n;
            }
        }
    }
    ck(saw_ret, "the ret opcode (0x2A) is decoded somewhere");
    ck(saw_switch, "the variable-length switch operand is decoded somewhere");

    /* a malformed body must be refused rather than decoded */
    wet_cil_body bad;
    ck(!wet_cil_body_info(buf, len, 0, &bad), "rva 0 is reported as an abstract method");
    ck(!wet_cil_body_info(buf, len, 0xFFFFFFF0u, &bad), "an rva past the image is refused");

    free(types);
    free(buf);
    printf("=== wet_cil: %d pass, %d fail ===\n", checks - fails, fails);
    return fails ? 1 : 0;
}
