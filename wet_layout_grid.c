/*
 * wet_layout_grid.c -- the Grid panel.
 *
 * Pure move from wet_layout.c: the static callbacks and the class vtable are
 * verbatim; only the linkage changed (the vtable is file-local and registered
 * through wet_layout_grid_register()).  The tabcontrol and the accessors stay
 * in wet_layout.c.
 */
#include "wet_internal.h"

#include "wet_layout_common.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ Grid */

static void grid_init(WetWidget *w)    { ((WetGridPanel *)w->payload)->cols = 2; }
static void grid_destroy(WetWidget *w) { (void)w; }

static void grid_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    WetGridPanel *g = (WetGridPanel *)w->payload;
    int cols = g->cols > 0 ? g->cols : 1;
    int rows = g->rows > 0 ? g->rows : 1;
    int gap = wet_panel_gap(w);

    int *cw = (int *)calloc((size_t)cols, sizeof *cw);
    int *rh = (int *)calloc((size_t)rows, sizeof *rh);
    if (!cw || !rh) { free(cw); free(rh); *desired = (WetSize){0,0}; return; }

    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (!c->visible) continue;
        WetSize d = measure_child(c, avail);
        int col = c->slot.grid_col < 0 ? i % cols : c->slot.grid_col;
        int row = c->slot.grid_row < 0 ? i / cols : c->slot.grid_row;
        if (col < 0) col = 0;
        if (col >= cols) col = cols - 1;
        if (row < 0) row = 0;
        if (row >= rows) row = rows - 1;
        if (d.w > cw[col]) cw[col] = d.w;
        if (d.h > rh[row]) rh[row] = d.h;
    }
    int total_w = 0, total_h = 0;
    for (int i = 0; i < cols; i++) total_w += cw[i] + (i ? gap : 0);
    for (int i = 0; i < rows; i++) total_h += rh[i] + (i ? gap : 0);
    free(cw); free(rh);
    *desired = (WetSize){ total_w, total_h };
}

static void grid_arrange(WetWidget *w, WetRect r) {
    WetGridPanel *g = (WetGridPanel *)w->payload;
    int cols = g->cols > 0 ? g->cols : 1;
    int rows = g->rows > 0 ? g->rows : 1;
    int gap = wet_panel_gap(w);

    int *cw = (int *)calloc((size_t)cols, sizeof *cw);
    int *rh = (int *)calloc((size_t)rows, sizeof *rh);
    if (!cw || !rh) { free(cw); free(rh); return; }

    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (!c->visible) continue;
        int col = c->slot.grid_col < 0 ? i % cols : c->slot.grid_col;
        int row = c->slot.grid_row < 0 ? i / cols : c->slot.grid_row;
        if (col < 0) col = 0;
        if (col >= cols) col = cols - 1;
        if (row < 0) row = 0;
        if (row >= rows) row = rows - 1;
        if (c->desired.w > cw[col]) cw[col] = c->desired.w;
        if (c->desired.h > rh[row]) rh[row] = c->desired.h;
    }

    int *x = (int *)calloc((size_t)cols, sizeof *x);
    int *y = (int *)calloc((size_t)rows, sizeof *y);
    if (!x || !y) { free(cw); free(rh); free(x); free(y); return; }
    int acc = r.x;
    for (int i = 0; i < cols; i++) { x[i] = acc; acc += cw[i] + gap; }
    acc = r.y;
    for (int i = 0; i < rows; i++) { y[i] = acc; acc += rh[i] + gap; }

    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (!c->visible) continue;
        int col = c->slot.grid_col < 0 ? i % cols : c->slot.grid_col;
        int row = c->slot.grid_row < 0 ? i / cols : c->slot.grid_row;
        if (col < 0) col = 0;
        if (col >= cols) col = cols - 1;
        if (row < 0) row = 0;
        if (row >= rows) row = rows - 1;
        int cw2 = cw[col] - slot_h(c);
        int ch2 = rh[row] - slot_v(c);
        if (cw2 < 0) cw2 = 0;
        if (ch2 < 0) ch2 = 0;
        wet_widget_arrange(c, (WetRect){ x[col] + c->slot.margin_l,
                                         y[row] + c->slot.margin_t, cw2, ch2 });
    }
    free(cw); free(rh); free(x); free(y);
}

static void grid_render(WetWidget *w, WetRender *r) {
    for (int i = 0; i < w->nchildren; i++) {
        WetWidget *c = w->children[i];
        if (c->visible) wet_widget_render(c, r);
    }
}


    static const WetWidgetClass grid_cls = {
        "grid", WET_CLASS_GRID, sizeof(WetGridPanel),
        grid_init, grid_measure, grid_arrange, grid_render, NULL, grid_destroy
    };

void wet_layout_grid_register(void) {
    wet_class_register(&grid_cls);
}
