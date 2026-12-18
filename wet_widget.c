/*
 * wet_widget.c -- the widget tree, the class registry, text measurement and
 * the theme palette.  Owns nothing else; panels live in wet_layout.c and
 * controls in wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ------------------------------------------------------------ class table */

#define WET_MAX_CLASSES 32
static const WetWidgetClass *g_classes[WET_MAX_CLASSES];
static int g_nclasses;

void wet_class_register(const WetWidgetClass *cls) {
    if (!cls || g_nclasses >= WET_MAX_CLASSES) return;
    g_classes[g_nclasses++] = cls;
}

const WetWidgetClass *wet_class_lookup(WetClassId id) {
    for (int i = 0; i < g_nclasses; i++)
        if (g_classes[i]->id == id) return g_classes[i];
    return NULL;
}

const WetWidgetClass *wet_class_by_name(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < g_nclasses; i++)
        if (strcmp(g_classes[i]->name, name) == 0) return g_classes[i];
    return NULL;
}

/* ------------------------------------------------------------------ tree */

static void wet_widget_free_children(WetWidget *w) {
    for (int i = 0; i < w->nchildren; i++) {
        wet_widget_free(w->children[i]);
        w->children[i] = NULL;
    }
    free(w->children);
    w->children = NULL;
    w->nchildren = w->capchildren = 0;
}

WetWidget *wet_widget_new(WetApp *app, WetClassId cls, const char *id) {
    const WetWidgetClass *c = wet_class_lookup(cls);
    if (!c) return NULL;

    WetWidget *w = (WetWidget *)calloc(1, sizeof *w);
    if (!w) return NULL;

    w->app     = app;
    w->cls     = c;
    w->visible = true;
    w->enabled = true;
    w->id      = id ? strdup(id) : NULL;
    w->slot.halign = -1;   /* -1 = "not set", so the panel decides */
    w->slot.valign = -1;
    w->slot.grid_col = -1; /* -1 = auto-flow, so the grid decides */
    w->slot.grid_row = -1;

    if (c->payload_size) {
        w->payload = calloc(1, c->payload_size);
        if (!w->payload) { free(w->id); free(w); return NULL; }
    }
    if (c->init) c->init(w);

    if (app && w->id) wet_app_index(app, w);
    return w;
}

void wet_widget_free(WetWidget *w) {
    if (!w) return;
    wet_widget_free_children(w);
    if (w->cls->destroy) w->cls->destroy(w);
    if (w->app) {
        /* Unindex, so wet.find() cannot hand back a dead widget. */
        for (int i = 0; i < w->app->index_n; i++) {
            if (w->app->index[i] == w) {
                w->app->index[i] = w->app->index[--w->app->index_n];
                break;
            }
        }
    }
    free(w->id);
    free(w->payload);
    free(w);
}

WetWidget *wet_widget_parent(const WetWidget *w) { return w ? w->parent : NULL; }

WetWidget *wet_widget_child(const WetWidget *w, int index) {
    if (!w || index < 0 || index >= w->nchildren) return NULL;
    return w->children[index];
}

int wet_widget_nchildren(const WetWidget *w) { return w ? w->nchildren : 0; }

void wet_widget_add(WetWidget *parent, WetWidget *child) {
    if (!parent || !child || child == parent) return;
    if (child->parent) wet_widget_remove(child->parent, child);

    if (parent->nchildren == parent->capchildren) {
        int cap = parent->capchildren ? parent->capchildren * 2 : 4;
        WetWidget **grown = (WetWidget **)realloc(parent->children,
                                                  (size_t)cap * sizeof *grown);
        if (!grown) return;
        parent->children = grown;
        parent->capchildren = cap;
    }
    parent->children[parent->nchildren++] = child;
    child->parent = parent;
}

void wet_widget_remove(WetWidget *parent, WetWidget *child) {
    if (!parent || !child) return;
    for (int i = 0; i < parent->nchildren; i++) {
        if (parent->children[i] == child) {
            for (int j = i + 1; j < parent->nchildren; j++)
                parent->children[j - 1] = parent->children[j];
            parent->nchildren--;
            child->parent = NULL;
            return;
        }
    }
}

/* -------------------------------------------------------------- walk passes
 * The three entry points a panel or the app uses to run the layout and draw
 * passes over the whole tree.  A control calls these on its children; a
 * control never calls them on itself. */

