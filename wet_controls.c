/*
 * wet_controls.c -- the leaf controls.
 *
 * Each one is a class: init, measure, arrange, render, input, destroy.  A
 * control measures itself from its own text (never from its current rect), so
 * the layout pass is honest -- a Stack can size a Button from the label it
 * will carry, not the space it happens to occupy.
 *
 * Controls never position themselves.  They only draw inside the rect a panel
 * gave them.
 *
 * Each control's callbacks and vtable live in its own wet_controls_<name>.c;
 * this file keeps the registration glue and the public accessors.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* The per-class modules (wet_controls_<name>.c) register their classes. */
void wet_controls_label_register(void);
void wet_controls_button_register(void);
void wet_controls_textbox_register(void);
void wet_controls_checkbox_register(void);
void wet_controls_listbox_register(void);
void wet_controls_progress_register(void);
void wet_controls_slider_register(void);
void wet_controls_separator_register(void);
void wet_controls_groupbox_register(void);
void wet_controls_image_register(void);
void wet_controls_listview_register(void);

/* ------------------------------------------------------------ registration */

void wet_controls_register(void) {
    wet_controls_label_register();
    wet_controls_button_register();
    wet_controls_textbox_register();
    wet_controls_checkbox_register();
    wet_controls_listbox_register();
    wet_controls_progress_register();
    wet_controls_slider_register();
    wet_controls_separator_register();
    wet_controls_groupbox_register();
    wet_controls_image_register();
    wet_controls_listview_register();
}

/* ------------------------------------------------------------- accessors */

const char *wet_label_text(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_LABEL) ? ((WetLabel *)w->payload)->text : NULL;
}
void wet_label_set_text(WetWidget *w, const char *text) {
    if (!w || w->cls->id != WET_CLASS_LABEL) return;
    WetLabel *l = (WetLabel *)w->payload;
    free(l->text);
    l->text = strdup(text ? text : "");
}

const char *wet_button_text(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_BUTTON) ? ((WetButton *)w->payload)->text : NULL;
}
void wet_button_set_text(WetWidget *w, const char *text) {
    if (!w || w->cls->id != WET_CLASS_BUTTON) return;
    WetButton *b = (WetButton *)w->payload;
    free(b->text);
    b->text = strdup(text ? text : "");
}

const char *wet_textbox_text(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_TEXTBOX) ? ((WetTextBox *)w->payload)->text : NULL;
}
void wet_textbox_set_text(WetWidget *w, const char *text) {
    if (!w || w->cls->id != WET_CLASS_TEXTBOX) return;
    WetTextBox *t = (WetTextBox *)w->payload;
    free(t->text);
    t->text = strdup(text ? text : "");
    t->caret = 0;
    t->sel_anchor = -1;
}
bool wet_textbox_password(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_TEXTBOX) ? ((WetTextBox *)w->payload)->password : false;
}
void wet_textbox_set_password(WetWidget *w, bool on) {
    if (w && w->cls->id == WET_CLASS_TEXTBOX) ((WetTextBox *)w->payload)->password = on;
}

int wet_textbox_caret(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_TEXTBOX) ? ((WetTextBox *)w->payload)->caret : 0;
}
void wet_textbox_set_caret(WetWidget *w, int pos) {
    if (w && w->cls->id == WET_CLASS_TEXTBOX) {
        WetTextBox *t = (WetTextBox *)w->payload;
        int len = (int)strlen(t->text ? t->text : "");
        if (pos < 0) pos = 0;
        if (pos > len) pos = len;
        t->caret = pos;
        t->sel_anchor = -1;   /* setting the caret collapses any selection */
    }
}
int wet_textbox_selection_start(const WetWidget *w) {
    if (!w || w->cls->id != WET_CLASS_TEXTBOX) return -1;
    WetTextBox *t = (WetTextBox *)w->payload;
    if (t->sel_anchor < 0) return -1;
    return t->caret < t->sel_anchor ? t->caret : t->sel_anchor;
}
int wet_textbox_selection_length(const WetWidget *w) {
    if (!w || w->cls->id != WET_CLASS_TEXTBOX) return 0;
    WetTextBox *t = (WetTextBox *)w->payload;
    if (t->sel_anchor < 0) return 0;
    int a = t->caret < t->sel_anchor ? t->caret : t->sel_anchor;
    int b = t->caret > t->sel_anchor ? t->caret : t->sel_anchor;
    return b - a;
}
void wet_textbox_select_all(WetWidget *w) {
    if (w && w->cls->id == WET_CLASS_TEXTBOX) {
        WetTextBox *t = (WetTextBox *)w->payload;
        t->sel_anchor = 0;
        t->caret = (int)strlen(t->text ? t->text : "");
    }
}

const char *wet_checkbox_text(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_CHECKBOX) ? ((WetCheckBox *)w->payload)->text : NULL;
}
bool wet_checkbox_checked(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_CHECKBOX) ? ((WetCheckBox *)w->payload)->checked : false;
}
void wet_checkbox_set_text(WetWidget *w, const char *text) {
    if (!w || w->cls->id != WET_CLASS_CHECKBOX) return;
    WetCheckBox *c = (WetCheckBox *)w->payload;
    free(c->text);
    c->text = strdup(text ? text : "");
}
void wet_checkbox_set_checked(WetWidget *w, bool on) {
    if (w && w->cls->id == WET_CLASS_CHECKBOX) ((WetCheckBox *)w->payload)->checked = on;
}

