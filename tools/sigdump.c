/* sigdump: print a MethodDef's signature blob and how this repo parses it.
 *
 *     sigdump <assembly> <method-row>
 *
 * Written to answer one question without guessing: when the interpreter says a native takes N
 * parameters, is that the metadata's answer or this repository's reading of it? It prints the raw
 * blob, the parameter count the parser found, and then each parsed parameter name.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../wet_netmeta.h"
#include "../wet_sig.h"

static uint8_t *slurp(const char *p, size_t *out)
{
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return NULL; }
    uint8_t *b = (uint8_t *)malloc((size_t)n);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f);
    *out = (size_t)n;
    return b;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <assembly> <method-row>\n", argv[0]);
        return 2;
    }
    size_t len = 0;
    uint8_t *buf = slurp(argv[1], &len);
    if (!buf) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }

    uint32_t row = (uint32_t)strtoul(argv[2], NULL, 0);
    const uint8_t *b = NULL;
    size_t n = 0;
    if (!wet_netmeta_method_sig_blob(buf, len, 0x06000000u | row, &b, &n) || !b) {
        fprintf(stderr, "row %u has no signature blob\n", row);
        free(buf);
        return 1;
    }
    printf("row=%u blob[%zu]:", row, n);
    for (size_t i = 0; i < n && i < 64; i++) printf(" %02X", b[i]);
    printf("\n");

    wet_sig_method sm;
    memset(&sm, 0, sizeof sm);
    if (!wet_sig_parse_method(b, n, &sm)) {
        printf("parse: FAILED\n");
        free(buf);
        return 1;
    }
    printf("cc=0x%02X generic_arity=%u nparams=%u ret='%s'\n", sm.cc, sm.generic_arity,
           sm.nparams, sm.ret);
    for (uint32_t i = 0; i < sm.nparams && i < 8; i++)
        printf("  param[%u] = '%s'\n", i, sm.params[i]);
    free(buf);
    return 0;
}
