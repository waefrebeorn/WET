/*
 * wet_wua.h -- the Wua binding for the .wet framework.
 *
 * One WetWua owns one WetApp and one Wua state (wb_lv, the slerm-Lua 5.4
 * engine in externals/wua -- NOT PUC Lua; there is no lua_* C API here).
 * A .wet applet is a Wua script that calls wet.applet{...}; the host builds
 * the widget tree from the tables the script passes.  Event handlers are
 * Wua functions called through wb_lv_pcall, so a raising handler is
 * reported, never fatal.
 *
 * wet_lua.h is the compat shim for hosts written against the old name.
 */
#ifndef WET_WUA_H
#define WET_WUA_H

#include "wet.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WetWua WetWua;

/* Create the state and register wet.* in it.  Returns NULL and fills err on
 * failure. */
WetWua *wet_wua_new(WetApp *app, char *err, size_t err_cap);
void    wet_wua_free(WetWua *ww);

WetApp *wet_wua_app(WetWua *ww);

/* Run a .wet script.  Returns NULL on success or a static error string. */
const char *wet_wua_run(WetWua *ww, const char *src, const char *chunkname);

/* Fire an event at the script's handlers.  Called by the framework; safe to
 * call when no Wua state exists.  `ev` is the framework's internal event and
 * is only meaningful to the binding. */
void wet_wua_dispatch(WetWua *ww, WetWidget *w, const void *ev);

/* The app's Wua state, or NULL.  Used by wet_app_load. */
void *wet_app_wua(WetApp *app);

/* The raw interpreter state, for tests that must read a global back. */
struct wb_lv;
struct wb_lv *wet_wua_state(WetWua *ww);

#ifdef __cplusplus
}
#endif

#endif /* WET_WUA_H */
