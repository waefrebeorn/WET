/*
 * wet_controls_progress.c -- the Progress control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_progress_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* -------------------------------------------------------------- Progress */

static void progress_init(WetWidget *w) {
    WetProgress *p = (WetProgress *)w->payload;
    p->maximum = 100;
    p->minimum = 0;
    p->value   = 0;
}

static void progress_destroy(WetWidget *w) { (void)w; }

static void progress_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    (void)w; (void)avail;
    *desired = (WetSize){ 120, wet_text_height() + 2 };
}

static void progress_arrange(WetWidget *w, WetRect r) { (void)w; (void)r; }

static void progress_render(WetWidget *w, WetRender *r) {
    WetProgress *p = (WetProgress *)w->payload;
    const WetTheme *t = wet_theme_get();
    wet_r_sunken(r, w->rect, w->rect, t->sunken);
    int range = p->maximum - p->minimum;
    if (range <= 0) range = 1;
    int v = p->value - p->minimum;
    if (v < 0) v = 0;
    if (v > range) v = range;
    int fill_w = (w->rect.w - 4) * v / range;
    if (fill_w > 0)
        wet_r_fill(r, w->rect, (WetRect){ w->rect.x + 2, w->rect.y + 2,
                                          fill_w, w->rect.h - 4 },
                   w->enabled ? t->accent : t->border);
}


    static const WetWidgetClass progress_cls = {
        "progress", WET_CLASS_PROGRESS, sizeof(WetProgress),
        progress_init, progress_measure, progress_arrange, progress_render, NULL, progress_destroy
    };

void wet_controls_progress_register(void) {
    wet_class_register(&progress_cls);
}
