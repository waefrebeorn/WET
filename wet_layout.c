/*
 * wet_layout.c -- the panels: Stack, Dock, Canvas, Grid.
 *
 * Every panel runs the same two passes.  measure() asks each child for its
 * desired size and combines them; arrange() hands out the real rects.  A
 * panel never touches a control's pixels -- that separation is what lets a
 * .wet script reflow at any window size without moving a single widget by
 * hand.
 *
 * The stack, dock, canvas and grid panels live in their own
 * wet_layout_<name>.c modules; this file keeps the tabcontrol, the accessors
 * and the registration glue.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "wet_layout_common.h"

/* The per-container modules (wet_layout_stack.c etc.) register their classes. */
void wet_layout_stack_register(void);
void wet_layout_dock_register(void);
void wet_layout_canvas_register(void);
void wet_layout_grid_register(void);

/* ------------------------------------------------------------- accessors */

WetOrient wet_stack_orient(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_STACK) ? ((WetStack *)w->payload)->orient
                                                : WET_ORIENT_VERTICAL;
}
void wet_stack_set_orient(WetWidget *w, WetOrient o) {
    if (w && w->cls->id == WET_CLASS_STACK) ((WetStack *)w->payload)->orient = o;
}
int  wet_stack_spacing(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_STACK) ? ((WetStack *)w->payload)->spacing : 0;
}
void wet_stack_set_spacing(WetWidget *w, int px) {
    if (w && w->cls->id == WET_CLASS_STACK) ((WetStack *)w->payload)->spacing = px;
}
bool wet_stack_expand(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_STACK) ? ((WetStack *)w->payload)->expand : false;
}
void wet_stack_set_expand(WetWidget *w, bool on) {
    if (w && w->cls->id == WET_CLASS_STACK) ((WetStack *)w->payload)->expand = on;
}

WetDock wet_dock_get(const WetWidget *child) {
    return child ? child->slot.dock : WET_DOCK_NONE;
}
void wet_dock_set(WetWidget *child, WetDock dock) {
    if (child) child->slot.dock = dock;
}

int  wet_canvas_left(const WetWidget *child) { return child ? child->slot.canvas_left : 0; }
int  wet_canvas_top (const WetWidget *child) { return child ? child->slot.canvas_top  : 0; }
void wet_canvas_set_left(WetWidget *child, int x) { if (child) child->slot.canvas_left = x; }
void wet_canvas_set_top (WetWidget *child, int y) { if (child) child->slot.canvas_top  = y; }

/* An explicit designer size.  Without this the canvas sizes a control from its
 * own measured content, which is right for flowing layouts and wrong for a form
 * designer that places a button at exactly 100x28. */
void wet_canvas_set_size(WetWidget *child, int w, int h) {
    if (!child) return;
    child->slot.size_set = true;
    child->slot.size_w = w;
    child->slot.size_h = h;
}
void wet_canvas_size(const WetWidget *child, int *w, int *h) {
    if (w) *w = 0;
    if (h) *h = 0;
    if (!child) return;
    if (child->slot.size_set) {
        if (w) *w = child->slot.size_w;
        if (h) *h = child->slot.size_h;
    } else {
        if (w) *w = child->desired.w;
        if (h) *h = child->desired.h;
    }
}

int  wet_grid_col(const WetWidget *child) { return child ? child->slot.grid_col : 0; }
int  wet_grid_row(const WetWidget *child) { return child ? child->slot.grid_row : 0; }
void wet_grid_set_col(WetWidget *child, int c) { if (child) child->slot.grid_col = c; }
void wet_grid_set_row(WetWidget *child, int r) { if (child) child->slot.grid_row = r; }
int  wet_grid_columns(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_GRID) ? ((WetGridPanel *)w->payload)->cols : 0;
}
int  wet_grid_rows(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_GRID) ? ((WetGridPanel *)w->payload)->rows : 0;
}
void wet_grid_set_columns(WetWidget *w, int n) {
    if (w && w->cls->id == WET_CLASS_GRID && n > 0) ((WetGridPanel *)w->payload)->cols = n;
}
void wet_grid_set_rows(WetWidget *w, int n) {
    if (w && w->cls->id == WET_CLASS_GRID && n > 0) ((WetGridPanel *)w->payload)->rows = n;
}
void wet_grid_set_col_gap(WetWidget *w, int v) {
    if (w && w->cls->id == WET_CLASS_GRID) ((WetGridPanel *)w->payload)->col_gap = v;
}
void wet_grid_set_row_gap(WetWidget *w, int v) {
    if (w && w->cls->id == WET_CLASS_GRID) ((WetGridPanel *)w->payload)->row_gap = v;
}



/* -------------------------------------------------------------- Tabcontrol */

