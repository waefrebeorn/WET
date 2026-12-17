/*
 * wet_netmeta_cache.c -- the parse cache: net_same_head, net_load (the
 * metadata image cache with its 8-slot ring) and wet_netmeta_cache_forget.
 * Pure move from wet_netmeta.c; net_load is exported (non-static) because
 * the accessors call it; the ring statics and net_same_head stay file-local.
 * No logic changed.
 */
#include "wet_netmeta_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* ---- the parse cache -------------------------------------------------------------
 * net_parse() walks the DOS/COFF/CLI headers and the whole table stream: 31 row counts, every
 * row size, every heap offset. Every accessor used to do that again, so one field lookup inside a
 * loop re-parsed the assembly and 500 interpreted calls re-parsed mscorlib 500 times. Measured
 * with WET_TRACE: 140,106 cache hits for a 20,000-call benchmark, 1 parse.
 *
 * Entries are validated by buffer address, length and the first 64 bytes: address and length
 * alone collide when a caller frees one image and loads another at the same address, and a stale
 * table offset would then point into unrelated bytes.
 */
typedef struct {
    const uint8_t *buf;
    size_t len;
    uint8_t head[64];
    netimg img;
} netcache_ent;
/* Entries are allocated INDIVIDUALLY and never move: net_load hands out &entry->img and
 * nested_of caches that pointer, so a realloc of a flat array would dangle both. The pointer
 * array grows; a forgotten entry is reused in place. Capacity is memory, not a count a
 * program can exhaust (binder priming + every Expression.Compile synth image). */
static netcache_ent **g_netcache;
static int g_netcache_n, g_netcache_cap;
unsigned long g_net_parses, g_net_hits;
/* Last-hit shortcut: consecutive metadata calls overwhelmingly name the same image (a dispatch
 * walk loops over one type's methods in one image), and the linear scan below costs a 64-byte
 * memcmp per cached image per call -- with every synth bind image ever minted still cached, that
 * scan alone was a measurable slice of the binder preload. The entry pointer is stable (entries
 * never move) and a forgotten slot is reused in place with buf overwritten, so the buf+len check
 * makes a stale hit impossible; reset_caches drops it anyway. */
static netcache_ent *g_net_last;
static const uint8_t *g_net_last_buf;
static size_t g_net_last_len;

/* A 64-byte memcmp, not a 256-byte hash: the hash cost as much as the parse it was meant to
 * avoid, which is why the first version of this cache measured no faster than no cache. */
static int net_same_head(const uint8_t *b, size_t n, const uint8_t *head) {
    size_t k = n < 64 ? n : 64;
    return memcmp(b, head, k) == 0;
}

/* Returns a POINTER into the cache, never a copy: netimg is ~1.5 KB of row counts, row sizes
 * and offsets, and copying it out on every accessor call was 210 MB of memcpy behind a
 * 20,000-call benchmark. A caller that needs a private copy can memcpy one.
 */
const netimg *net_load(const uint8_t *b, size_t n, const char **why) {
#ifdef NET_NO_CACHE
    /* The A/B control: same code path, cache skipped. Kept so the speed claim can be
     * re-measured on another machine instead of trusted. */
    static netimg scratch;
    return net_parse(b, n, &scratch, why) ? &scratch : NULL;
#endif
    if (g_net_last && g_net_last->buf == b && g_net_last_len == n &&
        net_same_head(b, n, g_net_last->head)) {
        g_net_hits++;
        return &g_net_last->img;
    }
    int dead = -1;
    for (int i = 0; i < g_netcache_n; i++) {
        if (!g_netcache[i]->buf) { if (dead < 0) dead = i; continue; }
        if (g_netcache[i]->buf == b && g_netcache[i]->len == n &&
            net_same_head(b, n, g_netcache[i]->head)) {
            g_net_hits++;
            g_net_last = g_netcache[i];
            g_net_last_buf = b;
            g_net_last_len = n;
            return &g_netcache[i]->img;
        }
    }
    int slot = dead;
    if (slot < 0) {
        if (g_netcache_n >= g_netcache_cap) {
            int nc = g_netcache_cap ? g_netcache_cap * 2 : 64;
            netcache_ent **na = (netcache_ent **)realloc(g_netcache, (size_t)nc * sizeof *na);
            if (!na) { *why = "out of memory"; return NULL; }
            g_netcache = na;
            g_netcache_cap = nc;
        }
        slot = g_netcache_n++;
        g_netcache[slot] = (netcache_ent *)calloc(1, sizeof(netcache_ent));
        if (!g_netcache[slot]) { *why = "out of memory"; return NULL; }
    }
    g_net_parses++;
    if (!net_parse(b, n, &g_netcache[slot]->img, why)) { g_netcache[slot]->buf = NULL; return NULL; }
    g_netcache[slot]->buf = b;
    g_netcache[slot]->len = n;
    memcpy(g_netcache[slot]->head, b, n < 64 ? n : 64);
    g_net_last = g_netcache[slot];
    g_net_last_buf = b;
    g_net_last_len = n;
    return &g_netcache[slot]->img;
}

/* Drop the cache entry for a buffer the caller is about to free. The cache is keyed by address,
 * length and the first 64 bytes -- and a .NET image's first 64 bytes are its DOS header, which is
 * the same for every program csc emits. A long-running host that loads program after program at a
 * reused address would therefore hit a STALE entry, and with the fixed eight slots it would run
 * out of them and report "no Program.Main()" for a program that is perfectly readable. Forgetting
 * the image when it is freed closes both: the entry cannot outlive the bytes it describes. */
void wet_netmeta_cache_forget(const uint8_t *buf) {
    /* The slot is MARKED DEAD, not removed: net_load hands out POINTERS into this array, and
     * swapping the last entry into the hole moved an image a live pointer was watching -- which
     * answered "type row is not in any loaded image's metadata" for a program that had just run
     * fine. A dead slot is skipped on lookup and reused first. */
    for (int i = 0; i < g_netcache_n; i++)
        if (g_netcache[i]->buf == buf) { g_netcache[i]->buf = NULL; return; }
}

/* Reset the cache's "last image" pointers; called by
 * wet_netmeta_reset_caches() (which spans several caches).  Keeps the statics
 * file-local while giving the aggregate reset a clean way to clear them. */
void net_cache_clear_last(void) {
    g_net_last = NULL;
    g_net_last_buf = NULL;
    g_net_last_len = 0;
}
