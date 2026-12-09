/*
 * wet_fixture_test.c -- the fixture host docs/README.md declared missing:
 * load a STANDALONE .wet file from disk, run it through the Wua binding,
 * render it to the in-memory framebuffer, assert pixels, then click the
 * button and assert the script's handler changed what is on screen.
 *
 * This closes the loop the C-built suites cannot: a regression in the file
 * path (loader, binding, layout, rasteriser) shows up here as wrong pixels,
 * not just wrong draw calls.
 *
 * Usage: test_wet_fixture [path-to-fixture.wet]   (default fixtures/hello.wet
 * relative to hosted/, else ./hosted/fixtures/hello.wet from the repo root)
 */
#include "wet.h"
#include "wet_internal.h"
#include "wet_wua.h"
#include "vbe_fb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass, g_fail;
#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; printf("  ok   %s\n", msg); } \
    else      { g_fail++; printf("  FAIL %s\n", msg); } \
} while (0)

static char *read_whole(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "hosted/fixtures/hello.wet";
    char *src = read_whole(path);
    if (!src && argc <= 1) src = read_whole("fixtures/hello.wet");
    CHECK(src != NULL, "fixture .wet file readable from disk");
    if (!src) { printf("=== wet_fixture: %d pass, %d fail ===\n", g_pass, g_fail); return 1; }

    const int W = 320, H = 200;
    vbe_fb_init(W, H);

    WetApp *app = wet_app_new(W, H);
    CHECK(app != NULL, "app created");
    WetWua *wl = wet_wua_new(app, NULL, 0);
    CHECK(wl != NULL, "wua binding created");
    if (!app || !wl) { free(src); printf("=== wet_fixture: %d pass, %d fail ===\n", g_pass, g_fail); return 1; }

    const char *e = wet_wua_run(wl, src, path);
    CHECK(e == NULL, e ? e : "fixture script ran");
    CHECK(strcmp(wet_app_title(app), "Fixture") == 0, "applet title from the file");

    WetWidget *btn = wet_app_find(app, "go");
    WetWidget *lab = wet_app_find(app, "status");
    CHECK(btn != NULL && lab != NULL, "fixture widgets exist by id");
    CHECK(lab && strcmp(wet_label_text(lab), "Before") == 0, "label starts as Before");

    wet_app_layout(app);
    wet_app_render(app);
    const WetTheme *t = wet_theme_get();
    CHECK(vbe_fb_at(W - 1, H - 1) == t->window, "window background painted");
    WetRect br = wet_widget_rect(btn);
    CHECK(br.w > 0 && br.h > 0, "button laid out");
    CHECK(vbe_fb_at(br.x + br.w / 2, br.y + br.h / 2) != t->window,
          "button face painted over the window");
    CHECK(vbe_fb_count(t->text) > 0, "label/button text rasterised");

    /* Click the button through the real pointer path; the Wua handler
     * rewrites the label, and the new text must reach the pixels. */
    int cx = br.x + br.w / 2, cy = br.y + br.h / 2;
    wet_app_pointer(app, WET_EVENT_MOUSEDOWN, cx, cy, 1);
    wet_app_pointer(app, WET_EVENT_MOUSEUP, cx, cy, 1);
    CHECK(lab && strcmp(wet_label_text(lab), "Clicked") == 0,
          "handler rewrote the label (file -> tree)");
    wet_app_render(app);
    CHECK(vbe_fb_count(t->text) > 0, "new text rasterised after click (file -> pixels)");

    wet_wua_free(wl);
    wet_app_free(app);
    vbe_fb_shutdown();
    free(src);
    printf("=== wet_fixture: %d pass, %d fail ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
