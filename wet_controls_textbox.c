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
    wet_r_text(r, w->rect, w->rect.x + 4, w->rect.y + 3, s, c);
}

static int textbox_input(WetWidget *w, const void *ev) {
    const WetEvent *e = (const WetEvent *)ev;
    WetTextBox *t = (WetTextBox *)w->payload;
    if (e->kind == WET_EVENT_KEYDOWN) {
        if (e->key == '\b') {
            size_t n = strlen(t->text ? t->text : "");
            if (n) {
                char *nt = (char *)malloc(n);
                if (nt) { memcpy(nt, t->text, n - 1); nt[n - 1] = 0;
                           free(t->text); t->text = nt; }
            }
        } else if (e->key >= 32 && e->key < 127) {
            size_t n = strlen(t->text ? t->text : "");
            char *nt = (char *)malloc(n + 2);
            if (nt) { if (t->text) memcpy(nt, t->text, n);
                      nt[n] = (char)e->key; nt[n + 1] = 0;
                      free(t->text); t->text = nt; }
        } else {
            return 0;
        }
        WetEvent out; memset(&out, 0, sizeof out);
        out.kind = WET_EVENT_TEXTCHANGED; out.widget = w; out.target = w;
        wet_dispatch(w->app, w, &out);
        return 1;
    }
    return 0;
}


    static const WetWidgetClass textbox_cls = {
        "textbox", WET_CLASS_TEXTBOX, sizeof(WetTextBox),
        textbox_init, textbox_measure, textbox_arrange, textbox_render, textbox_input, textbox_destroy
    };

void wet_controls_textbox_register(void) {
    wet_class_register(&textbox_cls);
}
