/*
 * wet_controls_button.c -- the Button control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_button_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------- Button */

static void button_init(WetWidget *w) {
    WetButton *b = (WetButton *)w->payload;
    b->text  = strdup("");
    b->color = wet_theme_get()->text;
}

static void button_destroy(WetWidget *w) { free(((WetButton *)w->payload)->text); }

static void button_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    (void)avail;
    WetButton *b = (WetButton *)w->payload;
    const WetTheme *t = wet_theme_get();
    int tw = wet_text_width(b->text);
    int th = wet_text_height();
    int pad = 4 + (b->default_button ? 4 : 0);
    *desired = (WetSize){ tw + pad * 2 + t->font_scale * 2, th + pad * 2 };
}

static void button_arrange(WetWidget *w, WetRect r) { (void)w; (void)r; }

static void button_render(WetWidget *w, WetRender *r) {
    WetButton *b = (WetButton *)w->payload;
    const WetTheme *t = wet_theme_get();
    bool hot = w->focused;
    WetColor face = w->enabled ? t->surface : t->window;
    wet_r_raised(r, w->rect, w->rect, face);
    if (b->default_button)
        wet_r_rect(r, w->rect, (WetRect){ w->rect.x + 2, w->rect.y + 2,
                                          w->rect.w - 4, w->rect.h - 4 }, t->border);
    if (hot) wet_r_rect(r, w->rect, (WetRect){ w->rect.x + 3, w->rect.y + 3,
                                              w->rect.w - 6, w->rect.h - 6 }, t->accent);
    WetColor c = w->enabled ? (hot ? t->accent_text : b->color) : t->text_dim;
    int tw = wet_text_width(b->text);
    int th = wet_text_height();
    int tx = w->rect.x + (w->rect.w - tw) / 2;
    int ty = w->rect.y + (w->rect.h - th) / 2;
    wet_r_text(r, w->rect, tx, ty, b->text ? b->text : "", c);
}

static int button_input(WetWidget *w, const void *ev) {
    const WetEvent *e = (const WetEvent *)ev;
    if (e->kind == WET_EVENT_CLICK || e->kind == WET_EVENT_KEYDOWN) {
        WetEvent out; memset(&out, 0, sizeof out);
        out.kind = WET_EVENT_CLICK; out.widget = w; out.target = w;
        wet_dispatch(w->app, w, &out);
        return 1;
    }
    return 0;
}


    static const WetWidgetClass button_cls = {
        "button", WET_CLASS_BUTTON, sizeof(WetButton),
        button_init, button_measure, button_arrange, button_render, button_input, button_destroy
    };

void wet_controls_button_register(void) {
    wet_class_register(&button_cls);
}
