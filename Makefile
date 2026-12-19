# .WET Framework — Makefile
#
# The framework is plain C11 with one vendored dependency: Wua (slerm-Lua),
# a submodule under externals/wua.  No PUC Lua, no other external deps --
# `make test` is the 0-dependency applet gate (framework + Wua binding +
# framebuffer).  The ILVM/.NET-parity gates (fixture, programs, mono) are
# separate targets and need the .NET Framework csc on Windows only.
#
#   make            build the test binaries
#   make test       build and run both suites
#   make check      alias for test
#
# A WuBuOS build does not use this file: it compiles the framework straight
# into the kernel and links the real vbe.c instead of hosted/vbe_shim.c.

# `?=` cannot fix a make default: make already has CC=cc, and Windows has no cc.exe.
ifeq ($(OS),Windows_NT)
CC := gcc
else
CC ?= gcc
endif
# -O2, not -O0: the default build is what every measurement in docs/ was taken against, and
# -O0 made the interpreter several times slower than the code being measured. Override for a
# debug build: `make CFLAGS="-O0 -g -std=c11 -Wall -Wextra"`.
CFLAGS  ?= -O2 -g -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra
LDLIBS  ?= -lm -lversion

# The interpreter runs a callee's frame on the C stack, and one frame is ~3 KB (64 evaluation slots,
# 32 locals, 32 arguments, 16 handlers). The binder's resource-string path needs well over the 24
# calls that fit in the 1 MB stack Windows gives a process by default, so the limit was never about
# recursion depth -- it was about stack size. Ask the linker for 16 MB and let CALLMAX be the real
# guard. Measured: with 1 MB the guard trips at depth 24; with 16 MB the same run continues.
# MinGW's dispatch walks keep a 256-method stack array per callvirt (~50 KB), so a binder
# recursion that reaches CALLMAX=512 needs well over the 16 MB that sufficed when frames were
# ~3 KB: measured segfault at depth ~350 on the dtest-050 binder path (gdb backtrace, 1046
# C frames) before the guard could refuse. 64 MB makes CALLMAX the bound that actually trips.
ifeq ($(OS),Windows_NT)
LDLIBS  += -Wl,--stack,67108864
endif

# MinGW's gcc appends .exe to -o build/test_wet; ELF gcc does not. Name the
# targets the way the compiler will, or make can never find what it built and
# the run step fails with CreateProcess.
ifeq ($(OS),Windows_NT)
EXE := .exe
else
EXE :=
endif

WUA     := externals/wua/src
# Wildcard, not a hand list: a new wb_lv_*.c in the submodule must not drift
# out of a Makefile copy in each repo.  (.d dep files are not .c.)
# Current Wua also charges its arena to the WuBuHIVE budget
# (thirdparty/wubuhive, vendored inside the submodule): wb_budget.c joins
# the source list and its include/ dir the search path.  Still in-tree WuBu
# code only -- no external dependency.
HIVE := externals/wua/thirdparty/wubuhive
WUA_SRCS := $(wildcard $(WUA)/wb_lv_*.c) $(HIVE)/src/wb_budget.c
CFLAGS += -I$(HIVE)/include

FRAMEWORK := wet_widget.c wet_theme.c wet_textmetrics.c wet_layout.c wet_layout_stack.c wet_layout_dock.c \
             wet_layout_canvas.c wet_layout_grid.c wet_layout_common.c \
             wet_render.c wet_controls.c \
             wet_controls_label.c wet_controls_button.c wet_controls_textbox.c \
             wet_controls_checkbox.c wet_controls_listbox.c wet_controls_listview.c \
             wet_controls_progress.c wet_controls_slider.c wet_controls_separator.c \
             wet_controls_groupbox.c wet_controls_image.c \
             wet_serialize.c wet_app.c wet_input.c wet_backend_vbe.c

TESTS := build/test_wet$(EXE) build/test_wet_wua$(EXE) build/test_wet_fb$(EXE) \
         build/test_wet_netmeta$(EXE) build/test_wet_cil$(EXE) build/test_wet_sig$(EXE) build/test_wet_cil_stack$(EXE) build/test_wet_ilvm$(EXE)

