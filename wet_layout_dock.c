/*
 * wet_layout_dock.c -- the Dock panel.
 *
 * Pure move from wet_layout.c: the static callbacks and the class vtable are
 * verbatim; only the linkage changed (the vtable is file-local and registered
 * through wet_layout_dock_register()).  The tabcontrol and the accessors stay
 * in wet_layout.c.
 */
#include "wet_internal.h"

#include "wet_layout_common.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ Dock */

static void dock_init(WetWidget *w)    { (void)w; }
static void dock_destroy(WetWidget *w) { (void)w; }

static void dock_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    int left = 0, top = 0, right = 0, bottom = 0, fill_w = 0, fill_h = 0;
    int gap = wet_panel_gap(w);
    bool has_fill = false;

    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (!c->visible) continue;
        WetSize d = measure_child(c, avail);
        switch (c->slot.dock) {
        case WET_DOCK_LEFT:   left  += d.w + gap; break;
        case WET_DOCK_RIGHT:  right += d.w + gap; break;
        case WET_DOCK_TOP:    top   += d.h + gap; break;
        case WET_DOCK_BOTTOM: bottom+= d.h + gap; break;
        default:
            has_fill = true;
            if (d.w > fill_w) fill_w = d.w;
            if (d.h > fill_h) fill_h = d.h;
            break;
        }
    }
    *desired = (WetSize){ left + right + fill_w + (left||right?gap:0),
                           top + bottom + fill_h + (top||bottom?gap:0) };
    (void)has_fill;
}

static void dock_arrange(WetWidget *w, WetRect r) {
    int gap = wet_panel_gap(w);
    int left = r.x, top = r.y;
    int right = r.x + r.w, bottom = r.y + r.h;

    /* First pass: the four edges, in declaration order. */
    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (!c->visible || c->slot.dock == WET_DOCK_NONE || c->slot.dock == WET_DOCK_FILL) continue;
        WetSize d = c->desired;
        WetRect g = WET_RECT_EMPTY;
        switch (c->slot.dock) {
        case WET_DOCK_LEFT:
            g = (WetRect){ left + c->slot.margin_l, top + c->slot.margin_t,
                            d.w - slot_h(c), bottom - top - slot_v(c) };
            left += d.w + gap;
            break;
        case WET_DOCK_RIGHT:
            g = (WetRect){ right - d.w + c->slot.margin_l, top + c->slot.margin_t,
                            d.w - slot_h(c), bottom - top - slot_v(c) };
            right -= d.w + gap;
            break;
        case WET_DOCK_TOP:
            g = (WetRect){ left + c->slot.margin_l, top + c->slot.margin_t,
                            right - left - slot_h(c), d.h - slot_v(c) };
            top += d.h + gap;
            break;
        case WET_DOCK_BOTTOM:
            g = (WetRect){ left + c->slot.margin_l, bottom - d.h + c->slot.margin_t,
                            right - left - slot_h(c), d.h - slot_v(c) };
            bottom -= d.h + gap;
            break;
        default: break;
        }
        if (g.w < 0) g.w = 0;
        if (g.h < 0) g.h = 0;
        wet_widget_arrange(c, g);
    }
    /* Second pass: the fill child takes what is left.  A child with no dock
     * at all fills too -- that is the .NET default, and it is what makes
     * `wet.dock { children = { toolbar, body } }` work without ceremony. */
    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (!c->visible) continue;
        if (c->slot.dock != WET_DOCK_FILL && c->slot.dock != WET_DOCK_NONE) continue;
        wet_widget_arrange(c, (WetRect){ left + c->slot.margin_l, top + c->slot.margin_t,
                                         right - left - slot_h(c), bottom - top - slot_v(c) });
    }
}

static void dock_render(WetWidget *w, WetRender *r) {
    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (c->visible) wet_widget_render(c, r);
    }
}


    static const WetWidgetClass dock_cls = {
        "dock", WET_CLASS_DOCK, sizeof(WetDockPanel),
        dock_init, dock_measure, dock_arrange, dock_render, NULL, dock_destroy
    };

void wet_layout_dock_register(void) {
    wet_class_register(&dock_cls);
}
