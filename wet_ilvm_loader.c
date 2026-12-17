/* wet_ilvm_loader.c -- the interpreter's image table and the metadata runtime behind it.
 *
 * wet_ilvm.c keeps the interpreter loop, the BCL type implementations and the reflection
 * surface. The pieces that move here are the ones that only ever touch wet->img/vm->buf/vm->len/
 * vm->rt and a header-declared helper (rt_get): a growable slot table per loaded assembly,
 * the swap that makes one image current at a time, and the lookup that maps a wet_netmeta_type
 * pointer back to the image whose runtime owns it.
 *
 * img_seed and wet_ilvm_add_image stay in wet_ilvm.c: img_seed is static to the interpreter's
 * start-up path and wet_ilvm_add_image is the loader entry that also stamps the C# dynamic
 * binder flag and bumps wet_cache_gen. The on-demand assembly loader (asm_load_once), the
 * TypeRef resolver (type_row_of_typeref) and open_type_of_token stay too: they are mutually
 * recursive and reach wet_ilvm.c-only state (loaded_push, g_grec/g_ngrec, the generic record
 * table, g_allow_asm_load, decode_type_arg), so moving any one of them alone would drag its
 * callers' statics along. open_type_of_token is declared here for those callers; its definition
 * stays in wet_ilvm.c.
 */
#include <stdlib.h>
#include <string.h>

#include "wet_ilvm_internal.h"

/* Grow vm->img so index vm->nimg is writable. Starts small and doubles: the table is
 * sized by the images a program actually loads (measured: 114 synthetic images on
 * dtest-collectioninit-01, framework priming on top), never by a fixed slot count. */
int img_reserve(wet_ilvm *vm) {
    if (vm->nimg < vm->imgcap) return 1;
    int nc = vm->imgcap ? vm->imgcap * 2 : 16;
    wet_ilvm_image *na = (wet_ilvm_image *)realloc(vm->img, (size_t)nc * sizeof *na);
    if (!na) return 0;
    memset(na + vm->imgcap, 0, (size_t)(nc - vm->imgcap) * sizeof *na);
    vm->img = na;
    vm->imgcap = nc;
    return 1;
}

int img_switch(wet_ilvm *vm, int idx) {
    if (idx < 0 || idx >= vm->nimg) return 0;
    /* A cached runtime belongs to the buffer it was built from. Serving one image's tables for
     * another is the silent-corruption shape this project forbids, so drop a mismatched cache and
     * let rt_build run again from the right bytes. */
    if (vm->img[idx].rt && ((wet_rt *)vm->img[idx].rt)->for_buf != vm->img[idx].buf)
        vm->img[idx].rt = NULL;
    /* Preserve a live vm->rt that belongs to the target image when its slot was lost:
     * loading the NULL slot would discard the only reference and force a rebuild. */
    if (!vm->img[idx].rt && vm->rt && ((wet_rt *)vm->rt)->for_buf == vm->img[idx].buf)
        vm->img[idx].rt = vm->rt;
    vm->img[vm->cur].rt = vm->rt;
    vm->cur = idx;
    vm->buf = vm->img[idx].buf;
    vm->len = vm->img[idx].len;
    vm->rt = vm->img[idx].rt;
    return 1;
}

/* The metadata-derived runtime for ANY image: built on first use and cached in the same slot
 * run_in_image caches its own, so an object allocated for image k and an object k's own IL
 * touches agree on slot numbering. */
wet_rt *rt_for(wet_ilvm *vm, int img) {
    if (img == vm->cur) return rt_get(vm);
    if (img < 0 || img >= vm->nimg) return NULL;
    /* A slot can hold a rt built for ANOTHER image's bytes (a switch/desync wrote the
     * then-current rt into the wrong slot); serving it answers type/field rows from the
     * wrong tables. Validate against the slot's own buffer, as img_switch does. */
    if (vm->img[img].rt && ((wet_rt *)vm->img[img].rt)->for_buf == vm->img[img].buf)
        return (wet_rt *)vm->img[img].rt;
    vm->img[img].rt = NULL;
    int save = vm->cur;
    if (!img_switch(vm, img)) return NULL;
    wet_rt *r = rt_get(vm);
    vm->img[img].rt = r;
    img_switch(vm, save);
    return r;
}

/* Which image's rt->types[] array holds `ty`? The method-table cache is keyed by image, and
 * callers hand it a `ty` from another image's runtime. -1 when `ty` is not a types[] element. */
int img_of_types_ptr(wet_ilvm *vm, const void *ty) {
    if (!vm || !ty) return -1;
    for (int q = 0; q < vm->nimg; q++) {
        wet_rt *r = rt_for(vm, q);
        if (!r || !r->types || r->ntypes <= 0) continue;
        if ((const wet_netmeta_type *)ty >= r->types &&
            (const wet_netmeta_type *)ty < r->types + r->ntypes) return q;
    }
    return -1;
}