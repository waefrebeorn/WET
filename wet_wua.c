/*
 * wet_wua.c -- the Wua half of the .wet framework.
 *
 * A .wet applet is a Wua script (slerm-Lua 5.4 syntax, wb_lv engine) that
 * calls wet.applet{...}.  The script builds the tree by calling constructors
 * -- wet.stack{ wet.label{text="A"} } -- and the host walks the resulting
 * tables, creating a real WetWidget for each one.  Numeric keys in a table
 * are children, which is the Wua idiom for a panel's content and reads like
 * XAML's nested elements.
 *
 * Event handlers are plain Wua functions.  The host stores them by value and
 * calls them through wb_lv_pcall, so a raising script cannot take the shell
 * down.  A handler receives `self`, a proxy whose metatable reads and writes
 * the widget's real properties -- so `wet.find("name").text = "x"` works
 * exactly as it reads, and `w.onclick = fn` attaches a handler at runtime.
 */
#include "wet_internal.h"
#include "wet_wua.h"
#include "wet_lua.h"   /* compat typedefs for the wet_lua_* wrappers below */

#include "wb_lv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ---------------------------------------------------------------- context */

typedef struct WetWuaCtx WetWuaCtx;

struct WetWua { WetWuaCtx *ctx; };

typedef struct WetHandlerRef {
    WetWidget   *w;
    WetEventKind kind;
    wb_lv_value  fn;
} WetHandlerRef;

struct WetWuaCtx {
    wb_lv    *L;
    WetApp   *app;

    /* Stored Lua handlers: widget + kind + function value. */
    WetHandlerRef *handlers;
    int nhandlers, caphandlers;

    /* Metatable for widget proxies, and the property accessor tables. */
    wb_lv_table *proxy_meta;
    wb_lv_table *proxy_index;      /* name -> getter C function */
    wb_lv_table *proxy_newindex;   /* name -> setter C function */
};

static WetWuaCtx *g_ctx;   /* one applet per process is the .wet model */

/* --------------------------------------------------------------- helpers */

static wb_lv_value str(const char *s) { return wb_lv_str(s); }

/* A key that must match a script's own literal.  The interpreter hashes table
 * keys by string identity, so a plain wb_lv_str("id") never finds the "id"
 * the lexer interned.  Intern every key we look up in a script table. */
static wb_lv_value k(wb_lv *L, const char *s) {
    return wb_lv_str(wb_lv_intern(L, s, strlen(s)));
}

static const char *kind_name(WetEventKind k) {
    switch (k) {
    case WET_EVENT_CLICK:        return "click";
    case WET_EVENT_DBLCLICK:     return "dblclick";
    case WET_EVENT_CHANGE:       return "change";
    case WET_EVENT_TEXTCHANGED:  return "textchanged";
    case WET_EVENT_SELECT:       return "select";
    case WET_EVENT_FOCUS:        return "focus";
    case WET_EVENT_BLUR:         return "blur";
    case WET_EVENT_KEYDOWN:      return "keydown";
    case WET_EVENT_KEYUP:        return "keyup";
    case WET_EVENT_MOUSEDOWN:    return "mousedown";
    case WET_EVENT_MOUSEUP:      return "mouseup";
    case WET_EVENT_MOUSEMOVE:    return "mousemove";
    case WET_EVENT_PAINT:        return "paint";
    default:                     return NULL;
    }
}

static WetEventKind kind_from(const char *name) {
    for (int k = 1; k < WET_EVENT_COUNT; k++)
        if (strcmp(kind_name((WetEventKind)k), name) == 0) return (WetEventKind)k;
    return WET_EVENT_NONE;
}

/* Get a widget pointer from a proxy table's hidden field. */
static WetWidget *proxy_widget(wb_lv *L, wb_lv_table *t) {
    if (!t) return NULL;
    wb_lv_value v = wb_lv_table_get(L, t, k(L, "_wet_ptr"));
    if (v.t == WB_LV_INT) return (WetWidget *)(intptr_t)v.as.i;
    return NULL;
}

static void proxy_set_ptr(wb_lv *L, wb_lv_table *t, WetWidget *w) {
    if (!t) return;
    wb_lv_table_set(L, t, k(L, "_wet_ptr"),
                    wb_lv_integer((int64_t)(intptr_t)w));
}

/* --------------------------------------------------------------- builder */

typedef struct {
    WetWuaCtx   *ctx;
    const char  *cls;       /* table key holding the class name */
    WetClassId   id;
} BuildErr;

static WetClassId class_from_name(const char *name) {
    if (!name) return 0;
    struct { const char *n; WetClassId id; } tab[] = {
        {"label", WET_CLASS_LABEL},       {"button", WET_CLASS_BUTTON},
        {"textbox", WET_CLASS_TEXTBOX},   {"checkbox", WET_CLASS_CHECKBOX},
        {"listbox", WET_CLASS_LISTBOX},   {"progress", WET_CLASS_PROGRESS},
        {"slider", WET_CLASS_SLIDER},     {"separator", WET_CLASS_SEPARATOR},
        {"groupbox", WET_CLASS_GROUPBOX}, {"image", WET_CLASS_IMAGE},
        {"stack", WET_CLASS_STACK},       {"dock", WET_CLASS_DOCK},
        {"canvas", WET_CLASS_CANVAS},     {"grid", WET_CLASS_GRID},
        {"tabcontrol", WET_CLASS_TABCONTROL}, {"listview", WET_CLASS_LISTVIEW},
        {NULL, 0}
    };
    for (int i = 0; tab[i].n; i++)
        if (strcmp(tab[i].n, name) == 0) return tab[i].id;
    return 0;
}

/* Apply a string property. */
static void set_string_prop(WetWuaCtx *ctx, WetWidget *w, const char *key,
                            const char *val) {
    if (strcmp(key, "text") == 0) {
        switch (w->cls->id) {
        case WET_CLASS_LABEL:    wet_label_set_text(w, val); return;
        case WET_CLASS_BUTTON:   wet_button_set_text(w, val); return;
        case WET_CLASS_TEXTBOX:  wet_textbox_set_text(w, val); return;
        case WET_CLASS_CHECKBOX: wet_checkbox_set_text(w, val); return;
        case WET_CLASS_GROUPBOX: wet_groupbox_set_text(w, val); return;
        default: return;
        }
    }
    if (strcmp(key, "src") == 0 || strcmp(key, "path") == 0) {
            if (w->cls->id == WET_CLASS_IMAGE) wet_image_set_path(w, val);
            return;
        }
    if (strcmp(key, "orient") == 0) {
        if (val && strcmp(val, "horizontal") == 0) wet_stack_set_orient(w, WET_ORIENT_HORIZONTAL);
        else if (val && strcmp(val, "vertical") == 0) wet_stack_set_orient(w, WET_ORIENT_VERTICAL);
        return;
    }
    (void)ctx;
}

