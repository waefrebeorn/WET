/* wet_lua.c -- COMPAT SHIM TU.  The implementation is wet_wua.c; this file
 * exists so hosts that compile wet_lua.c by name (WuBuOS mk/*.mk) link the
 * same code.  Never compile both wet_wua.c and wet_lua.c in one binary. */
#include "wet_wua.c"
