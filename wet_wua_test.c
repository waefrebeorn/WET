/*
 * wet_wua_test.c -- behaviour gates for the .wet Wua binding.
 *
 * Builds a real applet from a real script and then reads the tree back, fires
 * events at it, and verifies the script's handlers ran.  This is the contract
 * the framework exists for: a person writes a .wet file and it behaves.
 */
#include "wet_internal.h"
#include "wet_wua.h"
#include "wet_lua.h"   /* compat names, exercised by test_compat_aliases */

#include "wb_lv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* VBE stubs so the framework links headless.  Weak, so the real ones win when
 * this is built into the kernel. */
__attribute__((weak)) void vbe_clear(unsigned c){(void)c;}
__attribute__((weak)) void vbe_fill_rect(int x,int y,int w,int h,unsigned c){(void)x;(void)y;(void)w;(void)h;(void)c;}
__attribute__((weak)) void vbe_rect(int x,int y,int w,int h,unsigned c){(void)x;(void)y;(void)w;(void)h;(void)c;}
__attribute__((weak)) void vbe_hline(int a,int b,int y,unsigned c){(void)a;(void)b;(void)y;(void)c;}
__attribute__((weak)) void vbe_draw_text(int x,int y,const char*s,unsigned c,int sc){(void)x;(void)y;(void)s;(void)c;(void)sc;}
__attribute__((weak)) int  vbe_text_width(const char*s,int sc){(void)s;(void)sc;return 0;}

/* A render backend that counts, so a script-driven render is observable. */
static int g_fills, g_texts;
static void cnt_clear(void *ctx, WetColor c){(void)ctx;(void)c; g_fills=0; g_texts=0;}
static void cnt_fill(void *ctx,int x,int y,int w,int h,WetColor c){(void)ctx;(void)x;(void)y;(void)w;(void)h;(void)c; g_fills++;}
static void cnt_rect(void *ctx,int x,int y,int w,int h,WetColor c){(void)ctx;(void)x;(void)y;(void)w;(void)h;(void)c;}
static void cnt_hline(void *ctx,int a,int b,int y,WetColor c){(void)ctx;(void)a;(void)b;(void)y;(void)c;}
static void cnt_text(void *ctx,int x,int y,const char*s,WetColor c){(void)ctx;(void)x;(void)y;(void)s;(void)c; g_texts++;}
static int  cnt_tw(void *ctx,const char*s){(void)ctx; int n=0; for(const unsigned char*p=(const unsigned char*)(s?s:"");*p;p++) if((*p&0xC0)!=0x80)n++; return n*6;}
static int  cnt_th(void *ctx){(void)ctx; return 8;}
static WetRender g_cnt = { NULL, cnt_clear, cnt_fill, cnt_rect, cnt_hline,
                           cnt_text, cnt_tw, cnt_th };

static int g_checks, g_fails;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_fails++; printf("  FAIL %s (line %d)\n", msg, __LINE__); } \
} while (0)

/* Read a field off a script table.  wb_lv_get_global takes a FLAT name, so
 * "wet.clicks" is not a field lookup -- it names a global that does not exist. */
static wb_lv_value wua_field(WetWua *wl, const char *table, const char *field) {
    wb_lv *L = wet_wua_state(wl);
    wb_lv_value t = wb_lv_get_global(L, table);
    if (t.t != WB_LV_TABLE) return wb_lv_nil();
    return wb_lv_table_get(L, t.as.tab,
                           wb_lv_str(wb_lv_intern(L, field, strlen(field))));
}

static int wua_int(WetWua *wl, const char *table, const char *field) {
    int ok = 0;
    int v = (int)wb_lv_tointeger(wua_field(wl, table, field), &ok);
    return ok ? v : -999999;
}

static const char *wua_str(WetWua *wl, const char *table, const char *field) {
    return wb_lv_tostring(wua_field(wl, table, field));
}

static const char *HELLO =
    "wet.applet {\n"
    "  title = 'Hello',\n"
    "  width = 320, height = 200,\n"
    "  content = wet.stack {\n"
    "    spacing = 6,\n"
    "    children = {\n"
    "      wet.label { id = 'greet', text = 'Name:' },\n"
    "      wet.textbox { id = 'name' },\n"
    "      wet.button { id = 'go', text = 'Say' }\n"
    "    }\n"
    "  }\n"
    "}\n";

