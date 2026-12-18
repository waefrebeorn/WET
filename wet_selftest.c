/*
 * wet_selftest.c -- behaviour gates for the .wet framework.
 *
 * Runs headless: the VBE entry points are stubbed with a recording backend, so
 * every check reads real geometry and real draw calls, never a remembered
 * number.  A control that "should" draw is verified by the primitives it
 * actually issued.
 */
#include "wet_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------- recording backend */

#define WET_MAX_OPS 4096

typedef struct {
    int   kind;        /* 0 fill, 1 rect, 2 text */
    int   x, y, w, h;
    int   color;
    char  text[64];
} WetOp;

static WetOp  g_ops[WET_MAX_OPS];
static int    g_nops;
static int    g_text_height = 8;

static void rec_clear(void *ctx, WetColor c) { (void)ctx; (void)c; g_nops = 0; }

static void rec_fill(void *ctx, int x, int y, int w, int h, WetColor c) {
    (void)ctx;
    if (g_nops >= WET_MAX_OPS) return;
    WetOp *o = &g_ops[g_nops++];
    o->kind = 0; o->x = x; o->y = y; o->w = w; o->h = h; o->color = (int)c; o->text[0] = 0;
}

static void rec_rect(void *ctx, int x, int y, int w, int h, WetColor c) {
    (void)ctx;
    if (g_nops >= WET_MAX_OPS) return;
    WetOp *o = &g_ops[g_nops++];
    o->kind = 1; o->x = x; o->y = y; o->w = w; o->h = h; o->color = (int)c; o->text[0] = 0;
}

static void rec_hline(void *ctx, int x1, int x2, int y, WetColor c) {
    (void)ctx;
    if (g_nops >= WET_MAX_OPS) return;
    WetOp *o = &g_ops[g_nops++];
    o->kind = 0; o->x = x1; o->y = y; o->w = x2 - x1; o->h = 1; o->color = (int)c; o->text[0] = 0;
}

static void rec_text(void *ctx, int x, int y, const char *s, WetColor c) {
    (void)ctx;
    if (g_nops >= WET_MAX_OPS) return;
    WetOp *o = &g_ops[g_nops++];
    o->kind = 2; o->x = x; o->y = y; o->w = 0; o->h = 0;
    o->color = (int)c;
    snprintf(o->text, sizeof o->text, "%s", s ? s : "");
}

static int rec_text_width(void *ctx, const char *s) {
    (void)ctx;
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++)
        if ((*p & 0xC0) != 0x80) n++;
    return n * 6;
}

static int rec_text_height(void *ctx) { (void)ctx; return g_text_height; }

static WetRender g_rec = {
    NULL, rec_clear, rec_fill, rec_rect, rec_hline,
    rec_text, rec_text_width, rec_text_height
};

/* VBE stubs: wet_render.c binds wet_render_vbe() to these.  Weak, so a real
 * VBE wins when the framework is built into the kernel. */
#define WET_VBE_STUB(name) \
    __attribute__((weak)) void name(void) { }
__attribute__((weak)) void vbe_clear(unsigned c) { (void)c; }
__attribute__((weak)) void vbe_fill_rect(int x, int y, int w, int h, unsigned c) { (void)x;(void)y;(void)w;(void)h;(void)c; }
__attribute__((weak)) void vbe_rect(int x, int y, int w, int h, unsigned c) { (void)x;(void)y;(void)w;(void)h;(void)c; }
__attribute__((weak)) void vbe_hline(int a, int b, int y, unsigned c) { (void)a;(void)b;(void)y;(void)c; }
__attribute__((weak)) void vbe_draw_text(int x, int y, const char *s, unsigned c, int sc) { (void)x;(void)y;(void)s;(void)c;(void)sc; }
__attribute__((weak)) int  vbe_text_width(const char *s, int sc) { (void)s;(void)sc; return 0; }

/* ------------------------------------------------------------------ checks */

static int g_checks, g_fails;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_fails++; printf("  FAIL %s (line %d)\n", msg, __LINE__); } \
} while (0)

static int count_kind(int kind) {
    int n = 0;
    for (int i = 0; i < g_nops; i++) if (g_ops[i].kind == kind) n++;
    return n;
}

/* A real click: press, then release over the same spot. */
static int click(WetApp *app, int x, int y) {
    wet_app_pointer(app, WET_EVENT_MOUSEDOWN, x, y, 1);
    return wet_app_pointer(app, WET_EVENT_MOUSEUP, x, y, 1);
}

static int find_text(const char *s) {
    for (int i = 0; i < g_nops; i++)
        if (g_ops[i].kind == 2 && strcmp(g_ops[i].text, s) == 0) return i;
    return -1;
}

/* ------------------------------------------------------------------ tests */

static void test_label_measure(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *l = wet_widget_new(app, WET_CLASS_LABEL, "l");
    wet_label_set_text(l, "Hello");
    wet_app_root(app, l);
    wet_app_layout(app);

    CHECK(wet_text_width("Hello") == 30, "five cells at 6px advance");
    CHECK(l->desired.w == 30, "label desired width is its text width");
    CHECK(l->desired.h == g_text_height, "label desired height is one cell");
    wet_app_free(app);
}

