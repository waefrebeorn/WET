/*
 * wet_layout_canvas.c -- the Canvas panel.
 *
 * Pure move from wet_layout.c: the static callbacks and the class vtable are
 * verbatim; only the linkage changed (the vtable is file-local and registered
 * through wet_layout_canvas_register()).  The tabcontrol and the accessors stay
 * in wet_layout.c.
 */
#include "wet_internal.h"

#include "wet_layout_common.h"

#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- Canvas */

static void canvas_init(WetWidget *w)    { (void)w; }
static void canvas_destroy(WetWidget *w) { (void)w; }

static void canvas_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    int maxw = 0, maxh = 0;
    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (!c->visible) continue;
        WetSize d = measure_child(c, avail);
        int x2 = c->slot.canvas_left + d.w;
        int y2 = c->slot.canvas_top  + d.h;
        if (x2 > maxw) maxw = x2;
        if (y2 > maxh) maxh = y2;
    }
    *desired = (WetSize){ maxw, maxh };
}

static void canvas_arrange(WetWidget *w, WetRect r) {
    (void)r;
    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (!c->visible) continue;
        int cw, ch;
        if (c->slot.size_set) {
            cw = c->slot.size_w;
            ch = c->slot.size_h;
        } else {
            cw = c->desired.w - slot_h(c);
            ch = c->desired.h - slot_v(c);
        }
        if (cw < 0) cw = 0;
        if (ch < 0) ch = 0;
        wet_widget_arrange(c, (WetRect){ c->slot.canvas_left + c->slot.margin_l,
                                         c->slot.canvas_top  + c->slot.margin_t,
                                         cw, ch });
    }
}

static void canvas_render(WetWidget *w, WetRender *r) {
    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (c->visible) wet_widget_render(c, r);
    }
}


    static const WetWidgetClass canvas_cls = {
        "canvas", WET_CLASS_CANVAS, sizeof(WetCanvasPanel),
        canvas_init, canvas_measure, canvas_arrange, canvas_render, NULL, canvas_destroy
    };

void wet_layout_canvas_register(void) {
    wet_class_register(&canvas_cls);
}