static const char *EVENTS =
    "wet.clicks = 0\n"
    "wet.applet {\n"
    "  content = wet.stack {\n"
    "    children = {\n"
    "      wet.button { id = 'b', text = 'Go',\n"
    "        onclick = function(self) wet.clicks = wet.clicks + 1 end },\n"
    "      wet.checkbox { id = 'c', text = 'OK',\n"
    "        onchange = function(self, ev) wet.checked = ev.value end }\n"
    "    }\n"
    "  }\n"
    "}\n";

static const char *PROXY =
    "wet.applet {\n"
    "  content = wet.stack {\n"
    "    children = {\n"
    "      wet.label { id = 'l', text = 'Before' },\n"
    "      wet.button { id = 'b', text = 'Go' }\n"
    "    }\n"
    "  }\n"
    "}\n";

/* `wet.widget` is not a constructor, so the script itself fails to run. */
static const char *BAD_CTOR =
    "wet.applet { content = wet.widget { text = 'x' } }\n";

/* `content` that is not a table is rejected by the builder, not the parser. */
static const char *BAD_CONTENT =
    "wet.applet { content = 5 }\n";

static WetWua *new_app(WetApp **app_out, int w, int h) {
    WetApp *app = wet_app_new(w, h);
    app->render = &g_cnt;
    WetWua *wl = wet_wua_new(app, NULL, 0);
    if (!wl) { wet_app_free(app); return NULL; }
    *app_out = app;
    return wl;
}

static void test_build_from_script(void) {
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    CHECK(wl != NULL, "wua state created");
    if (!wl) return;

    const char *err = wet_wua_run(wl, HELLO, "hello.wet");
    CHECK(err == NULL, err ? err : "script ran");

    WetWidget *root = app->root;
    CHECK(root != NULL, "applet built a root");
    CHECK(root->cls->id == WET_CLASS_STACK, "root is the stack");
    CHECK(wet_widget_nchildren(root) == 3, "stack has three children");
    CHECK(app->width == 320 && app->height == 200, "script dimensions applied");

    WetWidget *l = wet_app_find(app, "greet");
    WetWidget *t = wet_app_find(app, "name");
    WetWidget *b = wet_app_find(app, "go");
    CHECK(l && t && b, "all three ids resolve");
    CHECK(strcmp(wet_label_text(l), "Name:") == 0, "label text applied");
    CHECK(strcmp(wet_button_text(b), "Say") == 0, "button text applied");
    CHECK(t->cls->id == WET_CLASS_TEXTBOX, "textbox class resolved");

    wet_wua_free(wl);
    wet_app_free(app);
}

static void test_script_renders(void) {
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    wet_wua_run(wl, HELLO, "hello.wet");
    wet_app_render(app);
    CHECK(g_texts > 0, "script-driven render issued text");
    wet_wua_free(wl);
    wet_app_free(app);
}

static void test_click_fires_script_handler(void) {
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    wet_wua_run(wl, EVENTS, "events.wet");

    WetWidget *b = wet_app_find(app, "b");
    CHECK(b != NULL, "button found");
    if (b) {
        wet_app_pointer(app, WET_EVENT_MOUSEDOWN, b->rect.x + 2, b->rect.y + 2, 1);
        wet_app_pointer(app, WET_EVENT_MOUSEUP,   b->rect.x + 2, b->rect.y + 2, 1);
    }
    CHECK(wua_int(wl, "wet", "clicks") == 1, "onclick ran exactly once");
    wet_wua_free(wl);
    wet_app_free(app);
}

static void test_checkbox_handler_gets_value(void) {
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    wet_wua_run(wl, EVENTS, "events.wet");

    WetWidget *c = wet_app_find(app, "c");
    CHECK(c != NULL, "checkbox found");
    if (c) {
        wet_app_pointer(app, WET_EVENT_MOUSEDOWN, c->rect.x + 2, c->rect.y + 2, 1);
        wet_app_pointer(app, WET_EVENT_MOUSEUP,   c->rect.x + 2, c->rect.y + 2, 1);
    }
    CHECK(wet_checkbox_checked(c), "checkbox toggled");
    CHECK(wua_int(wl, "wet", "checked") == 1, "onchange received value=1");
    wet_wua_free(wl);
    wet_app_free(app);
}