int         wet_listbox_count  (const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_LISTBOX) ? ((WetListBox *)w->payload)->nitems : 0;
}
const char *wet_listbox_item   (const WetWidget *w, int index) {
    if (!w || w->cls->id != WET_CLASS_LISTBOX) return NULL;
    WetListBox *l = (WetListBox *)w->payload;
    if (index < 0 || index >= l->nitems) return NULL;
    return l->items[index];
}
int  wet_listbox_select(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_LISTBOX) ? ((WetListBox *)w->payload)->selected : -1;
}
void wet_listbox_add(WetWidget *w, const char *text) {
    if (!w || w->cls->id != WET_CLASS_LISTBOX) return;
    WetListBox *l = (WetListBox *)w->payload;
    if (l->nitems == l->cap) {
        int cap = l->cap ? l->cap * 2 : 8;
        char **grown = (char **)realloc(l->items, (size_t)cap * sizeof *grown);
        if (!grown) return;
        l->items = grown;
        l->cap = cap;
    }
    l->items[l->nitems++] = strdup(text ? text : "");
}
void wet_listbox_set_select(WetWidget *w, int index) {
    if (!w || w->cls->id != WET_CLASS_LISTBOX) return;
    WetListBox *l = (WetListBox *)w->payload;
    if (index < -1 || index >= l->nitems) return;
    l->selected = index;
}
void wet_listbox_remove_at(WetWidget *w, int index) {
    if (!w || w->cls->id != WET_CLASS_LISTBOX) return;
    WetListBox *l = (WetListBox *)w->payload;
    if (index < 0 || index >= l->nitems) return;
    free(l->items[index]);
    for (int i = index + 1; i < l->nitems; i++) l->items[i - 1] = l->items[i];
    l->nitems--;
    if (l->selected >= l->nitems) l->selected = l->nitems - 1;
}
void wet_listbox_clear(WetWidget *w) {
    if (!w || w->cls->id != WET_CLASS_LISTBOX) return;
    WetListBox *l = (WetListBox *)w->payload;
    for (int i = 0; i < l->nitems; i++) free(l->items[i]);
    l->nitems = 0;
    l->selected = -1;
}

int wet_progress_value(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_PROGRESS) ? ((WetProgress *)w->payload)->value : 0;
}
void wet_progress_set_value(WetWidget *w, int v) {
    if (w && w->cls->id == WET_CLASS_PROGRESS) {
        WetProgress *p = (WetProgress *)w->payload;
        if (v < p->minimum) v = p->minimum;
        if (v > p->maximum) v = p->maximum;
        p->value = v;
    }
}
int wet_progress_maximum(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_PROGRESS) ? ((WetProgress *)w->payload)->maximum : 100;
}
void wet_progress_set_maximum(WetWidget *w, int v) {
    if (w && w->cls->id == WET_CLASS_PROGRESS) ((WetProgress *)w->payload)->maximum = v;
}

int wet_slider_value(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_SLIDER) ? ((WetSlider *)w->payload)->value : 0;
}
void wet_slider_set_value(WetWidget *w, int v) {
    if (w && w->cls->id == WET_CLASS_SLIDER) {
        WetSlider *s = (WetSlider *)w->payload;
        if (v < s->minimum) v = s->minimum;
        if (v > s->maximum) v = s->maximum;
        s->value = v;
    }
}
int wet_slider_minimum(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_SLIDER) ? ((WetSlider *)w->payload)->minimum : 0;
}
int wet_slider_maximum(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_SLIDER) ? ((WetSlider *)w->payload)->maximum : 100;
}
void wet_slider_set_minimum(WetWidget *w, int v) {
    if (w && w->cls->id == WET_CLASS_SLIDER) ((WetSlider *)w->payload)->minimum = v;
}
void wet_slider_set_maximum(WetWidget *w, int v) {
    if (w && w->cls->id == WET_CLASS_SLIDER) ((WetSlider *)w->payload)->maximum = v;
}
void wet_slider_set_step(WetWidget *w, int v) {
    if (w && w->cls->id == WET_CLASS_SLIDER) ((WetSlider *)w->payload)->step = v;
}

const char *wet_groupbox_text(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_GROUPBOX) ? ((WetGroupBox *)w->payload)->text : NULL;
}
void wet_groupbox_set_text(WetWidget *w, const char *text) {
    if (!w || w->cls->id != WET_CLASS_GROUPBOX) return;
    WetGroupBox *g = (WetGroupBox *)w->payload;
    free(g->text);
    g->text = strdup(text ? text : "");
}

bool wet_label_wrap(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_LABEL) ? ((WetLabel *)w->payload)->wrap : false;
}
void wet_label_set_wrap(WetWidget *w, bool on) {
    if (w && w->cls->id == WET_CLASS_LABEL) ((WetLabel *)w->payload)->wrap = on;
}
int wet_image_width(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_IMAGE) ? ((WetImage *)w->payload)->width : 0;
}
int wet_image_height(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_IMAGE) ? ((WetImage *)w->payload)->height : 0;
}
const char *wet_image_path(const WetWidget *w) {
    return (w && w->cls->id == WET_CLASS_IMAGE) ? ((WetImage *)w->payload)->path : NULL;
}
void wet_image_set_path(WetWidget *w, const char *path) {
    if (!w || w->cls->id != WET_CLASS_IMAGE) return;
    WetImage *im = (WetImage *)w->payload;
    free(im->path);
    im->path = path ? strdup(path) : NULL;
}