static void set_int_prop(WetWidget *w, const char *key, int v) {
    if (strcmp(key, "spacing") == 0)   { wet_stack_set_spacing(w, v); return; }
    if (strcmp(key, "checked") == 0)   { wet_checkbox_set_checked(w, v != 0); return; }
    if (strcmp(key, "value") == 0) {
        if (w->cls->id == WET_CLASS_PROGRESS) { wet_progress_set_value(w, v); return; }
        if (w->cls->id == WET_CLASS_SLIDER)   { wet_slider_set_value(w, v); return; }
        return;
    }
    if (strcmp(key, "maximum") == 0) {
        if (w->cls->id == WET_CLASS_PROGRESS) { wet_progress_set_maximum(w, v); return; }
        if (w->cls->id == WET_CLASS_SLIDER)   { wet_slider_set_maximum(w, v); return; }
        return;
    }
    if (strcmp(key, "minimum") == 0) {
        if (w->cls->id == WET_CLASS_SLIDER) { wet_slider_set_minimum(w, v); return; }
        return;
    }
    if (strcmp(key, "selected") == 0)  {
        if (w->cls->id == WET_CLASS_LISTVIEW) wet_listview_set_selected(w, v);
        else wet_listbox_set_select(w, v);
        return;
    }
    if (strcmp(key, "password") == 0)  { wet_textbox_set_password(w, v != 0); return; }
    if (strcmp(key, "columns") == 0)   { wet_grid_set_columns(w, v); return; }
    if (strcmp(key, "rows") == 0)      { wet_grid_set_rows(w, v); return; }
    if (strcmp(key, "cols") == 0)     { if (w->cls->id == WET_CLASS_GRID) wet_grid_set_columns(w, v); return; }
    if (strcmp(key, "col_gap") == 0)  { if (w->cls->id == WET_CLASS_GRID) wet_grid_set_col_gap(w, v); return; }
    if (strcmp(key, "row_gap") == 0)  { if (w->cls->id == WET_CLASS_GRID) wet_grid_set_row_gap(w, v); return; }
    if (strcmp(key, "step") == 0)     { if (w->cls->id == WET_CLASS_SLIDER) wet_slider_set_step(w, v); return; }
    if (strcmp(key, "dock") == 0) {
        static const WetDock d[] = { WET_DOCK_NONE, WET_DOCK_LEFT, WET_DOCK_TOP,
                                     WET_DOCK_RIGHT, WET_DOCK_BOTTOM, WET_DOCK_FILL };
        if (v >= 0 && v < 6) wet_dock_set(w, d[v]);
        return;
    }
    if (strcmp(key, "left") == 0)    { wet_canvas_set_left(w, v); return; }
    if (strcmp(key, "top") == 0)     { wet_canvas_set_top(w, v); return; }
    if (strcmp(key, "col") == 0)     { wet_grid_set_col(w, v); return; }
    if (strcmp(key, "row") == 0)     { wet_grid_set_row(w, v); return; }
    if (strcmp(key, "orient") == 0)  { wet_stack_set_orient(w, v ? WET_ORIENT_HORIZONTAL : WET_ORIENT_VERTICAL); return; }
    if (strcmp(key, "expand") == 0)  { wet_stack_set_expand(w, v != 0); return; }
    if (strcmp(key, "wrap") == 0)    { wet_label_set_wrap(w, v != 0); return; }
    if (strcmp(key, "visible") == 0) { wet_widget_set_visible(w, v != 0); return; }
    if (strcmp(key, "enabled") == 0) { wet_widget_set_enabled(w, v != 0); return; }
}

/* Register one script handler.  With replace=true (runtime attach through a
 * proxy) any previous handler for the same widget+kind is dropped first, so
 * `w.onclick = fn2` after `w.onclick = fn1` fires fn2 only. */
static void add_handler(WetWuaCtx *ctx, WetWidget *w, WetEventKind kind,
                        wb_lv_value fn, bool replace) {
    if (replace) {
        for (int i = 0; i < ctx->nhandlers; i++) {
            if (ctx->handlers[i].w == w && ctx->handlers[i].kind == kind) {
                ctx->handlers[i].fn = fn;
                return;
            }
        }
    }
    if (ctx->nhandlers == ctx->caphandlers) {
        int cap = ctx->caphandlers ? ctx->caphandlers * 2 : 16;
        WetHandlerRef *grown = (WetHandlerRef *)realloc(ctx->handlers,
                                                        (size_t)cap * sizeof *grown);
        if (!grown) return;
        ctx->handlers = grown;
        ctx->caphandlers = cap;
    }
    ctx->handlers[ctx->nhandlers].w    = w;
    ctx->handlers[ctx->nhandlers].kind = kind;
    ctx->handlers[ctx->nhandlers].fn   = fn;
    ctx->nhandlers++;
}

/* Apply a constructor table's named properties, listbox items, explicit
 * size and event handlers to a fresh widget.  Shared by build_widget (the
 * wet.<cls>{...} form) and wet.create(cls, id, {...}). */

/* ---- listview / tabcontrol construction helpers (Wua) ---- */
static wb_lv_table *lv_cols_table(WetWuaCtx *ctx, WetWidget *w) {
    wb_lv *L = ctx->L; int nc = wet_listview_ncols(w);
    wb_lv_table *arr = wb_lv_table_new(L, nc > 0 ? nc : 1, 0);
    for (int c = 0; c < nc; c++) { const char *s = wet_listview_title(w, c);
        wb_lv_table_set(L, arr, wb_lv_integer(c + 1), s ? str(s) : wb_lv_nil()); }
    return arr;
}
static wb_lv_table *lv_rows_table(WetWuaCtx *ctx, WetWidget *w) {
    wb_lv *L = ctx->L; int nr = wet_listview_nrows(w), nc = wet_listview_ncols(w);
    wb_lv_table *arr = wb_lv_table_new(L, nr > 0 ? nr : 1, 0);
    for (int r = 0; r < nr; r++) {
        wb_lv_table *row = wb_lv_table_new(L, nc > 0 ? nc : 1, 0);
        for (int c = 0; c < nc; c++) { const char *s = wet_listview_cell(w, r, c);
            wb_lv_table_set(L, row, wb_lv_integer(c + 1), s ? str(s) : wb_lv_nil()); }
        wb_lv_value v; v.t = WB_LV_TABLE; v.as.tab = row;
        wb_lv_table_set(L, arr, wb_lv_integer(r + 1), v);
    }
    return arr;
}
static void wua_lv_apply(WetWuaCtx *ctx, WetWidget *w, wb_lv_table *rows_tbl, wb_lv_table *cols_tbl) {
    wb_lv *L = ctx->L;
    int ncols = cols_tbl ? (int)wb_lv_table_len(cols_tbl) : 0;
    int nrows = rows_tbl ? (int)wb_lv_table_len(rows_tbl) : 0;
    if (ncols <= 0) {
        for (int i = 1; i <= nrows; i++) {
            wb_lv_value r = wb_lv_table_get(L, rows_tbl, wb_lv_integer(i));
            if (r.t == WB_LV_TABLE) { int rl = (int)wb_lv_table_len(r.as.tab); if (rl > ncols) ncols = rl; }
        }
    }
    if (ncols <= 0) ncols = 1;
    char **flat = calloc((size_t)(nrows > 0 ? nrows : 1) * (size_t)ncols, sizeof(char *));
    for (int i = 0; i < nrows; i++) {
        wb_lv_value r = wb_lv_table_get(L, rows_tbl, wb_lv_integer(i + 1));
        for (int j = 0; j < ncols; j++) {
            const char *s = "";
            if (r.t == WB_LV_TABLE) {
                wb_lv_value c = wb_lv_table_get(L, r.as.tab, wb_lv_integer(j + 1));
                if (c.t == WB_LV_STR) s = wb_lv_tostring(c);
            }
            flat[i * ncols + j] = strdup(s);
        }
    }
    char **titles = calloc((size_t)ncols, sizeof(char *));
    for (int c = 0; c < ncols; c++) {
        const char *s = "";
        if (cols_tbl) { wb_lv_value v = wb_lv_table_get(L, cols_tbl, wb_lv_integer(c + 1));
            if (v.t == WB_LV_STR) s = wb_lv_tostring(v); }
        titles[c] = strdup(s);
    }
    wet_listview_set_table(w, flat, nrows, ncols, titles);
}
static void wua_tc_apply_tabs(WetWuaCtx *ctx, WetWidget *w, wb_lv_table *tabs_tbl) {
    wb_lv *L = ctx->L;
    int n = tabs_tbl ? (int)wb_lv_table_len(tabs_tbl) : 0;
    char **labels = calloc((size_t)(n > 0 ? n : 1), sizeof(char *));
    for (int i = 0; i < n; i++) {
        wb_lv_value v = wb_lv_table_get(L, tabs_tbl, wb_lv_integer(i + 1));
        labels[i] = strdup(v.t == WB_LV_STR ? wb_lv_tostring(v) : "");
    }
    wet_tabcontrol_set_tabs(w, labels, n);
}