# The applet suites: the 0-dependency gate.  No csc, no CLR, no network --
# plain C11 + the vendored Wua sources.
APPLET_TESTS := build/test_wet$(EXE) build/test_wet_wua$(EXE) build/test_wet_fb$(EXE) \
                build/test_wet_fixture$(EXE)

# The object-model fixture: compiled with the .NET Framework's own C# compiler so the
# interpreter and the CLR execute the SAME IL (docs/net-parity.md).
CSC ?= C:/Windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe
ILASM ?= C:/Windows/Microsoft.NET/Framework64/v4.0.30319/ilasm.exe
MSLIB ?= C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll

.PHONY: all test check clean fixture
all: $(TESTS) fixture

build:
	mkdir -p build

# Framework only -- no interpreter, no VBE.
build/test_wet$(EXE): wet_selftest.c $(FRAMEWORK) hosted/vbe_shim.c | build
	$(CC) $(CFLAGS) -I. -Ihosted $^ $(LDLIBS) -o $@

# Framework + Wua binding, against Wua.
build/test_wet_wua$(EXE): wet_wua_test.c wet_wua.c $(FRAMEWORK) \
                          hosted/vbe_shim.c $(WUA_SRCS) | build
	$(CC) $(CFLAGS) -I. -Ihosted -I$(WUA) $^ $(LDLIBS) -o $@

# Compat name: hosts that still build test_wet_lua by name get the same gate.
build/test_wet_lua$(EXE): build/test_wet_wua$(EXE)
	cp $< $@

# Headless rendering gate: an in-memory framebuffer instead of the discarding
# shim, so pixels and hit-testing can be asserted (README's open item).
build/test_wet_fb$(EXE): hosted/wet_fb_test.c $(FRAMEWORK) hosted/vbe_fb.c | build
	$(CC) $(CFLAGS) -I. -Ihosted $^ $(LDLIBS) -o $@

# Fixture host: a standalone .wet FILE from disk, through the Wua binding,
# onto the framebuffer -- pixels asserted end to end (docs/README's gap).
build/test_wet_fixture$(EXE): hosted/wet_fixture_test.c wet_wua.c $(FRAMEWORK) \
                              hosted/vbe_fb.c $(WUA_SRCS) | build
	$(CC) $(CFLAGS) -I. -Ihosted -I$(WUA) $^ $(LDLIBS) -o $@

# ECMA-335 metadata reader: the CLI/BCL half of ".NET parity" (docs/net-parity.md).
# No interpreter, no VBE -- it reads a real assembly and asserts what the metadata says.
build/test_wet_netmeta$(EXE): hosted/wet_netmeta_test.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c wet_sig.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# CIL decoder: every method body in a real assembly, decoded and audited.
build/test_wet_cil$(EXE): hosted/wet_cil_test.c wet_cil.c wet_cil_verify.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c wet_sig.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# Signature blobs: every MethodDefSig and LocalVarSig in a real assembly.
build/test_wet_sig$(EXE): hosted/wet_sig_test.c wet_sig.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# Abstract stack verification over every body in a real assembly.
build/test_wet_cil_stack$(EXE): hosted/wet_cil_stack_test.c wet_cil.c wet_cil_verify.c wet_sig.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# WuBuHIVE (vendored): wet_ilvm's object arena is a wb_tagheap over wb_hive blocks.
HIVE_SRC := externals/wubuhive/wb_hive.c externals/wubuhive/wb_tagheap.c externals/wubuhive/wb_tls.c

# The IL interpreter: real methods executed, results compared with the CLR.
build/test_wet_ilvm$(EXE): hosted/wet_ilvm_test.c wet_ilvm.c wet_ilvm_image.c wet_ilvm_loader.c wet_ilvm_core.c wet_ilvm_intr.c wet_cil.c wet_cil_verify.c wet_sig.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c wet_clilayout.c $(HIVE_SRC) | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -static -o $@

# A fixture assembly the interpreter and the CLR both run. csc is resolved from the
# running cwd's angle, so the build happens in the fixture directory: passing it a
# "hosted/fixtures/x.cs" path from the repo root made it look for "x.cs" in the root.
# Not a gate on its own -- test_wet_ilvm asserts its values -- but `make fixture` builds it.
fixture: build/objmodel.dll build/throwfix.dll
build/objmodel.dll: hosted/fixtures/objmodel.cs | build
	@if [ ! -f "$(CSC)" ]; then \
	  echo "note: $(CSC) not found -- the object-model fixture cannot be built;"; \
	  echo "      test_wet_ilvm will report it as a missing gate (docs/net-parity.md)."; \
	  exit 1; \
	fi
	cd hosted/fixtures && "$(CSC)" -nologo -t:library -optimize+ -out:../../build/objmodel.dll objmodel.cs

