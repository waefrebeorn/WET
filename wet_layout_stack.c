/*
 * wet_layout_stack.c -- the Stack panel.
 *
 * Pure move from wet_layout.c: the static callbacks and the class vtable are
 * verbatim; only the linkage changed (the vtable is file-local and registered
 * through wet_layout_stack_register()).  The tabcontrol and the accessors stay
 * in wet_layout.c.
 */
#include "wet_internal.h"

#include "wet_layout_common.h"

#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------- Stack */

static void stack_init(WetWidget *w) {
    WetStack *s = (WetStack *)w->payload;
    s->orient = WET_ORIENT_VERTICAL;
    s->spacing = wet_panel_gap(w);   /* 0 is a real value: no gap */
}
static void stack_destroy(WetWidget *w)   { (void)w; }

static void stack_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    WetStack *s = (WetStack *)w->payload;
    int gap = s->spacing;
    int along = 0, across = 0;

    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        WetSize d = measure_child(c, avail);
        if (!c->visible) continue;
        if (s->orient == WET_ORIENT_VERTICAL) {
            along += d.h;
            if (d.w > across) across = d.w;
        } else {
            along += d.w;
            if (d.h > across) across = d.h;
        }
        if (i) along += gap;
    }
    *desired = (s->orient == WET_ORIENT_VERTICAL)
             ? (WetSize){ across, along }
             : (WetSize){ along, across };
}

static void stack_arrange(WetWidget *w, WetRect r) {
    WetStack *s = (WetStack *)w->payload;
    int gap = s->spacing;
    int pos = (s->orient == WET_ORIENT_VERTICAL) ? r.y : r.x;

    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (!c->visible) continue;
        WetSize d = c->desired;
        if (s->orient == WET_ORIENT_VERTICAL) {
            int x = r.x + c->slot.margin_l;
            int cw = r.w - slot_h(c);
            if (cw < 0) cw = 0;
            int ch = d.h - slot_v(c);
            if (ch < 0) ch = 0;
            if (s->expand || c->expand_v) ch = r.h - (pos - r.y) - slot_v(c);
            if (ch < 0) ch = 0;
            int y = pos + c->slot.margin_t;
            if (c->slot.valign == 1) y += (r.h - ch) / 2;
            if (c->slot.valign == 2) y += (r.h - ch) - slot_v(c);
            wet_widget_arrange(c, (WetRect){ x, y, cw, ch });
            pos += d.h + gap;
        } else {
            int y = r.y + c->slot.margin_t;
            int ch = r.h - slot_v(c);
            if (ch < 0) ch = 0;
            int cw = d.w - slot_h(c);
            if (cw < 0) cw = 0;
            if (s->expand || c->expand_h) cw = r.w - (pos - r.x) - slot_h(c);
            if (cw < 0) cw = 0;
            int x = pos + c->slot.margin_l;
            if (c->slot.halign == 1) x += (r.w - cw) / 2;
            if (c->slot.halign == 2) x += (r.w - cw) - slot_h(c);
            wet_widget_arrange(c, (WetRect){ x, y, cw, ch });
            pos += d.w + gap;
        }
    }
}

static void stack_render(WetWidget *w, WetRender *r) {
    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (c->visible) wet_widget_render(c, r);
    }
}


    static const WetWidgetClass stack_cls = {
        "stack", WET_CLASS_STACK, sizeof(WetStack),
        stack_init, stack_measure, stack_arrange, stack_render, NULL, stack_destroy
    };

void wet_layout_stack_register(void) {
    wet_class_register(&stack_cls);
}
