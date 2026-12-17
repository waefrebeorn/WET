/*
 * wet_controls_label.c -- the Label control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_label_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ Label */

static void label_init(WetWidget *w) {
    WetLabel *l = (WetLabel *)w->payload;
    l->text  = strdup("");
    l->color = wet_theme_get()->text;
    l->wrap  = false;
}

static void label_destroy(WetWidget *w) {
    free(((WetLabel *)w->payload)->text);
}

static void label_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    WetLabel *l = (WetLabel *)w->payload;
    int fh = wet_text_height();
    if (l->wrap && avail.w > 0) {
        int cell = 6 * wet_theme_get()->font_scale;
        int per  = avail.w / (cell ? cell : 1);
        if (per < 1) per = 1;
        int len  = (int)strlen(l->text ? l->text : "");
        int rows = (len + per - 1) / per;
        if (rows < 1) rows = 1;
        *desired = (WetSize){ avail.w, rows * fh };
    } else {
        *desired = (WetSize){ wet_text_width(l->text), fh };
    }
}

static void label_arrange(WetWidget *w, WetRect r) { (void)w; (void)r; }

static void label_render(WetWidget *w, WetRender *r) {
    WetLabel *l = (WetLabel *)w->payload;
    const WetTheme *t = wet_theme_get();
    WetColor c = w->enabled ? l->color : t->text_dim;
    wet_r_text(r, w->rect, w->rect.x, w->rect.y, l->text ? l->text : "", c);
}


    static const WetWidgetClass label_cls = {
        "label", WET_CLASS_LABEL, sizeof(WetLabel),
        label_init, label_measure, label_arrange, label_render, NULL, label_destroy
    };

void wet_controls_label_register(void) {
    wet_class_register(&label_cls);
}