static void apply_ctor_table(WetWuaCtx *ctx, WetWidget *w, wb_lv_table *t) {
    wb_lv *L = ctx->L;
    /* Order-independent construction: a script may write {selected=1,
     * items={...}} or {value=150, maximum=200} in any order, but selected
     * is rejected until items exist and value clamps to the CURRENT range.
     * So populate items and apply minimum/maximum first, then the full
     * property pass re-applies selected/value against the final state. */
    if (w->cls->id == WET_CLASS_LISTBOX) {
        wb_lv_value iv = wb_lv_table_get(L, t, k(L, "items"));
        if (iv.t == WB_LV_TABLE) {
            size_t in = wb_lv_table_len(iv.as.tab);
            for (size_t i = 1; i <= in; i++) {
                wb_lv_value v = wb_lv_table_get(L, iv.as.tab, wb_lv_integer((int64_t)i));
                if (v.t == WB_LV_STR) wet_listbox_add(w, wb_lv_tostring(v));
            }
        }
    }

    if (w->cls->id == WET_CLASS_LISTVIEW) {
        wb_lv_value rv = wb_lv_table_get(L, t, k(L, "rows"));
        wb_lv_value cv = wb_lv_table_get(L, t, k(L, "columns"));
        wua_lv_apply(ctx, w,
                     (rv.t == WB_LV_TABLE) ? rv.as.tab : NULL,
                     (cv.t == WB_LV_TABLE) ? cv.as.tab : NULL);
    } else if (w->cls->id == WET_CLASS_TABCONTROL) {
        wb_lv_value tv = wb_lv_table_get(L, t, k(L, "tabs"));
        if (tv.t == WB_LV_TABLE) wua_tc_apply_tabs(ctx, w, tv.as.tab);
        wb_lv_value av = wb_lv_table_get(L, t, k(L, "active"));
        if (av.t != WB_LV_NIL) { int ok = 0; wet_tabcontrol_set_active(w, (int)wb_lv_tointeger(av, &ok)); }
        wb_lv_value sv = wb_lv_table_get(L, t, k(L, "select"));
        if (sv.t != WB_LV_NIL) { int ok = 0; wet_tabcontrol_set_active(w, (int)wb_lv_tointeger(sv, &ok)); }
    }
    {
        wb_lv_value mn = wb_lv_table_get(L, t, k(L, "minimum"));
        wb_lv_value mx = wb_lv_table_get(L, t, k(L, "maximum"));
        int ok = 0, v;
        v = (int)wb_lv_tointeger(mn, &ok); if (ok) set_int_prop(w, "minimum", v);
        ok = 0; v = (int)wb_lv_tointeger(mx, &ok); if (ok) set_int_prop(w, "maximum", v);
    }

    static const char *props[] = {
        "text", "spacing", "checked", "value", "maximum", "minimum",
        "selected", "password", "columns", "cols", "rows", "col_gap", "row_gap", "step", "dock", "left", "top",
        "col", "row", "orient", "expand", "wrap", "src", "path", "visible", "enabled", NULL
    };
    for (int i = 0; props[i]; i++) {
        wb_lv_value v = wb_lv_table_get(L, t, k(L, props[i]));
        if (v.t == WB_LV_NIL) continue;
        if (v.t == WB_LV_STR) {
            set_string_prop(ctx, w, props[i], wb_lv_tostring(v));
        } else if (v.t == WB_LV_INT) {
            set_int_prop(w, props[i], (int)v.as.i);
        } else if (v.t == WB_LV_BOOL) {
            set_int_prop(w, props[i], v.as.b ? 1 : 0);
        } else if (v.t == WB_LV_NUM) {
            set_int_prop(w, props[i], (int)v.as.n);
        }
    }

    /* An explicit designer size (a form designer places a button at exactly
     * 100x28).  The canvas honours it over the control's measured size. */
    {
        wb_lv_value wv = wb_lv_table_get(L, t, k(L, "w"));
        wb_lv_value hv = wb_lv_table_get(L, t, k(L, "h"));
        if (wv.t == WB_LV_INT && hv.t == WB_LV_INT)
            wet_canvas_set_size(w, (int)wv.as.i, (int)hv.as.i);
    }

    /* Event handlers. */
    for (int ev = 1; ev < WET_EVENT_COUNT; ev++) {
        const char *base = kind_name((WetEventKind)ev);
        if (!base) continue;
        char kn[32];
        snprintf(kn, sizeof kn, "on%s", base);
        wb_lv_value fn = wb_lv_table_get(L, t, k(L, kn));
        if (fn.t != WB_LV_FUNCTION && fn.t != WB_LV_CFUNCTION) continue;
        add_handler(ctx, w, (WetEventKind)ev, fn, false);
    }
}

/* Build one widget from a table.  Returns NULL and fills err on failure. */
static WetWidget *build_widget(WetWuaCtx *ctx, wb_lv_table *t, const char **err) {
    wb_lv *L = ctx->L;
    WetWidget *w = NULL;

    /* A widget proxy (from wet.create / wet.find) used as a nested element
     * or as the applet content IS the widget -- return it as-is instead of
     * demanding a constructor marker.  This is the dynamic-build pattern:
     * create a canvas, attach children, then hand it to wet.applet. */
    w = proxy_widget(L, t);
    if (w) return w;

    wb_lv_value cls = wb_lv_table_get(L, t, k(L, "__wet"));
    if (cls.t != WB_LV_STR) { *err = "element has no class marker"; return NULL; }

    const char *cname = wb_lv_tostring(cls);
    WetClassId id = class_from_name(cname);
    if (!id) { static char bad[64]; snprintf(bad, sizeof bad, "unknown element '%s'", cname);
               *err = bad; return NULL; }

    wb_lv_value idv = wb_lv_table_get(L, t, k(L, "id"));
    const char *wid = (idv.t == WB_LV_STR) ? wb_lv_tostring(idv) : NULL;

    w = wet_widget_new(ctx->app, id, wid);
    if (!w) { *err = "out of memory"; return NULL; }

    /* Children.  The reliable form is an explicit array:
     *
     *   wet.stack { children = { wet.label{...}, wet.label{...} } }
     *
     * Numeric keys work too (wet.stack { wet.label{...}, ... }).  Wua fixed
     * the table-constructor bug that used to drop the array part when a keyed
     * field came first, so both forms are now reliable; `children` still wins
     * when both are present. */
    bool have_children = false;
    wb_lv_value cv = wb_lv_table_get(L, t, k(L, "children"));
    if (cv.t == WB_LV_TABLE) {
        size_t cn = wb_lv_table_len(cv.as.tab);
        for (size_t i = 1; i <= cn; i++) {
            wb_lv_value v = wb_lv_table_get(L, cv.as.tab, wb_lv_integer((int64_t)i));
            if (v.t != WB_LV_TABLE) continue;
            if (wb_lv_table_get(L, v.as.tab, k(L, "__wet")).t != WB_LV_STR) continue;
            const char *cerr = NULL;
            WetWidget *child = build_widget(ctx, v.as.tab, &cerr);
            if (!child) { *err = cerr; wet_widget_free(w); return NULL; }
            wet_widget_add(w, child);
            have_children = true;
        }
    }
    if (!have_children) {
        size_t n = wb_lv_table_len(t);
        for (size_t i = 1; i <= n; i++) {
            wb_lv_value v = wb_lv_table_get(L, t, wb_lv_integer((int64_t)i));
            if (v.t != WB_LV_TABLE) continue;
            if (wb_lv_table_get(L, v.as.tab, k(L, "__wet")).t != WB_LV_STR) continue;
            const char *cerr = NULL;
            WetWidget *child = build_widget(ctx, v.as.tab, &cerr);
            if (!child) { *err = cerr; wet_widget_free(w); return NULL; }
            wet_widget_add(w, child);
        }
    }

    /* Named properties, items, explicit size, event handlers. */
    apply_ctor_table(ctx, w, t);

    return w;
}

