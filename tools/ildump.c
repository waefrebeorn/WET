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

/* By-row modes. A dispatch that lands on the wrong type is a row number in a trace
 * ("MethodDef row=1235 owner=115"), and a name lookup cannot answer what that row IS --
 * especially when two types can carry the same method name. These take the row directly. */
static int row_mode(const uint8_t *buf, size_t n, const char *what, uint32_t row,
                    wet_netmeta_type *types, int nt) {
    /* A TypeSpec is where a generic instantiation is written down, and its row number means
     * nothing outside its own image: `callvirt #477::Select` in System.Core and a cast to #477 in
     * the caller are DIFFERENT types wearing the same number. Printing the bytes and the class
     * token is the only way to see which is which. */
    if (!strcmp(what, "typespec")) {
        const uint8_t *sb = NULL;
        size_t sl = 0;
        if (!wet_netmeta_typespec_blob(buf, n, row, &sb, &sl)) {
            fprintf(stderr, "no typespec with row %u\n", row);
            return 1;
        }
        printf("TypeSpec row=%u len=%u:", row, (unsigned)sl);
        for (size_t z = 0; z < sl; z++) printf(" %02X", sb[z]);
        printf("\n");
        if (sl >= 3 && sb[0] == 0x15) {
            uint32_t cls = 0;
            if (sb[1] == 0x11 || sb[1] == 0x12) {
                size_t o = 2;
                unsigned v = sb[o++];
                if ((v & 0x80) == 0) { }
                else if ((v & 0xC0) == 0x80) { v = (uint32_t)((v & 0x3Fu) << 8) | sb[o++]; }
                else if ((v & 0xE0) == 0xC0) { v = (uint32_t)((v & 0x1Fu) << 24) | ((uint32_t)sb[o] << 16) |
                                                   ((uint32_t)sb[o+1] << 8) | sb[o+2]; o += 3; }
                else { v = (uint32_t)((v & 0x0Fu) << 24) | ((uint32_t)sb[o] << 16) |
                                     ((uint32_t)sb[o+1] << 8) | sb[o+2]; o += 3; }
                uint32_t tbl = (v & 3u) == 0 ? 0x02u : (v & 3u) == 1 ? 0x01u : 0x1Bu;
                cls = (tbl << 24) | (v >> 2);
                char cn[2 * WET_NET_NAME_MAX + 2];
                cn[0] = 0;
                wet_netmeta_token_name(buf, n, cls, cn, sizeof cn);
                printf("  GENERICINST class=0x%08X '%s'\n", cls, cn);
            }
        }
        return 0;
    }

    /* A MemberRef is where a call to ANOTHER assembly actually points, and nothing else can
     * answer what its parent is: `callvirt` landing on the wrong owner is a MemberRef row in the
     * trace, and reading the parent token by hand is how a wrong name gets invented. */
    if (!strcmp(what, "memberref")) {
        uint32_t cls = 0, sig = 0;
        char nm[WET_NET_NAME_MAX];
        if (!wet_netmeta_memberref(buf, n, row, &cls, nm, sizeof nm, &sig)) {
            fprintf(stderr, "no memberref with row %u\n", row);
            return 1;
        }
        char cname[2 * WET_NET_NAME_MAX + 2];
        cname[0] = 0;
        if (cls) wet_netmeta_token_name(buf, n, cls, cname, sizeof cname);
        printf("MemberRef row=%u parent=0x%08X '%s' name='%s' sig=0x%X\n", row, cls, cname, nm, sig);
        /* The signature bytes decide `np`, and np decides which stack slot is the receiver:
         * printing them keeps that from being guessed at. */
        const uint8_t *sb = NULL;
        size_t sl = 0;
        if (wet_netmeta_blob(buf, n, sig, &sb, &sl) && sb) {
            printf("  sig bytes:");
            for (size_t z = 0; z < sl && z < 16; z++) printf(" %02X", sb[z]);
            printf("\n");
        }
        return 0;
    }

    /* `#field` used to fall through to the METHOD walk below, whose failure message then said
     * "no field with row N" for a field that exists -- a wrong measurement that turned into a wrong
     * hypothesis (a field row was believed to be from the wrong image when it was mscorlib's own).
     * A field row lives in a type's field range, so ask each type that owns that range. */
    if (!strcmp(what, "field")) {
        for (int i = 0; i < nt; i++) {
            if (!types[i].fields_last || row < types[i].fields_first || row > types[i].fields_last)
                continue;
            static wet_netmeta_field fs[512];
            int nf = wet_netmeta_fields(buf, n, &types[i], fs, 512);
            for (int k = 0; k < nf; k++)
                if (fs[k].row == row) {
                    /* The OWNER's row and its base type decide whether a null is legal where the
                     * field is read: a class field can be null, a struct field cannot (its storage
                     * exists). Printing the base answers that from metadata instead of inference. */
                    printf("Field row=%u owner='%s%s%s' type_row=%u flags=0x%X name='%s'\n",
                           row, types[i].ns, types[i].ns[0] ? "." : "", types[i].name, types[i].row,
                           types[i].flags, fs[k].name);
                    return 0;
                }
        }
        fprintf(stderr, "no field with row %u\n", row);
        return 1;
    }

    /* `#typeref` had NO branch: every row fell through to the loop below and printed
     * "no typeref with row N" for a table that exists and is not empty. That false negative sent
     * one investigation after the wrong image entirely, so the selector now answers from TypeRef's
     * own accessor (II.22.38: ResolutionScope, Name, Namespace). */
    if (!strcmp(what, "typeref")) {
        char ns[256], nm[256];
        if (!row || !wet_netmeta_typeref_name(buf, n, row, ns, sizeof ns, nm, sizeof nm)) {
            fprintf(stderr, "no typeref with row %u\n", row);
            return 1;
        }
        printf("TypeRef row=%u ns='%s' name='%s'\n", row, ns, nm);
        return 0;
    }

    for (int i = 0; i < nt; i++) {
        if (!strcmp(what, "type") && types[i].row == row) {
            printf("TypeDef row=%u ns='%s' name='%s' flags=0x%X nested_in=%u methods=%u..%u "
                   "fields=%u..%u\n", row, types[i].ns, types[i].name, types[i].flags,
                   types[i].enclosing, types[i].methods_first, types[i].methods_last,
                   types[i].fields_first, types[i].fields_last);
            return 0;
        }
        if (!strcmp(what, "method")) {
            int cap = 512;
            wet_netmeta_method ms[512];
            int nm = wet_netmeta_methods(buf, n, &types[i], ms, cap);
            for (int k = 0; k < nm; k++) {
                if (ms[k].row != row) continue;
                printf("%s%s%s::%s  row=%u rva=0x%X flags=0x%X\n", types[i].ns,
                       types[i].ns[0] ? "." : "", types[i].name, ms[k].name, ms[k].row, ms[k].rva,
                       ms[k].flags);
                wet_cil_body body;
                if (!ms[k].rva || !wet_cil_body_info(buf, n, ms[k].rva, &body)) {
                    fprintf(stderr, "no body (abstract, native or extern)\n");
                    return 1;
                }
                wet_cil_walk(buf, n, &body, show, NULL);
                return 0;
            }
        }
    }
    fprintf(stderr, "no %s with row %u\n", what, row);
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s <assembly> <Type> <Method>\n"
                        "       %s <assembly> #type <row>\n"
                        "       %s <assembly> #method <row>\n"
                        "       %s <assembly> #memberref <row>\n"
                        "       %s <assembly> #typespec <row>\n"
                        "       %s <assembly> #typeref <row>\n", argv[0], argv[0], argv[0],
                        argv[0], argv[0], argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "short read\n"); return 2; }
    fclose(f);

    /* mscorlib declares ~2000 types. A 256-entry cap meant a method that EXISTS was reported
     * as "no method StringBuilder::get_Length", which is the same lie as skipping a bodyless
     * match -- so size the table from the metadata instead of guessing at it. */
    wet_netmeta md;
    if (!wet_netmeta_parse(buf, (size_t)n, &md)) { fprintf(stderr, "metadata parse failed\n"); return 1; }
    int cap = (int)md.nrows_typedef + 8;
    wet_netmeta_type *types = (wet_netmeta_type *)malloc((size_t)cap * sizeof *types);
    if (!types) { fprintf(stderr, "out of memory\n"); return 1; }
    int nt = wet_netmeta_types(buf, (size_t)n, types, cap);
    if (nt < 0) { fprintf(stderr, "metadata parse failed\n"); return 1; }
    if (argv[2][0] == '#')
        return row_mode(buf, (size_t)n, argv[2] + 1, (uint32_t)strtoul(argv[3], NULL, 0), types, nt);
    for (int i = 0; i < nt; i++) {
        char name[WET_NET_NAME_MAX];
        snprintf(name, sizeof name, "%s", types[i].name);
        const char *dot = strrchr(name, '.');
        const char *shortname = dot ? dot + 1 : name;
        if (strcmp(name, argv[2]) && strcmp(shortname, argv[2])) continue;
        wet_netmeta_method ms[512];
        int nm = wet_netmeta_methods(buf, (size_t)n, &types[i], ms, 512);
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