static void test_proxy_read_and_write(void) {
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    wet_wua_run(wl, PROXY, "proxy.wet");

    /* Read through the proxy: run a snippet that touches the widget. */
    const char *rd =
        "local p = wet.find('l')\n"
        "if p then wet.seen = p.text else wet.seen = 'MISSING' end\n";
    const char *e1 = wet_wua_run(wl, rd, "read");
    CHECK(e1 == NULL, e1 ? e1 : "read ran");
    CHECK(strcmp(wua_str(wl, "wet", "seen"), "Before") == 0, "proxy read the label text");

    const char *wr =
        "wet.find('l').text = 'After'\n";
    const char *e2 = wet_wua_run(wl, wr, "write");
    CHECK(e2 == NULL, e2 ? e2 : "write ran");
    WetWidget *l = wet_app_find(app, "l");
    CHECK(strcmp(wet_label_text(l), "After") == 0, "proxy write changed the widget");

    const char *mi = "wet.missing = wet.find('nope')\n";
    wet_wua_run(wl, mi, "missing");
    CHECK(wua_field(wl, "wet", "missing").t == WB_LV_NIL, "unknown id yields nil");

    wet_wua_free(wl);
    wet_app_free(app);
}

static void test_unknown_constructor_is_isolated(void) {
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    const char *err = wet_wua_run(wl, BAD_CTOR, "bad.wet");
    CHECK(err != NULL, "unknown constructor is reported");
    CHECK(app->root == NULL, "no partial tree is left installed");
    CHECK(wet_wua_state(wl) != NULL, "state survives a bad script");
    wet_wua_free(wl);
    wet_app_free(app);
}

static void test_non_widget_content_is_rejected(void) {
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    const char *err = wet_wua_run(wl, BAD_CONTENT, "badcontent.wet");
    CHECK(err == NULL, "script parses");
    const char *le = wet_app_last_error(app);
    CHECK(le != NULL, "builder reported an error");
    CHECK(strstr(le, "content") != NULL, "error names the bad content");
    CHECK(app->root == NULL, "no partial tree is left installed");
    wet_wua_free(wl);
    wet_app_free(app);
}

static void test_nested_panels(void) {
    const char *src =
        "wet.applet {\n"
        "  content = wet.dock {\n"
        "    children = {\n"
        "      wet.label { id = 'top', text = 'Bar', dock = 2 },\n"
        "      wet.stack { id = 'body', children = {\n"
        "        wet.label { text = 'One' },\n"
        "        wet.label { text = 'Two' } } }\n"
        "    }\n"
        "  }\n"
        "}\n";
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    const char *err = wet_wua_run(wl, src, "dock.wet");
    CHECK(err == NULL, err ? err : "dock script ran");

    WetWidget *top = wet_app_find(app, "top");
    WetWidget *body = wet_app_find(app, "body");
    CHECK(top && body, "both docked elements resolve");
    CHECK(top->rect.y == 0, "docked top at the top");
    CHECK(body->rect.y >= top->rect.h, "body below the docked bar");
    CHECK(wet_widget_nchildren(body) == 2, "nested stack has two labels");
    wet_wua_free(wl);
    wet_app_free(app);
}

static void test_handler_error_is_isolated(void) {
    const char *src =
        "wet.applet {\n"
        "  content = wet.stack {\n"
        "    children = {\n"
        "      wet.button { id = 'b', text = 'Go',\n"
        "        onclick = function(self) error('boom') end }\n"
        "    }\n"
        "  }\n"
        "}\n";
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    wet_wua_run(wl, src, "boom.wet");
    WetWidget *b = wet_app_find(app, "b");
    if (b) {
        wet_app_pointer(app, WET_EVENT_MOUSEDOWN, b->rect.x + 2, b->rect.y + 2, 1);
        wet_app_pointer(app, WET_EVENT_MOUSEUP,   b->rect.x + 2, b->rect.y + 2, 1);
    }
    const char *le = wet_app_last_error(app);
    CHECK(le != NULL, "raising handler was reported");
    CHECK(strstr(le, "click") != NULL, "report names the raising handler");
    /* The raised message itself.  wb_lv_pcall used to stash an empty string
     * here, so this read "raised: " with nothing after the colon. */
    CHECK(strstr(le, "boom") != NULL, "report carries the raised message");
    /* The app is still alive and usable. */
    CHECK(app->root != NULL, "tree survives a raising handler");
    wet_wua_free(wl);
    wet_app_free(app);
}

