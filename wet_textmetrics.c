/*
 * wet_textmetrics.c -- VBE 8x8 cell text measurement and drawing.
 * Pure move from wet_widget.c; font scale read via wet_theme_get()
 * (the g_theme statics moved with the theme module); no logic changed.
 */
#include "wet_internal.h"
/* ------------------------------------------------------------ text metrics
 * The VBE font is a fixed 8x8 cell; GLYPH_ADVANCE is the advance width.  A
 * control measures itself in whole cells so the numbers stay exact at any
 * text scale. */

#define GLYPH_W 8
#define GLYPH_H 8
#define GLYPH_ADVANCE 6

int wet_text_width(const char *s) {
    if (!s) return 0;
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        /* Count UTF-8 continuation bytes as part of the preceding cell. */
        if ((*p & 0xC0) != 0x80) n++;
    }
    return n * GLYPH_ADVANCE * wet_theme_get()->font_scale;
}

int wet_text_height(void) { return GLYPH_H * wet_theme_get()->font_scale; }

void wet_text_draw(WetRender *r, int x, int y, const char *s, WetColor c) {
    if (!r || !s) return;
    r->text(r->ctx, x, y, s, c);
}
