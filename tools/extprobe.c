#include <stdio.h>
#include <stdlib.h>
#include "wet_netmeta.h"
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); if (!f) return 2;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)n); if (fread(b, 1, (size_t)n, f) != (size_t)n) return 3;
    fclose(f);
    for (int i = 2; i < argc; i++) {
        uint32_t row = (uint32_t)strtoul(argv[i], NULL, 10);
        printf("type %u extends tok=0x%08X def=%u open=%u\n", row,
               wet_netmeta_type_extends_tok(b, (size_t)n, row),
               wet_netmeta_type_extends(b, (size_t)n, row),
               wet_netmeta_type_extends_open(b, (size_t)n, row));
    }
    return 0;
}