/* -------------------------------------------------- dynamic construction */
/*
 * Store a message in a Lua global.
 *
 * wb_lv_table_set keeps the string POINTER, not the bytes, so handing it a
 * stack buffer would leave __wet_err pointing at a dead frame -- the reader
 * would see an empty or corrupt message.  Intern first: an interned string is
 * owned by the arena and stays valid for the life of the state.
 */
static void set_err_global(wb_lv *L, const char *msg) {
    size_t n = msg ? strlen(msg) : 0;
    wb_lv_set_global(L, "__wet_err", wb_lv_str(wb_lv_intern(L, msg ? msg : "", n)));
}

/*
 * A designer must be able to instantiate a control at runtime, not only from a
 * table literal.  wet.create(class, id) makes one and returns its proxy; it is
 * unattached until wet.attach(parent, child) or wet.add(parent, child).
 */

static wb_lv_value make_proxy(wb_lv *L, WetWuaCtx *ctx, WetWidget *w) {
    wb_lv_table *proxy = wb_lv_table_new(L, 0, 2);
    proxy_set_ptr(L, proxy, w);
    wb_lv_setmetatable(L, proxy, ctx->proxy_meta);
    wb_lv_value out; out.t = WB_LV_TABLE; out.as.tab = proxy;
    return out;
}

static wb_lv_value wet_create_fn(wb_lv *L, wb_lv_value *args, int n, void *ud) {
    WetWuaCtx *ctx = (WetWuaCtx *)ud;
    if (n < 2) { wb_lv_set_global(L, "__wet_err", wb_lv_str("wet.create needs class and id")); return wb_lv_nil(); }
    const char *cls = wb_lv_tostring(args[0]);
    const char *id  = wb_lv_tostring(args[1]);
    WetClassId cid = 0;
    /* Look the class up by name against the registered classes. */
    extern const WetWidgetClass *wet_class_by_name(const char *name);
    const WetWidgetClass *c = wet_class_by_name(cls);
    if (c) cid = c->id;
    if (!cid) {
        char buf[160];
        snprintf(buf, sizeof buf, "wet.create: unknown class '%s'", cls ? cls : "?");
        set_err_global(L, buf);
        return wb_lv_nil();
    }
    WetWidget *w = wet_widget_new(ctx->app, cid, id);
    if (!w) { wb_lv_set_global(L, "__wet_err", wb_lv_str("wet.create: alloc failed")); return wb_lv_nil(); }
    /* Optional third argument: a constructor table applied exactly as the
     * wet.<cls>{...} form applies it -- wet.create("button", "b", {text="Hi",
     * left=4, top=8, w=90, h=24, onclick=fn}). */
    if (n >= 3 && args[2].t == WB_LV_TABLE)
        apply_ctor_table(ctx, w, args[2].as.tab);
    return make_proxy(L, ctx, w);
}

/* Attach a proxy (or an id) to a parent id. */
/* Attach a proxy (or an id) to a parent id. */
static wb_lv_value wet_attach_fn(wb_lv *L, wb_lv_value *a, int n, void *ud) {
    WetWuaCtx *ctx = (WetWuaCtx *)ud;
    if (n < 2) return wb_lv_bool(0);
    WetWidget *parent = NULL;
    if (a[0].t == WB_LV_TABLE) parent = proxy_widget(L, a[0].as.tab);
    else if (a[0].t == WB_LV_STR) parent = wet_app_find(ctx->app, wb_lv_tostring(a[0]));
    if (!parent) { wb_lv_set_global(L, "__wet_err", wb_lv_str("wet.attach: no parent")); return wb_lv_bool(0); }

    WetWidget *child = NULL;
    if (a[1].t == WB_LV_TABLE) child = proxy_widget(L, a[1].as.tab);
    else if (a[1].t == WB_LV_STR) child = wet_app_find(ctx->app, wb_lv_tostring(a[1]));
    if (!child) { wb_lv_set_global(L, "__wet_err", wb_lv_str("wet.attach: no child")); return wb_lv_bool(0); }

    wet_widget_add(parent, child);
    wet_app_layout(ctx->app);
    return wb_lv_bool(1);
}

static wb_lv_value wet_detach_fn(wb_lv *L, wb_lv_value *a, int n, void *ud) {
    (void)L;
    WetWuaCtx *ctx = (WetWuaCtx *)ud;
    if (n < 1) return wb_lv_bool(0);
    WetWidget *w = NULL;
    if (a[0].t == WB_LV_TABLE) w = proxy_widget(L, a[0].as.tab);
    else if (a[0].t == WB_LV_STR) w = wet_app_find(ctx->app, wb_lv_tostring(a[0]));
    if (!w || !w->parent) return wb_lv_bool(0);
    wet_widget_remove(w->parent, w);
    wet_app_layout(ctx->app);
    return wb_lv_bool(1);
}

/* --------------------------------------------------------------- events */

/* Look up the C handler for a widget+kind, then call its Lua function. */
static void call_handlers(WetWuaCtx *ctx, WetWidget *w, const WetEvent *ev) {
    wb_lv *L = ctx->L;
    for (int i = 0; i < ctx->nhandlers; i++) {
        if (ctx->handlers[i].w != w || ctx->handlers[i].kind != ev->kind) continue;

        /* self = a proxy table for this widget */
        wb_lv_table *proxy = wb_lv_table_new(L, 0, 2);
        proxy_set_ptr(L, proxy, w);
        wb_lv_setmetatable(L, proxy, ctx->proxy_meta);

        /* ev = a table the script can read */
        wb_lv_table *tev = wb_lv_table_new(L, 0, 4);
        wb_lv_table_set(L, tev, k(L, "kind"), str(kind_name(ev->kind)));
        wb_lv_table_set(L, tev, k(L, "x"), wb_lv_integer(ev->x));
        wb_lv_table_set(L, tev, k(L, "y"), wb_lv_integer(ev->y));
        wb_lv_table_set(L, tev, k(L, "value"), wb_lv_integer(ev->value));
        if (ev->text) wb_lv_table_set(L, tev, k(L, "text"), str(ev->text));

        wb_lv_value args[2];
        args[0].t = WB_LV_TABLE; args[0].as.tab = proxy;
        args[1].t = WB_LV_TABLE; args[1].as.tab = tev;

        wb_lv_value out[8]; int nout = 0;
        int rc = wb_lv_pcall(L, ctx->handlers[i].fn, args, 2, out, &nout);
        if (rc != 0) {
            /* wb_lv_pcall leaves nout at 0 on error; the message is stashed
             * in __lv_last_error rather than returned in out[]. */
            wb_lv_value errv = wb_lv_get_global(L, "__lv_last_error");
            const char *e = (errv.t == WB_LV_STR) ? wb_lv_tostring(errv) : NULL;
            char buf[256];
            snprintf(buf, sizeof buf, "wet: handler '%s' raised: %s",
                     kind_name(ev->kind), e ? e : "unknown error");
            wet_app_error(ctx->app, buf);
        }
    }
}

