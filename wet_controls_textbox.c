/*
 * wet_controls_textbox.c -- the TextBox control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_textbox_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- TextBox */

static void textbox_init(WetWidget *w) {
    WetTextBox *t = (WetTextBox *)w->payload;
    t->text = strdup("");
    t->caret = 0;
    t->sel_anchor = -1;
    t->scroll = 0;
}

static void textbox_destroy(WetWidget *w) { free(((WetTextBox *)w->payload)->text); }

static void textbox_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    WetTextBox *t = (WetTextBox *)w->payload;
    const WetTheme *t2 = wet_theme_get();
    int fh = wet_text_height();
    int rows = t->multiline ? 4 : 1;
    int inner = t->text ? wet_text_width(t->text) : 0;
    int want = inner + fh;
    if (avail.w > 0 && want > avail.w) want = avail.w;
    if (want < fh * 2) want = fh * 2;
    *desired = (WetSize){ want, rows * fh + t2->font_scale * 2 };
}

static void textbox_arrange(WetWidget *w, WetRect r) { (void)w; (void)r; }

/* Replace t->text[start,end) with insert; move the caret past the insertion,
   clear the selection, and fire WET_EVENT_TEXTCHANGED. */
static void tbox_replace(WetWidget *w, WetTextBox *t, int start, int end, const char *insert) {
    size_t oldlen = strlen(t->text ? t->text : "");
    size_t inslen = strlen(insert);
    if (start < 0) start = 0;
    if (end > (int)oldlen) end = (int)oldlen;
    if (start > end) start = end;
    char *nt = (char *)malloc(oldlen - (size_t)(end - start) + inslen + 1);
    if (!nt) return;
    memcpy(nt, t->text ? t->text : "", (size_t)start);
    memcpy(nt + start, insert, inslen);
    memcpy(nt + start + inslen, t->text ? t->text + end : "", oldlen - (size_t)end);
    nt[oldlen - (size_t)(end - start) + inslen] = 0;
    free(t->text);
    t->text = nt;
    t->caret = start + (int)inslen;
    t->sel_anchor = -1;
    WetEvent out; memset(&out, 0, sizeof out);
    out.kind = WET_EVENT_TEXTCHANGED; out.widget = w; out.target = w;
    wet_dispatch(w->app, w, &out);
}

static int tbox_sel_start(const WetTextBox *t) {
    if (t->sel_anchor < 0) return -1;
    return t->caret < t->sel_anchor ? t->caret : t->sel_anchor;
}
static int tbox_sel_len(const WetTextBox *t) {
    if (t->sel_anchor < 0) return 0;
    int a = t->caret < t->sel_anchor ? t->caret : t->sel_anchor;
    int b = t->caret > t->sel_anchor ? t->caret : t->sel_anchor;
    return b - a;
}
/* Prefix width in pixels: x offset of character index idx. */
static int tbox_offset(const char *s, int idx) {
    int x = 0; char c[2];
    for (int i = 0; i < idx && s[i]; i++) { c[0] = s[i]; c[1] = 0; x += wet_text_width(c); }
    return x;
}

static void textbox_render(WetWidget *w, WetRender *r) {
    WetTextBox *t = (WetTextBox *)w->payload;
    const WetTheme *th = wet_theme_get();
    wet_r_sunken(r, w->rect, w->rect, th->sunken);
    if (w->focused)
        wet_r_rect(r, w->rect, (WetRect){ w->rect.x + 2, w->rect.y + 2,
                                          w->rect.w - 4, w->rect.h - 4 },
                   th->accent);
    const char *s = t->text ? t->text : "";
    char masked[1024];
    if (t->password) {
        size_t n = strlen(s);
        if (n >= sizeof masked) n = sizeof masked - 1;
        memset(masked, '*', n);
        masked[n] = 0;
        s = masked;
    }
    WetColor c = w->enabled ? th->text : th->text_dim;
    int x0 = w->rect.x + 4, y0 = w->rect.y + 3;
    int fh = wet_text_height();
    wet_r_text(r, w->rect, x0, y0, s, c);
    int sel_start = tbox_sel_start(t);
    int sel_len = tbox_sel_len(t);
    if (sel_len > 0 && w->enabled) {
        int xs = x0 + tbox_offset(s, sel_start);
        int xe = x0 + tbox_offset(s, sel_start + sel_len);
        wet_r_fill(r, w->rect, (WetRect){ xs, y0, xe - xs, fh }, th->selection);
        char *seg = (char *)malloc((size_t)sel_len + 1);
        if (seg) {
            memcpy(seg, s + sel_start, (size_t)sel_len);
            seg[sel_len] = 0;
            wet_r_text(r, w->rect, xs, y0, seg, th->selection_text);
            free(seg);
        }
    }
    if (w->focused) {
        int xc = x0 + tbox_offset(s, t->caret);
        wet_r_fill(r, w->rect, (WetRect){ xc, y0, 2, fh },
                   w->enabled ? th->accent : th->text_dim);
    }
}