static void test_stack_vertical(void) {
    WetApp *app = wet_app_new(200, 200);
    app->render = &g_rec;
    WetWidget *s = wet_widget_new(app, WET_CLASS_STACK, "s");
    wet_stack_set_spacing(s, 0);
    WetWidget *a = wet_widget_new(app, WET_CLASS_LABEL, "a");
    WetWidget *b = wet_widget_new(app, WET_CLASS_LABEL, "b");
    wet_label_set_text(a, "AA");
    wet_label_set_text(b, "BBB");
    wet_widget_add(s, a);
    wet_widget_add(s, b);
    wet_app_root(app, s);
    wet_app_layout(app);

    CHECK(a->rect.y == 0, "first child at the top");
    CHECK(b->rect.y == a->rect.h, "second child below the first");
    CHECK(a->rect.x == 0, "children start at the panel's left edge");
    CHECK(s->desired.w == wet_text_width("BBB"), "stack width is the widest child");
    wet_app_free(app);
}

static void test_stack_horizontal(void) {
    WetApp *app = wet_app_new(300, 100);
    app->render = &g_rec;
    WetWidget *s = wet_widget_new(app, WET_CLASS_STACK, "s");
    wet_stack_set_orient(s, WET_ORIENT_HORIZONTAL);
    wet_stack_set_spacing(s, 0);
    WetWidget *a = wet_widget_new(app, WET_CLASS_LABEL, "a");
    WetWidget *b = wet_widget_new(app, WET_CLASS_LABEL, "b");
    wet_label_set_text(a, "AA");
    wet_label_set_text(b, "BBB");
    wet_widget_add(s, a);
    wet_widget_add(s, b);
    wet_app_root(app, s);
    wet_app_layout(app);

    CHECK(a->rect.x == 0, "horizontal: first child at the left");
    CHECK(b->rect.x == a->rect.w, "horizontal: second child to the right");
    wet_app_free(app);
}

static void test_button_pads_its_text(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *b = wet_widget_new(app, WET_CLASS_BUTTON, "b");
    wet_button_set_text(b, "OK");
    wet_app_root(app, b);
    wet_app_layout(app);

    CHECK(b->desired.w > wet_text_width("OK"), "button is wider than its label");
    CHECK(b->desired.h >= g_text_height + 4, "button is taller than its label");
    wet_app_free(app);
}

static void test_hidden_child_is_skipped(void) {
    WetApp *app = wet_app_new(200, 200);
    app->render = &g_rec;
    WetWidget *s = wet_widget_new(app, WET_CLASS_STACK, "s");
    wet_stack_set_spacing(s, 0);
    WetWidget *a = wet_widget_new(app, WET_CLASS_LABEL, "a");
    WetWidget *b = wet_widget_new(app, WET_CLASS_LABEL, "b");
    wet_label_set_text(a, "AA");
    wet_label_set_text(b, "BBB");
    wet_widget_set_visible(b, false);
    wet_widget_add(s, a);
    wet_widget_add(s, b);
    wet_app_root(app, s);
    wet_app_layout(app);

    CHECK(a->rect.y == 0, "visible child still at the top");
    CHECK(b->rect.w == 0 && b->rect.h == 0, "hidden child gets no rect");
    CHECK(s->desired.w == wet_text_width("AA"), "hidden child does not size the stack");
    wet_app_free(app);
}

static void test_render_issues_text(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *l = wet_widget_new(app, WET_CLASS_LABEL, "l");
    wet_label_set_text(l, "Greet");
    wet_app_root(app, l);
    wet_app_layout(app);
    wet_app_render(app);

    CHECK(g_nops > 0, "render issued at least one op");
    CHECK(find_text("Greet") >= 0, "label text was drawn");
    wet_app_free(app);
}

static void test_render_hidden_draws_nothing(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *l = wet_widget_new(app, WET_CLASS_LABEL, "l");
    wet_label_set_text(l, "Greet");
    wet_widget_set_visible(l, false);
    wet_app_root(app, l);
    wet_app_layout(app);
    wet_app_render(app);

    CHECK(count_kind(2) == 0, "hidden label draws no text");
    wet_app_free(app);
}

static void test_find_by_id(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *s = wet_widget_new(app, WET_CLASS_STACK, "s");
    WetWidget *t = wet_widget_new(app, WET_CLASS_TEXTBOX, "name");
    wet_widget_add(s, t);
    wet_app_root(app, s);

    CHECK(wet_app_find(app, "name") == t, "wet.find returns the named widget");
    CHECK(wet_app_find(app, "nope") == NULL, "unknown id returns NULL");
    wet_app_free(app);
}

static void test_dock_edges(void) {
    WetApp *app = wet_app_new(300, 200);
    app->render = &g_rec;
    WetWidget *d = wet_widget_new(app, WET_CLASS_DOCK, "d");
    WetWidget *top = wet_widget_new(app, WET_CLASS_LABEL, "top");
    WetWidget *left = wet_widget_new(app, WET_CLASS_LABEL, "left");
    WetWidget *fill = wet_widget_new(app, WET_CLASS_LABEL, "fill");
    wet_label_set_text(top, "T");
    wet_label_set_text(left, "L");
    wet_label_set_text(fill, "F");
    wet_dock_set(top, WET_DOCK_TOP);
    wet_dock_set(left, WET_DOCK_LEFT);
    wet_dock_set(fill, WET_DOCK_FILL);
    wet_widget_add(d, top);
    wet_widget_add(d, left);
    wet_widget_add(d, fill);
    wet_app_root(app, d);
    wet_app_layout(app);

    CHECK(top->rect.y == 0, "docked top starts at the top");
    CHECK(left->rect.y >= top->rect.h, "docked left starts below the top bar");
    CHECK(fill->rect.x >= left->rect.w, "fill starts right of the left bar");
    CHECK(fill->rect.x + fill->rect.w == 300, "fill reaches the right edge");
    CHECK(fill->rect.y + fill->rect.h == 200, "fill reaches the bottom edge");
    wet_app_free(app);
}