/* --------------------------------------------------------------- proxies */

/* Proxy methods (w:add(x), w:remove(i), w:clear(), w:item(i)) are closures:
 * __index returns a C function whose userdata is a small {widget, id} pair,
 * so the call that follows gets ordinary (self, arg...) arguments.  The pair
 * is intentionally never freed -- it dies with the interpreter state, and a
 * method handle a script kept past wet_wua_free would dangle either way. */
typedef struct WetMethod {
    WetWidget *w;
    int        id;   /* 1=item 2=add 3=remove 4=clear */
} WetMethod;

static wb_lv_value proxy_method_fn(wb_lv *L, wb_lv_value *args, int n, void *ud) {
    (void)L;
    WetMethod *m = (WetMethod *)ud;
    if (!m || !m->w) return wb_lv_nil();
    WetWidget *w = m->w;
    switch (m->id) {
    case 1: { /* item(i): the C index, as it has always been */
        int ok = 0;
        int idx = (int)wb_lv_tointeger(args[1], &ok);
        if (!ok) return wb_lv_nil();
        const char *s = wet_listbox_item(w, idx);
        return s ? wb_lv_str(wb_lv_intern(L, s, strlen(s))) : wb_lv_nil();
    }
    case 2: /* add(text) */
        if (n > 1 && args[1].t == WB_LV_STR) wet_listbox_add(w, wb_lv_tostring(args[1]));
        return wb_lv_nil();
    case 3: { /* remove(i): 1-based, as a Wua script counts */
        int ok = 0;
        int idx = (int)wb_lv_tointeger(args[1], &ok);
        if (ok) wet_listbox_remove_at(w, idx - 1);
        return wb_lv_nil();
    }
    case 4: /* clear() */
        wet_listbox_clear(w);
        return wb_lv_nil();
    default:
        return wb_lv_nil();
    }
}

static wb_lv_value make_method(wb_lv *L, WetWidget *w, int id) {
    WetMethod *m = (WetMethod *)calloc(1, sizeof *m);
    if (!m) return wb_lv_nil();
    m->w = w;
    m->id = id;
    wb_lv_value out;
    out.t = WB_LV_CFUNCTION;
    out.as.cf = wb_lv_cf_make(L, proxy_method_fn, m);
    return out;
}

static wb_lv_value proxy_index_fn(wb_lv *L, wb_lv_value *args, int n, void *ud) {
    WetWuaCtx *ctx = (WetWuaCtx *)ud;
    if (n < 2) return wb_lv_nil();
    WetWidget *w = proxy_widget(L, args[0].as.tab);
    if (!w) return wb_lv_nil();
    const char *key = wb_lv_tostring(args[1]);
    if (!key) return wb_lv_nil();


    if (w->cls->id == WET_CLASS_LISTVIEW) {
        if (strcmp(key, "columns") == 0) { wb_lv_value o; o.t = WB_LV_TABLE; o.as.tab = lv_cols_table(ctx, w); return o; }
        if (strcmp(key, "rows") == 0)    { wb_lv_value o; o.t = WB_LV_TABLE; o.as.tab = lv_rows_table(ctx, w); return o; }
        if (strcmp(key, "selected") == 0) return wb_lv_integer(wet_listview_selected(w));
        if (strcmp(key, "items") == 0 || strcmp(key, "item") == 0 ||
            strcmp(key, "add") == 0 || strcmp(key, "remove") == 0 || strcmp(key, "clear") == 0)
            return wb_lv_nil();
    } else if (w->cls->id == WET_CLASS_TABCONTROL) {
        if (strcmp(key, "tabs") == 0) {
            int n = (int)wet_widget_nchildren(w);
            wb_lv_table *arr = wb_lv_table_new(L, n > 0 ? n : 1, 0);
            char buf[64];
            for (int i = 0; i < n; i++) {
                const char *l = wet_tabcontrol_label(w, i);
                if (!l) { snprintf(buf, sizeof buf, "Tab %d", i + 1); l = buf; }
                wb_lv_table_set(L, arr, wb_lv_integer(i + 1), str(l));
            }
            wb_lv_value o; o.t = WB_LV_TABLE; o.as.tab = arr; return o;
        }
        if (strcmp(key, "active") == 0 || strcmp(key, "select") == 0)
            return wb_lv_integer(wet_tabcontrol_active(w));
    }
    if (strcmp(key, "text") == 0) {
        const char *s = NULL;
        switch (w->cls->id) {
        case WET_CLASS_LABEL:   s = wet_label_text(w); break;
        case WET_CLASS_BUTTON:  s = wet_button_text(w); break;
        case WET_CLASS_TEXTBOX: s = wet_textbox_text(w); break;
        case WET_CLASS_CHECKBOX: s = wet_checkbox_text(w); break;
        case WET_CLASS_GROUPBOX: s = wet_groupbox_text(w); break;
        default: break;
        }
        return s ? str(s) : wb_lv_nil();
    }
    if (strcmp(key, "checked") == 0)   return wb_lv_bool(wet_checkbox_checked(w));
    if (strcmp(key, "value") == 0) {
        if (w->cls->id == WET_CLASS_PROGRESS) return wb_lv_integer(wet_progress_value(w));
        if (w->cls->id == WET_CLASS_SLIDER)   return wb_lv_integer(wet_slider_value(w));
        return wb_lv_nil();
    }
    if (strcmp(key, "maximum") == 0) {
        if (w->cls->id == WET_CLASS_PROGRESS) return wb_lv_integer(wet_progress_maximum(w));
        if (w->cls->id == WET_CLASS_SLIDER)   return wb_lv_integer(wet_slider_maximum(w));
        return wb_lv_nil();
    }
    if (strcmp(key, "minimum") == 0) {
        if (w->cls->id == WET_CLASS_SLIDER)   return wb_lv_integer(wet_slider_minimum(w));
        return wb_lv_nil();
    }
    if (strcmp(key, "selected") == 0)   return wb_lv_integer(wet_listbox_select(w));
    if (strcmp(key, "count") == 0)      return wb_lv_integer(wet_listbox_count(w));
    if (strcmp(key, "password") == 0)   return wb_lv_bool(wet_textbox_password(w));
    if (strcmp(key, "src") == 0) {
        const char *p = wet_image_path(w);
        return p ? str(p) : wb_lv_nil();
    }
    if (strcmp(key, "id") == 0)         return w->id ? str(w->id) : wb_lv_nil();
    if (strcmp(key, "visible") == 0)    return wb_lv_bool(wet_widget_visible(w));
    if (strcmp(key, "enabled") == 0)    return wb_lv_bool(wet_widget_enabled(w));
    if (strcmp(key, "spacing") == 0)    return wb_lv_integer(wet_stack_spacing(w));
    if (strcmp(key, "orient") == 0)     return wb_lv_integer(wet_stack_orient(w));
    if (strcmp(key, "expand") == 0)     return wb_lv_bool(wet_stack_expand(w));
    if (strcmp(key, "wrap") == 0)       return wb_lv_bool(wet_label_wrap(w));
    if (strcmp(key, "columns") == 0)    return wb_lv_integer(wet_grid_columns(w));
    if (strcmp(key, "rows") == 0)       return wb_lv_integer(wet_grid_rows(w));
    if (strcmp(key, "left") == 0)       return wb_lv_integer(wet_canvas_left(w));
    if (strcmp(key, "top") == 0)        return wb_lv_integer(wet_canvas_top(w));
    if (strcmp(key, "col") == 0)        return wb_lv_integer(wet_grid_col(w));
    if (strcmp(key, "row") == 0)        return wb_lv_integer(wet_grid_row(w));
    if (strcmp(key, "dock") == 0)       return wb_lv_integer(wet_dock_get(w));
    if (strcmp(key, "class") == 0)      return str(wet_widget_class_name(w));
    if (strcmp(key, "w") == 0 || strcmp(key, "h") == 0) {
        int cw = 0, ch = 0;
        wet_canvas_size(w, &cw, &ch);
        return wb_lv_integer(key[0] == 'w' ? cw : ch);
    }
    if (strcmp(key, "items") == 0) {
        /* The listbox items as a table, so a script can read them all back
         * (the runtime twin of the constructor items={...} form). */
        wb_lv_table *arr = wb_lv_table_new(L, wet_listbox_count(w), 0);
        for (int i = 0; i < wet_listbox_count(w); i++) {
            const char *s = wet_listbox_item(w, i);
            wb_lv_table_set(L, arr, wb_lv_integer((int64_t)(i + 1)), s ? str(s) : wb_lv_nil());
        }
        wb_lv_value out; out.t = WB_LV_TABLE; out.as.tab = arr;
        return out;
    }
    if (strcmp(key, "item") == 0)  return make_method(L, w, 1);
    if (strcmp(key, "add") == 0)   return make_method(L, w, 2);
    if (strcmp(key, "clear") == 0)  return make_method(L, w, 4);
    if (strcmp(key, "remove") == 0) return make_method(L, w, 3);
    (void)ctx;
    return wb_lv_nil();
}

