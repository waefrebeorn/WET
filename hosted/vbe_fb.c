/*
 * vbe_fb.c -- a headless VBE that actually rasterises.
 *
 * hosted/vbe_shim.c satisfies the interface by discarding every drawing call,
 * which is fine for layout tests and useless for rendering tests: nothing can
 * assert what was painted. The README's open item was exactly that -- "a real
 * one needs a headless applet host that renders a fixture and asserts pixel
 * output" -- so this file is that host's backend.
 *
 * It keeps a 32-bit XRGB surface in memory. Text is drawn as a filled box of
 * the glyph advance, because the assertion should be about geometry and colour,
 * not about a font that differs per host.
 *
 * Symbols match vbe_interface.h exactly, so a build links either this file or
 * hosted/vbe_shim.c -- never both.
 */
#include "vbe_interface.h"
#include "vbe_fb.h"

#include <stdlib.h>
#include <string.h>

#define FB_MAX_W 4096
#define FB_MAX_H 4096

static uint32_t *fb_pixels;
static int fb_w, fb_h;

void vbe_fb_init(int width, int height) {
    if (width <= 0 || width > FB_MAX_W) width = 640;
    if (height <= 0 || height > FB_MAX_H) height = 480;
    free(fb_pixels);
    fb_pixels = (uint32_t *)calloc((size_t)width * (size_t)height, sizeof(uint32_t));
    fb_w = width;
    fb_h = height;
}

void vbe_fb_shutdown(void) {
    free(fb_pixels);
    fb_pixels = NULL;
    fb_w = fb_h = 0;
}

int vbe_fb_width(void) { return fb_w; }
int vbe_fb_height(void) { return fb_h; }

const uint32_t *vbe_fb_surface(void) { return fb_pixels; }

uint32_t vbe_fb_at(int x, int y) {
    if (!fb_pixels || x < 0 || y < 0 || x >= fb_w || y >= fb_h) return 0xDEADBEEFu;
    return fb_pixels[(size_t)y * (size_t)fb_w + (size_t)x];
}

/* Count pixels of one colour: lets a test say "the button face is somewhere in
 * this rect" without pinning an exact coordinate. */
int vbe_fb_count(uint32_t color) {
    int n = 0;
    if (!fb_pixels) return 0;
    for (int i = 0; i < fb_w * fb_h; i++)
        if (fb_pixels[i] == color) n++;
    return n;
}

/* ------------------------------------------------------------ the VBE API */

void vbe_clear(uint32_t color) {
    if (!fb_pixels) return;
    for (int i = 0; i < fb_w * fb_h; i++) fb_pixels[i] = color;
}

void vbe_fill_rect(int x, int y, int w, int h, uint32_t color) {
    if (!fb_pixels || w <= 0 || h <= 0) return;
    int x1 = x < 0 ? 0 : x, y1 = y < 0 ? 0 : y;
    int x2 = x + w > fb_w ? fb_w : x + w;
    int y2 = y + h > fb_h ? fb_h : y + h;
    for (int yy = y1; yy < y2; yy++)
        for (int xx = x1; xx < x2; xx++)
            fb_pixels[(size_t)yy * (size_t)fb_w + (size_t)xx] = color;
}

void vbe_rect(int x, int y, int w, int h, uint32_t color) {
    vbe_fill_rect(x, y, w, 1, color);
    vbe_fill_rect(x, y + h - 1, w, 1, color);
    vbe_fill_rect(x, y, 1, h, color);
    vbe_fill_rect(x + w - 1, y, 1, h, color);
}

void vbe_hline(int x1, int x2, int y, uint32_t color) {
    if (x2 < x1) { int t = x1; x1 = x2; x2 = t; }
    vbe_fill_rect(x1, y, x2 - x1 + 1, 1, color);
}

int vbe_text_width(const char *s, int scale) {
    int n = 0;
    if (scale <= 0) scale = 1;
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++)
        if ((*p & 0xC0) != 0x80) n++;
    return n * 6 * scale;
}

void vbe_draw_text(int x, int y, const char *s, uint32_t color, int scale) {
    int w = vbe_text_width(s, scale);
    int h = 8 * (scale > 0 ? scale : 1);
    /* A solid box of the text's advance: enough to assert that the control
     * painted its label inside its own rect, with no font dependency. */
    vbe_fill_rect(x, y, w, h, color);
}
