/*
 * wet_controls_listview.c -- the Listview control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_listview_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* -------------------------------------------------------------- Listview */

static int lv_col_w(WetListView *l, int c) {
    if (l->col_widths && l->col_widths[c] > 0) return l->col_widths[c];
    int w = 0;
    if (l->col_titles) w = wet_text_width(l->col_titles[c]);
    for (int r = 0; r < l->nrows; r++) {
        const char *cell = l->cells[r * l->ncols + c];
        int cw = cell ? wet_text_width(cell) : 0;
        if (cw > w) w = cw;
    }
    return w + 8;
}
static int lv_total_w(WetListView *l) {
    int t = 0; for (int c = 0; c < l->ncols; c++) t += lv_col_w(l, c); return t;
}
static void listview_init(WetWidget *w) {
    WetListView *l = (WetListView *)w->payload;
    l->ncols = 0; l->nrows = 0; l->selected = -1; l->scroll = 0;
    l->col_titles = NULL; l->col_widths = NULL; l->cells = NULL;
}
static void listview_destroy(WetWidget *w) {
    WetListView *l = (WetListView *)w->payload;
    if (l->cells) { for (int i = 0; i < l->nrows * l->ncols; i++) free(l->cells[i]); free(l->cells); }
    if (l->col_titles) { for (int c = 0; c < l->ncols; c++) free(l->col_titles[c]); free(l->col_titles); }
    free(l->col_widths);
}
static void listview_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    WetListView *l = (WetListView *)w->payload;
    const WetTheme *t = wet_theme_get();
    int fh = wet_text_height(); int hdr = fh + 2;
    int rows = l->nrows > 0 ? l->nrows : 4;
    int total = lv_total_w(l) + 6;
    if (avail.w > 0 && total > avail.w) total = avail.w;
    *desired = (WetSize){ total, hdr + rows * fh + t->font_scale * 2 };
}
static void listview_arrange(WetWidget *w, WetRect r) { (void)w; (void)r; }
static void listview_render(WetWidget *w, WetRender *r) {
    WetListView *l = (WetListView *)w->payload;
    const WetTheme *t = wet_theme_get();
    int fh = wet_text_height(); int hdr = fh + 2;
    wet_r_sunken(r, w->rect, w->rect, t->sunken);
    int *xs = malloc(sizeof(int) * (l->ncols > 0 ? l->ncols : 1));
    int x = w->rect.x + 2;
    for (int c = 0; c < l->ncols; c++) { xs[c] = x; x += lv_col_w(l, c); }
    wet_r_fill(r, w->rect, (WetRect){ w->rect.x + 1, w->rect.y + 1, w->rect.w - 2, hdr }, t->sunken);
    for (int c = 0; c < l->ncols; c++) {
        const char *title = l->col_titles ? l->col_titles[c] : "";
        if (title && *title) wet_r_text(r, w->rect, xs[c] + 2, w->rect.y + 2, title, t->text);
    }
    int top = w->rect.y + hdr;
    for (int row = l->scroll; row < l->nrows; row++) {
        int y = top + (row - l->scroll) * fh;
        if (y + fh > w->rect.y + w->rect.h) break;
        if (row == l->selected)
            wet_r_fill(r, w->rect, (WetRect){ w->rect.x + 1, y, w->rect.w - 2, fh }, t->selection);
        for (int c = 0; c < l->ncols; c++) {
            const char *cell = l->cells[row * l->ncols + c];
            if (!cell) continue;
            wet_r_text(r, w->rect, xs[c] + 2, y, cell, row == l->selected ? t->selection_text : t->text);
        }
    }
    free(xs);
}
static int listview_input(WetWidget *w, const void *ev) {
    const WetEvent *e = (const WetEvent *)ev;
    if (e->kind != WET_EVENT_CLICK) return 0;
    WetListView *l = (WetListView *)w->payload;
    int fh = wet_text_height(); int hdr = fh + 2;
    int y = e->y - (w->rect.y + hdr);
    if (y < 0) return 0;
    int row = y / fh + l->scroll;
    if (row < 0 || row >= l->nrows) return 0;
    if (l->selected == row) return 0;
    l->selected = row;
    WetEvent out; memset(&out, 0, sizeof out);
    out.kind = WET_EVENT_SELECT; out.widget = w; out.target = w; out.value = row;
    wet_dispatch(w->app, w, &out);
    return 1;
}
/* accessors */
int wet_listview_ncols(WetWidget *w) { return (w && w->cls->id == WET_CLASS_LISTVIEW) ? ((WetListView *)w->payload)->ncols : 0; }
int wet_listview_nrows(WetWidget *w) { return (w && w->cls->id == WET_CLASS_LISTVIEW) ? ((WetListView *)w->payload)->nrows : 0; }
const char *wet_listview_title(WetWidget *w, int c) {
    if (!(w && w->cls->id == WET_CLASS_LISTVIEW)) return NULL;
    WetListView *l = (WetListView *)w->payload;
    return (c >= 0 && c < l->ncols) ? l->col_titles[c] : NULL;
}
const char *wet_listview_cell(WetWidget *w, int row, int col) {
    if (!(w && w->cls->id == WET_CLASS_LISTVIEW)) return NULL;
    WetListView *l = (WetListView *)w->payload;
    if (row < 0 || row >= l->nrows || col < 0 || col >= l->ncols) return NULL;
    return l->cells[row * l->ncols + col];
}
int wet_listview_selected(WetWidget *w) { return (w && w->cls->id == WET_CLASS_LISTVIEW) ? ((WetListView *)w->payload)->selected : -1; }
void wet_listview_set_selected(WetWidget *w, int row) {
    if (!(w && w->cls->id == WET_CLASS_LISTVIEW)) return;
    WetListView *l = (WetListView *)w->payload;
    l->selected = (row >= 0 && row < l->nrows) ? row : -1;
}
/* Takes ownership of flat (nrows*ncols) and titles (ncols). */
void wet_listview_set_table(WetWidget *w, char **flat, int nrows, int ncols, char **titles) {
    if (!(w && w->cls->id == WET_CLASS_LISTVIEW)) {
        if (flat) { for (int i = 0; i < (nrows>0?nrows:0)*(ncols>0?ncols:0); i++) free(flat[i]); free(flat); }
        if (titles) { for (int c = 0; c < ncols; c++) free(titles[c]); free(titles); }
        return;
    }
    WetListView *l = (WetListView *)w->payload;
    if (l->cells) { for (int i = 0; i < l->nrows * l->ncols; i++) free(l->cells[i]); free(l->cells); }
    if (l->col_titles) { for (int c = 0; c < l->ncols; c++) free(l->col_titles[c]); free(l->col_titles); }
    free(l->col_widths);
    l->cells = flat; l->nrows = nrows; l->ncols = ncols; l->col_titles = titles; l->col_widths = NULL;
    if (l->selected >= l->nrows) l->selected = l->nrows > 0 ? l->nrows - 1 : -1;
}

static const WetWidgetClass listview_cls = {
    "listview", WET_CLASS_LISTVIEW, sizeof(WetListView),
    listview_init, listview_measure, listview_arrange, listview_render, listview_input, listview_destroy
};

void wet_controls_listview_register(void) {
    wet_class_register(&listview_cls);
}