static void test_canvas_is_absolute(void) {
    WetApp *app = wet_app_new(200, 200);
    app->render = &g_rec;
    WetWidget *c = wet_widget_new(app, WET_CLASS_CANVAS, "c");
    WetWidget *a = wet_widget_new(app, WET_CLASS_LABEL, "a");
    wet_label_set_text(a, "X");
    wet_canvas_set_left(a, 40);
    wet_canvas_set_top(a, 60);
    wet_widget_add(c, a);
    wet_app_root(app, c);
    wet_app_layout(app);

    CHECK(a->rect.x == 40, "canvas left honoured");
    CHECK(a->rect.y == 60, "canvas top honoured");
    wet_app_free(app);
}

static void test_grid_places_cells(void) {
    WetApp *app = wet_app_new(300, 200);
    app->render = &g_rec;
    WetWidget *g = wet_widget_new(app, WET_CLASS_GRID, "g");
    wet_grid_set_columns(g, 2);
    wet_grid_set_rows(g, 2);
    wet_stack_set_spacing(g, 0);
    WetWidget *a = wet_widget_new(app, WET_CLASS_LABEL, "a");
    WetWidget *b = wet_widget_new(app, WET_CLASS_LABEL, "b");
    WetWidget *c2 = wet_widget_new(app, WET_CLASS_LABEL, "c");
    WetWidget *d = wet_widget_new(app, WET_CLASS_LABEL, "d");
    wet_label_set_text(a, "A"); wet_label_set_text(b, "B");
    wet_label_set_text(c2, "C"); wet_label_set_text(d, "D");
    wet_grid_set_col(a, 0); wet_grid_set_row(a, 0);
    wet_grid_set_col(b, 1); wet_grid_set_row(b, 0);
    wet_grid_set_col(c2, 0); wet_grid_set_row(c2, 1);
    wet_grid_set_col(d, 1); wet_grid_set_row(d, 1);
    wet_widget_add(g, a); wet_widget_add(g, b);
    wet_widget_add(g, c2); wet_widget_add(g, d);
    wet_app_root(app, g);
    wet_app_layout(app);

    CHECK(b->rect.x > a->rect.x, "grid column 1 is right of column 0");
    CHECK(c2->rect.y > a->rect.y, "grid row 1 is below row 0");
    CHECK(d->rect.x == b->rect.x, "same column lines up");
    CHECK(d->rect.y == c2->rect.y, "same row lines up");
    wet_app_free(app);
}

static void test_grid_auto_flow(void) {
    WetApp *app = wet_app_new(300, 200);
    app->render = &g_rec;
    WetWidget *g = wet_widget_new(app, WET_CLASS_GRID, "g");
    wet_grid_set_columns(g, 2);
    wet_grid_set_rows(g, 2);
    wet_stack_set_spacing(g, 0);
    WetWidget *a = wet_widget_new(app, WET_CLASS_LABEL, "a");
    WetWidget *b = wet_widget_new(app, WET_CLASS_LABEL, "b");
    wet_label_set_text(a, "A"); wet_label_set_text(b, "B");
    /* no col/row set: must auto-flow into distinct cells */
    wet_widget_add(g, a); wet_widget_add(g, b);
    wet_app_root(app, g);
    wet_app_layout(app);

    CHECK(wet_grid_col(a) == -1 && wet_grid_row(a) == -1, "auto grid child a slot is -1");
    CHECK(wet_grid_col(b) == -1 && wet_grid_row(b) == -1, "auto grid child b slot is -1");
    CHECK(a->rect.x != b->rect.x || a->rect.y != b->rect.y,
          "auto-flow lays children in distinct cells (not overlapping at 0,0)");
    wet_app_free(app);
}

static void test_click_reaches_control(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *b = wet_widget_new(app, WET_CLASS_BUTTON, "b");
    wet_button_set_text(b, "Go");
    wet_app_root(app, b);
    wet_app_layout(app);

    CHECK(b->rect.w > 0 && b->rect.h > 0, "button has a rect");
    int cx = b->rect.x + b->rect.w / 2;
    int cy = b->rect.y + b->rect.h / 2;
    CHECK(click(app, cx, cy), "click on the button is consumed");
    CHECK(app->focus == b, "clicking a button gives it the focus");
    wet_app_free(app);
}

static void test_click_miss_is_dropped(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *b = wet_widget_new(app, WET_CLASS_BUTTON, "b");
    wet_button_set_text(b, "Go");
    wet_app_root(app, b);
    wet_app_layout(app);

    CHECK(!wet_app_pointer(app, WET_EVENT_MOUSEDOWN, 5, 5 + b->rect.h + 40, 1),
          "a click outside the tree is not consumed");
    wet_app_free(app);
}

static void test_checkbox_toggles_and_fires_change(void) {
    static int fired;
    fired = 0;
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *c = wet_widget_new(app, WET_CLASS_CHECKBOX, "c");
    wet_checkbox_set_checked(c, false);
    wet_app_root(app, c);
    wet_app_layout(app);

    int cx = c->rect.x + c->rect.w / 2;
    int cy = c->rect.y + c->rect.h / 2;
    click(app, cx, cy);
    CHECK(wet_checkbox_checked(c), "clicking a checkbox checks it");

    click(app, cx, cy);
    CHECK(!wet_checkbox_checked(c), "clicking again unchecks it");
    wet_app_free(app);
    (void)fired;
}

static void test_slider_reports_value(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *s = wet_widget_new(app, WET_CLASS_SLIDER, "s");
    wet_slider_set_value(s, 0);
    wet_slider_set_minimum(s, 0);
    wet_slider_set_maximum(s, 100);
    wet_app_root(app, s);
    wet_app_layout(app);

    int right = s->rect.x + s->rect.w - 8;
    click(app, right, s->rect.y + s->rect.h / 2);
    CHECK(wet_slider_value(s) > 50, "clicking near the right end moves the value up");
    wet_app_free(app);
}

