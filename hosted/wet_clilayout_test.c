/* wet_clilayout_test.c -- managed sizes against the CLR, then a sweep of a real assembly.
 *
 * The fixture structs are all-blittable, so Marshal.SizeOf and the managed size agree and the
 * CLR prints the oracle for us. The sweep over mscorlib is a coverage number, not a pass/fail:
 * every refusal is counted with its reason, because "cannot lay this out" is information.
 */
#include "wet_clilayout.h"
#include "wet_netmeta.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks = 0, fails = 0;

static void ck(int cond, const char *what) {
    checks++;
    if (cond) {
        printf("  ok   %s\n", what);
    } else {
        printf("  FAIL %s\n", what);
        fails++;
    }
}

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
    const char *fx = (argc > 1) ? argv[1] : "build/objmodel.dll";
    const char *ref = (argc > 2) ? argv[2] : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";

    size_t len = 0;
    uint8_t *buf = slurp(fx, &len);
    printf("=== wet_clilayout: %s\n", fx);
    if (!buf) {
        printf("  FAIL the layout fixture is readable (run `make fixture`)\n");
        return 1;
    }

    wet_netmeta m;
    if (!wet_netmeta_parse(buf, len, &m)) {
        printf("  FAIL the layout fixture parses\n");
        return 1;
    }
    int cap = (int)m.nrows_typedef + 4;
    wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
    int nt = ts ? wet_netmeta_types(buf, len, ts, cap) : 0;

    /* sizes printed by the CLR via Marshal.SizeOf(Type) on the same fixture */
    static const struct { const char *name; int size; } want[] = {
        {"Pair", 8}, {"Big", 16}, {"Nested", 12}, {"WithRef", 16}, {"Floats", 16}, {"Colour", 4},
    };
    int matched = 0, asked = 0;
    for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        uint32_t row = 0;
        for (int k = 0; k < nt && !row; k++)
            if (!strcmp(ts[k].name, want[i].name)) row = ts[k].row;
        if (!row) { printf("  (skip) %s is not in the fixture\n", want[i].name); continue; }
        wet_layout L;
        memset(&L, 0, sizeof L);
        int ok = wet_layout_type(buf, len, row, &L);
        asked++;
        int good = ok && !L.refused && L.size == want[i].size;
        if (good) matched++;
        printf("  %-5s %-7s size=%-3d align=%-2d value=%d  (CLR: %d)%s\n",
               good ? "ok" : "WRONG", want[i].name, L.size, L.align, L.is_value, want[i].size,
               L.refused ? L.why : "");
    }
    ck(matched == asked && asked >= 6, "every fixture struct has the size the CLR gives it");

    /* value-type-ness: structs yes, classes no, and an enum is a value type with a 4-byte
     * underlying type */
    {
        int val_ok = 1, cls_ok = 1;
        for (int k = 0; k < nt; k++) {
            if (!strcmp(ts[k].name, "Pair") && !wet_layout_is_value_type(buf, len, ts[k].row)) val_ok = 0;
            if (!strcmp(ts[k].name, "Probes") && wet_layout_is_value_type(buf, len, ts[k].row)) cls_ok = 0;
        }
        ck(val_ok, "Pair is recognised as a value type");
        ck(cls_ok, "Probes is recognised as a reference type");
    }

    free(ts);
    free(buf);

    /* ---- sweep: how much of a real assembly's value types can be laid out? ---- */
    size_t rlen = 0;
    uint8_t *rbuf = slurp(ref, &rlen);
    if (!rbuf) {
        printf("  (skip) no reference assembly at %s\n", ref);
    } else {
        wet_netmeta rm;
        if (wet_netmeta_parse(rbuf, rlen, &rm)) {
            int rcap = (int)rm.nrows_typedef + 4;
            wet_netmeta_type *rts = (wet_netmeta_type *)calloc((size_t)rcap, sizeof *rts);
            int rnt = rts ? wet_netmeta_types(rbuf, rlen, rts, rcap) : 0;
            int values = 0, laid = 0, refused = 0, differs = 0;
            struct { char why[96]; int n; } hist[8];
            int nh = 0;
            for (int i = 0; i < rnt; i++) {
                if (!wet_layout_is_value_type(rbuf, rlen, rts[i].row)) continue;
                values++;
                wet_layout L;
                memset(&L, 0, sizeof L);
                wet_layout_type(rbuf, rlen, rts[i].row, &L);
                if (L.refused) {
                    refused++;
                    int hit = -1;
                    for (int h = 0; h < nh; h++) if (!strcmp(hist[h].why, L.why)) hit = h;
                    if (hit < 0 && nh < 8) { hit = nh++; snprintf(hist[hit].why, sizeof hist[0].why, "%s", L.why); hist[hit].n = 0; }
                    if (hit >= 0) hist[hit].n++;
                } else {
                    laid++;
                    if (L.marshal_differs) differs++;
                }
            }
            printf("  swept %s: %d value types, %d laid out (%d with bool/char, so Marshal.SizeOf\n"
                   "   would answer a different question), %d refused\n",
                   ref, values, laid, differs, refused);
            for (int h = 0; h < nh; h++)
                printf("   refused %4d: %s\n", hist[h].n, hist[h].why);
            ck(values > 100, "the reference assembly has value types to sweep");
            ck(laid > refused, "more value types can be laid out than not");
            free(rts);
        }
        free(rbuf);
    }

    printf("=== wet_clilayout: %d pass, %d fail ===\n", checks - fails, fails);
    return fails ? 1 : 0;
}