static wb_lv_value proxy_newindex_fn(wb_lv *L, wb_lv_value *args, int n, void *ud) {
    WetWuaCtx *ctx = (WetWuaCtx *)ud;
    if (n < 3) return wb_lv_nil();
    WetWidget *w = proxy_widget(L, args[0].as.tab);
    if (!w) return wb_lv_nil();
    const char *key = wb_lv_tostring(args[1]);
    if (!key) return wb_lv_nil();

    /* Runtime handler attach: w.onclick = function(self, ev) ... end.
     * This is how a wet.create'd widget (a designer surface, a palette
     * button) gets its handlers -- there is no constructor table. */
    if (key[0] == 'o' && key[1] == 'n' && ctx &&
        (args[2].t == WB_LV_FUNCTION || args[2].t == WB_LV_CFUNCTION)) {
        WetEventKind kind = kind_from(key + 2);
        if (kind != WET_EVENT_NONE) {
            add_handler(ctx, w, kind, args[2], true);
            return wb_lv_nil();
        }
    }


    if (w->cls->id == WET_CLASS_LISTVIEW) {
        if (strcmp(key, "rows") == 0) {
            if (args[2].t == WB_LV_TABLE) wua_lv_apply(ctx, w, args[2].as.tab, lv_cols_table(ctx, w));
            return wb_lv_nil();
        }
        if (strcmp(key, "columns") == 0) {
            if (args[2].t == WB_LV_TABLE) wua_lv_apply(ctx, w, lv_rows_table(ctx, w), args[2].as.tab);
            return wb_lv_nil();
        }
        if (strcmp(key, "selected") == 0) { int ok = 0; wet_listview_set_selected(w, (int)wb_lv_tointeger(args[2], &ok)); return wb_lv_nil(); }
        if (strcmp(key, "items") == 0 || strcmp(key, "item") == 0 ||
            strcmp(key, "add") == 0 || strcmp(key, "remove") == 0 || strcmp(key, "clear") == 0)
            return wb_lv_nil();
    } else if (w->cls->id == WET_CLASS_TABCONTROL) {
        if (strcmp(key, "tabs") == 0) {
            if (args[2].t == WB_LV_TABLE) wua_tc_apply_tabs(ctx, w, args[2].as.tab);
            return wb_lv_nil();
        }
        if (strcmp(key, "active") == 0 || strcmp(key, "select") == 0) {
            int ok = 0; wet_tabcontrol_set_active(w, (int)wb_lv_tointeger(args[2], &ok)); return wb_lv_nil();
        }
    }
    if (strcmp(key, "text") == 0) {
        const char *s = (args[2].t == WB_LV_STR) ? wb_lv_tostring(args[2]) : NULL;
        switch (w->cls->id) {
        case WET_CLASS_LABEL:   wet_label_set_text(w, s); break;
        case WET_CLASS_BUTTON:  wet_button_set_text(w, s); break;
        case WET_CLASS_TEXTBOX: wet_textbox_set_text(w, s); break;
        case WET_CLASS_CHECKBOX:  wet_checkbox_set_text(w, s); break;
        case WET_CLASS_GROUPBOX:  wet_groupbox_set_text(w, s); break;
        default: break;
        }
        return wb_lv_nil();
    }
    if (strcmp(key, "checked") == 0)  { wet_checkbox_set_checked(w, wb_lv_truthy(args[2])); return wb_lv_nil(); }
    if (strcmp(key, "value") == 0) {
        int ok = 0; int v = (int)wb_lv_tointeger(args[2], &ok);
        if (w->cls->id == WET_CLASS_PROGRESS) wet_progress_set_value(w, v);
        if (w->cls->id == WET_CLASS_SLIDER)   wet_slider_set_value(w, v);
        return wb_lv_nil();
    }
    if (strcmp(key, "maximum") == 0) {
        int ok=0; int v=(int)wb_lv_tointeger(args[2],&ok);
        if (w->cls->id == WET_CLASS_PROGRESS) wet_progress_set_maximum(w, v);
        if (w->cls->id == WET_CLASS_SLIDER)   wet_slider_set_maximum(w, v);
        return wb_lv_nil();
    }
    if (strcmp(key, "minimum") == 0) {
        int ok=0; int v=(int)wb_lv_tointeger(args[2],&ok);
        if (w->cls->id == WET_CLASS_SLIDER)   wet_slider_set_minimum(w, v);
        return wb_lv_nil();
    }
    if (strcmp(key, "selected") == 0){ int ok=0; wet_listbox_set_select(w,(int)wb_lv_tointeger(args[2],&ok)); return wb_lv_nil(); }
    if (strcmp(key, "password") == 0){ wet_textbox_set_password(w, wb_lv_truthy(args[2])); return wb_lv_nil(); }
    if (strcmp(key, "src") == 0) {
        if (w->cls->id == WET_CLASS_IMAGE)
            wet_image_set_path(w, args[2].t == WB_LV_STR ? wb_lv_tostring(args[2]) : NULL);
        return wb_lv_nil();
    }
    if (strcmp(key, "visible") == 0) { wet_widget_set_visible(w, wb_lv_truthy(args[2])); return wb_lv_nil(); }
    if (strcmp(key, "enabled") == 0) { wet_widget_set_enabled(w, wb_lv_truthy(args[2])); return wb_lv_nil(); }
    if (strcmp(key, "spacing") == 0) { int ok=0; wet_stack_set_spacing(w,(int)wb_lv_tointeger(args[2],&ok)); return wb_lv_nil(); }
    if (strcmp(key, "orient") == 0) {
        if (args[2].t == WB_LV_STR) {
            const char *s = wb_lv_tostring(args[2]);
            if (s && strcmp(s, "horizontal") == 0) wet_stack_set_orient(w, WET_ORIENT_HORIZONTAL);
            else if (s && strcmp(s, "vertical") == 0) wet_stack_set_orient(w, WET_ORIENT_VERTICAL);
        } else {
            int ok=0; wet_stack_set_orient(w, wb_lv_tointeger(args[2],&ok) ? WET_ORIENT_HORIZONTAL : WET_ORIENT_VERTICAL);
        }
        return wb_lv_nil();
    }
    if (strcmp(key, "expand") == 0) { wet_stack_set_expand(w, wb_lv_truthy(args[2])); return wb_lv_nil(); }
    if (strcmp(key, "wrap") == 0)   { wet_label_set_wrap(w, wb_lv_truthy(args[2])); return wb_lv_nil(); }
    if (strcmp(key, "columns") == 0) { int ok=0; wet_grid_set_columns(w,(int)wb_lv_tointeger(args[2],&ok)); return wb_lv_nil(); }
    if (strcmp(key, "rows") == 0)    { int ok=0; wet_grid_set_rows(w,(int)wb_lv_tointeger(args[2],&ok)); return wb_lv_nil(); }
    if (strcmp(key, "left") == 0)    { int ok=0; wet_canvas_set_left(w,(int)wb_lv_tointeger(args[2],&ok)); return wb_lv_nil(); }
    if (strcmp(key, "top") == 0)     { int ok=0; wet_canvas_set_top(w,(int)wb_lv_tointeger(args[2],&ok)); return wb_lv_nil(); }
    if (strcmp(key, "col") == 0)     { int ok=0; wet_grid_set_col(w,(int)wb_lv_tointeger(args[2],&ok)); return wb_lv_nil(); }
    if (strcmp(key, "row") == 0)     { int ok=0; wet_grid_set_row(w,(int)wb_lv_tointeger(args[2],&ok)); return wb_lv_nil(); }
    if (strcmp(key, "dock") == 0) {
        int ok=0; int v=(int)wb_lv_tointeger(args[2],&ok);
        static const WetDock d[] = { WET_DOCK_NONE, WET_DOCK_LEFT, WET_DOCK_TOP,
                                     WET_DOCK_RIGHT, WET_DOCK_BOTTOM, WET_DOCK_FILL };
        if (v >= 0 && v < 6) wet_dock_set(w, d[v]);
        return wb_lv_nil();
    }
    if (strcmp(key, "w") == 0 || strcmp(key, "h") == 0) {
        /* Keep the other dimension: w.h/w.w arrive one at a time from a
         * designer (w.left, w.top, w.w, w.h = ...), so read-modify-write. */
        int cw = 0, ch = 0, ok = 0;
        wet_canvas_size(w, &cw, &ch);
        int v = (int)wb_lv_tointeger(args[2], &ok);
        if (key[0] == 'w') cw = v; else ch = v;
        wet_canvas_set_size(w, cw, ch);
        return wb_lv_nil();
    }
    return wb_lv_nil();
}

