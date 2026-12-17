/*
 * wet_netmeta_heap.c -- the low-level heap/row readers: heap_str (string heap),
 * rd_idx (2/4-byte table index) and copy_name (bounded name copy).
 * Pure move from wet_netmeta.c; the three are exported non-static because the
 * accessor tree calls them.  No logic changed.
 */
#include "wet_netmeta_internal.h"

#include <stdlib.h>
#include <string.h>
/* ---- heap + row readers --------------------------------------------------------- */

const char *heap_str(const netimg *img, uint32_t idx) {
    const deftables *d = &img->d;
    if (!d->str || idx >= d->strsz) return "";
    const char *s = (const char *)(d->str + idx);
    size_t maxn = d->strsz - idx;
    for (size_t i = 0; i < maxn; i++)
        if (!s[i]) return s;
    return "";
}

uint32_t rd_idx(const uint8_t *tbl, size_t sz, size_t o, int wide, int *ok) {
    uint32_t v = 0;
    if (wide) { *ok = rd_u32(tbl, sz, o, &v); return v; }
    uint32_t t = 0;
    *ok = rd_u16(tbl, sz, o, &t);
    return t;
}

void copy_name(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (!src) { dst[0] = 0; return; }
    while (src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

