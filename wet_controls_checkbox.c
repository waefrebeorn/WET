/*
 * wet_controls_checkbox.c -- the CheckBox control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_checkbox_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* --------------------------------------------------------------- CheckBox */

static void checkbox_init(WetWidget *w) {
    WetCheckBox *c = (WetCheckBox *)w->payload;
    c->text = strdup("");
}

static void checkbox_destroy(WetWidget *w) { free(((WetCheckBox *)w->payload)->text); }

static void checkbox_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    (void)avail;
    WetCheckBox *c = (WetCheckBox *)w->payload;
    int box = wet_text_height();
    int tw  = wet_text_width(c->text);
    *desired = (WetSize){ box + 4 + tw, box };
}

static void checkbox_arrange(WetWidget *w, WetRect r) { (void)w; (void)r; }

static void checkbox_render(WetWidget *w, WetRender *r) {
    WetCheckBox *c = (WetCheckBox *)w->payload;
    const WetTheme *t = wet_theme_get();
    int fh = wet_text_height();
    int box = fh;
    WetRect b = (WetRect){ w->rect.x, w->rect.y + (w->rect.h - box) / 2, box, box };
    wet_r_sunken(r, w->rect, b, t->sunken);
    if (c->checked) {
        WetColor m = w->enabled ? t->text : t->text_dim;
        wet_r_rect(r, w->rect, (WetRect){ b.x + 2, b.y + 2, b.w - 4, 1 }, m);
        wet_r_rect(r, w->rect, (WetRect){ b.x + 2, b.y + 2, 1, b.h - 4 }, m);
        wet_r_rect(r, w->rect, (WetRect){ b.x + 2, b.y + b.h / 2 - 1, b.w - 4, 2 }, m);
        wet_r_rect(r, w->rect, (WetRect){ b.x + b.w / 2 - 1, b.y + 2, 2, b.h - 4 }, m);
    }
    WetColor col = w->enabled ? t->text : t->text_dim;
    wet_r_text(r, w->rect, b.x + box + 4, w->rect.y + (w->rect.h - fh) / 2,
               c->text ? c->text : "", col);
}

static int checkbox_input(WetWidget *w, const void *ev) {
    const WetEvent *e = (const WetEvent *)ev;
    if (e->kind != WET_EVENT_CLICK) return 0;
    WetCheckBox *c = (WetCheckBox *)w->payload;
    c->checked = !c->checked;
    WetEvent out; memset(&out, 0, sizeof out);
    out.kind = WET_EVENT_CHANGE; out.widget = w; out.target = w;
    out.value = c->checked;
    wet_dispatch(w->app, w, &out);
    return 1;
}


    static const WetWidgetClass checkbox_cls = {
        "checkbox", WET_CLASS_CHECKBOX, sizeof(WetCheckBox),
        checkbox_init, checkbox_measure, checkbox_arrange, checkbox_render, checkbox_input, checkbox_destroy
    };

void wet_controls_checkbox_register(void) {
    wet_class_register(&checkbox_cls);
}
