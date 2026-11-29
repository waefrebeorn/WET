/*
 * vbe_fb.h -- in-memory framebuffer backend for headless rendering tests.
 *
 * Link vbe_fb.c INSTEAD of vbe_shim.c. Call vbe_fb_init() before wet_app_new()
 * and vbe_fb_shutdown() at the end.
 */
#ifndef WET_VBE_FB_H
#define WET_VBE_FB_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void vbe_fb_init(int width, int height);
void vbe_fb_shutdown(void);
int  vbe_fb_width(void);
int  vbe_fb_height(void);

/* The surface is XRGB, row-major, vbe_fb_width() words per row. */
const uint32_t *vbe_fb_surface(void);

/* 0xDEADBEEF for out-of-bounds, so a bad assertion reads as a bad assertion
 * rather than as black. */
uint32_t vbe_fb_at(int x, int y);

/* How many pixels currently hold this colour. */
int vbe_fb_count(uint32_t color);

#ifdef __cplusplus
}
#endif

#endif /* WET_VBE_FB_H */