static void test_find_returns_live_widget(void) {
    const char *src =
        "wet.applet {\n"
        "  content = wet.stack {\n"
        "    children = { wet.listbox { id = 'l' } }\n"
        "  }\n"
        "}\n";
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    wet_wua_run(wl, src, "list.wet");
    WetWidget *l = wet_app_find(app, "l");
    wet_listbox_add(l, "alpha");
    wet_listbox_add(l, "beta");

    const char *rd = "wet.n = wet.find('l').count\n";
    const char *e = wet_wua_run(wl, rd, "count");
    CHECK(e == NULL, e ? e : "count ran");
    CHECK(wua_int(wl, "wet", "n") == 2, "proxy read the live listbox count");
    wet_wua_free(wl);
    wet_app_free(app);
}

static void test_theme_from_script(void) {
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    CHECK(wl != NULL, "wua state created");
    if (!wl) return;

    const char *err = wet_wua_run(wl,
        "local names = wet.themes()\n"
        "wet.picked = names[1]\n"
        "wet.active = wet.theme('win98')\n"
        "wet.bad = wet.theme('nope')\n"
        "wet.err = __wet_err\n", "theme.wet");
    /* The bad call is reported twice by design: the script can read __wet_err
     * itself, and wet_wua_run consumes it and returns it as the run error. */
    CHECK(err != NULL && strstr(err, "unknown theme") != NULL,
          "the bad theme is the run error");
    const char *picked = wua_str(wl, "wet", "picked");
    const char *active = wua_str(wl, "wet", "active");
    const char *e = wua_str(wl, "wet", "err");
    CHECK(picked && strcmp(picked, "light") == 0,
          "wet.themes lists the default first");
    CHECK(active && strcmp(active, "win98") == 0,
          "wet.theme returns the name now active");
    CHECK(e && strstr(e, "unknown theme") != NULL,
          "an unknown theme sets __wet_err");
    CHECK(strcmp(wet_theme_name(), "win98") == 0,
          "a rejected theme does not switch the palette");

    wet_wua_free(wl);
    wet_app_free(app);
    wet_theme_set(NULL);   /* the theme is global; leave it as we found it */
}

/* Declarative listbox items and image src from Lua: a designer-emitted applet
 * must be able to carry both without dropping to the C API. */
static void test_declarative_items_and_src(void) {
    const char *src =
        "wet.applet {\n"
        "  content = wet.stack {\n"
        "    children = {\n"
        "      wet.listbox { id = 'l', selected = 2, items = {'alpha', 'beta', 'gamma'} },\n"
        "      wet.slider   { id = 'sl', value = 150, maximum = 200 },\n"
        "      wet.image   { id = 'im', src = 'pic.bmp' }\n"
        "    }\n"
        "  }\n"
        "}\n";
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    const char *e = wet_wua_run(wl, src, "decl.wet");
    CHECK(e == NULL, e ? e : "declarative items/src script ran");
    WetWidget *l = wet_app_find(app, "l");
    CHECK(l && wet_listbox_count(l) == 3, "listbox items from Wua constructor");
    CHECK(l && wet_listbox_item(l, 1) && strcmp(wet_listbox_item(l, 1), "beta") == 0,
          "listbox item order preserved");
    /* Order-independent construction: selected names an index that only
     * exists once items are in, and value clamps to maximum -- both must
     * land even though the script (and the old fixed prop order) put the
     * dependent property first. */
    CHECK(l && wet_listbox_select(l) == 2, "selected applied after items");
    WetWidget *sl = wet_app_find(app, "sl");
    CHECK(sl && wet_slider_value(sl) == 150 && wet_slider_maximum(sl) == 200,
          "slider value applied against its own maximum");
    WetWidget *im = wet_app_find(app, "im");
    CHECK(im && wet_image_path(im) && strcmp(wet_image_path(im), "pic.bmp") == 0,
          "image src from Wua constructor");
    /* And back out through the proxy. */
    e = wet_wua_run(wl, "wet.s = wet.find('im').src\nwet.n = wet.find('l').count\n", "rd");
    CHECK(e == NULL, e ? e : "proxy read ran");
    CHECK(wet_image_path(im) && strcmp(wet_image_path(im), "pic.bmp") == 0, "image src stable");
    wet_wua_free(wl);
    wet_app_free(app);
}

