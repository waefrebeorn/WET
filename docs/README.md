# WET -- the applet runtime

Shell surfaces are `.WET` applets, not hand-drawn C. This repo is the runtime that
parses and runs them.

## Build

`make` -- consumed by WuBuOS as a submodule; the parent also compiles these sources
directly in `mk/tests.mk`.

## Verify

`make test` is the 0-dependency applet gate (plain C11 + the vendored Wua in
`externals/wua`; no csc/CLR/network needed). It builds and runs four suites:
`test_wet` (76 checks: geometry, layout, input routing, and every draw
primitive asserted against a recording backend), `test_wet_wua` (88 checks:
script-driven construction, constructor and proxy properties, runtime
handler attach, `wet.find` proxies, error isolation, compat aliases),
`test_wet_fb` (22 checks: real pixels through the in-memory framebuffer
`hosted/vbe_fb.c`), and `test_wet_fixture` (13 checks: the fixture host —
a standalone `.wet` file loaded from disk, run through the binding, rendered
to the framebuffer, clicked, with pixels asserted end to end).

`make check` additionally runs the ILVM/.NET-parity suites against the
objmodel fixture; that path needs the .NET Framework csc/ilasm on Windows.

The fixture-host gap that used to be declared here is closed:
`hosted/wet_fixture_test.c` + `hosted/fixtures/hello.wet`. A regression that
renders the wrong thing in the right place is now visible to the gate. The
remaining known gaps are the ILVM/.NET-parity classes in
`docs/wet-modules.md` (the mg36 corpus), which need CLR-oracle fixture work,
not applet-runtime work.

See `docs/net-parity.md` for what ".NET replacement" can and cannot mean here.

## Docs

Parent: `docs/compendium/04-roadmap/win11-desktop-standard.md` is the contract for
which surface is `.WET` and which is C.