# The throw half: C# cannot emit `throw` of a non-Exception, so this one is IL, assembled by
# ilasm. The CLR refuses to run it, so the gate checks it against ECMA-335, not the CLR.
build/throwfix.dll: hosted/fixtures/throw.il | build
	@if [ ! -f "$(ILASM)" ]; then echo "note: $(ILASM) not found"; exit 1; fi
	cd hosted/fixtures && "$(ILASM)" /nologo /dll /output=../../build/throwfix.dll throw.il

# Type layout: sizes against the CLR's own answer for every value type in an assembly it can
# answer for. `layoutdump` prints ours; the PowerShell script prints the CLR's; the compare
# exits with the number of mismatches.
build/test_wet_clilayout$(EXE): hosted/wet_clilayout_test.c wet_clilayout.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c wet_sig.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

build/layoutdump$(EXE): tools/layoutdump.c wet_clilayout.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c wet_sig.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# Not a gate, a lens: print one method's CIL with this repo's own decoder. A disagreement is
# much cheaper to fix when it can name its instructions -- `ildump asm.dll WideProbes LongProbe`
# is what showed that 3000000000L arrives as ldc.i4 -1294967296 + conv.u8.
ildump: build/ildump$(EXE)
build/ildump$(EXE): tools/ildump.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c wet_cil.c wet_cil_verify.c wet_sig.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# The differential gate: every probe, the CLR's answer against the interpreter's. The expected
# values are produced by the CLR at run time -- they are not written down anywhere.
probe-run: build/probe_run$(EXE) | build
build/probe_run$(EXE): tools/probe_run.c wet_ilvm.c wet_ilvm_image.c wet_ilvm_loader.c wet_ilvm_core.c wet_ilvm_intr.c wet_cil.c wet_cil_verify.c wet_sig.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c wet_clilayout.c $(HIVE_SRC) | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -static -o $@

# tools/gate.c is the gate itself, in C: it asks the CLR for every expected value at run time and
# never writes one down. The python scripts remain only as the older drivers of the same two
# binaries, so a verdict can be cross-checked; they are no longer what `make` runs.
gate: build/gate$(EXE)
build/gate$(EXE): tools/gate.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

probe-matrix: probe-run fixture build/gate$(EXE)
	./build/gate$(EXE) probes build/objmodel.dll

# The strongest gate in the repo: compile a PROGRAM with csc, run it twice -- once by the CLR,
# once by the interpreter -- and diff stdout. The expected output is the CLR's own, never
# written down here. CSC runs with cwd = hosted/fixtures because it resolves the source there
# and MSYS paths break native tools.
CSC     ?= C:/Windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe
runmain: build/runmain$(EXE)
build/runmain$(EXE): tools/runmain.c wet_ilvm.c wet_ilvm_image.c wet_ilvm_loader.c wet_ilvm_core.c wet_ilvm_intr.c wet_cil.c wet_cil_verify.c wet_sig.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c wet_clilayout.c $(HIVE_SRC) | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -static -o $@

program-check: build/runmain$(EXE) | build
	cd hosted/fixtures && "$(CSC)" /nologo /target:exe /out:../../build/app.exe app.cs
	./build/app.exe > build/app_clr.out
	./build/runmain$(EXE) build/app.exe > build/app_wet.out
		diff -u build/app_clr.out build/app_wet.out && \
		  echo "program-check: stdout identical, $$(wc -l < build/app_clr.out) lines"

# Every .cs under hosted/progs: compiled by csc, run by the CLR and by this interpreter, stdouts
# compared line for line. The single program above is a smoke test; this is the corpus, and it
# found three defects in its first three runs (an escaping raise re-running its own call, an
# empty string with length one, and a Split/Replace/Join surface that did not exist).
programs: build/runmain$(EXE) build/gate$(EXE) | build
	./build/gate$(EXE) programs

