# WET -- the applet runtime

Shell surfaces are `.WET` applets, not hand-drawn C. This repo is the runtime that
parses and runs them.

## Build

`make` -- consumed by WuBuOS as a submodule; the parent also compiles these sources
directly in `mk/tests.mk`.

## Verify

`make test` builds and runs two suites: `test_wet` (76 checks: geometry, layout,
input routing, and every draw primitive asserted against a recording backend) and
`test_wet_lua` (45 checks: script-driven construction, `wet.find` proxies,
handlers, error isolation). Conditions: Windows 11 / gcc 16.1.0 (`make test CC=gcc`),
2026-11-29, 0 failures.

The remaining declared gap is narrower than "no test target": there is still no
**fixture host** that loads a standalone `.wet` file and asserts pixels end to end.
The current suites build their trees in C or in inline Lua, so a regression that
renders the wrong thing in the right place is invisible to them.

See `docs/net-parity.md` for what ".NET replacement" can and cannot mean here.

## Docs

Parent: `docs/compendium/04-roadmap/win11-desktop-standard.md` is the contract for
which surface is `.WET` and which is C.
