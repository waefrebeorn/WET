/*
 * wet_controls_listbox.c -- the ListBox control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_listbox_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- ListBox */

static void listbox_init(WetWidget *w) {
    WetListBox *l = (WetListBox *)w->payload;
    l->selected = -1;
}

static void listbox_destroy(WetWidget *w) {
    WetListBox *l = (WetListBox *)w->payload;
    for (int i = 0; i < l->nitems; i++) free(l->items[i]);
    free(l->items);
}

static void listbox_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    WetListBox *l = (WetListBox *)w->payload;
    const WetTheme *t = wet_theme_get();
    int fh = wet_text_height();
    int rows = l->nitems > 0 ? l->nitems : 4;
    int widest = 0;
    for (int i = 0; i < l->nitems; i++) {
        int iw = wet_text_width(l->items[i]);
        if (iw > widest) widest = iw;
    }
    int want = widest + fh * 2;
    if (avail.w > 0 && want > avail.w) want = avail.w;
    *desired = (WetSize){ want, rows * fh + t->font_scale * 2 };
}

static void listbox_arrange(WetWidget *w, WetRect r) { (void)w; (void)r; }

static void listbox_render(WetWidget *w, WetRender *r) {
    WetListBox *l = (WetListBox *)w->payload;
    const WetTheme *t = wet_theme_get();
    wet_r_sunken(r, w->rect, w->rect, t->sunken);
    int fh = wet_text_height();
    WetRect inner = (WetRect){ w->rect.x + 2, w->rect.y + 2,
                                w->rect.w - 4, w->rect.h - 4 };
    for (int i = 0; i < l->nitems; i++) {
        int y = inner.y + i * fh - l->scroll;
        if (y + fh < inner.y || y > inner.y + inner.h) continue;
        if (i == l->selected) {
            wet_r_fill(r, w->rect, (WetRect){ inner.x, y, inner.w, fh }, t->selection);
            wet_r_text(r, w->rect, inner.x + 2, y, l->items[i], t->selection_text);
        } else {
            wet_r_text(r, w->rect, inner.x + 2, y, l->items[i], t->text);
        }
    }
}

static int listbox_input(WetWidget *w, const void *ev) {
    const WetEvent *e = (const WetEvent *)ev;
    if (e->kind != WET_EVENT_CLICK) return 0;
    WetListBox *l = (WetListBox *)w->payload;
    int fh = wet_text_height();
    int inner_y = w->rect.y + 2;
    int idx = (e->y - inner_y) / fh + l->scroll;
    if (idx < 0 || idx >= l->nitems) return 0;
    if (l->selected == idx) return 0;
    l->selected = idx;
    WetEvent out; memset(&out, 0, sizeof out);
    out.kind = WET_EVENT_SELECT; out.widget = w; out.target = w;
    out.value = idx;
    wet_dispatch(w->app, w, &out);
    return 1;
}



    static const WetWidgetClass listbox_cls = {
        "listbox", WET_CLASS_LISTBOX, sizeof(WetListBox),
        listbox_init, listbox_measure, listbox_arrange, listbox_render, listbox_input, listbox_destroy
    };

void wet_controls_listbox_register(void) {
    wet_class_register(&listbox_cls);
}
