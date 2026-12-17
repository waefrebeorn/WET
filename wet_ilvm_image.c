/* wet_ilvm_image.c -- the interpreter's image loader entry.
 *
 * wet_ilvm.c keeps the interpreter loop, the BCL type implementations and the reflection
 * surface. The pieces that move here are the loader entry itself: img_seed plants the first
 * image (static, called only by wet_ilvm_add_image) and wet_ilvm_add_image appends an image,
 * stamps the Microsoft.CSharp binder flag and bumps wet_cache_gen so every pointer-keyed cache
 * is invalidated. Both touch only wet_ilvm fields, img_reserve (wet_ilvm_loader.c) and
 * wet_netmeta_assembly_name (wet_netmeta.h) -- header-declared things and the VM layout, so the
 * module has no dependency on wet_ilvm.c's interpreter state.
 */
#include <string.h>

#include "wet_ilvm_internal.h"

/* Seed the growable image table with the image the VM was constructed with. Called only from
 * wet_ilvm_add_image, which is why it stays static here. */
static void img_seed(wet_ilvm *vm) {
    if (vm->nimg) return;
    if (!img_reserve(vm)) return;   /* slot 0 is written below: the table is growable now, not inline */
    vm->img[0].buf = vm->buf;
    vm->img[0].len = vm->len;

    vm->nimg = 1;
    vm->cur = 0;
}

/* The growable image table, its swap and the image-of-a-types-pointer lookup live in
 * wet_ilvm_loader.c; this is the loader entry that appends to it. A new image means new bytes,
 * possibly at an address a previous program's bytes had: every pointer-keyed cache in wet_ilvm.c
 * is stale from here (wet_cache_gen). wet_netmeta's buffer-keyed tables are NOT reset here any
 * more: within one VM every buffer stays alive in vm->img/vm->loaded until wet_ilvm_free, so the
 * entries remain valid, and wiping them on every assembly load forced binder priming to rebuild
 * mscorlib's 3,360-row type table per synth image (gdb-sampled). The reset belongs at the program
 * boundary: run_one in the batch runner and wet_ilvm_free below. */
int wet_ilvm_add_image(wet_ilvm *vm, const uint8_t *buf, size_t len) {
    if (!vm || !buf || !len) return -1;
    img_seed(vm);
    wet_cache_gen++;
    /* g_ngrec is NOT reset here (was): generic records name this VM's image indices, which
     * add_image only appends to -- but LIVE 0xF0 tokens in targ/objgen records minted before
     * an assembly load dangle the moment the table resets under them (measured on
     * gtest-etree-03: targ[0]=0xF0000001 with g_ngrec==1 after System.Core loaded). The reset
     * belongs at VM free, with the other per-VM tables. */
    if (!img_reserve(vm)) return -1;
    vm->img[vm->nimg].buf = buf;
    vm->img[vm->nimg].len = len;
    vm->img[vm->nimg].rt = NULL;
    /* The C# dynamic binder is recognised by its own assembly, because what makes it unusable here
     * is not a missing intrinsic: it builds a symbol table for every type in mscorlib before it
     * dispatches anything. Measured on dtest-005: 4 minutes, 18,322 interpreted calls, 193
     * dictionary inserts -- hours per program once the whole framework is in. Its IL must not run
     * until there is a way to run it in reasonable time, and a run killed halfway produces output
     * that DIFFERS, which is a wrong value. See docs/net-parity.md, "the dynamic binder". */
    vm->img[vm->nimg].binder = 0;
    {
        char an[WET_NET_NAME_MAX];
        an[0] = 0;
        if (wet_netmeta_assembly_name(buf, len, an, sizeof an) && !strcmp(an, "Microsoft.CSharp"))
            vm->img[vm->nimg].binder = 1;
    }
    return vm->nimg++;
}