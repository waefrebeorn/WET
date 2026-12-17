/*
 * wet_controls_image.c -- the Image control.
 *
 * Pure move from wet_controls.c: the static callbacks and the class vtable
 * are verbatim, only the linkage changed (the vtable is now file-local and
 * registered through wet_controls_image_register()).  The accessors stay in
 * wet_controls.c.
 */
#include "wet_internal.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ Image */

static void image_init(WetWidget *w) {
    WetImage *im = (WetImage *)w->payload;
    im->width = im->height = 0;
    im->pixels = NULL;
}

static void image_destroy(WetWidget *w) {
    WetImage *im = (WetImage *)w->payload;
    free(im->pixels);
    free(im->path);
}

static void image_measure(WetWidget *w, WetSize avail, WetSize *desired) {
    WetImage *im = (WetImage *)w->payload;
    (void)avail;
    *desired = (WetSize){ im->width ? im->width : 32, im->height ? im->height : 32 };
}

static void image_arrange(WetWidget *w, WetRect r) { (void)w; (void)r; }

static void image_render(WetWidget *w, WetRender *r) {
    WetImage *im = (WetImage *)w->payload;
    const WetTheme *t = wet_theme_get();
    wet_r_sunken(r, w->rect, w->rect, t->surface);
    if (im->pixels && im->width > 0 && im->height > 0) {
        for (int y = 0; y < im->height && y < w->rect.h; y++) {
            for (int x = 0; x < im->width && x < w->rect.w; x++) {
                wet_r_fill(r, w->rect,
                           (WetRect){ w->rect.x + x, w->rect.y + y, 1, 1 },
                           im->pixels[y * im->width + x]);
            }
        }
    }
}


    static const WetWidgetClass image_cls = {
        "image", WET_CLASS_IMAGE, sizeof(WetImage),
        image_init, image_measure, image_arrange, image_render, NULL, image_destroy
    };

void wet_controls_image_register(void) {
    wet_class_register(&image_cls);
}
