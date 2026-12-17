/* runmain.c -- run an assembly's entry point under the interpreter.
 *
 * The strongest parity test this repo has: a real program is compiled by csc, then run twice
 * -- once by the CLR, once here -- and the two stdouts compared byte for byte (make
 * program-check). Nothing about the expected output is written down by hand, which is what
 * makes it a measurement rather than an assertion.
 *
 * Usage: runmain <assembly.exe> [Program] [Main]
 */
extern volatile unsigned long wet_g_ndisp, wet_g_nenter, wet_g_nins, wet_g_nobj;
extern volatile unsigned long wet_g_prof[16];
extern volatile unsigned long wet_g_mbrhit, wet_g_mbrfull;
extern volatile unsigned long long wet_g_nbytes;
#include "wet_ilvm_internal.h"
#include "wet_netmeta.h"
#include "wet_sig.h"

#include <stdio.h>
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n <= 0) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *b = (uint8_t *)malloc((size_t)n);
    if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f);
    *len = (size_t)n;
    return b;
}
/* The framework directory the VM may fetch one more assembly from, when a TypeRef's
 * ResolutionScope names an assembly the program never referenced (System.dll, for an attribute the
 * C# binder reads). Same directory as mscorlib: that is where the CLR finds it too. */
static char g_asmdir[512];
static uint8_t *asm_fetch_default(void *ud, const char *name, size_t *len) {
    (void)ud;
    if (!g_asmdir[0] || !name || !name[0] || strchr(name, '/') || strchr(name, '\\')) return NULL;
    char path[2048];
    snprintf(path, sizeof path, "%.480s/%.200s.dll", g_asmdir, name);
    return slurp(path, len);
}


/* A watchdog, because an interpreter defect can spin WITHOUT executing an instruction, and the
 * instruction budget only counts instructions. Measured: mscorlib's FormatHelper, reached through
 * String.Format, re-entered the resolver forever with the budget untouched. The watchdog reports
 * that as a timeout with a name instead of leaving a caller to wonder whether the program was
 * merely slow. */
static DWORD WINAPI watchdog(LPVOID arg) {
    DWORD ms = (DWORD)(uintptr_t)arg;
    Sleep(ms);
    /* The counters are a diagnostic, and stderr is part of what the gate compares: printing them
     * unconditionally turned eight timeouts into DIFFERs whose "interpreter" side was this line.
     * WET_STAT=1 asks for them. */
    {
        const char *st = getenv("WET_STAT");
        if (st && st[0] == '1') {
            fprintf(stderr, "WETSTAT disp=%lu insns=%lu obj=%lu bytes=%llu\n",
                    wet_g_ndisp, wet_g_nins, wet_g_nobj, wet_g_nbytes);
            fprintf(stderr, "WETMBR hit=%lu full=%lu\n", wet_g_mbrhit, wet_g_mbrfull);
            fprintf(stderr, "WETPROF methods_of=%lu row_of_name=%lu row_by_fullname=%lu grec_find=%lu "
                    "find_by_name=%lu own_method=%lu on_row=%lu expl_iface=%lu expl_any=%lu dispatch=%lu\n",
                    wet_g_prof[0], wet_g_prof[1], wet_g_prof[2], wet_g_prof[3], wet_g_prof[4],
                    wet_g_prof[5], wet_g_prof[6], wet_g_prof[7], wet_g_prof[8], wet_g_prof[9]);
            fprintf(stderr, "WETPROF2 field_slot=%lu field_named=%lu struct_off=%lu run_body=%lu "
                    "mchit=%lu mcmiss=%lu\n", wet_g_prof[12], wet_g_prof[13], wet_g_prof[14],
                    wet_g_prof[15], wet_g_prof[10], wet_g_prof[11]);
        }
    }
    fprintf(stderr, "TIMEOUT: still running after %lu ms without finishing; the interpreter is "
                    "spinning (this is not the program taking a long time)\n", (unsigned long)ms);
    fflush(stderr);
    ExitProcess(3);
    return 0;
}

