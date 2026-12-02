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

    /* ---- generic parameters, by OWNER ----------------------------------------
     * The Owner column of GenericParam is a TypeOrMethodDef coded index with ONE tag bit,
     * so the declaring row is `owner >> 1`. These are the CLR's own answers for mscorlib:
     * List`1 declares one parameter and the OPEN type's ToString lists it by name. */
    {
        uint32_t rl = 0;
        for (int i = 0; i < nt; i++) {
            char fn[512];
            full_name(types, nt, i, fn, sizeof fn);
            if (!strcmp(fn, "System.Collections.Generic.List`1")) { rl = types[i].row; break; }
        }
        ck(rl != 0, "List`1 is in the type table");
        if (rl) {
            int ng = wet_netmeta_type_generic_params(buf, len, rl);
            char oa[256];
            int na = wet_netmeta_open_type_args(buf, len, rl, oa, sizeof oa);
            printf("  List`1 row=%u params=%d open-args=[%s]\n", rl, ng, oa);
            ck(ng == 1, "List`1 declares exactly one generic parameter");
            ck(na == 1 && !strcmp(oa, "T"), "the open type's parameter list is its own name, T");
            /* A non-generic type answers none -- the same read, on a row that has no list. */
            uint32_t ro = 0;
            for (int i = 0; i < nt; i++)
                if (!strcmp(types[i].ns, "System") && !strcmp(types[i].name, "Object")) ro = types[i].row;
            ck(ro && wet_netmeta_type_generic_params(buf, len, ro) == 0,
               "System.Object declares no generic parameters");
        }
    }

    /* ---- the object model's half of the reader ---------------------------------- */
    /* The FieldDef ranges must partition the table the same way the MethodDef ranges do:
     * a wrong column offset for FieldList shows up here as overlap or gap, not as a
     * plausible-looking field list. */
    {
        uint32_t fcovered = 0;
        int foverlap = 0, fdisorder = 0, named = 0, seen = 0;
        uint32_t fprev = 0;
        unsigned statics = 0, instances = 0;
        for (int i = 0; i < nt; i++) {
            if (types[i].fields_last >= types[i].fields_first && types[i].fields_first)
                fcovered += types[i].fields_last - types[i].fields_first + 1;
            if (types[i].fields_first && types[i].fields_first <= fprev) foverlap++;
            if (types[i].fields_last) fprev = types[i].fields_last;
            if (types[i].fields_first && types[i].fields_last &&
                types[i].fields_last < types[i].fields_first) fdisorder++;
            if (!types[i].fields_last) continue;
            wet_netmeta_field fs[64];
            int nf = wet_netmeta_fields(buf, len, &types[i], fs, 64);
            for (int k = 0; k < nf; k++) {
                seen++;
                if (fs[k].name[0]) named++;
                if (fs[k].flags & 0x0010) statics++; else instances++;
                if (fs[k].row < types[i].fields_first || fs[k].row > types[i].fields_last) fdisorder++;
            }
        }
        printf("  fields: %u covered, %d read, %u static, %u instance\n", fcovered, seen,
               statics, instances);
        ck(fcovered == m.nrows_field, "the type field ranges cover the FieldDef table exactly");
        ck(!foverlap, "no FieldDef row belongs to two types");
        ck(!fdisorder, "every type's field range is ordered and its rows land inside it");
        ck(seen > 0 && named == seen, "every field row read resolves a name");
        ck(instances > 0 && statics > 0, "both static and instance fields are present");

        /* TypeDefOrRef is coded: a wrong tag width makes the base chain point at the wrong
         * rows. System.Object has no base and everything else in mscorlib does. */
        int object_row = 0, string_row = 0, exc_row = 0;
        for (int i = 0; i < nt; i++) {
            if (!strcmp(types[i].ns, "System") && !strcmp(types[i].name, "Object")) object_row = (int)types[i].row;
            if (!strcmp(types[i].ns, "System") && !strcmp(types[i].name, "String")) string_row = (int)types[i].row;
            if (!strcmp(types[i].ns, "System") && !strcmp(types[i].name, "Exception")) exc_row = (int)types[i].row;
        }
        uint32_t oext = object_row ? wet_netmeta_type_extends(buf, len, (uint32_t)object_row) : 1;
        uint32_t sext = wet_netmeta_type_extends(buf, len, (uint32_t)string_row);
        uint32_t eext = wet_netmeta_type_extends(buf, len, (uint32_t)exc_row);
        int resolved = 0, forward = 0, badbase = 0;
        for (int i = 0; i < nt; i++) {
            uint32_t b = wet_netmeta_type_extends(buf, len, types[i].row);
            if (!b) continue;
            resolved++;
            if (b >= types[i].row) forward++;      /* forward reference: legal in ECMA-335 */
            if (b > m.nrows_typedef) badbase++;    /* this would be a wrong coded index */
        }
        printf("  extends: Object->%u String->%u Exception->%u  resolved=%d\n", oext, sext,
               eext, resolved);
        ck(oext == 0, "System.Object extends nothing");
        ck(sext == (uint32_t)object_row && eext == (uint32_t)object_row,
           "System.String and System.Exception extend System.Object");
        ck(resolved > 1000, "most types extend a type defined in this assembly");
        ck(!badbase, "every base token resolves to a valid TypeDef row");
        printf("  forward base references: %d of %d (ECMA-335 does not order TypeDef rows)\n",
               forward, resolved);

        /* every TypeRef row must name a type: this is where a wrong ResolutionScope width
         * would show up as empty names rather than as an error */
        int trefs = 0, tnamed = 0;
        for (uint32_t r = 1; r <= m.nrows_typeref; r++) {
            char ns[WET_NET_NAME_MAX], nm[WET_NET_NAME_MAX];
            if (!wet_netmeta_typeref_name(buf, len, r, ns, sizeof ns, nm, sizeof nm)) continue;
            trefs++;
            if (nm[0]) tnamed++;
        }
        printf("  typerefs named: %d/%u\n", tnamed, m.nrows_typeref);
        ck(trefs == (int)m.nrows_typeref, "every TypeRef row is readable");
        ck(m.nrows_typeref > 0 ? (tnamed == trefs)
                               : 1,   /* a self-contained assembly has no TypeRef rows */
           "every TypeRef row resolves a name (none in this image)");
    }

    /* embedded .resources: the text of the BCL's own exception messages. Measured against
     * strings the reference source names, and against the two ways this can fail -- a key that
     * is genuinely absent, and a stream that cannot be read. */
    {
        uint32_t rrva = 0, rsize = 0;
        int hasres = wet_netmeta_resources(buf, len, &rrva, &rsize);
        printf("  resources: has=%d rva=0x%X size=%u\n", hasres, rrva, rsize);
        ck(hasres && rsize > 0, "the image's Resources directory is found");
        char v[2048];
        int r = wet_netmeta_resource_string(buf, len, "Arg_ParamName_Name", v, sizeof v);
        printf("  Arg_ParamName_Name -> r=%d '%s'\n", r, r == 1 ? v : "");
        ck(r == 1 && !strcmp(v, "Parameter name: {0}"),
           "a known resource key returns its text, exactly");
        r = wet_netmeta_resource_string(buf, len, "InvalidOperation_EmptyStack", v, sizeof v);
        ck(r == 1 && !strcmp(v, "Stack empty."), "a second key returns its text");
        r = wet_netmeta_resource_string(buf, len, "NoSuchKey_ThisIsNotAKey_ZZZ", v, sizeof v);
        ck(r == 0, "an absent key is reported as absent, not as empty text");
        r = wet_netmeta_resource_string((const uint8_t *)"not a pe file", 13, "K", v, sizeof v);
        ck(r == -1, "an unreadable stream is reported as unreadable, not as a missing key");
    }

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
