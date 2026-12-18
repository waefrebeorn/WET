#include "wet.h"
#include "wet_internal.h"
#include <stdio.h>

int main(void) {
    WetApp *app = wet_app_new(400, 300);
    WetWidget *g = wet_widget_new(app, WET_CLASS_GRID, "g");
    wet_grid_set_columns(g, 3);
    wet_grid_set_rows(g, 2);
    for (int i = 0; i < 4; i++) {
        char id[16]; snprintf(id, sizeof id, "c%d", i);
        WetWidget *c = wet_widget_new(app, WET_CLASS_LABEL, id);
        wet_label_set_text(c, id);
        wet_widget_add(g, c);   /* NO col/row set -- what is the default? */
    }
    wet_app_root(app, g);
    wet_app_layout(app);
    printf("grid %dx%d, children=%d\n", wet_grid_columns(g), wet_grid_rows(g), wet_widget_nchildren(g));
    for (int i = 0; i < wet_widget_nchildren(g); i++) {
        WetWidget *c = g->children[i];
        printf("  %s: grid_col=%d grid_row=%d  rect=(%d,%d %dx%d)\n",
               c->id, c->slot.grid_col, c->slot.grid_row,
               c->rect.x, c->rect.y, c->rect.w, c->rect.h);
    }
    /* now set one explicit cell and see the difference */
    wet_grid_set_col(g->children[2], 2);
    wet_grid_set_row(g->children[2], 0);
    wet_app_layout(app);
    printf("after setting child2 to (2,0):\n");
    for (int i = 0; i < wet_widget_nchildren(g); i++) {
        WetWidget *c = g->children[i];
        printf("  %s: grid_col=%d grid_row=%d  rect=(%d,%d %dx%d)\n",
               c->id, c->slot.grid_col, c->slot.grid_row,
               c->rect.x, c->rect.y, c->rect.w, c->rect.h);
    }
    wet_app_free(app);
    return 0;
}