/* ------------------------------------------------------------ constructors */

/* wet.label{...}, wet.stack{...} and friends: stamp the class marker onto the
 * script's own table and hand it back. */
static wb_lv_value wet_ctor(wb_lv *L, wb_lv_value *args, int n, void *ud) {
    const char *cls = (const char *)ud;
    if (n < 1 || args[0].t != WB_LV_TABLE) {
        wb_lv_set_global(L, "__wet_err", str("element constructor expects a table"));
        return wb_lv_nil();
    }
    wb_lv_table_set(L, args[0].as.tab, k(L, "__wet"), str(cls));
    return args[0];
}

/* --------------------------------------------------------------- wet.applet */

static wb_lv_value wet_applet_fn(wb_lv *L, wb_lv_value *args, int n, void *ud) {
    WetWuaCtx *ctx = (WetWuaCtx *)ud;
    if (n < 1 || args[0].t != WB_LV_TABLE) {
        wb_lv_set_global(L, "__wet_err", str("wet.applet expects a table"));
        return wb_lv_nil();
    }
    wb_lv_table *t = args[0].as.tab;

    /* Dimensions are optional; the host window decides otherwise. */
    int ok = 0;
    wb_lv_value wv = wb_lv_table_get(L, t, k(L, "width"));
    wb_lv_value hv = wb_lv_table_get(L, t, k(L, "height"));
    int w = (wv.t == WB_LV_INT) ? (int)wv.as.i : ctx->app->width;
    int h = (hv.t == WB_LV_INT) ? (int)hv.as.i : ctx->app->height;

    wet_app_resize(ctx->app, w, h);

    wb_lv_value titlev = wb_lv_table_get(L, t, k(L, "title"));
    if (titlev.t == WB_LV_STR) wet_app_set_title(ctx->app, wb_lv_tostring(titlev));

    wb_lv_value content = wb_lv_table_get(L, t, k(L, "content"));
    const char *err = NULL;
    if (content.t == WB_LV_TABLE) {
        WetWidget *root = build_widget(ctx, content.as.tab, &err);
        if (!root) {
            char buf[256];
            snprintf(buf, sizeof buf, "wet: %s", err ? err : "bad content");
            wet_app_error(ctx->app, buf);
            return wb_lv_nil();
        }
        wet_app_root(ctx->app, root);
    } else if (content.t != WB_LV_NIL) {
        wet_app_error(ctx->app, "wet: 'content' must be a widget element");
        return wb_lv_nil();
    }

    wet_app_layout(ctx->app);
    wet_app_render(ctx->app);
    (void)ok;
    return wb_lv_nil();
}

/* --------------------------------------------------------------- wet.find */

static wb_lv_value wet_find_fn(wb_lv *L, wb_lv_value *args, int n, void *ud) {
    WetWuaCtx *ctx = (WetWuaCtx *)ud;
    if (n < 1) return wb_lv_nil();
    const char *id = wb_lv_tostring(args[0]);
    WetWidget *w = wet_app_find(ctx->app, id);
    if (!w) return wb_lv_nil();

    wb_lv_table *proxy = wb_lv_table_new(L, 0, 2);
    proxy_set_ptr(L, proxy, w);
    wb_lv_setmetatable(L, proxy, ctx->proxy_meta);
    wb_lv_value out; out.t = WB_LV_TABLE; out.as.tab = proxy;
    return out;
}

/* ---------------------------------------------------------- wet.messagebox */

static wb_lv_value wet_messagebox_fn(wb_lv *L, wb_lv_value *args, int n, void *ud) {
    WetWuaCtx *ctx = (WetWuaCtx *)ud;
    const char *text = (n >= 1) ? wb_lv_tostring(args[0]) : "";
    const char *title = (n >= 2) ? wb_lv_tostring(args[1]) : "Message";
    char buf[512];
    snprintf(buf, sizeof buf, "%s\n\n%s", title ? title : "Message", text ? text : "");
    wet_app_error(ctx->app, buf);
    (void)L;
    return wb_lv_nil();
}

/* --------------------------------------------------------------- theming */

/* wet.theme("win98") -- switch the palette a control paints with.  Returns the
 * name now active, or false (with __wet_err) for an unknown name. */
static wb_lv_value wet_theme_fn(wb_lv *L, wb_lv_value *args, int n, void *ud) {
    (void)ud;
    if (n < 1) {
        wb_lv_set_global(L, "__wet_err", wb_lv_str("wet.theme needs a name"));
        return wb_lv_bool(0);
    }
    const char *name = wb_lv_tostring(args[0]);
    const WetTheme *t = wet_theme_by_name(name);
    if (!t) {
        char buf[160];
        snprintf(buf, sizeof buf, "wet.theme: unknown theme '%s'",
                 name ? name : "");
        set_err_global(L, buf);
        return wb_lv_bool(0);
    }
    wet_theme_set(t);
    return wb_lv_str(t->name);
}