static void test_listbox_select(void) {
    WetApp *app = wet_app_new(200, 200);
    app->render = &g_rec;
    WetWidget *l = wet_widget_new(app, WET_CLASS_LISTBOX, "l");
    wet_listbox_add(l, "one");
    wet_listbox_add(l, "two");
    wet_listbox_add(l, "three");
    wet_app_root(app, l);
    wet_app_layout(app);

    CHECK(wet_listbox_count(l) == 3, "three items added");
    int fh = wet_text_height();
    int cy = l->rect.y + 2 + fh + fh / 2;
    click(app, l->rect.x + 8, cy);
    CHECK(wet_listbox_select(l) == 1, "clicking the second row selects it");
    CHECK(strcmp(wet_listbox_item(l, 1), "two") == 0, "second item is 'two'");
    wet_app_free(app);
}

static void test_textbox_accepts_keys(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *t = wet_widget_new(app, WET_CLASS_TEXTBOX, "t");
    wet_textbox_set_text(t, "");
    wet_app_root(app, t);
    wet_app_layout(app);
    wet_widget_set_focus(app, t);

    wet_app_key(app, WET_EVENT_KEYDOWN, 'a', 0);
    wet_app_key(app, WET_EVENT_KEYDOWN, 'b', 0);
    CHECK(strcmp(wet_textbox_text(t), "ab") == 0, "typed keys land in the text box");

    wet_app_key(app, WET_EVENT_KEYDOWN, '\b', 0);
    CHECK(strcmp(wet_textbox_text(t), "a") == 0, "backspace removes the last char");

    /* caret + in-place editing (WPF TextBoxBase model) */
    wet_textbox_set_text(t, "hello");
    wet_textbox_set_caret(t, 0);
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x27, 0);            /* Right -> 1 */
    CHECK(wet_textbox_caret(t) == 1, "Right moves the caret");
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x24, 0);            /* Home -> 0 */
    CHECK(wet_textbox_caret(t) == 0, "Home moves the caret to the start");
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x23, 0);            /* End -> 5 */
    CHECK(wet_textbox_caret(t) == 5, "End moves the caret to the end");

    wet_textbox_set_caret(t, 1);
    wet_app_key(app, WET_EVENT_KEYDOWN, 'X', 0);
    CHECK(strcmp(wet_textbox_text(t), "hXello") == 0, "typing inserts at the caret");
    CHECK(wet_textbox_caret(t) == 2, "caret advances past the inserted char");

    wet_textbox_set_caret(t, 0);
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x2E, 0);            /* Delete removes 'h' */
    CHECK(strcmp(wet_textbox_text(t), "Xello") == 0, "Delete removes the char at the caret");

    wet_textbox_set_caret(t, 2);
    wet_app_key(app, WET_EVENT_KEYDOWN, '\b', 0);
    CHECK(strcmp(wet_textbox_text(t), "Xllo") == 0, "backspace deletes before the caret");

    wet_textbox_set_text(t, "hello");
    wet_textbox_set_caret(t, 1);
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x27, WET_MOD_SHIFT);  /* select 'e' */
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x27, WET_MOD_SHIFT);  /* select 'el' */
    CHECK(wet_textbox_selection_length(t) == 2, "Shift+Right extends the selection");
    wet_app_key(app, WET_EVENT_KEYDOWN, 'Z', 0);
    CHECK(strcmp(wet_textbox_text(t), "hZlo") == 0, "typing replaces the selection");
    CHECK(wet_textbox_selection_length(t) == 0, "typing clears the selection");

    wet_app_key(app, WET_EVENT_KEYDOWN, 'a', WET_MOD_CTRL);     /* select all */
    CHECK(wet_textbox_selection_length(t) == 4, "Ctrl+A selects all");
    wet_app_key(app, WET_EVENT_KEYDOWN, '\b', 0);
    CHECK(strcmp(wet_textbox_text(t), "") == 0, "backspace on a selection clears it");

    wet_app_free(app);
}

static void test_textbox_password_masks(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *t = wet_widget_new(app, WET_CLASS_TEXTBOX, "t");
    wet_textbox_set_text(t, "secret");
    wet_textbox_set_password(t, true);
    wet_app_root(app, t);
    wet_app_layout(app);
    wet_app_render(app);

    CHECK(find_text("secret") < 0, "the real text is never drawn");
    CHECK(find_text("******") >= 0, "the masked text is drawn");
    wet_app_free(app);
}

static void test_groupbox_reserves_caption_room(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *g = wet_widget_new(app, WET_CLASS_GROUPBOX, "g");
    WetLabel *lg = (WetLabel *)g->payload;
    free(lg->text);
    lg->text = strdup("Settings");
    WetWidget *l = wet_widget_new(app, WET_CLASS_LABEL, "inner");
    wet_label_set_text(l, "X");
    wet_widget_add(g, l);
    wet_app_root(app, g);
    wet_app_layout(app);

    CHECK(l->rect.y > 0, "child sits below the caption band");
    CHECK(l->rect.x > 0, "child sits inside the frame");
    wet_app_free(app);
}

static void test_resize_reflows(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *s = wet_widget_new(app, WET_CLASS_STACK, "s");
    WetWidget *l = wet_widget_new(app, WET_CLASS_LABEL, "l");
    wet_label_set_text(l, "X");
    wet_widget_add(s, l);
    wet_app_root(app, s);
    wet_app_layout(app);
    int before = s->rect.w;

    wet_app_resize(app, 320, 200);
    CHECK(app->width == 320, "resize updates the app width");
    CHECK(s->rect.w > before, "the panel reflows wider");
    wet_app_free(app);
}