# The same gate, sharded: WET_GATE_SHARD=i/n runs a strided slice per process (scratch files
# are tagged per shard; the compile and reference caches are per-program, so slices never
# collide). The serial sweep's wall time is mostly interpreter startups and the CLR oracle;
# 8 shards turn ~25 min into ~4 on an 8-core box. SHARDS overridable: `make gatefast SHARDS=4`.
SHARDS ?= 8
PYTHON ?= C:/Users/eman5/AppData/Local/Programs/Python/Python311/python.exe
gatefast: build/runmain$(EXE) build/gate$(EXE) | build
	@for i in $$(seq 0 $(SHARDS)); do \
	  [ $$i -lt $(SHARDS) ] || break; \
	  WET_GATE_SHARD=$$i/$(SHARDS) ./build/gate$(EXE) programs > build/gate-s$$i.log 2>&1 & \
	done; wait
	"$(PYTHON)" tools/merge_gate.py | tee build/gatefast.log; \
	test $${PIPESTATUS[0]} -eq 0

# The EXTERNAL corpus: Mono's own compiler test suite (mcs/tests), filtered down to the programs
# the desktop CLR compiles, runs deterministically, and whose output is small and machine
# independent. Same differential gate, different directory: the oracle is still the CLR at run
# time, so nothing here is a stored expected value. See hosted/mono/README.md.
mono: build/runmain$(EXE) build/gate$(EXE) | build
	WET_CORPUS=hosted/mono ./build/gate$(EXE) programs

layout-check: build/layoutdump$(EXE) | build
	./build/layoutdump$(EXE) "$(MSLIB)" > build/our_sizes.tsv
	powershell -NoProfile -ExecutionPolicy Bypass -File tools/clr_marshal_sizes.ps1 \
	  -Assembly "$(MSLIB)" > build/clr_sizes.tsv
	python tools/compare_layout.py build/our_sizes.tsv build/clr_sizes.tsv

# Not a gate: the honest coverage measurement. Reports how many method bodies in a real
# assembly the interpreter can run, and which opcodes block the rest.
dotnet-coverage: | build
	$(CC) $(CFLAGS) -I. tools/dotnet_coverage.c wet_ilvm.c wet_ilvm_image.c wet_ilvm_loader.c wet_ilvm_core.c wet_ilvm_intr.c wet_cil.c wet_cil_verify.c wet_sig.c wet_netmeta_parse.c wet_netmeta.c wet_netmeta_heap.c wet_netmeta_cache.c wet_clilayout.c $(HIVE_SRC) \
	      $(LDLIBS) -static -o build/dotnet_coverage$(EXE)
	./build/dotnet_coverage$(EXE)

# On Windows the program gate is part of `check`: a real program, compiled by
# csc, run by the CLR and by the interpreter, stdout diffed. Elsewhere there
# is no csc, so it is skipped rather than silently passing.
ifeq ($(OS),Windows_NT)
CHECK_EXTRA := program-check
else
CHECK_EXTRA :=
endif

# `make test` -- the 0-dependency applet gate (framework, Wua binding,
# framebuffer).  This is the WuBuOS workflow gate: it needs only a C11
# compiler and the vendored Wua submodule.
test: $(APPLET_TESTS)
	./build/test_wet$(EXE)
	./build/test_wet_wua$(EXE)
	./build/test_wet_fb$(EXE)
	./build/test_wet_fixture$(EXE) hosted/fixtures/hello.wet

# `make check` -- everything: the ILVM/.NET-parity suites.  Needs the .NET
# Framework csc/ilasm on Windows (the fixture the CLR-oracle gates diff
# against); off Windows the fixture rule says so by name instead of failing
# the applet gate.
check: $(TESTS) build/test_wet_clilayout$(EXE) build/test_wet_fixture$(EXE) fixture $(CHECK_EXTRA)
	./build/test_wet$(EXE)
	./build/test_wet_wua$(EXE)
	./build/test_wet_fb$(EXE)
	./build/test_wet_fixture$(EXE) hosted/fixtures/hello.wet
	./build/test_wet_netmeta$(EXE)
	./build/test_wet_cil$(EXE)
	./build/test_wet_sig$(EXE)
	./build/test_wet_cil_stack$(EXE)
	./build/test_wet_ilvm$(EXE)
	./build/test_wet_clilayout$(EXE)
	$(MAKE) --no-print-directory programs

clean:
	rm -rf build
