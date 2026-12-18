/*
 * wet_serialize.c -- tree -> .wet (Wua source) serializer + save/load.
 *
 * The .wet format is a Wua DSL that builds a widget tree from source
 * (see wet_app_load).  This module walks a live WetWidget tree and emits
 * the equivalent declarative .wet source, so a tree can be written to disk
 * and rebuilt losslessly (for the declarative/structural state).  Event
 * handlers are Lua closures and are not serializable; the round trip
 * preserves widget classes, ids, text, and the layout/children structure.
 *
 * Emitted source is the same syntax the loader consumes:
 *   wet.applet { title='...', width=..., height=..., content = <root> }
 * with children as `wet.<cls> { ... , children = { ... } }`.
 */
#include "wet.h"
#include "wet_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/* ---- growable string buffer ------------------------------------------- */
typedef struct { char *data; size_t len, cap; } SB;

static void sb_init(SB *b) { b->cap = 256; b->len = 0; b->data = (char *)malloc(b->cap); if (b->data) b->data[0] = 0; }
static int sb_need(SB *b, size_t extra) {
    if (b->len + extra + 1 > b->cap) {
        size_t nc = b->cap * 2;
        while (nc < b->len + extra + 1) nc *= 2;
        char *p = (char *)realloc(b->data, nc);
        if (!p) return 0;
        b->data = p; b->cap = nc;
    }
    return 1;
}
static int sb_puts(SB *b, const char *s) { size_t n = strlen(s); if (!sb_need(b, n)) return 0; memcpy(b->data + b->len, s, n); b->len += n; b->data[b->len] = 0; return 1; }
static int sb_ch(SB *b, char c) { if (!sb_need(b, 1)) return 0; b->data[b->len++] = c; b->data[b->len] = 0; return 1; }
static int sb_printf(SB *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return 0;
    if ((size_t)n >= sizeof tmp) { /* long: fall back to direct */ }
    if (!sb_need(b, (size_t)n)) return 0;
    memcpy(b->data + b->len, tmp, (size_t)n); b->len += (size_t)n; b->data[b->len] = 0;
    return 1;
}
static void sb_free(SB *b) { free(b->data); b->data = NULL; b->len = b->cap = 0; }

/* ---- string escaping (single-quoted .wet literal) ----------------------- */
static int sb_str(SB *b, const char *s) {
    if (!sb_ch(b, '\'')) return 0;
    for (const char *p = s ? s : ""; *p; p++) {
        switch (*p) {
            case '\'': if (!sb_puts(b, "\\'")) return 0; break;
            case '\\': if (!sb_puts(b, "\\\\")) return 0; break;
            case '\n': if (!sb_puts(b, "\\n")) return 0; break;
            case '\t': if (!sb_puts(b, "\\t")) return 0; break;
            case '\r': if (!sb_puts(b, "\\r")) return 0; break;
            default:   if (!sb_ch(b, *p)) return 0;
        }
    }
    return sb_ch(b, '\'');
}

/* ---- per-type property emission ---------------------------------------- */
static void emit_text(SB *b, const char *text) {
    if (text) { sb_puts(b, "text = "); sb_str(b, text); sb_puts(b, ", "); }
}
static void emit_id(SB *b, const char *id) {
    if (id) { sb_puts(b, "id = "); sb_str(b, id); sb_puts(b, ", "); }
}

static void emit_widget(const WetWidget *w, SB *b, int indent);

static void emit_children(const WetWidget *w, SB *b, int indent) {
    if (w->nchildren <= 0) return;
    sb_puts(b, "children = { ");
    for (int i = 0; i < w->nchildren; i++) {
        if (i) sb_puts(b, ", ");
        emit_widget(w->children[i], b, indent + 1);
    }
    sb_puts(b, " }");
}

