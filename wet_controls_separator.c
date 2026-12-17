/*
 * wet_controls_separator.c -- the Separator control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_separator_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------- Separator */

static void separator_init(WetWidget *w) { ((WetSeparator *)w->payload)->vertical = false; }
static void separator_destroy(WetWidget *w) { (void)w; }

static void separator_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    (void)avail;
    bool vert = ((WetSeparator *)w->payload)->vertical;
    *desired = vert ? (WetSize){ 2, 0 } : (WetSize){ 0, 2 };
}

static void separator_arrange(WetWidget *w, WetRect r) { (void)w; (void)r; }

static void separator_render(WetWidget *w, WetRender *r) {
    const WetTheme *t = wet_theme_get();
    if (((WetSeparator *)w->payload)->vertical) {
        wet_r_rect(r, w->rect, (WetRect){ w->rect.x, w->rect.y, 1, w->rect.h }, t->border_shade);
        wet_r_rect(r, w->rect, (WetRect){ w->rect.x + 1, w->rect.y, 1, w->rect.h }, t->border_lit);
    } else {
        wet_r_rect(r, w->rect, (WetRect){ w->rect.x, w->rect.y, w->rect.w, 1 }, t->border_shade);
        wet_r_rect(r, w->rect, (WetRect){ w->rect.x, w->rect.y + 1, w->rect.w, 1 }, t->border_lit);
    }
}


    static const WetWidgetClass separator_cls = {
        "separator", WET_CLASS_SEPARATOR, sizeof(WetSeparator),
        separator_init, separator_measure, separator_arrange, separator_render, NULL, separator_destroy
    };

void wet_controls_separator_register(void) {
    wet_class_register(&separator_cls);
}