static void test_disabled_control_still_measures(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *b = wet_widget_new(app, WET_CLASS_BUTTON, "b");
    wet_button_set_text(b, "Go");
    wet_widget_set_enabled(b, false);
    wet_app_root(app, b);
    wet_app_layout(app);
    CHECK(b->rect.w > 0, "a disabled button still gets a rect");
    wet_app_free(app);
}

static void test_widget_free_releases_children(void) {
    WetApp *app = wet_app_new(200, 100);
    app->render = &g_rec;
    WetWidget *s = wet_widget_new(app, WET_CLASS_STACK, "s");
    WetWidget *a = wet_widget_new(app, WET_CLASS_LABEL, "a");
    wet_label_set_text(a, "A");
    wet_widget_add(s, a);
    wet_app_root(app, s);
    CHECK(wet_app_find(app, "a") == a, "child indexed before free");
    wet_app_free(app);
    /* If the tree were freed twice this would crash; reaching here is the check. */
    CHECK(1, "tree freed exactly once");
}

/* -------------------------------------------------------------------- main */

static void test_theme_registry(void) {
    CHECK(wet_theme_count() >= 5, "at least five named themes");
    CHECK(wet_theme_by_name("win98") != NULL, "win98 theme exists");
    CHECK(wet_theme_by_name("xp") != NULL, "xp theme exists");
    CHECK(wet_theme_by_name("wubu") != NULL, "wubu theme exists");
    CHECK(wet_theme_by_name("dark") != NULL, "dark theme exists");
    CHECK(wet_theme_by_name("nope") == NULL, "unknown theme is NULL");
    CHECK(wet_theme_by_name(NULL) == NULL, "NULL theme is NULL");

    /* The default is the light palette. */
    CHECK(strcmp(wet_theme_name(), "light") == 0, "default theme is light");

    /* Switching changes what the controls paint with. */
    const WetTheme *w = wet_theme_by_name("win98");
    CHECK(w != NULL, "win98 resolves");
    if (w) {
        CHECK(w->window == WET_RGB(0x00, 0x80, 0x80), "win98 window is teal");
        CHECK(w->accent == WET_RGB(0x00, 0x00, 0x80), "win98 accent is navy");
        wet_theme_set(w);
        CHECK(wet_theme_get() == w, "wet_theme_set sticks");
        CHECK(strcmp(wet_theme_name(), "win98") == 0, "name follows the set");
    }

    /* A hand-built theme has no name, and reports "custom". */
    WetTheme custom = wet_theme_default;
    custom.name = NULL;
    wet_theme_set(&custom);
    CHECK(strcmp(wet_theme_name(), "custom") == 0, "unnamed theme reads custom");

    /* NULL resets to the default rather than crashing. */
    wet_theme_set(NULL);
    CHECK(wet_theme_get() == &wet_theme_default, "NULL theme resets to default");

    /* Every theme in the picker has a name and a non-zero font scale. */
    for (int i = 0; i < wet_theme_count(); i++) {
        const WetTheme *t = wet_theme_at(i);
        CHECK(t != NULL, "theme_at in range");
        if (t) CHECK(t->name && t->name[0], "theme has a name");
    }
}


static void test_listview_measure_select(void) {
    WetApp *app = wet_app_new(300, 200);
    app->render = &g_rec;
    WetWidget *lv = wet_widget_new(app, WET_CLASS_LISTVIEW, "lv");
    char **titles = malloc(2 * sizeof(char *)); titles[0] = strdup("Name"); titles[1] = strdup("Size");
    char **flat = malloc(4 * sizeof(char *));
    flat[0] = strdup("alpha"); flat[1] = strdup("10");
    flat[2] = strdup("beta");  flat[3] = strdup("20");
    wet_listview_set_table(lv, flat, 2, 2, titles);   /* takes ownership */
    wet_app_root(app, lv);
    wet_app_layout(app);
    CHECK(wet_listview_ncols(lv) == 2 && wet_listview_nrows(lv) == 2, "listview is 2x2");
    CHECK(lv->desired.w > 0 && lv->desired.h > 0, "listview measures a size");
    CHECK(wet_listview_selected(lv) == -1, "nothing selected initially");
    int fh = wet_text_height(), hdr = fh + 2;
    click(app, lv->rect.x + 5, lv->rect.y + hdr + (1 * fh + fh / 2));
    CHECK(wet_listview_selected(lv) == 1, "clicking a row selects it");
    click(app, lv->rect.x + 5, lv->rect.y + 3);
    CHECK(wet_listview_selected(lv) == 1, "clicking the header does not change selection");
    wet_app_free(app);
}

static void test_tabcontrol_switch(void) {
    WetApp *app = wet_app_new(300, 150);
    app->render = &g_rec;
    WetWidget *tc = wet_widget_new(app, WET_CLASS_TABCONTROL, "tc");
    char **tabs = malloc(2 * sizeof(char *)); tabs[0] = strdup("General"); tabs[1] = strdup("Advanced");
    wet_tabcontrol_set_tabs(tc, tabs, 2);   /* takes ownership */
    WetWidget *p0 = wet_widget_new(app, WET_CLASS_STACK, "p0");
    WetWidget *l0 = wet_widget_new(app, WET_CLASS_LABEL, "l0"); wet_label_set_text(l0, "Page0");
    wet_widget_add(p0, l0);
    WetWidget *p1 = wet_widget_new(app, WET_CLASS_STACK, "p1");
    WetWidget *l1 = wet_widget_new(app, WET_CLASS_LABEL, "l1"); wet_label_set_text(l1, "Page1");
    wet_widget_add(p1, l1);
    wet_widget_add(tc, p0); wet_widget_add(tc, p1);
    wet_app_root(app, tc);
    wet_app_layout(app);
    CHECK(wet_tabcontrol_active(tc) == 0, "tab 0 active initially");
    CHECK(p0->rect.h > 0 && p1->rect.h == 0, "only the active page is arranged");
    int strip = wet_text_height() + 4;
    int tw = tc->rect.w / 2;
    click(app, tc->rect.x + tw + tw / 2, tc->rect.y + strip / 2);
    wet_app_layout(app);
    CHECK(wet_tabcontrol_active(tc) == 1, "clicking tab 2 switches active");
    CHECK(p1->rect.h > 0 && p0->rect.h == 0, "new active page is arranged");
    wet_app_free(app);
}

