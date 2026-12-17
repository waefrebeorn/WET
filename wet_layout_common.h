/*
 * wet_layout_common.h -- the panel helpers shared by wet_layout.c and the
 * per-container modules (see wet_layout_common.c).
 */
#ifndef WET_LAYOUT_COMMON_H
#define WET_LAYOUT_COMMON_H

#include "wet_internal.h"

int  wet_panel_gap(const WetWidget *w);
int  slot_h(const WetWidget *c);
int  slot_v(const WetWidget *c);
WetSize measure_child(WetWidget *c, WetSize avail);

#endif /* WET_LAYOUT_COMMON_H */