/* wet.themes() -- the picker table, so a script can offer the names. */
static wb_lv_value wet_themes_fn(wb_lv *L, wb_lv_value *args, int n, void *ud) {
    (void)args; (void)n; (void)ud;
    wb_lv_table *t = wb_lv_table_new(L, wet_theme_count(), 0);
    for (int i = 0; i < wet_theme_count(); i++) {
        const char *nm = wet_theme_name_at(i);
        wb_lv_table_set(L, t, wb_lv_integer((int64_t)(i + 1)),
                        wb_lv_str(nm ? nm : ""));
    }
    wb_lv_value v; v.t = WB_LV_TABLE; v.as.tab = t;
    return v;
}

/* --------------------------------------------------------------- register */

void wet_wua_register(WetWua *wl) {
    if (!wl || !wl->ctx) return;
    WetWuaCtx *ctx = wl->ctx;
    g_ctx = ctx;

    wb_lv *L = ctx->L;

    /* The proxy metatable: __index / __newindex are C functions. */
    ctx->proxy_meta = wb_lv_table_new(L, 0, 2);
    wb_lv_value gi; gi.t = WB_LV_CFUNCTION; gi.as.cf = wb_lv_cf_make(L, proxy_index_fn, ctx);
    wb_lv_value si; si.t = WB_LV_CFUNCTION; si.as.cf = wb_lv_cf_make(L, proxy_newindex_fn, ctx);
    wb_lv_table_set(L, ctx->proxy_meta, k(L, "__index"), gi);
    wb_lv_table_set(L, ctx->proxy_meta, k(L, "__newindex"), si);

    /* `wet` is a real table, so `wet.applet{...}` is a field access on it --
     * registering a global literally named "wet.applet" would leave `wet`
     * nil and the script dead on line 1.  Keys are interned because the
     * interpreter hashes table keys by string identity. */
    wb_lv_table *wet = wb_lv_table_new(L, 0, 20);
    if (!wet) return;

#define WET_KEY(name) wb_lv_str(wb_lv_intern(L, (name), strlen(name)))
#define WET_FN(name, fn, udv) \
    { wb_lv_value v; v.t = WB_LV_CFUNCTION; v.as.cf = wb_lv_cf_make(L, (fn), (udv)); \
      wb_lv_table_set(L, wet, WET_KEY(name), v); }

    static const char *ctors[] = {
        "label", "button", "textbox", "checkbox", "listbox", "progress",
        "slider", "separator", "groupbox", "image", "stack", "dock",
        "canvas", "grid", "listview", "tabcontrol", NULL
    };
    for (int i = 0; ctors[i]; i++)
        WET_FN(ctors[i], wet_ctor, (void *)ctors[i]);

    WET_FN("create",     wet_create_fn, ctx);
    WET_FN("attach",     wet_attach_fn, ctx);
    WET_FN("detach",     wet_detach_fn, ctx);
    WET_FN("applet",     wet_applet_fn, ctx);
    WET_FN("find",       wet_find_fn,   ctx);
    WET_FN("messagebox", wet_messagebox_fn, ctx);
    WET_FN("theme",      wet_theme_fn,      ctx);
    WET_FN("themes",     wet_themes_fn,     ctx);
#undef WET_KEY
#undef WET_FN

    wb_lv_value wv; wv.t = WB_LV_TABLE; wv.as.tab = wet;
    wb_lv_set_global(L, "wet", wv);

    /* Bare names too, so a script can `local find = wet.find` or call the
     * constructor unqualified -- both read naturally. */
    wb_lv_register_global(L, "applet",     wet_applet_fn, ctx);
    wb_lv_register_global(L, "find",       wet_find_fn,   ctx);
    wb_lv_register_global(L, "messagebox", wet_messagebox_fn, ctx);
    wb_lv_register_global(L, "theme",      wet_theme_fn,      ctx);
    wb_lv_register_global(L, "themes",     wet_themes_fn,     ctx);
    for (int i = 0; ctors[i]; i++)
        wb_lv_register_global(L, ctors[i], wet_ctor, (void *)ctors[i]);
}

/* --------------------------------------------------------------- lifecycle */

WetWua *wet_wua_new(WetApp *app, char *err, size_t err_cap) {
    if (!app) return NULL;
    WetWuaCtx *ctx = (WetWuaCtx *)calloc(1, sizeof *ctx);
    if (!ctx) return NULL;

    ctx->L = wb_lv_new();
    if (!ctx->L) { free(ctx); if (err) snprintf(err, err_cap, "wua state failed"); return NULL; }
    /* wb_lv_new() already opened the libraries; calling wb_lv_openlibs()
     * again re-initialises the state and leaves the intern table empty. */

    ctx->app = app;
    app->wua_state = ctx->L;

    WetWua *wl = (WetWua *)calloc(1, sizeof *wl);
    if (!wl) { wb_lv_free(ctx->L); free(ctx); return NULL; }
    wl->ctx = ctx;
    /* The app holds the PUBLIC handle: wet_wua_dispatch and wet_wua_run both
     * take WetWua*, and the internal ctx is wl->ctx.  Storing ctx here would
     * make the dispatcher read ctx->L as if it were a handle. */
    app->wua_ctx = wl;
    app->wua_dispatch = (void (*)(void *, WetWidget *, const WetEvent *))wet_wua_dispatch;

    wet_wua_register(wl);
    return wl;
}

void wet_wua_free(WetWua *wl) {
    if (!wl) return;
    WetWuaCtx *ctx = wl->ctx;
    if (!ctx) { free(wl); return; }
    if (ctx->app) {
        ctx->app->wua_ctx = NULL;
        ctx->app->wua_dispatch = NULL;
        ctx->app->wua_state = NULL;
    }
    free(ctx->handlers);
    if (ctx->L) wb_lv_free(ctx->L);
    free(ctx);
    free(wl);
}

WetApp *wet_wua_app(WetWua *wl) {
    return (wl && wl->ctx) ? wl->ctx->app : NULL;
}

struct wb_lv *wet_wua_state(WetWua *wl) {
    return (wl && wl->ctx) ? wl->ctx->L : NULL;
}

/* Run a .wet script.  The script must call wet.applet{...}. */
const char *wet_wua_run(WetWua *wl, const char *src, const char *chunkname) {
    if (!wl) return "no wua state";
    WetWuaCtx *ctx = wl->ctx;
    const char *e = wb_lv_run(ctx->L, src, chunkname ? chunkname : "wet");
    if (e) return e;
    wb_lv_value er = wb_lv_get_global(ctx->L, "__wet_err");
    if (er.t == WB_LV_STR) {
        static char buf[512];
        snprintf(buf, sizeof buf, "%s", wb_lv_tostring(er));
        wb_lv_set_global(ctx->L, "__wet_err", wb_lv_nil());
        return buf;
    }
    return NULL;
}

/* Called by the framework when a control fires an event. */
void wet_wua_dispatch(WetWua *wl, WetWidget *w, const void *ev) {
    const WetEvent *evp = (const WetEvent *)ev;
    if (!wl || !wl->ctx || !w || !evp) return;
    call_handlers(wl->ctx, w, evp);
}

/* ------------------------------------------------------------ compat shim */
/* Old names, kept so hosts written against wet_lua.h link unchanged.  The
 * engine was always Wua; only the spelling changes. */
WetLua *wet_lua_new(WetApp *app, char *err, size_t err_cap) { return wet_wua_new(app, err, err_cap); }
void wet_lua_free(WetLua *wl) { wet_wua_free(wl); }
WetApp *wet_lua_app(WetLua *wl) { return wet_wua_app(wl); }
const char *wet_lua_run(WetLua *wl, const char *src, const char *chunkname) { return wet_wua_run(wl, src, chunkname); }
void wet_lua_dispatch(WetLua *wl, WetWidget *w, const void *ev) { wet_wua_dispatch(wl, w, ev); }
struct wb_lv *wet_lua_state(WetLua *wl) { return wet_wua_state(wl); }