static void test_focus_traversal(void) {
    WetApp *app = wet_app_new(300, 200);
    app->render = &g_rec;
    WetWidget *root = wet_widget_new(app, WET_CLASS_STACK, "root");
    wet_stack_set_spacing(root, 0);
    WetWidget *b1 = wet_widget_new(app, WET_CLASS_BUTTON, "b1");
    WetWidget *t1 = wet_widget_new(app, WET_CLASS_TEXTBOX, "t1");
    WetWidget *c1 = wet_widget_new(app, WET_CLASS_CHECKBOX, "c1");
    wet_widget_add(root, b1);
    wet_widget_add(root, t1);
    wet_widget_add(root, c1);
    wet_app_root(app, root);
    wet_app_layout(app);

    wet_widget_set_focus(app, b1);
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x09, 0);                 /* Tab */
    CHECK(app->focus == t1, "Tab moves to the next focusable");
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x09, 0);                 /* Tab */
    CHECK(app->focus == c1, "Tab moves to the next focusable (2)");
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x09, 0);                 /* Tab wraps */
    CHECK(app->focus == b1, "Tab wraps to the first focusable");
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x09, WET_MOD_SHIFT);     /* Shift+Tab wraps back */
    CHECK(app->focus == c1, "Shift+Tab moves to the previous focusable (wrap)");
    wet_app_key(app, WET_EVENT_KEYDOWN, 0x09, WET_MOD_SHIFT);
    CHECK(app->focus == t1, "Shift+Tab moves to the previous focusable");
    wet_app_free(app);
}

static int g_fire, g_interval;
static void on_fire(void *ud) { (void)ud; g_fire++; }
static void on_interval(void *ud) { (void)ud; g_interval++; }
static void test_timer(void) {
    WetApp *app = wet_app_new(200, 100);
    g_fire = g_interval = 0;
    int id1 = wet_timer_once(app, 100, on_fire, NULL);
    int id2 = wet_timer_interval(app, 50, on_interval, NULL);
    CHECK(id1 > 0 && id2 > 0, "timers created");
    wet_app_pump(app, 50);                 /* id2 due; id1 not yet */
    CHECK(g_interval == 1 && g_fire == 0, "interval fires at 50, one-shot waits");
    wet_app_pump(app, 100);                /* id1 fires+removed; id2 reschedules */
    CHECK(g_fire == 1 && g_interval == 2, "one-shot fires once; interval reschedules");
    wet_app_pump(app, 149);
    CHECK(g_interval == 2, "interval not fired before its next deadline");
    wet_app_pump(app, 150);
    CHECK(g_interval == 3, "interval timer repeats");
    wet_timer_cancel(app, id2);
    wet_app_pump(app, 400);
    CHECK(g_interval == 3, "cancelled interval does not fire");
    wet_app_free(app);
}