/* One assembly, one VM. `rbuf` is passed in rather than loaded here because the batch mode below
 * runs every program against ONE mscorlib buffer: wet_netmeta's parse cache is keyed by the
 * buffer, so the first program pays the ~1 s mscorlib parse and the rest do not. */
/* Find a method by (type short name, method name) that can be an entry point: no parameters, or a
 * single `string[]`. Returns the MethodDef row, 0 when there is none. */
static uint32_t find_entry(const uint8_t *abuf, size_t alen, const wet_netmeta_type *ts, int nt,
                           const char *want_type, const char *want_name, int *entry_args) {
    for (int i = 0; i < nt; i++) {
        if (strcmp(ts[i].name, want_type)) continue;
        wet_netmeta_method ms[1024];
        int nm = wet_netmeta_methods(abuf, alen, &ts[i], ms, 1024);
        for (int k = 0; k < nm; k++) {
            if (strcmp(ms[k].name, want_name)) continue;
            const uint8_t *blob = NULL;
            size_t blen = 0;
            wet_sig_method sm;
            memset(&sm, 0, sizeof sm);
            if (!wet_netmeta_blob(abuf, alen, ms[k].sig_idx, &blob, &blen)) continue;
            if (!wet_sig_parse_method(blob, blen, &sm)) continue;
            if (sm.nparams > 1) continue;
            if (sm.nparams == 1 && strcmp(sm.params[0], "string[]") &&
                strcmp(sm.params[0], "System.String[]"))
                continue;
            if (entry_args) *entry_args = (sm.nparams == 1);
            return ms[k].row;
        }
    }
    return 0;
}