static void emit_widget(const WetWidget *w, SB *b, int indent) {
    if (!w || !w->cls) return;
    for (int i = 0; i < indent; i++) sb_puts(b, "  ");
    sb_puts(b, "wet.");
    sb_puts(b, w->cls->name ? w->cls->name : "label");
    sb_puts(b, " { ");
    emit_id(b, w->id);

    switch (w->cls->id) {
    case WET_CLASS_LABEL:    { WetLabel *p = (WetLabel *)w->payload;    emit_text(b, p->text); break; }
    case WET_CLASS_BUTTON:   { WetButton *p = (WetButton *)w->payload;   emit_text(b, p->text); break; }
    case WET_CLASS_TEXTBOX:  { WetTextBox *p = (WetTextBox *)w->payload; emit_text(b, p->text);
                              if (p->password) sb_puts(b, "password = true, ");
                              if (p->multiline) sb_puts(b, "multiline = true, ");
                              break; }
    case WET_CLASS_CHECKBOX: { WetCheckBox *p = (WetCheckBox *)w->payload; emit_text(b, p->text);
                              if (p->checked) sb_puts(b, "checked = true, "); break; }
    case WET_CLASS_GROUPBOX: { WetGroupBox *p = (WetGroupBox *)w->payload; emit_text(b, p->text); break; }
    case WET_CLASS_STACK:    { WetStack *p = (WetStack *)w->payload;
                              sb_printf(b, "spacing = %d, ", p->spacing);
                              sb_printf(b, "orient = '%s', ", p->orient == WET_ORIENT_VERTICAL ? "vertical" : "horizontal");
                              if (p->expand) sb_puts(b, "expand = true, ");
                              break; }
    case WET_CLASS_GRID:     { WetGridPanel *p = (WetGridPanel *)w->payload;
                              sb_printf(b, "cols = %d, rows = %d, col_gap = %d, row_gap = %d, ", p->cols, p->rows, p->col_gap, p->row_gap); break; }
    case WET_CLASS_TABCONTROL:{ WetTabControl *p = (WetTabControl *)w->payload;
                              sb_printf(b, "active = %d, ", p->active);
                              if (p->nlabels > 0) { sb_puts(b, "tabs = { "); for (int i = 0; i < p->nlabels; i++) { if (i) sb_puts(b, ", "); sb_str(b, p->tabs[i]); } sb_puts(b, " }, "); } break; }
    case WET_CLASS_LISTVIEW: { WetListView *p = (WetListView *)w->payload;
                              /* Emit the constructor form the loader reads
                               * (rows/columns), not just ncols -- otherwise a
                               * round-trip drops the table. */
                              if (p->selected >= 0) sb_printf(b, "selected = %d, ", p->selected);
                              if (p->ncols > 0) { sb_puts(b, "columns = { ");
                                  for (int c = 0; c < p->ncols; c++) {
                                      if (c) sb_puts(b, ", ");
                                      sb_str(b, (p->col_titles && p->col_titles[c]) ? p->col_titles[c] : "");
                                  }
                                  sb_puts(b, " }, "); }
                              if (p->nrows > 0) { sb_puts(b, "rows = { ");
                                  for (int r = 0; r < p->nrows; r++) {
                                      if (r) sb_puts(b, ", ");
                                      sb_puts(b, "{ ");
                                      for (int c = 0; c < p->ncols; c++) {
                                          if (c) sb_puts(b, ", ");
                                          sb_str(b, (p->cells && p->cells[r * p->ncols + c]) ? p->cells[r * p->ncols + c] : "");
                                      }
                                      sb_puts(b, " }");
                                  }
                                  sb_puts(b, " }, "); }
                              break; }
    case WET_CLASS_LISTBOX:  { WetListBox *p = (WetListBox *)w->payload;
                              if (p->selected >= 0) sb_printf(b, "selected = %d, ", p->selected);
                              if (p->nitems > 0) { sb_puts(b, "items = { "); for (int i = 0; i < p->nitems; i++) { if (i) sb_puts(b, ", "); sb_str(b, p->items[i]); } sb_puts(b, " }, "); } break; }
    case WET_CLASS_PROGRESS: { WetProgress *p = (WetProgress *)w->payload;
                              sb_printf(b, "value = %d, minimum = %d, maximum = %d, ", p->value, p->minimum, p->maximum); break; }
    case WET_CLASS_SLIDER:   { WetSlider *p = (WetSlider *)w->payload;
                              sb_printf(b, "value = %d, minimum = %d, maximum = %d, step = %d, ", p->value, p->minimum, p->maximum, p->step); break; }
    case WET_CLASS_SEPARATOR:{ WetSeparator *p = (WetSeparator *)w->payload;
                              if (p->vertical) sb_puts(b, "vertical = true, "); break; }
    case WET_CLASS_IMAGE:    { WetImage *p = (WetImage *)w->payload;
                              if (p->path) { sb_puts(b, "path = "); sb_str(b, p->path); sb_puts(b, ", "); }
                              break; }
    default: break;
    }

    /* Canvas children are absolutely positioned: persist left/top and,
     * when explicitly sized, w/h.  Grid children carry an explicit cell
     * (default 0,0; the <0 auto branch is unreachable via the public API),
     * so their col/row are persisted too.  Dock children persist their dock. */
    if (w->parent && w->parent->cls->id == WET_CLASS_CANVAS) {
        const WetLayoutSlot *sl = &w->slot;
        sb_printf(b, "left = %d, top = %d, ", sl->canvas_left, sl->canvas_top);
        if (sl->size_set) sb_printf(b, "w = %d, h = %d, ", sl->size_w, sl->size_h);
    }

    if (w->parent && w->parent->cls->id == WET_CLASS_DOCK && w->slot.dock != WET_DOCK_NONE)
        sb_printf(b, "dock = %d, ", w->slot.dock);
    if (w->parent && w->parent->cls->id == WET_CLASS_GRID) {
        const WetLayoutSlot *sl = &w->slot;
        if (sl->grid_col >= 0) sb_printf(b, "col = %d, ", sl->grid_col);
        if (sl->grid_row >= 0) sb_printf(b, "row = %d, ", sl->grid_row);
    }
    if (w->nchildren > 0) { sb_puts(b, " "); emit_children(w, b, indent); }
    sb_puts(b, " }");
}

/* ---- public API -------------------------------------------------------- */
const char *wet_tree_to_string(const WetApp *app) {
    if (!app || !app->root) return NULL;
    SB b; sb_init(&b);
    if (!b.data) return NULL;
    sb_puts(&b, "wet.applet { title = ");
    sb_str(&b, app->title ? app->title : "");
    sb_printf(&b, ", width = %d, height = %d, content = ", app->width, app->height);
    emit_widget(app->root, &b, 0);
    sb_puts(&b, " }");
    char *out = (char *)malloc(b.len + 1);
    if (out) { memcpy(out, b.data, b.len + 1); }
    sb_free(&b);
    return out;
}

int wet_save_tree(const WetApp *app, const char *path) {
    if (!app || !path) return -1;
    char *src = wet_tree_to_string(app);
    if (!src) return -1;
    FILE *f = fopen(path, "wb");
    if (!f) { free(src); return -1; }
    int rc = (fputs(src, f) < 0) ? -1 : 0;
    fclose(f);
    free(src);
    return rc;
}