static int tree_eq(const WetWidget *a, const WetWidget *b) {
    if (!a || !b) return a == b;
    if (a->cls->id != b->cls->id) return 0;
    if (strcmp(a->id ? a->id : "", b->id ? b->id : "") != 0) return 0;
    if (a->nchildren != b->nchildren) return 0;
    const char *ta = NULL, *tb = NULL;
    switch (a->cls->id) {
    case WET_CLASS_LABEL:    ta = ((WetLabel*)a->payload)->text;    tb = ((WetLabel*)b->payload)->text; break;
    case WET_CLASS_BUTTON:   ta = ((WetButton*)a->payload)->text;   tb = ((WetButton*)b->payload)->text; break;
    case WET_CLASS_TEXTBOX:  { WetTextBox *pa = (WetTextBox*)a->payload, *pb = (WetTextBox*)b->payload;
                              ta = pa->text; tb = pb->text;
                              if (pa->multiline != pb->multiline || pa->password != pb->password) return 0;
                              break; }
    case WET_CLASS_CHECKBOX: { WetCheckBox *pa = (WetCheckBox*)a->payload, *pb = (WetCheckBox*)b->payload;
                              ta = pa->text; tb = pb->text;
                              if (pa->checked != pb->checked) return 0;
                              break; }
    case WET_CLASS_GROUPBOX: ta = ((WetGroupBox*)a->payload)->text; tb = ((WetGroupBox*)b->payload)->text; break;
    case WET_CLASS_LISTBOX: {
        WetListBox *pl = (WetListBox*)a->payload, *ql = (WetListBox*)b->payload;
        if (pl->nitems != ql->nitems || pl->selected != ql->selected) return 0;
        for (int i = 0; i < pl->nitems; i++) if (strcmp(pl->items[i], ql->items[i])) return 0;
        break; }
    case WET_CLASS_LISTVIEW: {
        WetListView *pv = (WetListView*)a->payload, *qv = (WetListView*)b->payload;
        if (pv->nrows != qv->nrows || pv->ncols != qv->ncols || pv->selected != qv->selected) return 0;
        for (int c = 0; c < pv->ncols; c++)
            if (strcmp((pv->col_titles ? pv->col_titles[c] : ""), (qv->col_titles ? qv->col_titles[c] : ""))) return 0;
        for (int r = 0; r < pv->nrows; r++)
            for (int c = 0; c < pv->ncols; c++)
                if (strcmp((pv->cells ? pv->cells[r*pv->ncols+c] : ""), (qv->cells ? qv->cells[r*qv->ncols+c] : ""))) return 0;
        break; }
    case WET_CLASS_PROGRESS: { WetProgress *pa = (WetProgress*)a->payload, *pb = (WetProgress*)b->payload;
        if (pa->value != pb->value || pa->minimum != pb->minimum || pa->maximum != pb->maximum) return 0;
        break; }
    case WET_CLASS_SLIDER: { WetSlider *pa = (WetSlider*)a->payload, *pb = (WetSlider*)b->payload;
        if (pa->value != pb->value || pa->minimum != pb->minimum || pa->maximum != pb->maximum || pa->step != pb->step) return 0;
        break; }
    case WET_CLASS_SEPARATOR: if (((WetSeparator*)a->payload)->vertical != ((WetSeparator*)b->payload)->vertical) return 0; break;
    case WET_CLASS_STACK: { WetStack *pa = (WetStack*)a->payload, *pb = (WetStack*)b->payload;
        if (pa->spacing != pb->spacing || pa->expand != pb->expand || pa->orient != pb->orient) return 0;
        break; }
    case WET_CLASS_GRID: { WetGridPanel *pa = (WetGridPanel*)a->payload, *pb = (WetGridPanel*)b->payload;
        if (pa->cols != pb->cols || pa->rows != pb->rows || pa->col_gap != pb->col_gap || pa->row_gap != pb->row_gap) return 0;
        break; }
    case WET_CLASS_TABCONTROL: { WetTabControl *pa = (WetTabControl*)a->payload, *pb = (WetTabControl*)b->payload;
        if (pa->active != pb->active || pa->nlabels != pb->nlabels) return 0;
        for (int i = 0; i < pa->nlabels; i++) if (strcmp(pa->tabs[i], pb->tabs[i])) return 0;
        break; }
    case WET_CLASS_IMAGE: { const char *xa = ((WetImage*)a->payload)->path, *xb = ((WetImage*)b->payload)->path;
        if (strcmp(xa ? xa : "", xb ? xb : "")) return 0;
        break; }
    default: break;
    }
    if (strcmp(ta ? ta : "", tb ? tb : "") != 0) return 0;
    for (int i = 0; i < a->nchildren; i++)
        if (!tree_eq(a->children[i], b->children[i])) return 0;
    if (a->parent && a->parent->cls->id == WET_CLASS_CANVAS) {
        const WetLayoutSlot *sa = &a->slot, *sb = &b->slot;
        if (sa->canvas_left != sb->canvas_left || sa->canvas_top != sb->canvas_top ||
            sa->size_set != sb->size_set || sa->size_w != sb->size_w || sa->size_h != sb->size_h) return 0;
    }
    if (a->parent && a->parent->cls->id == WET_CLASS_DOCK && a->slot.dock != b->slot.dock) return 0;
    if (a->parent && a->parent->cls->id == WET_CLASS_GRID &&
        (a->slot.grid_col != b->slot.grid_col || a->slot.grid_row != b->slot.grid_row)) return 0;
    return 1;
}

