/*
 * wet_lua.h -- COMPAT SHIM.  The binding is Wua (wet_wua.h), not Lua:
 * the engine is slerm-Lua (wb_lv_*), there is no PUC Lua dependency.
 * Old hosts that include this header and call wet_lua_* keep working;
 * new code should use wet_wua.h / wet_wua_*.
 */
#ifndef WET_LUA_H
#define WET_LUA_H

#include "wet_wua.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef WetWua WetLua;

WetLua *wet_lua_new(WetApp *app, char *err, size_t err_cap);
void    wet_lua_free(WetLua *wl);
WetApp *wet_lua_app(WetLua *wl);
const char *wet_lua_run(WetLua *wl, const char *src, const char *chunkname);
void    wet_lua_dispatch(WetLua *wl, WetWidget *w, const void *ev);
struct wb_lv *wet_lua_state(WetLua *wl);
/* wet_app_lua() is declared in wet.h's compat alias in wet_app.c; the
 * declaration lives here for callers that included only this header. */
void *wet_app_lua(WetApp *app);

#ifdef __cplusplus
}
#endif

#endif /* WET_LUA_H */
