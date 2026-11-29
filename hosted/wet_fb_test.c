/*
 * wet_fb_test.c -- turn the README's open item into a gate.
 *
 * README: "NO test target yet -- a real one needs a headless applet host that
 * renders a fixture and asserts pixel output". wet_selftest.c already asserts
 * the draw CALLS a control issues; this asserts the other end of the pipe: that
 * wet_render_vbe() actually rasterises through the VBE onto a surface, at the
 * coordinates the layout pass assigned, in the colours the theme declares.
 *
 * Backend: hosted/vbe_fb.c (an in-memory XRGB framebuffer), linked instead of
 * hosted/vbe_shim.c, which throws every drawing call away.
 */
#include "wet.h"
#include "wet_internal.h"
#include "vbe_fb.h"

#include <stdio.h>
#include <string.h>

static int g_pass, g_fail;
#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; printf("  ok   %s\n", msg); } \
    else      { g_fail++; printf("  FAIL %s\n", msg); } \
} while (0)

static int g_clicks;
static int on_click(WetApp *app, WetWidget *w, const void *ev, void *ud) {
    (void)app; (void)ev; (void)ud;
    (void)w;
    g_clicks++;
    return 1;
}

int main(void) {
    const int W = 240, H = 160;
    vbe_fb_init(W, H);

    WetApp *app = wet_app_new(W, H);
    CHECK(app != NULL, "applet created");

    WetWidget *root = wet_widget_new(app, WET_CLASS_STACK, "root");
    wet_stack_set_orient(root, WET_ORIENT_VERTICAL);
    wet_stack_set_spacing(root, 6);
    wet_app_root(app, root);

    WetWidget *b1 = wet_widget_new(app, WET_CLASS_BUTTON, "b1");
    wet_button_set_text(b1, "One");
    WetWidget *b2 = wet_widget_new(app, WET_CLASS_BUTTON, "b2");
    wet_button_set_text(b2, "Two");
    wet_widget_add(root, b1);
    wet_widget_add(root, b2);
    wet_widget_on(b2, WET_EVENT_CLICK, on_click, NULL);

    wet_app_layout(app);

    /* --- geometry: what the two-pass layout actually assigned ------------- */
    WetRect r1 = wet_widget_rect(b1), r2 = wet_widget_rect(b2);
    printf("  [rects] b1=(%d,%d,%d,%d) b2=(%d,%d,%d,%d)\n",
           r1.x, r1.y, r1.w, r1.h, r2.x, r2.y, r2.w, r2.h);
    CHECK(r1.w > 0 && r1.h > 0, "button 1 laid out with a non-empty rect");
    CHECK(r2.w > 0 && r2.h > 0, "button 2 laid out with a non-empty rect");
    CHECK(r2.y >= r1.y + r1.h, "vertical stack puts button 2 below button 1");
    CHECK(r2.y == r1.y + r1.h + wet_stack_spacing(root),
          "stack spacing is exactly the gap between the buttons");
    CHECK(r1.x == r2.x, "stack aligns the buttons on the same column");
    CHECK(wet_rect_contains(r2, r2.x + r2.w / 2, r2.y + r2.h / 2),
          "button 2's centre is inside its own rect");

    /* --- pixels: the same facts, read off the surface --------------------- */
    wet_app_render(app);

    const WetTheme *t = wet_theme_get();
    CHECK(vbe_fb_at(W - 1, H - 1) == t->window,
          "the applet cleared the surface to the theme window colour");

    uint32_t inside1 = vbe_fb_at(r1.x + r1.w / 2, r1.y + r1.h / 2);
    uint32_t inside2 = vbe_fb_at(r2.x + r2.w / 2, r2.y + r2.h / 2);
    CHECK(inside1 != t->window, "button 1's face is painted over the window");
    CHECK(inside2 != t->window, "button 2's face is painted over the window");

    CHECK(vbe_fb_at(r1.x, r1.y) == t->border_lit,
          "button 1's top-left edge is the lit border (raised face)");
    CHECK(vbe_fb_at(r1.x, r1.y + r1.h - 1) == t->border_shade,
          "button 1's bottom edge is the shaded border");
    CHECK(vbe_fb_at(r1.x + r1.w - 1, r1.y) == t->border_shade,
          "button 1's right edge is the shaded border");

    /* Nothing painted below the last button: that area is still window. */
    int below_y = wet_rect_bottom(r2) + 1;
    if (below_y < H - 1)
        CHECK(vbe_fb_at(5, H - 2) == t->window,
              "the area under the last button is untouched window background");

    /* A label's text colour must appear inside the surface at all. */
    CHECK(vbe_fb_count(t->text) > 0 || vbe_fb_count(t->text_dim) > 0,
          "some text ink (theme text colour) reached the surface");

    /* --- input: the hit test routes to the widget under the point --------- */
    int hit = wet_app_pointer(app, WET_EVENT_CLICK,
                              r2.x + r2.w / 2, r2.y + r2.h / 2, 1);
    CHECK(hit == 1, "a click inside button 2 is consumed by the tree");
    CHECK(g_clicks == 1, "button 2's click handler ran exactly once");

    /* WET's panels ARE hit-testable: the root stack is arranged to the whole
     * applet, so a click on empty space is consumed by it. WPF differs -- a
     * Panel with no Background is transparent to hit testing and the click
     * reaches the window. This asserts what WET does and marks the deviation
     * rather than pretending to match .NET. */
    int empty = wet_app_pointer(app, WET_EVENT_CLICK, W - 2, H - 2, 1);
    CHECK(empty == 1, "empty-area click is consumed by the root panel (WET-vs-WPF deviation)");
    CHECK(g_clicks == 1, "and it fired no control handler");

    /* --- resize: the same tree at another size, still consistent ---------- */
    /* The backend surface must follow the window it renders into. */
    wet_app_resize(app, 320, 200);
    vbe_fb_init(320, 200);
    wet_app_render(app);
    WetRect n1 = wet_widget_rect(b1), n2 = wet_widget_rect(b2);
    CHECK(n1.w == 320 && n2.w == 320, "buttons track the wider window");
    CHECK(n2.y == n1.y + n1.h + wet_stack_spacing(root),
          "stack spacing survives a resize");
    CHECK(vbe_fb_at(319, 199) == wet_theme_get()->window,
          "the resized surface was cleared across its whole width");

    wet_app_free(app);
    vbe_fb_shutdown();

    printf("\n=== wet_fb: %d pass, %d fail ===\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