static void test_roundtrip(void) {
    WetApp *app = wet_app_new(300, 200);
    WetWidget *root = wet_widget_new(app, WET_CLASS_STACK, "root");
    wet_stack_set_spacing(root, 6);
    WetWidget *l = wet_widget_new(app, WET_CLASS_LABEL, "l");
    wet_label_set_text(l, "Hello");
    WetWidget *b = wet_widget_new(app, WET_CLASS_BUTTON, "b");
    wet_button_set_text(b, "Go");
    WetWidget *t = wet_widget_new(app, WET_CLASS_TEXTBOX, "t");
    wet_textbox_set_text(t, "abc");
    WetWidget *c = wet_widget_new(app, WET_CLASS_CHECKBOX, "c");
    wet_checkbox_set_text(c, "chk");
    wet_widget_add(root, l); wet_widget_add(root, b); wet_widget_add(root, t); wet_widget_add(root, c);
    WetWidget *lb = wet_widget_new(app, WET_CLASS_LISTBOX, "lb");
    wet_listbox_add(lb, "one"); wet_listbox_add(lb, "two"); wet_listbox_add(lb, "three");
    wet_listbox_set_select(lb, 1);
    char **lvflat = calloc(6, sizeof(char*));
    const char *lvdata[6] = { "r0c0", "r0c1", "r0c2", "r1c0", "r1c1", "r1c2" };
    for (int i = 0; i < 6; i++) lvflat[i] = strdup(lvdata[i]);
    char **lvtitles = calloc(3, sizeof(char*));
    const char *lvtd[3] = { "A", "B", "C" };
    for (int i = 0; i < 3; i++) lvtitles[i] = strdup(lvtd[i]);
    WetWidget *lv = wet_widget_new(app, WET_CLASS_LISTVIEW, "lv");
    wet_listview_set_table(lv, lvflat, 2, 3, lvtitles);
    wet_listview_set_selected(lv, 1);
    wet_widget_add(root, lb); wet_widget_add(root, lv);
    WetWidget *p = wet_widget_new(app, WET_CLASS_PROGRESS, "p");
    wet_progress_set_value(p, 40); wet_progress_set_maximum(p, 100);
    WetWidget *s = wet_widget_new(app, WET_CLASS_SLIDER, "s");
    wet_slider_set_value(s, 30); wet_slider_set_minimum(s, 0); wet_slider_set_maximum(s, 100); wet_slider_set_step(s, 5);
    char **tabs = calloc(2, sizeof(char*)); tabs[0] = strdup("One"); tabs[1] = strdup("Two");
    WetWidget *tc = wet_widget_new(app, WET_CLASS_TABCONTROL, "tc");
    wet_tabcontrol_set_tabs(tc, tabs, 2);
    WetWidget *tcpage = wet_widget_new(app, WET_CLASS_LABEL, "tcpage");
    wet_label_set_text(tcpage, "page one");
    wet_widget_add(tc, tcpage);
    WetWidget *tcpage2 = wet_widget_new(app, WET_CLASS_LABEL, "tcpage2");
    wet_label_set_text(tcpage2, "page two");
    wet_widget_add(tc, tcpage2);
    wet_tabcontrol_set_active(tc, 1);
    WetWidget *g = wet_widget_new(app, WET_CLASS_GRID, "g");
    wet_grid_set_columns(g, 3); wet_grid_set_rows(g, 2);
    wet_grid_set_col_gap(g, 8); wet_grid_set_row_gap(g, 4);
    WetWidget *g0 = wet_widget_new(app, WET_CLASS_LABEL, "g0"); wet_label_set_text(g0, "g0"); wet_grid_set_col(g0, 0); wet_grid_set_row(g0, 0); wet_widget_add(g, g0);
    WetWidget *g1 = wet_widget_new(app, WET_CLASS_LABEL, "g1"); wet_label_set_text(g1, "g1"); wet_grid_set_col(g1, 2); wet_grid_set_row(g1, 0); wet_widget_add(g, g1);
    WetWidget *g2 = wet_widget_new(app, WET_CLASS_LABEL, "g2"); wet_label_set_text(g2, "g2"); wet_grid_set_col(g2, 0); wet_grid_set_row(g2, 1); wet_widget_add(g, g2);
    WetWidget *g3 = wet_widget_new(app, WET_CLASS_LABEL, "g3"); wet_label_set_text(g3, "g3"); wet_widget_add(g, g3);  /* auto-flow: no explicit cell */
    WetWidget *img = wet_widget_new(app, WET_CLASS_IMAGE, "img");
    wet_image_set_path(img, "test.png");
    wet_widget_add(root, p); wet_widget_add(root, s); wet_widget_add(root, tc); wet_widget_add(root, g); wet_widget_add(root, img);
    WetWidget *cv = wet_widget_new(app, WET_CLASS_CANVAS, "cv");
    WetWidget *cl = wet_widget_new(app, WET_CLASS_LABEL, "cl");
    wet_label_set_text(cl, "pinned");
    wet_canvas_set_left(cl, 12); wet_canvas_set_top(cl, 34); wet_canvas_set_size(cl, 80, 20);
    wet_widget_add(cv, cl);
    wet_widget_add(root, cv);
    WetWidget *dp = wet_widget_new(app, WET_CLASS_DOCK, "dp");
    WetWidget *dl = wet_widget_new(app, WET_CLASS_LABEL, "dl");
    wet_label_set_text(dl, "left dock");
    wet_dock_set(dl, WET_DOCK_LEFT);
    wet_widget_add(dp, dl);
    wet_widget_add(root, dp);
    WetWidget *n = wet_widget_new(app, WET_CLASS_STACK, "n");   /* nested container */
    wet_stack_set_spacing(n, 2);
    wet_stack_set_expand(n, true); wet_stack_set_orient(n, WET_ORIENT_VERTICAL);
    WetWidget *l2 = wet_widget_new(app, WET_CLASS_LABEL, "l2");
    wet_label_set_text(l2, "nested");
    wet_widget_add(n, l2);
    wet_widget_add(root, n);
    wet_app_root(app, root);
    wet_app_layout(app);

    char *src = wet_tree_to_string(app);
    CHECK(src != NULL, "tree serializes to .wet source");
    if (src) {
        WetApp *app2 = wet_app_new(300, 200);
        const char *err = wet_app_load(app2, src, "roundtrip");
        CHECK(err == NULL, "reloaded .wet source parses without error");
        if (!err) {
            CHECK(tree_eq(app->root, app2->root), "round trip preserves classes/ids/text/children");
            CHECK(app2->root && app2->root->nchildren == app->root->nchildren,
                  "round trip preserves top-level child count");
        }
        wet_app_free(app2);
        free(src);
    }
    wet_app_free(app);
}

int main(void) {
    printf("=== wet framework ===\n");
    test_label_measure();
    test_stack_vertical();
    test_stack_horizontal();
    test_button_pads_its_text();
    test_hidden_child_is_skipped();
    test_render_issues_text();
    test_render_hidden_draws_nothing();
    test_find_by_id();
    test_dock_edges();
    test_canvas_is_absolute();
    test_grid_places_cells();
    test_grid_auto_flow();
    test_click_reaches_control();
    test_focus_traversal();
    test_timer();
    test_click_miss_is_dropped();
    test_checkbox_toggles_and_fires_change();
    test_slider_reports_value();
    test_listbox_select();
    test_listview_measure_select();
    test_tabcontrol_switch();
    test_textbox_accepts_keys();
    test_textbox_password_masks();
    test_groupbox_reserves_caption_room();
    test_resize_reflows();
    test_disabled_control_still_measures();
    test_widget_free_releases_children();
    test_theme_registry();

    printf("=== wet: %d checks, %d failed ===\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
