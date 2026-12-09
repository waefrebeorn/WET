# .WET Framework

**WuBu's .net** — a declarative, scriptable applet stack for WuBuOS.

A `.wet` applet is a **Wua** script (slerm-Lua 5.4 syntax on the `wb_lv`
engine — not PUC Lua; there is no `lua_*` C API in this stack) that builds a
widget tree and hands it to the framework.  The framework runs a real
**measure/arrange** layout pass (the WPF model, not a pile of hand-placed
rects), renders through the VBE so a `.wet` applet composites with the same
Win98 shell as a C app, and calls back into Wua when the user touches
something.

C11 substrate, Wua for the surface.  Heavy and stable in C; creative and
fast-moving in Wua.

---


> **~WuBu~ AGI** — one system, many repositories. This is the **applet framework**. The Body is [WuBuOS](https://github.com/waefrebeorn/WuBuOS), the Brain wubuwizard, the Compiler WuBuNOS.

## The model

| .WET | .NET |
|---|---|
| `WetApp` | `Application` — owns the tree, the focus, the render backend |
| `WetWidget` | `FrameworkElement` — id, desired size, final rect, handlers |
| `stack` / `dock` / `canvas` / `grid` | `Panel` — measures and arranges children |
| `label` / `button` / `textbox` / … | `Control` |
| `onclick`, `onchange`, … | routed events, bubbling to the parent panel |

Layout is two-pass: a panel asks each child *how big do you want to be*, then
says *here is what you get*.  A control never positions itself, so the same
script reflows correctly at any window size.

## A .wet applet

```wua
wet.clicks = 0

wet.applet {
  title  = "Hello",
  width  = 320,
  height = 200,

  content = wet.stack {
    spacing = 6,
    children = {
      wet.label  { id = "greet", text = "Name:" },
      wet.textbox{ id = "name" },
      wet.button { id = "go", text = "Say",
                   onclick = function(self)
                     wet.messagebox("Hello, " .. (wet.find("name").text or ""))
                   end },
      wet.checkbox { id = "c", text = "OK",
                     onchange = function(self, ev) wet.checked = ev.value end },
    },
  },
}
```

Children are an explicit `children = { ... }` array.  Numeric keys
(`wet.stack { wet.label{...}, wet.label{...} }`) also work, but only while no
property precedes them — see the Wua table-literal note below.

`wet.find(id)` returns a **proxy** whose metatable reads and writes the live
widget, so `wet.find("name").text = "x"` is a real property assignment.

## Elements

**Controls** — `label`, `button`, `textbox`, `checkbox`, `listbox`,
`progress`, `slider`, `separator`, `groupbox`, `image`.

**Panels** — `stack` (`spacing`, `orient`, `expand`), `dock` (per-child
`dock` = 1..5 for left/top/right/bottom/fill), `canvas` (per-child `left`,
`top`), `grid` (`columns`, `rows`, per-child `col`, `row`).

**Events** — `onclick`, `ondblclick`, `onchange`, `ontextchanged`,
`onselect`, `onfocus`, `onblur`, `onkeydown`, `onkeyup`, `onmousedown`,
`onmouseup`, `onmousemove`, `onpaint`.

**Globals** — `wet.applet{...}`, `wet.find(id)`, `wet.messagebox(text, title)`.
Constructors are also registered bare (`label{...}`) for scripts that prefer it.

## Building

```bash
git submodule update --init --recursive   # fetches Wua
make test
```

`make test` is the 0-dependency applet gate — plain C11 plus the vendored
Wua submodule, no csc/CLR/network. It builds and runs four suites:
`test_wet` (76 checks: framework geometry, layout, input routing, rendering),
`test_wet_wua` (88 checks: script-driven build, constructor/proxy properties,
runtime handler attach, error isolation, compat aliases),
`test_wet_fb` (22: real pixels through an in-memory framebuffer), and
`test_wet_fixture` (13: a standalone `.wet` file from disk through the
binding onto the framebuffer, clicked, pixels asserted).

`make check` additionally runs the ILVM/.NET-parity suites against the
objmodel fixture (needs the .NET Framework csc/ilasm on Windows).

The framework is plain C11 and has **one** dependency, vendored in-tree:
Wua (`externals/wua`), for the Wua binding (`wet_wua.c`; `wet_lua.*` is a
compat shim for hosts written against the old name).  A pure-C applet links
without it — the interpreter is an optional bridge, reached through a
function pointer the app fills in.

## Layout in WuBuOS

WuBuOS consumes this repository as a submodule at `src/gui/wet` and links the
real `vbe.c`.  `hosted/vbe_shim.c` exists only so this repository's own tests
run without a kernel; it is never compiled into the OS.

---

## Interface contract with Wua

`.WET` needs these from Wua.  All are already present except where noted.

**Required, working**
- `wb_lv_new` / `wb_lv_free`, `wb_lv_run`, `wb_lv_get_global` /
  `wb_lv_set_global`, `wb_lv_register_global`
- `wb_lv_table_new` / `set` / `get` / `len`, `wb_lv_intern`
- `wb_lv_call`, `wb_lv_pcall`
- `wb_lv_str` / `strl` / `integer` / `number` / `bool` / `nil`,
  `wb_lv_tostring`, `wb_lv_tonumber`, `wb_lv_tointeger`, `wb_lv_truthy`
- metatables: `wb_lv_getmetatable`, `wb_lv_setmetatable`, `wb_lv_has_meta`
- the full Wua (Lua 5.4) language surface, including string methods (`s:upper()`)

**Fixed upstream (Wua `0a389a0` and later)**
- `wb_lv_pcall` now reports the caught message correctly.  It stashes the raised
  *value* when there is one (`error(obj)` raises the object, exactly as in
  Lua), otherwise the stringified message.  `__lv_last_error` is no longer an
  empty string, so a raising handler reports its own text.
- `wb_lv_coro.c` compiles on non-Windows hosts, so `coroutine.*` is available
  everywhere and the `wubu_lua_compat.c` shim is gone.
- Table constructors no longer let keyed fields shift the array part:
  `{spacing=6, 'a','b','c'}` and `{'a','b','c', spacing=6}` are the same table,
  and a trailing call or vararg still expands to every value.

**Note for other embedders**
`__attribute__((weak))` on a *definition* is an ELF-only idiom.  On MinGW/PE it
does not emit a global weak definition — `nm` shows a weak *undefined*
reference plus the body under a local `.weak.<name>.` symbol — so the link
still fails.  That is why the old `wubu_lua_compat.c` shim did not work here.

See `WET.md` in the WuBuOS repository for the integration notes.

## Standard

- **Layer:** WET applet runtime (shell surfaces as data)
- **Build:** `make`
- **Verify:** `make test` -- the 0-dependency applet gate, all green: `test_wet` (76 checks), `test_wet_wua` (88, the Wua binding), `test_wet_fb` (22, real pixels through an in-memory framebuffer) and `test_wet_fixture` (13, a standalone `.wet` file asserted end to end on pixels). `make check` adds the ILVM/.NET-parity suites. The framebuffer gate replaced the discarding VBE shim for rendering assertions: `hosted/vbe_fb.c` rasterises, so a test can read back the colour of any pixel the framework painted.
- **Docs:** this `docs/` directory; the parent's `docs/compendium/04-roadmap/submodule-standard.md` is the front door for the tree-wide conventions
- **Provenance:** own C11; no vendored third-party source without a note

Part of the ~WuBu~ tree: this repository is held to the same conventions as the
parent. See the parent's `docs/compendium/04-roadmap/submodule-standard.md` for the
checklist and why each item exists.
