/*
 * wet_layout_common.c -- the panel helpers shared by the layout modules.
 *
 * Pure move from wet_layout.c: wet_panel_gap, slot_h, slot_v and measure_child
 * were file-static there.  They are shared by the stack, dock, canvas and grid
 * modules (and tabcontrol still uses measure_child), so they move here with
 * external linkage.  No logic changed.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* --------------------------------------------------------------- helpers */

int wet_panel_gap(const WetWidget *w) {
    (void)w;
    return 4;
}

/* Sum a child's margins, so a panel can add them without knowing the type. */
int slot_h(const WetWidget *c) {
    return c->slot.margin_l + c->slot.margin_r;
}
int slot_v(const WetWidget *c) {
    return c->slot.margin_t + c->slot.margin_b;
}

/* Desired size of one child, clamped to what is available. */
WetSize measure_child(WetWidget *c, WetSize avail) {
    if (!c->visible) return (WetSize){0, 0};
    WetSize want = avail;
    if (want.w > 0) want.w -= slot_h(c);
    if (want.h > 0) want.h -= slot_v(c);
    c->cls->measure(c, want, &c->desired);
    WetSize d = c->desired;
    d.w += slot_h(c);
    d.h += slot_v(c);
    if (d.w < slot_h(c)) d.w = slot_h(c);
    if (d.h < slot_v(c)) d.h = slot_v(c);
    return d;
}
