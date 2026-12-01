# .WET Framework — Makefile
#
# The framework is plain C11 with one optional dependency: Wua (slerm-Lua),
# linked in as a submodule under externals/wua.  Everything else is in-tree.
#
#   make            build the test binaries
#   make test       build and run both suites
#   make check      alias for test
#
# A WuBuOS build does not use this file: it compiles the framework straight
# into the kernel and links the real vbe.c instead of hosted/vbe_shim.c.

CC      ?= cc
CFLAGS  ?= -O0 -g -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra
LDLIBS  ?= -lm

# MinGW's gcc appends .exe to -o build/test_wet; ELF gcc does not. Name the
# targets the way the compiler will, or make can never find what it built and
# the run step fails with CreateProcess.
ifeq ($(OS),Windows_NT)
EXE := .exe
else
EXE :=
endif

WUA     := externals/wua/src
WUA_SRCS := $(WUA)/wb_lv_arena.c $(WUA)/wb_lv_coro.c $(WUA)/wb_lv_eval.c \
            $(WUA)/wb_lv_host.c $(WUA)/wb_lv_lex.c $(WUA)/wb_lv_parse.c \
            $(WUA)/wb_lv_value.c $(WUA)/wb_lv_stdlib.c $(WUA)/wb_lv_string.c

FRAMEWORK := wet_widget.c wet_layout.c wet_render.c wet_controls.c \
             wet_app.c wet_input.c wet_backend_vbe.c

TESTS := build/test_wet$(EXE) build/test_wet_lua$(EXE) build/test_wet_fb$(EXE) \
         build/test_wet_netmeta$(EXE) build/test_wet_cil$(EXE) build/test_wet_sig$(EXE) build/test_wet_cil_stack$(EXE) build/test_wet_ilvm$(EXE)

.PHONY: all test check clean
all: $(TESTS)

build:
	mkdir -p build

# Framework only -- no interpreter, no VBE.
build/test_wet$(EXE): wet_selftest.c $(FRAMEWORK) hosted/vbe_shim.c | build
	$(CC) $(CFLAGS) -I. -Ihosted $^ $(LDLIBS) -o $@

# Framework + Lua binding, against Wua.
build/test_wet_lua$(EXE): wet_lua_test.c wet_lua.c $(FRAMEWORK) \
                          hosted/vbe_shim.c $(WUA_SRCS) | build
	$(CC) $(CFLAGS) -I. -Ihosted -I$(WUA) $^ $(LDLIBS) -o $@

# Headless rendering gate: an in-memory framebuffer instead of the discarding
# shim, so pixels and hit-testing can be asserted (README's open item).
build/test_wet_fb$(EXE): hosted/wet_fb_test.c $(FRAMEWORK) hosted/vbe_fb.c | build
	$(CC) $(CFLAGS) -I. -Ihosted $^ $(LDLIBS) -o $@

# ECMA-335 metadata reader: the CLI/BCL half of ".NET parity" (docs/net-parity.md).
# No interpreter, no VBE -- it reads a real assembly and asserts what the metadata says.
build/test_wet_netmeta$(EXE): hosted/wet_netmeta_test.c wet_netmeta.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# CIL decoder: every method body in a real assembly, decoded and audited.
build/test_wet_cil$(EXE): hosted/wet_cil_test.c wet_cil.c wet_netmeta.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# Signature blobs: every MethodDefSig and LocalVarSig in a real assembly.
build/test_wet_sig$(EXE): hosted/wet_sig_test.c wet_sig.c wet_netmeta.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# Abstract stack verification over every body in a real assembly.
build/test_wet_cil_stack$(EXE): hosted/wet_cil_stack_test.c wet_cil.c wet_sig.c wet_netmeta.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# The IL interpreter: real methods executed, results compared with the CLR.
build/test_wet_ilvm$(EXE): hosted/wet_ilvm_test.c wet_ilvm.c wet_cil.c wet_sig.c wet_netmeta.c | build
	$(CC) $(CFLAGS) -I. $^ $(LDLIBS) -o $@

# Not a gate: the honest coverage measurement. Reports how many method bodies in a real
# assembly the interpreter can run, and which opcodes block the rest.
dotnet-coverage: | build
	$(CC) $(CFLAGS) -I. tools/dotnet_coverage.c wet_ilvm.c wet_cil.c wet_sig.c wet_netmeta.c \
	      $(LDLIBS) -o build/dotnet_coverage$(EXE)
	./build/dotnet_coverage$(EXE)

test check: $(TESTS)
	./build/test_wet$(EXE)
	./build/test_wet_lua$(EXE)
	./build/test_wet_fb$(EXE)
	./build/test_wet_netmeta$(EXE)
	./build/test_wet_cil$(EXE)
	./build/test_wet_sig$(EXE)
	./build/test_wet_cil_stack$(EXE)
	./build/test_wet_ilvm$(EXE)

clean:
	rm -rf build