static int textbox_input(WetWidget *w, const void *ev) {
    const WetEvent *e = (const WetEvent *)ev;
    WetTextBox *t = (WetTextBox *)w->payload;
    if (e->kind != WET_EVENT_KEYDOWN) return 0;

    bool shift = (e->mods & WET_MOD_SHIFT) != 0;
    bool ctrl  = (e->mods & WET_MOD_CTRL) != 0;
    int sel_start = tbox_sel_start(t);
    int sel_len = tbox_sel_len(t);
    int len = (int)strlen(t->text ? t->text : "");

    if (ctrl && (e->key == 'a' || e->key == 'A')) {  /* select all */
        t->sel_anchor = 0;
        t->caret = len;
        return 1;
    }
    if (ctrl) return 0;  /* Ctrl+C/X/V (clipboard) and other ctrl chords: host's */

    switch (e->key) {
    case 0x25:  /* Left */
        if (shift) { if (t->sel_anchor < 0) t->sel_anchor = t->caret; t->caret = t->caret > 0 ? t->caret - 1 : 0; }
        else if (t->sel_anchor >= 0) { t->caret = tbox_sel_start(t); t->sel_anchor = -1; }
        else t->caret = t->caret > 0 ? t->caret - 1 : 0;
        return 1;
    case 0x27:  /* Right */
        if (shift) { if (t->sel_anchor < 0) t->sel_anchor = t->caret; t->caret = t->caret < len ? t->caret + 1 : len; }
        else if (t->sel_anchor >= 0) { t->caret = t->caret > t->sel_anchor ? t->caret : t->sel_anchor; t->sel_anchor = -1; }
        else t->caret = t->caret < len ? t->caret + 1 : len;
        return 1;
    case 0x24:  /* Home */
        if (shift) { if (t->sel_anchor < 0) t->sel_anchor = t->caret; t->caret = 0; }
        else { t->caret = 0; t->sel_anchor = -1; }
        return 1;
    case 0x23:  /* End */
        if (shift) { if (t->sel_anchor < 0) t->sel_anchor = t->caret; t->caret = len; }
        else { t->caret = len; t->sel_anchor = -1; }
        return 1;
    case 0x2E:  /* Delete: forward delete (or selection) */
        if (sel_len > 0) tbox_replace(w, t, sel_start, sel_start + sel_len, "");
        else if (t->caret < len) tbox_replace(w, t, t->caret, t->caret + 1, "");
        return 1;
    case '\b':  /* Backspace: delete before caret (or selection) */
        if (sel_len > 0) tbox_replace(w, t, sel_start, sel_start + sel_len, "");
        else if (t->caret > 0) tbox_replace(w, t, t->caret - 1, t->caret, "");
        return 1;
    default: break;
    }
    if (e->key >= 32 && e->key < 127) {  /* printable insert at caret */
        char buf[2] = { (char)e->key, 0 };
        if (sel_len > 0) tbox_replace(w, t, sel_start, sel_start + sel_len, buf);
        else tbox_replace(w, t, t->caret, t->caret, buf);
        return 1;
    }
    return 0;  /* Tab, Up/Down (multiline), unconsumed */
}


    static const WetWidgetClass textbox_cls = {
        "textbox", WET_CLASS_TEXTBOX, sizeof(WetTextBox),
        textbox_init, textbox_measure, textbox_arrange, textbox_render, textbox_input, textbox_destroy
    };

void wet_controls_textbox_register(void) {
    wet_class_register(&textbox_cls);
}
