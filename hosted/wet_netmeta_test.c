/* wet_netmeta_test.c -- read a real managed assembly and assert what the metadata says.
 *
 * The oracle is not another C implementation: the counts and names below are compared
 * against what the CLR itself reports through reflection (the PowerShell command is in
 * docs/net-parity.md). What this test asserts on its own:
 *
 *   - the PE/CLI/metadata walk succeeds and names the assembly
 *   - every TypeDef row is reachable and the row numbers are dense 1..N
 *   - the MethodDef ranges of the types partition 1..nrows_methoddef exactly: no gap,
 *     no overlap, no method belonging to two types -- which is the property that breaks
 *     first when a table row size is computed wrongly
 *   - row 1 is <Module>, as II.22 requires for every module
 */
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


/* Reflection-style FullName: the enclosing chain joined with '+', the OUTERMOST type's
 * namespace in front. This is the form the CLR reports and the form a name-level parity
 * check has to use; the metadata's own view is a bare name plus an empty namespace. */
static void full_name(const wet_netmeta_type *types, int nt, int idx, char *dst, size_t cap) {
    uint32_t chain[32];
    int cn = 0, guard = 0;
    (void)nt;
    uint32_t cur = types[idx].row;
    while (cur && guard++ < 32) { chain[cn++] = cur; cur = types[cur - 1].enclosing; }
    dst[0] = 0;
    if (!cn) return;
    const wet_netmeta_type *outer = &types[chain[cn - 1] - 1];
    if (outer->ns[0]) snprintf(dst, cap, "%s.", outer->ns);
    for (int k = cn - 1; k >= 0; k--) {
        size_t used = strlen(dst);
        snprintf(dst + used, cap > used ? cap - used : 0, "%s%s", (k == cn - 1) ? "" : "+",
                 types[chain[k] - 1].name);
    }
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

int main(int argc, char **argv) {
    const char *path = (argc > 1) ? argv[1] : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
    size_t len = 0;
    uint8_t *buf = slurp(path, &len);
    printf("=== wet_netmeta: %s\n", path);
    if (!buf) { printf("  FAIL cannot read the file\n=== wet_netmeta: 0 pass, 1 fail ===\n"); return 1; }

    wet_netmeta m;
    int ok = wet_netmeta_parse(buf, len, &m);
    ck(ok, "the image parses as a managed PE with a #~ table stream");
    if (!ok) {
        printf("  why: %s\n", m.why);
        free(buf);
        printf("=== wet_netmeta: %d pass, %d fail ===\n", checks - fails, fails);
        return 1;
    }
    printf("  assembly=%s types=%u methods=%u typerefs=%u fields=%u params=%u memberrefs=%u\n",
           m.assembly_name, m.nrows_typedef, m.nrows_methoddef, m.nrows_typeref,
           m.nrows_field, m.nrows_param, m.nrows_memberref);
    printf("  streams=%u tables=%u strings=%u bytes blob=%u bytes corflags=0x%08x\n",
           m.nstreams, m.ntables_present, m.strings_size, m.blob_size, m.corflags);

    ck(m.assembly_name[0] != 0, "the Assembly table names the assembly");
    ck(m.nrows_typedef > 1, "the image defines more than the module type");
    ck(m.nrows_methoddef > 1, "the image defines methods");
    ck(m.ntables_present >= 8, "at least eight metadata tables are present");

    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *types = (wet_netmeta_type *)calloc((size_t)cap, sizeof *types);
    if (!types) { free(buf); return 1; }
    int nt = wet_netmeta_types(buf, len, types, cap);
    ck(nt == (int)m.nrows_typedef, "every TypeDef row is readable");
    ck(nt > 0 && types[0].row == 1 && !strcmp(types[0].name, "<Module>"),
       "row 1 of TypeDef is <Module> (ECMA-335 II.22)");

    /* the ranges must partition the MethodDef table exactly */
    uint32_t covered = 0;
    int overlaps = 0, disorder = 0;
    uint32_t prev_last = 0;
    for (int i = 0; i < nt; i++) {
        if (types[i].methods_last >= types[i].methods_first && types[i].methods_first)
            covered += types[i].methods_last - types[i].methods_first + 1;
        if (types[i].methods_first && types[i].methods_first <= prev_last) overlaps++;
        if (types[i].methods_last) prev_last = types[i].methods_last;
        if (types[i].methods_first && types[i].methods_last &&
            types[i].methods_last < types[i].methods_first) disorder++;
    }
    ck(!overlaps, "no MethodDef row belongs to two types");
    ck(!disorder, "every type's method range is ordered");
    ck(covered == m.nrows_methoddef, "the type method ranges cover the MethodDef table exactly");

    /* a named sample: the first type with methods, and its first three */
    int shown = 0;
    for (int i = 0; i < nt && shown < 3; i++) {
        if (!types[i].methods_last) continue;
        wet_netmeta_method ms[8];
        int nm = wet_netmeta_methods(buf, len, &types[i], ms, 8);
        if (nm <= 0) continue;
        printf("  type %s%s%s -> %d method(s), first '%s' rva=%u\n",
               types[i].ns, types[i].ns[0] ? "." : "", types[i].name, nm, ms[0].name, ms[0].rva);
        ck(ms[0].name[0] != 0, "the method row resolves a name from the #Strings heap");
        shown++;
    }
    ck(shown > 0, "at least one type exposes its methods");

    /* NestedClass (0x29): metadata keeps a nested type's namespace empty and its name
     * bare, while reflection reports "Outer+Inner" in the ENCLOSING namespace. The table
     * is the difference, so it is checked directly rather than assumed. */
    ck(m.nrows_nestedclass > 0, "NestedClass rows exist");
    int badedge = 0, nested = 0;
    for (int i = 0; i < nt; i++) {
        if (!types[i].enclosing) continue;
        nested++;
        if (types[i].enclosing >= types[i].row) badedge++;      /* II.22: enclosing precedes */
        if (types[i].enclosing > (uint32_t)nt) badedge++;
    }
    ck(nested > 0, "at least one type is nested");
    ck(!badedge, "every nesting edge points at an earlier, existing TypeDef row");

    int printed_nested = 0;
    for (int i = 0; i < nt && printed_nested < 3; i++) {
        if (!types[i].enclosing) continue;
        char full[2 * WET_NET_NAME_MAX];
        const wet_netmeta_type *en = &types[types[i].enclosing - 1];
        snprintf(full, sizeof full, "%s%s%s+%s", en->ns, en->ns[0] ? "." : "", en->name,
                 types[i].name);
        printf("  nested %s (namespace in metadata: '%s')\n", full, types[i].ns);
        ck(types[i].ns[0] == 0, "a nested type carries an empty namespace in metadata");
        printed_nested++;
    }


    /* Full-name parity: these are the names the CLR reports for the same rows, including
     * the nested types whose namespace is empty in metadata. */
    {
        static const char *expect[] = {
            "System.Object", "System.String", "System.Exception", "System.Collections.Hashtable",
            "Microsoft.Win32.Win32Native+SystemTime",
            "Microsoft.Win32.Win32Native+TimeZoneInformation",
            "System.Collections.Generic.List`1", "System.Array", "System.Type",
        };
        int have = 0;
        for (size_t e = 0; e < sizeof expect / sizeof expect[0]; e++) {
            for (int i = 0; i < nt; i++) {
                char fn[512];
                full_name(types, nt, i, fn, sizeof fn);
                if (!strcmp(fn, expect[e])) { have++; break; }
            }
        }
        ck(have == (int)(sizeof expect / sizeof expect[0]),
           "every expected CLR full name is reconstructed from the metadata rows");
        printf("  full names matched: %d/%d\n", have, (int)(sizeof expect / sizeof expect[0]));
    }
    /* System.Object must exist in an assembly that defines the BCL root */
    int have_object = 0, have_string = 0;
    for (int i = 0; i < nt; i++) {
        if (!strcmp(types[i].ns, "System") && !strcmp(types[i].name, "Object")) have_object = 1;
        if (!strcmp(types[i].ns, "System") && !strcmp(types[i].name, "String")) have_string = 1;
    }
    ck(have_object, "System.Object is defined");
    ck(have_string, "System.String is defined");

    /* a malformed buffer must be refused, not crash */
    wet_netmeta bad;
    ck(!wet_netmeta_parse(buf, 64, &bad), "a truncated image is refused");
    ck(!wet_netmeta_parse((const uint8_t *)"not a pe file at all, no sir", 28, &bad),
       "a non-PE buffer is refused");

    free(types);
    free(buf);
    printf("=== wet_netmeta: %d pass, %d fail ===\n", checks - fails, fails);
    return fails ? 1 : 0;
}
