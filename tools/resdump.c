/* resdump: list an image's embedded resources and where their bytes actually are.
 *
 *     resdump <assembly>
 *
 * The ManifestResource table says Offset, and the CLI header says where the Resources block starts.
 * This prints both, plus the four-byte length that precedes the data, so the relationship between
 * them is MEASURED rather than assumed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../wet_netmeta.h"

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
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2) { fprintf(stderr, "usage: %s <assembly>\n", argv[0]); return 2; }
    size_t len = 0;
    uint8_t *buf = slurp(argv[1], &len);
    if (!buf) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }

    printf("loaded %zu bytes\n", len);
    uint32_t rva = 0, rsize = 0;
    size_t roff = 0;
    int have = wet_netmeta_resources(buf, len, &rva, &rsize);
    if (have) wet_netmeta_rva_to_off(buf, len, rva, &roff);
    printf("resources dir: rva=0x%X size=%u%s\n", rva, rsize, have ? "" : " (none)");
    if (have) printf("resources file offset: 0x%zX\n", roff);

    int n = wet_netmeta_manifest_resource_count(buf, len);
    printf("%d ManifestResource row(s)\n", n);
    for (int i = 1; i <= n; i++) {
        uint32_t off = 0, flags = 0, itag = 0, irow = 0;
        char nm[256];
        if (!wet_netmeta_manifest_resource(buf, len, (uint32_t)i, &off, &flags, nm, sizeof nm,
                                           &itag, &irow)) {
            printf("  row %d: unreadable\n", i);
            continue;
        }
        printf("  row %d '%s' offset=0x%X flags=0x%X impl=%s%u", i, nm, off, flags,
               itag == 0xFFu ? "embedded" : (itag == 0 ? "file#" : itag == 1 ? "asmref#" : "exported#"),
               itag == 0xFFu ? 0u : irow);
        if (itag == 0xFFu && have && roff + off + 4 <= len) {
            const uint8_t *p = buf + roff + off;
            uint32_t rl = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
                          ((uint32_t)p[3] << 24);
            printf(" len@off=%u first=[%02X %02X %02X %02X]", rl, p[4], p[5], p[6], p[7]);
            if ((size_t)rl > rsize || off + 4 + (size_t)rl > rsize) printf("  <-- does not fit the dir");
        }
        printf("\n");
    }
    if (argc >= 3) {
        static char val[65536];
        int r = wet_netmeta_resource_string(buf, len, argv[2], val, sizeof val);
        printf("lookup '%s' -> %d%s%s\n", argv[2], r, r == 1 ? " value: " : "", r == 1 ? val : "");
    }
    free(buf);
    return 0;
}
