/*
 * wet_controls_groupbox.c -- the GroupBox control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_groupbox_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* --------------------------------------------------------------- GroupBox */

static void groupbox_init(WetWidget *w) { ((WetGroupBox *)w->payload)->text = strdup(""); }
static void groupbox_destroy(WetWidget *w) { free(((WetGroupBox *)w->payload)->text); }

static void groupbox_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    WetGroupBox *g = (WetGroupBox *)w->payload;
    int fh = wet_text_height();
    int tw = wet_text_width(g->text);
    if (w->nchildren) {
        WetSize child; child.w = child.h = 0;
        for (int i = 0; i < w->nchildren; i++) {
            WetWidget *c = w->children[i];
            wet_widget_measure(c, avail);
            if (c->desired.w > child.w) child.w = c->desired.w;
            if (c->desired.h > child.h) child.h = c->desired.h;
        }
        *desired = (WetSize){ child.w + 12, child.h + fh + 12 };
    } else {
        *desired = (WetSize){ tw + 12, fh + 12 };
    }
}

static void groupbox_arrange(WetWidget *w, WetRect r) {
    int fh = wet_text_height();
    WetRect inner = (WetRect){ r.x + 6, r.y + fh + 4, r.w - 12, r.h - fh - 10 };
    if (inner.w < 0) inner.w = 0;
    if (inner.h < 0) inner.h = 0;
    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (c->visible) wet_widget_arrange(c, inner);
    }
}

static void groupbox_render(WetWidget *w, WetRender *r) {
    WetGroupBox *g = (WetGroupBox *)w->payload;
    const WetTheme *t = wet_theme_get();
    int fh = wet_text_height();
    int tw = wet_text_width(g->text);
    /* Frame, with a gap behind the caption. */
    wet_r_rect(r, w->rect, (WetRect){ w->rect.x, w->rect.y + fh / 2,
                                      w->rect.w, w->rect.h - fh / 2 }, t->border);
    wet_r_fill(r, w->rect, (WetRect){ w->rect.x + 4, w->rect.y, tw + 6, fh }, t->surface);
    wet_r_text(r, w->rect, w->rect.x + 6, w->rect.y, g->text ? g->text : "", t->text);
    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (c->visible) wet_widget_render(c, r);
    }
}


    static const WetWidgetClass groupbox_cls = {
        "groupbox", WET_CLASS_GROUPBOX, sizeof(WetGroupBox),
        groupbox_init, groupbox_measure, groupbox_arrange, groupbox_render, NULL, groupbox_destroy
    };

void wet_controls_groupbox_register(void) {
    wet_class_register(&groupbox_cls);
}
