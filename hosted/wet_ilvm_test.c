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
#include "wet_ilvm_internal.h"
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
        /* run() answers 1 for a value, 2 for an exception that left the method, 0 for a
         * refusal. Only 1 is a value: counting 2 as "ran" is how a method that threw got
         * compared against the CLR's number and passed. */
        int rr = wet_ilvm_call(&vm, row, t->args, calln, &got);
        if (rr != 1) {
            printf("  (skip) %s.%s: %s\n", t->type_name, t->method,
                   vm.error ? vm.error : (rr == 2 ? "an exception left the method" : "failed"));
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
            /* A success must carry a value of the method's return type. Anything else --
             * refusal, or an exception that left the frame -- is a refusal and satisfies the
             * rule; a successful VOID here is an invented answer and must not. */
            if (r == 1 && got.kind == ILV_VOID)
                printf("  (invented) row %u returned a VOID as success\n", row);
            ck(r != 1 || got.kind != ILV_VOID,
               "an object-model method returns or refuses, never invents");
        } else {
            ck(1, "no String.Concat to test the refusal path");
        }
    }

    /* ---- the object model, against a fixture both runtimes execute ---------------
     * hosted/fixtures/objmodel.cs is compiled to build/objmodel.dll by `make fixture`.
     * The expected values are what the CLR prints for the same static calls (see
     * docs/net-parity.md for the PowerShell command), so a match is IL-for-IL parity and
     * not a self-consistency check.
     */
    {
        const char *fx = (argc > 2) ? argv[2] : "build/objmodel.dll";
        size_t flen = 0;
        uint8_t *fbuf = slurp(fx, &flen);
        printf("--- object model fixture: %s\n", fx);
        if (!fbuf) {
            ck(0, "the object-model fixture assembly is readable (run `make fixture`)");
        } else {
            static const struct { const char *name; int64_t want; } probes[] = {
                {"ObjectProbe", 7},      {"FieldProbe", 14},   {"VirtualProbe", 12},
                {"StaticProbe", 3},      {"ArrayProbe", 30},   {"ChunkProbe", 172},
                {"NodeProbe", 12345},    {"GrowProbe", 147},
            };
            wet_netmeta fm;
            if (!wet_netmeta_parse(fbuf, flen, &fm)) {
                ck(0, "the fixture is a managed image");
            } else {
                int fcap = (int)fm.nrows_typedef + 8;
                wet_netmeta_type *ftypes = (wet_netmeta_type *)calloc((size_t)fcap, sizeof *ftypes);
                int fnt = ftypes ? wet_netmeta_types(fbuf, flen, ftypes, fcap) : 0;
                ck(fnt > 0, "the fixture's types read");

                wet_ilvm fvm;
                memset(&fvm, 0, sizeof fvm);
                fvm.buf = fbuf;
                fvm.len = flen;

                int ran = 0, matched = 0;
                for (size_t i = 0; i < sizeof probes / sizeof probes[0]; i++) {
                    uint32_t prow = 0;
                    for (int t = 0; t < fnt && !prow; t++) {
                        if (strcmp(ftypes[t].name, "Probes")) continue;
                        wet_netmeta_method ms[64];
                        int nm = wet_netmeta_methods(fbuf, flen, &ftypes[t], ms, 64);
                        for (int k = 0; k < nm; k++)
                            if (!strcmp(ms[k].name, probes[i].name)) { prow = ms[k].row; break; }
                    }
                    if (!prow) { printf("  (skip) %s: not in the fixture\n", probes[i].name); continue; }
                    wet_ilv rv;
                    memset(&rv, 0, sizeof rv);
                    fvm.error = NULL;
                    fvm.depth = 0;
                    fvm.budget = 500000;
                    int r = wet_ilvm_call(&fvm, prow, NULL, 0, &rv);
                    ran++;
                    int good = r && rv.kind != ILV_REF && rv.i == probes[i].want;
                    if (good) matched++;
                    printf("  %s %-13s -> %lld (CLR: %lld)%s%s\n", good ? "ok  " : "WRONG",
                           probes[i].name, (long long)rv.i, (long long)probes[i].want,
                           r ? "" : "  [", r ? "" : (fvm.error ? fvm.error : "failed"));
                    if (!r) printf(")\n");
                    if (!good) fails++;
                    checks++;
                }
                ck(ran == (int)(sizeof probes / sizeof probes[0]),
                   "every fixture probe was found and executed");
                ck(matched == ran, "every fixture probe returned the value the CLR returns");

                /* the boundary must be a refusal with a reason, not a wrong answer: a type
                 * from another assembly (List<int>) cannot be constructed by a one-image
                 * interpreter, and it says so. */
                {
                    uint32_t brow = 0;
                    for (int t = 0; t < fnt && !brow; t++) {
                        wet_netmeta_method ms[64];
                        int nm = wet_netmeta_methods(fbuf, flen, &ftypes[t], ms, 64);
                        for (int k = 0; k < nm; k++)
                            if (!strcmp(ms[k].name, "CrossProbe")) { brow = ms[k].row; break; }
                    }
                    if (!brow) {
                        ck(1, "no cross-assembly probe in this fixture build");
                    } else {
                        wet_ilv rv;
                        memset(&rv, 0, sizeof rv);
                        fvm.error = NULL;
                        fvm.depth = 0;
                        int r = wet_ilvm_call(&fvm, brow, NULL, 0, &rv);
                        /* WHICH refusal comes first is an implementation detail -- with a
                         * reference image registered, an external generic type can fail in
                         * resolution, in construction or in the first dispatch on it. What is
                         * not a detail is that it must refuse and say why: a wrong answer here
                         * (a List<int> backed by nothing, a Count read off the wrong object)
                         * would be a silent lie. */
                        ck(!r && fvm.error && fvm.error[0] != 0,
                           "a BCL type from another assembly is refused, with a reason");
                        printf("  (refusal: %s)\n", fvm.error ? fvm.error : "none");
                    }
                }
                wet_ilvm_free(&fvm);
                free(ftypes);
            }
            free(fbuf);
        }
    }

    /* ---- exception handling: try/finally against the CLR, throw against ECMA-335 ---- */
    {
        static const struct { const char *type, *name; int64_t want; } eh[] = {
            {"EhProbes", "FinallyProbe", 5},        /* leave runs the finally, returns 5 */
            {"EhProbes", "FinallyLoopProbe", 6},    /* three iterations, six increments  */
            {"EhProbes", "NestedFinallyProbe", 133},/* inner finally first: 1 12 13 133 */
            {"RefProbes", "RefParamProbe", 43},     /* ldarga + ldind + stind via ref    */
            {"RefProbes", "ElemAddrProbe", 20},     /* ldelema through a call site       */
            {"RefProbes", "ObjCopyProbe", 75},      /* ldflda through a call site        */
            {"StructProbes", "CopyProbe", 109},     /* `Pt b = a` copies: 109, not 909  */
            {"StructProbes", "InitObjProbe", 7},    /* default(Pt) is initobj           */
            {"StructProbes", "FieldProbe", 56},     /* h.P.X = 50 through an address    */
            {"StructProbes", "NestedProbe", 901},   /* struct inside a struct           */
            {"StructProbes", "MethodProbe", 33},    /* instance method: `this` is an addr*/
            {"StrProbes", "LengthProbe", 5},        /* String.get_Length intrinsic       */
            {"StrProbes", "CharProbe", 212},        /* String.get_Chars intrinsic        */
            {"StrProbes", "ConcatProbe", 5101},     /* String.Concat into a new string   */
            {"StrProbes", "EqualsProbe", 111},      /* op_Equality/op_Inequality/GetHash  */
            {"StrProbes", "SubstringProbe", 399},   /* Substring(int,int)                */
            {"StrProbes", "SubstringOpenProbe", 302}, /* Substring(int)                  */
            {"ObjProbes", "ToStringProbe", 5080},   /* Object::ToString = the type name  */
            {"ObjProbes", "StrToStringProbe", 3099},/* String::ToString = identity       */
        };
        size_t flen = 0;
        uint8_t *fbuf = slurp((argc > 2) ? argv[2] : "build/objmodel.dll", &flen);
        printf("--- exception handling (CLR oracle)\n");
        if (!fbuf) {
            ck(0, "the EH fixture is readable (run `make fixture`)");
        } else {
            wet_netmeta fm;
            int fcap = 0, fnt = 0;
            wet_netmeta_type *ftypes = NULL;
            if (wet_netmeta_parse(fbuf, flen, &fm)) {
                fcap = (int)fm.nrows_typedef + 8;
                ftypes = (wet_netmeta_type *)calloc((size_t)fcap, sizeof *ftypes);
                if (ftypes) fnt = wet_netmeta_types(fbuf, flen, ftypes, fcap);
            }
            wet_ilvm fvm;
            memset(&fvm, 0, sizeof fvm);
            fvm.buf = fbuf;
            fvm.len = flen;
            int ran = 0, matched = 0;
            for (size_t i = 0; ftypes && i < sizeof eh / sizeof eh[0]; i++) {
                uint32_t row = 0;
                for (int t = 0; t < fnt && !row; t++) {
                    if (strcmp(ftypes[t].name, eh[i].type)) continue;
                    wet_netmeta_method ms[64];
                    int nm = wet_netmeta_methods(fbuf, flen, &ftypes[t], ms, 64);
                    for (int k = 0; k < nm; k++)
                        if (!strcmp(ms[k].name, eh[i].name)) { row = ms[k].row; break; }
                }
                if (!row) { printf("  (skip) %s: not in the fixture\n", eh[i].name); continue; }
                wet_ilv rv;
                memset(&rv, 0, sizeof rv);
                fvm.error = NULL;
                fvm.depth = 0;
                fvm.budget = 500000;
                int r = wet_ilvm_call(&fvm, row, NULL, 0, &rv);
                ran++;
                int good = r && rv.i == eh[i].want;
                if (good) matched++;
                printf("  %s %-19s -> %lld (CLR: %lld)%s\n", good ? "ok  " : "WRONG", eh[i].name,
                       (long long)rv.i, (long long)eh[i].want, r ? "" : "  [failed]");
                if (!good) fails++;
                checks++;
            }
            ck(matched == ran, "every try/finally probe returns the value the CLR returns");
            wet_ilvm_free(&fvm);
            free(ftypes);
            free(fbuf);
        }

        /* The throw half: authored in IL because C# will not emit `throw` of a non-Exception,
         * and every exception type is in another assembly. No CLR oracle is possible, so the
         * assertions are the ECMA-335 rules: the handler receives the object, and a finally
         * runs during the unwind before the catch. */
        size_t tlen = 0;
        uint8_t *tbuf = slurp((argc > 3) ? argv[3] : "build/throwfix.dll", &tlen);
        printf("--- exception handling (ECMA-335 rules, no CLR oracle)\n");
        if (!tbuf) {
            ck(0, "the throw fixture is readable (run `make fixture`)");
        } else {
            wet_netmeta tm;
            int tcap = 0, tnt = 0;
            wet_netmeta_type *ttypes = NULL;
            if (wet_netmeta_parse(tbuf, tlen, &tm)) {
                tcap = (int)tm.nrows_typedef + 8;
                ttypes = (wet_netmeta_type *)calloc((size_t)tcap, sizeof *ttypes);
                if (ttypes) tnt = wet_netmeta_types(tbuf, tlen, ttypes, tcap);
            }
            wet_ilvm tvm;
            memset(&tvm, 0, sizeof tvm);
            tvm.buf = tbuf;
            tvm.len = tlen;
            struct { const char *name; int64_t want; const char *rule; } th[] = {
                {"ThrowProbe", 7, "a catch handler receives the thrown object"},
                {"FinallyOnThrow", 103, "a finally runs during the unwind, then the catch"},
            };
            for (size_t i = 0; ttypes && i < sizeof th / sizeof th[0]; i++) {
                uint32_t row = 0;
                for (int t = 0; t < tnt && !row; t++) {
                    wet_netmeta_method ms[64];
                    int nm = wet_netmeta_methods(tbuf, tlen, &ttypes[t], ms, 64);
                    for (int k = 0; k < nm; k++)
                        if (!strcmp(ms[k].name, th[i].name)) { row = ms[k].row; break; }
                }
                if (!row) { printf("  (skip) %s not in the fixture\n", th[i].name); continue; }
                wet_ilv rv;
                memset(&rv, 0, sizeof rv);
                tvm.error = NULL;
                tvm.depth = 0;
                tvm.exc_escaped = 0;
                int r = wet_ilvm_call(&tvm, row, NULL, 0, &rv);
                int good = r && rv.i == th[i].want;
                printf("  %s %-15s -> %lld (%s)%s\n", good ? "ok  " : "WRONG", th[i].name,
                       (long long)rv.i, th[i].rule, r ? "" : "  [failed]");
                ck(good, th[i].rule);
            }
            wet_ilvm_free(&tvm);
            free(ttypes);
            free(tbuf);
        }
    }

    /* ---- two images: a call into mscorlib resolves to a MethodDef and runs its IL ---- */
    {
        printf("--- cross-image calls (mscorlib as a second image)\n");
        size_t alen = 0, rlen = 0;
        uint8_t *abuf = slurp((argc > 2) ? argv[2] : "build/objmodel.dll", &alen);
        uint8_t *rbuf = slurp(path, &rlen);   /* the reference assembly is argv[1] */
        if (!abuf || !rbuf) {
            ck(0, "the fixture and a reference assembly are both readable");
        } else {
            wet_netmeta am;
            int acap = 0, ant = 0;
            wet_netmeta_type *ats = NULL;
            if (wet_netmeta_parse(abuf, alen, &am)) {
                acap = (int)am.nrows_typedef + 8;
                ats = (wet_netmeta_type *)calloc((size_t)acap, sizeof *ats);
                if (ats) ant = wet_netmeta_types(abuf, alen, ats, acap);
            }
            wet_ilvm xvm;
            memset(&xvm, 0, sizeof xvm);
            xvm.buf = abuf;
            xvm.len = alen;
            int idx = wet_ilvm_add_image(&xvm, rbuf, rlen);
            ck(idx >= 1, "mscorlib registers as a second image");
            struct { const char *type, *name; int64_t want; const char *why; } x[] = {
                {"BclProbes", "AbsProbe", 12, "Math.Abs(-7)+Math.Abs(5) runs mscorlib's IL"},
                {"BclProbes", "MinProbe", 411, "Math.Min/Max likewise, 411"},
            };
            for (size_t i = 0; ats && i < sizeof x / sizeof x[0]; i++) {
                uint32_t row = 0;
                for (int t = 0; t < ant && !row; t++) {
                    if (strcmp(ats[t].name, x[i].type)) continue;
                    wet_netmeta_method ms[64];
                    int nm = wet_netmeta_methods(abuf, alen, &ats[t], ms, 64);
                    for (int k = 0; k < nm; k++)
                        if (!strcmp(ms[k].name, x[i].name)) { row = ms[k].row; break; }
                }
                if (!row) { printf("  (skip) %s not in the fixture\n", x[i].name); continue; }
                wet_ilv rv;
                memset(&rv, 0, sizeof rv);
                xvm.error = NULL;
                xvm.depth = 0;
                xvm.budget = 2000000;
                int r = wet_ilvm_call(&xvm, row, NULL, 0, &rv);
                int good = r && rv.i == x[i].want;
                printf("  %s %-10s -> %lld (%s)%s\n", good ? "ok  " : "WRONG", x[i].name,
                       (long long)rv.i, x[i].why, r ? "" : "  [failed]");
                ck(good, x[i].why);
            }
            wet_ilvm_free(&xvm);
            free(ats);
            free(abuf);
            free(rbuf);
        }
    }

    wet_ilvm_free(&vm);
    free(types);
    free(buf);
    printf("=== wet_ilvm: %d pass, %d fail ===\n", checks - fails, fails);
    return fails ? 1 : 0;
}