static int run_one(const char *asm_path, const char *ref_path, const char *want_type,
                   const char *want_name, uint8_t *rbuf, size_t rlen) {
    /* --batch runs program after program in ONE process, and the interpreter's metadata caches are
     * keyed by (buffer, length). The next program's buffer can land at the same address with the
     * same length -- these test assemblies are all a few kilobytes -- so a table cached for the
     * previous program answered questions about this one. The gate read it as `no Program.Main() in
     * <enumunderlying.exe>` while the very same file ran perfectly on its own. The generation is
     * bumped HERE, before any lookup, because run_one asks the metadata for the entry point before
     * the VM (which is what normally bumps it) exists. */
    wet_netmeta_reset_caches();
    size_t alen = 0;
    uint8_t *abuf = slurp(asm_path, &alen);
    if (!abuf) { fprintf(stderr, "cannot read %s\n", asm_path); return 2; }

    wet_netmeta m;
    if (!wet_netmeta_parse(abuf, alen, &m)) {
        fprintf(stderr, "not managed: %s\n", m.why);
        free(abuf);
        return 2;
    }
    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
    if (!ts) { free(abuf); return 2; }
    int nt = wet_netmeta_types(abuf, alen, ts, cap);

    int entry_args = 0;
    uint32_t row = find_entry(abuf, alen, ts, nt, want_type, want_name, &entry_args);
    /* Not found by NAME. A program need not call its entry `Program.Main` -- Mono's compiler test
     * suite alone has forty different entry class names -- and the image STATES which method runs:
     * the CLI header's EntryPointToken. Read the owner of that row, then ask for it by name through
     * the same path, so a `Main(string[])` is judged by the same rule. */
    if (!row) {
        char efull[2 * WET_NET_NAME_MAX + 2] = "";
        char emeth[WET_NET_NAME_MAX] = "";
        uint32_t erow = 0;
        int erc = wet_netmeta_entry_point(abuf, alen, efull, sizeof efull, emeth, sizeof emeth, &erow);
        if (erc == 1 && erow && emeth[0]) {
            for (int i = 0; i < nt && !row; i++) {
                if (erow < ts[i].methods_first || erow > ts[i].methods_last) continue;
                row = find_entry(abuf, alen, &ts[i], 1, ts[i].name, emeth, &entry_args);
            }
        }
    }
    if (!row) {
        fprintf(stderr, "no %s.%s() in %s\n", want_type, want_name, asm_path);
        free(abuf);
        return 2;
    }

    wet_ilvm vm;
    memset(&vm, 0, sizeof vm);
    vm.buf = abuf;
    vm.len = alen;
    if (rbuf) wet_ilvm_add_image(&vm, rbuf, rlen);
    /* The CLR hands the program an absolute path (Assembly.Location); a relative argv path
     * made Path.GetFullPath(Location) throw "Absolute path information is required"
     * (test-868). Absolutize once, here, for every caller. */
    {   static char fullp[1024];
        if (_fullpath(fullp, asm_path, sizeof fullp)) asm_path = fullp;
    }
    wet_ilvm_set_asm_path(&vm, asm_path);
    /* Every assembly the program's AssemblyRef table NAMES, opened from the same directory as
     * mscorlib. Without this the only framework image is mscorlib, so `Queue<T>` and `Stack<T>`
     * -- which live in System.dll in .NET Framework -- were "a type outside this assembly" even
     * though the program says exactly where it is. Bounded by the image slots the VM has; a
     * reference that is not next to mscorlib is skipped, which leaves the refusal it had before. */
    uint8_t *extra[8];
    size_t extralen[8];
    int nextra = 0;
    if (rbuf && !getenv("WET_NO_ASMREF_LOAD")) {
        char refs[8][WET_NET_NAME_MAX];
        int nr = wet_netmeta_asmrefs(abuf, alen, refs, 8);
        if (getenv("WET_TRACE")) {
            fprintf(stderr, "[images] %d assembly reference(s):", nr);
            for (int i = 0; i < nr; i++) fprintf(stderr, " '%s'", refs[i]);
            fprintf(stderr, "\n");
        }
        char dir[512];
        snprintf(dir, sizeof dir, "%s", ref_path);
        char *sl = strrchr(dir, '/');
        if (sl) *sl = 0;
        snprintf(g_asmdir, sizeof g_asmdir, "%s", dir);
        for (int i = 0; i < nr; i++) {
            char path[2048];
            size_t rl2 = 0;
            if (!strcmp(refs[i], "mscorlib")) continue;   /* already image 1 */
            snprintf(path, sizeof path, "%.480s/%.200s.dll", dir, refs[i]);
            uint8_t *b2 = slurp(path, &rl2);
            if (!b2) continue;
            if (wet_ilvm_add_image(&vm, b2, rl2)) {
                if (nextra < 8) { extra[nextra] = b2; extralen[nextra++] = rl2; }
                if (getenv("WET_TRACE"))
                    fprintf(stderr, "[images] loaded %s (%zu bytes)\n", refs[i], rl2);
            } else {
                free(b2);
            }
        }
    }
    /* A program, not a probe: the guard is generous. WET_BUDGET lowers it, which is how a hang
     * gets a location instead of a timeout. */
    /* Refusals that used to read "X is not defined in any loaded image" when X lives in an
     * assembly the program never referenced are answered by fetching it, exactly as the CLR does. */
    wet_ilvm_set_asm_loader(&vm, asm_fetch_default, NULL);
    vm.entry_args = entry_args;
    vm.budget = 400000000;
    if (getenv("WET_BUDGET")) vm.budget = atoi(getenv("WET_BUDGET"));
    wet_ilv rv;
    memset(&rv, 0, sizeof rv);
    int rr = wet_ilvm_call(&vm, row, NULL, 0, &rv);
    int rc = 0;
    if (rr && vm.exc_escaped) {
        /* An unhandled exception left Main. The CLR prints it and exits non-zero; calling that
         * success would let a program that produced no output look like a program that agreed. */
        /* The CLR host report: a blank line, "Unhandled Exception: " and Exception.ToString()
         * (measured byte-for-byte on test-async-11's AggregateException). WET_TRACE keeps the
         * row-level witness on stderr as well. */
        {
            static char etxt[16384];
            if (wet_ilvm_exc_text(&vm, etxt, sizeof etxt))
                fprintf(stderr, "\nUnhandled Exception: %s\n", etxt);
            else
                fprintf(stderr, "\nUnhandled Exception: %s\n", vm.exc_name[0] ? vm.exc_name : "(unnamed)");
        }
        if (getenv("WET_TRACE")) {
        fprintf(stderr, "UNHANDLED: %s\n", vm.exc_name[0] ? vm.exc_name : "(unnamed)");
        fprintf(stderr, "  raised in row=%u il_%04X\n", (unsigned)vm.exc_row, (unsigned)vm.exc_pc);
        if (vm.exc_msg[0]) fprintf(stderr, "  message: %s\n", vm.exc_msg);
        {
            /* Always: an unhandled exception with no message leaves these frames as the only
             * witness, and requiring WET_TRACE meant the reader saw nothing to act on. */
            /* The DEPTH stack, not the ring: the ring is a log of entries and reading it as a stack
             * produced a sequence with Object::.ctor in the middle of an ETW registration. */
            int d = vm.exc_depth > 0 ? vm.exc_depth : (int)vm.depth;
            const uint32_t *rows = vm.exc_depth > 0 ? vm.exc_stkrow : vm.stkrow;
            const int16_t *imgs = vm.exc_depth > 0 ? vm.exc_stkimg : vm.stkimg;
            if (d > 0 && d < (int)(sizeof vm.stkrow / sizeof vm.stkrow[0])) {
                fprintf(stderr, "  stack:");
                for (int i = 0; i < d; i++)
                    fprintf(stderr, " %u(img%d)", (unsigned)rows[i], (int)imgs[i]);
                fprintf(stderr, "\n");
            } else {
                fprintf(stderr, "  frames: (depth %d)", d);
                fprintf(stderr, "\n");
            }
        }
        }
        rc = 1;
    } else if (!rr) {
        fprintf(stderr, "REFUSED: %s\n", vm.error ? vm.error : "(no reason)");
        rc = 1;
    } else if (rv.kind == ILV_I4 && rv.i != 0) {
        /* Main returned a non-zero code: a program that asserts by returning 1, 2, 3... prints
         * NOTHING, so "empty output" and "the third check failed" look identical to the gate.
         * Report the code on stderr (the diff is stdout, so this does not pollute it) and exit
         * with it: the number is the line the program stopped believing. */
        fprintf(stderr, "[main returned %lld]\n", (long long)rv.i);
        rc = (int)rv.i;
    }
    wet_ilvm_free(&vm);
    /* The parse cache is keyed by address and the caller is about to free these buffers (and the
     * next program will very likely be loaded where this one was): forget them, or the cache hands
     * back the PREVIOUS program's tables. */
    wet_netmeta_cache_forget(abuf);
    free(abuf);
    for (int i = 0; i < nextra; i++) {
        wet_netmeta_cache_forget(extra[i]);
        free(extra[i]);
    }
    (void)extralen;
    return rc;
}