/* Constructor props that used to be accepted silently and dropped:
 * orient (string and int), expand, wrap, visible, enabled. */
static void test_constructor_layout_props(void) {
    const char *src =
        "wet.applet {\n"
        "  title = 'Props', width = 320, height = 200,\n"
        "  content = wet.stack { id = 's', orient = 'horizontal', expand = true,\n"
        "    children = {\n"
        "      wet.label { id = 'lab', text = 'x', wrap = true },\n"
        "      wet.button { id = 'hid', text = 'h', visible = false },\n"
        "      wet.button { id = 'dis', text = 'd', enabled = false },\n"
        "      wet.slider { id = 'sl', value = 30, minimum = 10, maximum = 90 }\n"
        "    } }\n"
        "}\n";
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    const char *e = wet_wua_run(wl, src, "props.wet");
    CHECK(e == NULL, e ? e : "layout-props script ran");
    CHECK(strcmp(wet_app_title(app), "Props") == 0, "applet title stored on the app");
    WetWidget *s = wet_app_find(app, "s");
    CHECK(s && wet_stack_orient(s) == WET_ORIENT_HORIZONTAL, "orient='horizontal' applied");
    CHECK(s && wet_stack_expand(s), "expand=true applied");
    WetWidget *lab = wet_app_find(app, "lab");
    CHECK(lab && wet_label_wrap(lab), "wrap=true applied to label");
    WetWidget *hid = wet_app_find(app, "hid");
    CHECK(hid && !wet_widget_visible(hid), "visible=false applied");
    WetWidget *dis = wet_app_find(app, "dis");
    CHECK(dis && !wet_widget_enabled(dis), "enabled=false applied");
    WetWidget *sl = wet_app_find(app, "sl");
    CHECK(sl && wet_slider_minimum(sl) == 10 && wet_slider_maximum(sl) == 90 &&
          wet_slider_value(sl) == 30, "slider min/max/value applied");
    /* Back out through the proxy: maximum/minimum must answer for the
     * slider's class, not the progress class. */
    e = wet_wua_run(wl,
        "wet.mx = wet.find('sl').maximum\n"
        "wet.mn = wet.find('sl').minimum\n"
        "wet.or2 = wet.find('s').orient\n", "rd");
    CHECK(e == NULL, e ? e : "proxy read ran");
    CHECK(wua_int(wl, "wet", "mx") == 90, "proxy slider maximum");
    CHECK(wua_int(wl, "wet", "mn") == 10, "proxy slider minimum");
    CHECK(wua_int(wl, "wet", "or2") == 1, "proxy stack orient");
    wet_wua_free(wl);
    wet_app_free(app);
}

/* wet.create + a props table, proxy geometry writes (left/top/w/h), and
 * runtime handler attach (w.onclick = fn) with replace semantics.  This is
 * the pattern a designer surface uses for every control it builds. */
