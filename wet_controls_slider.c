/*
 * wet_controls_slider.c -- the Slider control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_slider_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------- Slider */

static void slider_init(WetWidget *w) {
    WetSlider *s = (WetSlider *)w->payload;
    s->minimum = 0; s->maximum = 100; s->value = 0; s->step = 1;
}

static void slider_destroy(WetWidget *w) { (void)w; }

static void slider_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    (void)w; (void)avail;
    *desired = (WetSize){ 120, wet_text_height() + 2 };
}

static void slider_arrange(WetWidget *w, WetRect r) { (void)w; (void)r; }

static void slider_render(WetWidget *w, WetRender *r) {
    WetSlider *s = (WetSlider *)w->payload;
    const WetTheme *t = wet_theme_get();
    int mid = w->rect.y + w->rect.h / 2;
    wet_r_rect(r, w->rect, (WetRect){ w->rect.x + 4, mid, w->rect.w - 8, 1 }, t->border_shade);
    int range = s->maximum - s->minimum;
    if (range <= 0) range = 1;
    int frac = (s->value - s->minimum) * (w->rect.w - 20) / range;
    int tx = w->rect.x + 8 + frac;
    WetRect thumb = (WetRect){ tx - 4, mid - 6, 8, 12 };
    wet_r_raised(r, w->rect, thumb, w->enabled ? t->surface : t->window);
}

static int slider_input(WetWidget *w, const void *ev) {
    const WetEvent *e = (const WetEvent *)ev;
    if (e->kind != WET_EVENT_CLICK) return 0;
    WetSlider *s = (WetSlider *)w->payload;
    int range = s->maximum - s->minimum;
    if (range <= 0) return 0;
    int frac = (e->x - w->rect.x - 8) * range / (w->rect.w - 20);
    int v = s->minimum + frac;
    if (v < s->minimum) v = s->minimum;
    if (v > s->maximum) v = s->maximum;
    if (v == s->value) return 0;
    s->value = v;
    WetEvent out; memset(&out, 0, sizeof out);
    out.kind = WET_EVENT_CHANGE; out.widget = w; out.target = w;
    out.value = v;
    wet_dispatch(w->app, w, &out);
    return 1;
}


    static const WetWidgetClass slider_cls = {
        "slider", WET_CLASS_SLIDER, sizeof(WetSlider),
        slider_init, slider_measure, slider_arrange, slider_render, slider_input, slider_destroy
    };

void wet_controls_slider_register(void) {
    wet_class_register(&slider_cls);
}