static const char *tc_label(WetWidget *w, int i, char *buf, int bufn) {
    WetTabControl *t = (WetTabControl *)w->payload;
    if (i >= 0 && i < t->nlabels && t->tabs) return t->tabs[i];
    snprintf(buf, bufn, "Tab %d", i + 1);
    return buf;
}
static int tab_active(WetWidget *w) { return ((WetTabControl *)w->payload)->active; }
static void tabcontrol_init(WetWidget *w) {
    WetTabControl *t = (WetTabControl *)w->payload;
    t->tabs = NULL; t->nlabels = 0; t->active = 0;
}
static void tabcontrol_destroy(WetWidget *w) {
    WetTabControl *t = (WetTabControl *)w->payload;
    for (int i = 0; i < t->nlabels; i++) free(t->tabs[i]);
    free(t->tabs);
}
static void tabcontrol_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    int strip = wet_text_height() + 4;
    int ch = 0, cw = 0; int n = w->nchildren;
    if (n > 0) {
        int active = tab_active(w) < n ? tab_active(w) : 0;
        measure_child(w->children[active], avail);
        ch = w->children[active]->desired.h;
        cw = w->children[active]->desired.w;
    }
    if (cw <= 0) cw = avail.w > 0 ? avail.w : 200;
    if (ch <= 0) ch = (avail.h > strip) ? avail.h - strip : 100;
    *desired = (WetSize){ cw, strip + ch };
}
static void tabcontrol_arrange(WetWidget *w, WetRect r) {
    int strip = wet_text_height() + 4;
    WetRect content = { r.x, r.y + strip, r.w, r.h - strip };
    if (content.h < 0) content.h = 0;
    int n = w->nchildren;
    for (int i = 0; i < n; i++) {
        if (i == tab_active(w)) wet_widget_arrange(w->children[i], content);
        else w->children[i]->rect = (WetRect){ 0, 0, 0, 0 };
    }
}
static void tabcontrol_render(WetWidget *w, WetRender *r) {
    const WetTheme *t = wet_theme_get();
    int strip = wet_text_height() + 4;
    int n = w->nchildren;
    wet_r_fill(r, w->rect, (WetRect){ w->rect.x, w->rect.y, w->rect.w, strip }, t->sunken);
    int tw = n > 0 ? w->rect.w / n : w->rect.w;
    char buf[64];
    for (int i = 0; i < n; i++) {
        WetRect tr = { w->rect.x + i * tw, w->rect.y, tw, strip };
        if (i == tab_active(w)) wet_r_fill(r, w->rect, tr, t->selection);
        const char *label = tc_label(w, i, buf, sizeof buf);
        wet_r_text(r, w->rect, tr.x + 3, tr.y + (strip - wet_text_height()) / 2, label,
                   i == tab_active(w) ? t->selection_text : t->text);
    }
    if (n > 0) {
        int active = tab_active(w) < n ? tab_active(w) : 0;
        WetRect content = { w->rect.x, w->rect.y + strip, w->rect.w, w->rect.h - strip };
        if (content.h > 0) wet_widget_render(w->children[active], r);
    }
}
static int tabcontrol_input(WetWidget *w, const void *ev) {
    const WetEvent *e = (const WetEvent *)ev;
    if (e->kind != WET_EVENT_CLICK) return 0;
    int strip = wet_text_height() + 4;
    if (e->y < w->rect.y || e->y >= w->rect.y + strip) return 0;
    int n = w->nchildren;
    if (n <= 0) return 0;
    int tw = w->rect.w / n;
    int col = (e->x - w->rect.x) / tw;
    if (col < 0 || col >= n) return 0;
    if (col == tab_active(w)) return 0;
    ((WetTabControl *)w->payload)->active = col;
    WetEvent out;
    out.kind = WET_EVENT_SELECT; out.widget = w; out.target = w;
    out.x = out.y = 0; out.button = 0; out.key = 0; out.mods = 0; out.text = NULL; out.value = col;
    wet_dispatch(w->app, w, &out);
    return 1;
}
/* accessors */
int wet_tabcontrol_active(WetWidget *w) { return (w && w->cls->id == WET_CLASS_TABCONTROL) ? ((WetTabControl *)w->payload)->active : 0; }
void wet_tabcontrol_set_active(WetWidget *w, int idx) {
    if (!(w && w->cls->id == WET_CLASS_TABCONTROL)) return;
    WetTabControl *t = (WetTabControl *)w->payload;
    int n = w->nchildren;
    t->active = (idx >= 0 && idx < n) ? idx : 0;
}
const char *wet_tabcontrol_label(WetWidget *w, int i) {
    if (!(w && w->cls->id == WET_CLASS_TABCONTROL)) return NULL;
    WetTabControl *t = (WetTabControl *)w->payload;
    return (i >= 0 && i < t->nlabels) ? t->tabs[i] : NULL;
}
void wet_tabcontrol_set_tabs(WetWidget *w, char **labels, int n) {
    if (!(w && w->cls->id == WET_CLASS_TABCONTROL)) { if (labels) free(labels); return; }
    WetTabControl *t = (WetTabControl *)w->payload;
    for (int i = 0; i < t->nlabels; i++) free(t->tabs[i]);
    free(t->tabs);
    t->tabs = labels; t->nlabels = n;
}
static const WetWidgetClass tabcontrol_cls = {
    "tabcontrol", WET_CLASS_TABCONTROL, sizeof(WetTabControl),
    tabcontrol_init, tabcontrol_measure, tabcontrol_arrange, tabcontrol_render, tabcontrol_input, tabcontrol_destroy
};
/* ------------------------------------------------------------ registration */

void wet_layout_register(void) {
    wet_layout_stack_register();
    wet_layout_dock_register();
    wet_layout_canvas_register();
    wet_layout_grid_register();
    wet_class_register(&tabcontrol_cls);
}