static void test_create_props_and_runtime_attach(void) {
    const char *src =
        "wet.clicks = 0\n"
        "local root = wet.create('canvas', 'root')\n"
        "wet.applet { title = 'Dyn', width = 320, height = 200, content = root }\n"
        "local b = wet.create('button', 'dyn', { text = 'Go', left = 10, top = 20,\n"
        "                                         w = 90, h = 24 })\n"
        "b.onclick = function(self) wet.clicks = wet.clicks + 100 end\n"
        "b.onclick = function(self) wet.clicks = wet.clicks + 1 end\n"
        "wet.attach(root, b)\n"
        "local other = wet.create('button', 'other')\n"
        "other.left, other.top, other.w, other.h = 150, 100, 70, 22\n"
        "other.text = 'Two'\n"
        "wet.attach(root, other)\n";
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    const char *e = wet_wua_run(wl, src, "dyn.wet");
    CHECK(e == NULL, e ? e : "create/attach script ran");
    WetWidget *b = wet_app_find(app, "dyn");
    CHECK(b != NULL, "wet.create with props table registered the id");
    if (b) {
        CHECK(wet_canvas_left(b) == 10 && wet_canvas_top(b) == 20,
              "create props left/top applied");
        int cw = 0, ch = 0;
        wet_canvas_size(b, &cw, &ch);
        CHECK(cw == 90 && ch == 24, "create props w/h applied");
        wet_app_render(app);   /* lay out, so rects are real */
        CHECK(b->rect.w == 90 && b->rect.h == 24, "canvas honoured the explicit size");
        wet_app_pointer(app, WET_EVENT_MOUSEDOWN, b->rect.x + 2, b->rect.y + 2, 1);
        wet_app_pointer(app, WET_EVENT_MOUSEUP,   b->rect.x + 2, b->rect.y + 2, 1);
    }
    CHECK(wua_int(wl, "wet", "clicks") == 1,
          "runtime onclick fired once (replaced handler, not both)");
    WetWidget *other = wet_app_find(app, "other");
    CHECK(other && wet_canvas_left(other) == 150 && wet_canvas_top(other) == 100,
          "proxy left/top writes applied");
    if (other) {
        int cw = 0, ch = 0;
        wet_canvas_size(other, &cw, &ch);
        CHECK(cw == 70 && ch == 22, "proxy w/h writes applied (other dimension kept)");
    }
    /* Proxy geometry reads back. */
    e = wet_wua_run(wl, "wet.lx = wet.find('dyn').left\nwet.ww = wet.find('dyn').w\n", "rd");
    CHECK(e == NULL, e ? e : "proxy geometry read ran");
    CHECK(wua_int(wl, "wet", "lx") == 10, "proxy left read");
    CHECK(wua_int(wl, "wet", "ww") == 90, "proxy w read");
    wet_wua_free(wl);
    wet_app_free(app);
}

/* Listbox through the proxy: add / items / remove / clear. */
static void test_listbox_proxy_methods(void) {
    const char *src =
        "wet.applet { width = 320, height = 200, content = wet.stack {\n"
        "  children = { wet.listbox { id = 'l', items = {'a', 'b'} } } } }\n";
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    const char *e = wet_wua_run(wl, src, "lb.wet");
    CHECK(e == NULL, e ? e : "listbox script ran");
    e = wet_wua_run(wl,
        "local l = wet.find('l')\n"
        "l:add('c')\n"
        "wet.n = l.count\n"
        "local it = l.items\n"
        "wet.last = it[3]\n"
        "l:remove(1)\n"
        "wet.first = l.items[1]\n"
        "wet.n2 = l.count\n", "methods");
    CHECK(e == NULL, e ? e : "listbox methods ran");
    CHECK(wua_int(wl, "wet", "n") == 3, "add() appended through the proxy");
    CHECK(strcmp(wua_str(wl, "wet", "last"), "c") == 0, "items table reads back");
    CHECK(strcmp(wua_str(wl, "wet", "first"), "b") == 0, "remove(1) dropped the head");
    CHECK(wua_int(wl, "wet", "n2") == 2, "count after remove");
    e = wet_wua_run(wl, "wet.find('l'):clear()\nwet.n3 = wet.find('l').count\n", "clear");
    CHECK(e == NULL, e ? e : "clear ran");
    CHECK(wua_int(wl, "wet", "n3") == 0, "clear() emptied the listbox");
    wet_wua_free(wl);
    wet_app_free(app);
}

/* The compat wet_lua_* names still link and work (hosts predate the rename). */
static void test_compat_aliases(void) {
    WetApp *app = wet_app_new(320, 200);
    app->render = &g_cnt;
    WetLua *wl = wet_lua_new(app, NULL, 0);
    CHECK(wl != NULL, "wet_lua_new alias created a state");
    if (!wl) { wet_app_free(app); return; }
    const char *e = wet_lua_run(wl, HELLO, "compat.wet");
    CHECK(e == NULL, e ? e : "wet_lua_run alias ran the script");
    CHECK(wet_app_find(app, "go") != NULL, "compat-built tree is live");
    CHECK(wet_lua_state(wl) == wet_app_lua(app), "wet_app_lua matches wet_lua_state");
    wet_lua_free(wl);
    wet_app_free(app);
}


