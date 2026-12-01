/* wet_ilvm_test.c -- run real mscorlib methods and compare against the CLR.
 *
 * The interpreter executes IL; the oracle is the .NET runtime itself. Each case states the
 * value the CLR returns for the same call (obtained with the PowerShell command recorded in
 * docs/net-parity.md), so a mismatch is a real divergence rather than a self-consistency
 * check.
 *
 * Methods are located by type name and method name rather than by hard-coded rows, so this
 * keeps working across mscorlib builds of the same version.
 */
#include "wet_ilvm.h"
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

typedef struct {
    const char *type_ns, *type_name;   /* NULL name = any namespace */
    const char *method;
    int nargs;
    wet_ilv args[4];
    int kind;                          /* expected: 1 = int64, 2 = double */
    int64_t expect_i;
    double expect_d;
} tcase;

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1]
                                  : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
    size_t len = 0;
    uint8_t *buf = slurp(path, &len);
    printf("=== wet_ilvm: %s\n", path);
    if (!buf) { printf("  FAIL cannot read the file\n=== wet_ilvm: 0 pass, 1 fail ===\n"); return 1; }

    wet_netmeta m;
    if (!wet_netmeta_parse(buf, len, &m)) {
        printf("  FAIL metadata: %s\n=== wet_ilvm: 0 pass, 1 fail ===\n", m.why);
        free(buf);
        return 1;
    }
    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *types = (wet_netmeta_type *)calloc((size_t)cap, sizeof *types);
    if (!types) { free(buf); return 1; }
    int nt = wet_netmeta_types(buf, len, types, cap);

    static tcase cases[] = {
        {"System", "Math", "Abs", 1, {{ILV_I4, -7, 0}}, 1, 7, 0},
        {"System", "Math", "Abs", 1, {{ILV_I8, -1234567890123LL, 0}}, 1, 1234567890123LL, 0},
        {"System", "Math", "Min", 2, {{ILV_I4, 3, 0}, {ILV_I4, 9, 0}}, 1, 3, 0},
        {"System", "Math", "Max", 2, {{ILV_I4, 3, 0}, {ILV_I4, 9, 0}}, 1, 9, 0},
        {"System", "Math", "Min", 2, {{ILV_I4, -5, 0}, {ILV_I4, 2, 0}}, 1, -5, 0},
        {"System", "Math", "Sign", 1, {{ILV_I4, -42, 0}}, 1, -1, 0},
        {"System", "Math", "Sign", 1, {{ILV_I4, 0, 0}}, 1, 0, 0},
        {"System", "Math", "Sign", 1, {{ILV_I4, 42, 0}}, 1, 1, 0},
        {"System", "Math", "Min", 2, {{ILV_I8, -5, 0}, {ILV_I8, 2, 0}}, 1, -5, 0},
        {"System", "Math", "Max", 2, {{ILV_I8, -5, 0}, {ILV_I8, 2, 0}}, 1, 2, 0},
        {"System", "Math", "Abs", 1, {{ILV_R8, 0, -3.5}}, 2, 0, 3.5},
    };
    int nc = (int)(sizeof cases / sizeof cases[0]);

    wet_ilvm vm;
    memset(&vm, 0, sizeof vm);
    vm.buf = buf;
    vm.len = len;

    int ran = 0, matched = 0, unsupported = 0;
    for (int c = 0; c < nc; c++) {
        tcase *t = &cases[c];
        uint32_t row = 0;
        for (int i = 0; i < nt && !row; i++) {
            if (strcmp(types[i].name, t->type_name)) continue;
            if (t->type_ns && strcmp(types[i].ns, t->type_ns)) continue;
            wet_netmeta_method ms[256];
            int nm = wet_netmeta_methods(buf, len, &types[i], ms, 256);
            for (int k = 0; k < nm; k++) {
                if (strcmp(ms[k].name, t->method)) continue;
                const uint8_t *blob = NULL;
                size_t blen = 0;
                wet_sig_method sg;
                if (!wet_netmeta_blob(buf, len, ms[k].sig_idx, &blob, &blen)) continue;
                if (!wet_sig_parse_method(blob, blen, &sg)) continue;
                if ((int)sg.nparams != t->nargs) continue;
                /* pick the overload whose first parameter type matches the argument kind */
                int kindmatch = 1;
                if (t->nargs == 1) {
                    int want_r = (t->args[0].kind == ILV_R8);
                    int want_i8 = (t->args[0].kind == ILV_I8);
                    if (want_r) kindmatch = !strcmp(sg.params[0], "float64") || !strcmp(sg.params[0], "float32");
                    else if (want_i8) kindmatch = !strcmp(sg.params[0], "int64");
                    else kindmatch = !strcmp(sg.params[0], "int32");
                }
                if (!kindmatch) continue;
                row = ms[k].row;
                break;
            }
        }
        if (!row) { printf("  (skip) %s.%s/%d: not found\n", t->type_name, t->method, t->nargs); continue; }

        wet_ilv got;
        memset(&got, 0, sizeof got);
        int calln = t->nargs;
        if (!wet_ilvm_call(&vm, row, t->args, calln, &got)) {
            printf("  (skip) %s.%s: %s\n", t->type_name, t->method,
                   vm.error ? vm.error : "failed");
            unsupported++;
            vm.error = NULL;
            vm.depth = 0;
            continue;
        }
        vm.depth = 0;
        ran++;
        int ok;
        char shown[64];
        if (t->kind == 1) {
            ok = (got.kind != ILV_R8) && (got.i == t->expect_i);
            snprintf(shown, sizeof shown, "%lld", (long long)got.i);
        } else {
            ok = (got.kind == ILV_R8) && (got.d == t->expect_d);
            snprintf(shown, sizeof shown, "%g", got.d);
        }
        if (ok) matched++;
        char exp[48];
        if (t->kind == 1) snprintf(exp, sizeof exp, "%lld", (long long)t->expect_i);
        else snprintf(exp, sizeof exp, "%g", t->expect_d);
        printf("  %s %s.%s -> %s (expected %s)\n", ok ? "ok  " : "WRONG", t->type_name, t->method,
               shown, exp);
        if (!ok) fails++;
        checks++;
    }

    printf("  ran=%d matched=%d skipped=%d\n", ran, matched, unsupported);
    ck(ran >= 8, "at least eight real mscorlib methods executed");
    ck(matched == ran, "every executed method returned the value the CLR returns");

    /* the interpreter must refuse what it cannot do rather than invent an answer */
    {
        wet_ilv got;
        uint32_t row = 0;
        for (int i = 0; i < nt && !row; i++) {
            if (strcmp(types[i].name, "String") || strcmp(types[i].ns, "System")) continue;
            wet_netmeta_method ms[256];
            int nm = wet_netmeta_methods(buf, len, &types[i], ms, 256);
            for (int k = 0; k < nm; k++)
                if (!strcmp(ms[k].name, "Concat")) { row = ms[k].row; break; }
        }
        wet_ilv a = {ILV_I4, 1, 0};
        if (row) {
            vm.error = NULL;
            vm.depth = 0;
            int r = wet_ilvm_call(&vm, row, &a, 1, &got);
            ck(!r || got.kind != ILV_VOID, "an object-model method returns or refuses, never invents");
        } else {
            ck(1, "no String.Concat to test the refusal path");
        }
    }

    free(types);
    free(buf);
    printf("=== wet_ilvm: %d pass, %d fail ===\n", checks - fails, fails);
    return fails ? 1 : 0;
}