void wet_widget_measure(WetWidget *w, WetSize avail) {
    if (!w) return;
    if (!w->visible) { w->desired = (WetSize){0,0}; return; }
    w->cls->measure(w, avail, &w->desired);
}

void wet_widget_arrange(WetWidget *w, WetRect r) {
    if (!w) return;
    w->rect = r;
    if (!w->visible) return;
    w->cls->arrange(w, r);
}

void wet_widget_render(WetWidget *w, WetRender *r) {
    if (!w || !w->visible || !r) return;
    const WetTheme *t = wet_theme_get();
    if (!w->enabled) {
        /* Draw disabled controls in place, but the caller may grey them. */
        (void)t;
    }
    w->cls->render(w, r);
}

/* -------------------------------------------------------------- accessors */

const char  *wet_widget_id     (const WetWidget *w) { return w ? w->id : NULL; }
WetClassId   wet_widget_class (const WetWidget *w) { return w ? w->cls->id : 0; }
const char  *wet_widget_class_name(const WetWidget *w) {
    return (w && w->cls) ? w->cls->name : NULL;
}
WetRect      wet_widget_rect  (const WetWidget *w) { return w ? w->rect : WET_RECT_EMPTY; }
WetSize      wet_widget_desired(const WetWidget *w) { return w ? w->desired : (WetSize){0,0}; }
void        *wet_widget_payload(WetWidget *w)      { return w ? w->payload : NULL; }

void  wet_widget_set_visible(WetWidget *w, bool v) { if (w) w->visible = v; }
bool  wet_widget_visible(const WetWidget *w)       { return w && w->visible; }
void  wet_widget_set_enabled(WetWidget *w, bool v) { if (w) w->enabled = v; }
bool  wet_widget_enabled(const WetWidget *w)       { return w && w->enabled; }

void wet_widget_set_focus(WetApp *app, WetWidget *w) {
    if (!app) return;
    if (app->focus == w) return;
    WetEvent ev; memset(&ev, 0, sizeof ev);
    ev.kind = WET_EVENT_BLUR; ev.target = app->focus; ev.widget = app->focus;
    if (app->focus) wet_dispatch(app, app->focus, &ev);
    app->focus = w;
    if (w) {
        ev.kind = WET_EVENT_FOCUS; ev.target = w; ev.widget = w;
        wet_dispatch(app, w, &ev);
    }
}

void wet_widget_on(WetWidget *w, WetEventKind kind, WetHandler fn, void *ud) {
    if (!w || kind <= WET_EVENT_NONE || kind >= WET_EVENT_COUNT) return;
    w->handlers[kind] = (WetHandlerSlot){ fn, ud, true };
}

/* -------------------------------------------------------------- dispatch */

int wet_dispatch(WetApp *app, WetWidget *w, const WetEvent *ev) {
    if (!w || !ev) return 0;
    const WetHandlerSlot *s = &w->handlers[ev->kind];
    if (s->used && s->fn) {
        if (s->fn(app, w, ev, s->ud)) return 1;
    }
    /* Script handlers run before the event bubbles, so a .wet applet sees
     * the event at the control it came from. */
    if (app && app->wua_dispatch)
        app->wua_dispatch(app->wua_ctx, w, ev);

    /* Bubbles to the parent, the .NET route-event way. */
    return w->parent ? wet_dispatch(app, w->parent, ev) : 0;
}

/* ------------------------------------------------------------------ index */

void wet_app_index(WetApp *app, WetWidget *w) {
    if (!app || !w || !w->id) return;
    if (app->index_n == app->index_cap) {
        int cap = app->index_cap ? app->index_cap * 2 : 16;
        WetWidget **grown = (WetWidget **)realloc(app->index,
                                                  (size_t)cap * sizeof *grown);
        if (!grown) return;
        app->index = grown;
        app->index_cap = cap;
    }
    app->index[app->index_n++] = w;
}

WetWidget *wet_app_lookup(WetApp *app, const char *id) {
    if (!app || !id) return NULL;
    for (int i = 0; i < app->index_n; i++)
        if (app->index[i]->id && strcmp(app->index[i]->id, id) == 0)
            return app->index[i];
    return NULL;
}