/* A crash report that names where it happened, in offsets from the module base, so `addr2line`
 * can turn it into a function and a line. Set WET_CRASH_TRACE=1 to arm it. */
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep) {
    uintptr_t base = (uintptr_t)GetModuleHandle(NULL);
    uintptr_t rip = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    fprintf(stderr, "[crash] code=0x%08X rip=0x%llx\n", (unsigned)ep->ExceptionRecord->ExceptionCode,
            (unsigned long long)(rip - base));
    void *frames[40];
    USHORT n = RtlCaptureStackBackTrace(0, 40, frames, NULL);
    for (USHORT i = 0; i < n; i++)
        fprintf(stderr, "[crash] #%u 0x%llx\n", (unsigned)i,
                (unsigned long long)((uintptr_t)frames[i] - base));
    fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

int main(int argc, char **argv) {
    /* stderr carries CLR-shaped text with CRLF joins; text mode would double the CR. */
    _setmode(_fileno(stderr), _O_BINARY);
    if (getenv("WET_CRASH_TRACE")) SetUnhandledExceptionFilter(crash_filter);
    /* Batch mode: `runmain --batch <list>`, one line per assembly, with a `=== <path>` marker
     * before each. The gate uses it to run the whole corpus in ONE process: the mscorlib parse
     * is the interpreter's startup cost, and paying it fifteen times was the difference between
     * a 9 s gate and a 1 s one. Each program still gets its own VM. */
    if (argc > 2 && !strcmp(argv[1], "--batch")) {
        const char *ref_path = argc > 3 ? argv[3]
                                        : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
        size_t rlen = 0;
        uint8_t *rbuf = slurp(ref_path, &rlen);
        DWORD wd_ms = 30000; { const char *we9 = getenv("WET_WATCHDOG_MS"); if (we9 && *we9) { int v9 = atoi(we9); if (v9 > 0) wd_ms = (DWORD)v9; } } /* WET_WATCHDOG_MS: measure how long a fixture really needs */
        if (getenv("WET_TIMEOUT_MS")) wd_ms = (DWORD)atoi(getenv("WET_TIMEOUT_MS"));
        if (wd_ms) CreateThread(NULL, 0, watchdog, (LPVOID)(uintptr_t)wd_ms, 0, NULL);
        FILE *lf = fopen(argv[2], "r");
        if (!lf) { fprintf(stderr, "cannot read %s\n", argv[2]); return 2; }
        char line[2048];
        int worst = 0;
        while (fgets(line, sizeof line, lf)) {
            char *nl = strpbrk(line, "\r\n");
            if (nl) *nl = 0;
            if (!line[0]) continue;
            /* The marker must start on a line of its own: the gate splits sections on "\n=== ".
             * A program that ends with Console.Write (no newline) used to glue its output to the
             * NEXT program's marker -- "ok=== C:\\...\\gtest-292.exe" -- so the gate read that
             * program's section as the following program's, and nine programs "differed" by
             * printing the runner's own path. One newline before every marker fixes both. */
            printf("\n=== %s\n", line);
            fflush(stdout);
            int rc = run_one(line, ref_path, "Program", "Main", rbuf, rlen);
            fflush(stdout);
            fflush(stderr);
            if (rc > worst) worst = rc;
        }
        fclose(lf);
        free(rbuf);
        return worst;
    }

    const char *asm_path = (argc > 1) ? argv[1] : "build/app.exe";
    const char *want_type = (argc > 2) ? argv[2] : "Program";
    const char *want_name = (argc > 3) ? argv[3] : "Main";
    const char *ref_path = (argc > 4) ? argv[4]
                                      : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
    DWORD wd_ms = 30000; { const char *we9 = getenv("WET_WATCHDOG_MS"); if (we9 && *we9) { int v9 = atoi(we9); if (v9 > 0) wd_ms = (DWORD)v9; } } /* WET_WATCHDOG_MS: measure how long a fixture really needs */
    if (getenv("WET_TIMEOUT_MS")) wd_ms = (DWORD)atoi(getenv("WET_TIMEOUT_MS"));
    if (wd_ms) CreateThread(NULL, 0, watchdog, (LPVOID)(uintptr_t)wd_ms, 0, NULL);
    size_t rlen = 0;
    uint8_t *rbuf = slurp(ref_path, &rlen);
    int rc = run_one(asm_path, ref_path, want_type, want_name, rbuf, rlen);
    free(rbuf);
    return rc;
}