static void test_declarative_listview_tabcontrol(void) {
    const char *src =
        "wet.applet {\n"
        "  content = wet.stack {\n"
        "    children = {\n"
        "      wet.listview { id = 'lv', columns = {'Name','Size'}, rows = { {'alpha','10'}, {'beta','20'} } },\n"
        "      wet.tabcontrol { id = 'tc', tabs = {'General','Advanced'}, children = {\n"
        "        wet.stack { children = { wet.label { text = 'P0' } } },\n"
        "        wet.stack { children = { wet.label { text = 'P1' } } }\n"
        "      }\n"
        "      }\n"
        "    }\n"
        "  }\n"
        "}\n";
    WetApp *app; WetWua *wl = new_app(&app, 320, 200);
    if (!wl) { CHECK(0, "wua state created"); return; }
    const char *e = wet_wua_run(wl, src, "lvtc.wet");
    CHECK(e == NULL, e ? e : "listview/tabcontrol script ran");
    WetWidget *lv = wet_app_find(app, "lv");
    CHECK(lv && wet_listview_ncols(lv) == 2 && wet_listview_nrows(lv) == 2, "listview 2x2 from Wua constructor");
    CHECK(lv && wet_listview_title(lv, 0) && strcmp(wet_listview_title(lv, 0), "Name") == 0, "listview column title");
    CHECK(lv && wet_listview_cell(lv, 1, 1) && strcmp(wet_listview_cell(lv, 1, 1), "20") == 0, "listview cell value");
    CHECK(lv && wet_listview_selected(lv) == -1, "listview starts unselected");
    WetWidget *tc = wet_app_find(app, "tc");
    CHECK(tc && wet_tabcontrol_active(tc) == 0, "tabcontrol starts on tab 0");
    e = wet_wua_run(wl, "wet.find('lv').selected = 1\nwet.find('tc').active = 1\n", "set.wet");
    CHECK(e == NULL, e ? e : "runtime set ran");
    CHECK(wet_listview_selected(lv) == 1, "lv.selected = 1 applied");
    CHECK(wet_tabcontrol_active(tc) == 1, "tc.active = 1 applied");
    e = wet_wua_run(wl, "local r = wet.find('lv').rows\nwet.nr = #r\nwet.nc = #r[1]\nlocal t = wet.find('tc').tabs\nwet.tt = t[2]\n", "rd.wet");
    CHECK(e == NULL, e ? e : "proxy read ran");
    CHECK(wua_int(wl, "wet", "nr") == 2, "rows length read back");
    CHECK(wua_int(wl, "wet", "nc") == 2, "row width read back");
    CHECK(strcmp(wua_str(wl, "wet", "tt"), "Advanced") == 0, "tabs[2] read back");
    wet_wua_free(wl);
    wet_app_free(app);
}

/* Round trip needs a Wua binding (wet_app_load runs the emitted .wet source
 * through Lua), so it lives here rather than in the pure-C selftest. */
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
    WetApp *app; WetWua *wl = new_app(&app, 300, 200);
    CHECK(wl != NULL, "wua state created for roundtrip");
    if (!wl) return;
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
    CHECK(wet_grid_col(g3) == -1 && wet_grid_row(g3) == -1, "grid child with no cell defaults to auto-flow (-1)");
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
    WetWidget *n = wet_widget_new(app, WET_CLASS_STACK, "n");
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
        WetApp *app2; WetWua *wl2 = new_app(&app2, 300, 200);
        if (wl2) {
            const char *err = wet_app_load(app2, src, "roundtrip");
            CHECK(err == NULL, "reloaded .wet source parses without error");
            if (!err)
                CHECK(tree_eq(app->root, app2->root), "round trip preserves classes/ids/text/children");
        }
        free(src);
    }
    wet_app_free(app);
}

int main(void) {
    printf("=== wet wua binding ===\n");
    test_build_from_script();
    test_script_renders();
    test_click_fires_script_handler();
    test_checkbox_handler_gets_value();
    test_proxy_read_and_write();
    test_unknown_constructor_is_isolated();
    test_non_widget_content_is_rejected();
    test_nested_panels();
    test_handler_error_is_isolated();
    test_find_returns_live_widget();
    test_declarative_items_and_src();
    test_declarative_listview_tabcontrol();
    test_constructor_layout_props();
    test_create_props_and_runtime_attach();
    test_listbox_proxy_methods();
    test_compat_aliases();
    test_roundtrip();
    test_theme_from_script();
    printf("=== wet_wua: %d checks, %d failed ===\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
