#include "wet_clilayout.h"
#include "wet_netmeta.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) {
    const char *p = argc > 1 ? argv[1] : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
    FILE *f = fopen(p, "rb"); if (!f) return 1;
    fseek(f,0,SEEK_END); long n=ftell(f); rewind(f);
    uint8_t *b = malloc((size_t)n); if (!b || fread(b,1,(size_t)n,f)!=(size_t)n) return 1; fclose(f);
    wet_netmeta m; if (!wet_netmeta_parse(b,(size_t)n,&m)) return 1;
    int cap=(int)m.nrows_typedef+4; wet_netmeta_type *ts=calloc((size_t)cap,sizeof*ts);
    int nt=wet_netmeta_types(b,(size_t)n,ts,cap);
    for (int i=0;i<nt;i++) {
        if (!wet_layout_is_value_type(b,(size_t)n,ts[i].row)) continue;
        wet_layout L; memset(&L,0,sizeof L);
        wet_layout_type(b,(size_t)n,ts[i].row,&L);
        if (L.refused || L.marshal_differs) continue;
        char full[256];
        if (!wet_netmeta_token_name(b,(size_t)n,(0x02u<<24)|ts[i].row,full,sizeof full)) continue;
        printf("%s\t%d\n", full, L.size);
    }
    return 0;
}
