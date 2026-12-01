/* runmain.c -- run an assembly's entry point under the interpreter.
 *
 * The strongest parity test this repo has: a real program is compiled by csc, then run twice
 * -- once by the CLR, once here -- and the two stdouts compared byte for byte (make
 * program-check). Nothing about the expected output is written down by hand, which is what
 * makes it a measurement rather than an assertion.
 *
 * Usage: runmain <assembly.exe> [Program] [Main]
 */
#include "wet_ilvm.h"
#include "wet_netmeta.h"
#include "wet_sig.h"

#include <stdio.h>
#include <windows.h>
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

/* A watchdog, because an interpreter defect can spin WITHOUT executing an instruction, and the
 * instruction budget only counts instructions. Measured: mscorlib's FormatHelper, reached through
 * String.Format, re-entered the resolver forever with the budget untouched. The watchdog reports
 * that as a timeout with a name instead of leaving a caller to wonder whether the program was
 * merely slow. */
static DWORD WINAPI watchdog(LPVOID arg) {
    DWORD ms = (DWORD)(uintptr_t)arg;
    Sleep(ms);
    fprintf(stderr, "TIMEOUT: still running after %lu ms without finishing; the interpreter is "
                    "spinning (this is not the program taking a long time)\n", (unsigned long)ms);
    fflush(stderr);
    ExitProcess(3);
    return 0;
}

int main(int argc, char **argv) {
    const char *asm_path = (argc > 1) ? argv[1] : "build/app.exe";
    const char *want_type = (argc > 2) ? argv[2] : "Program";
    const char *want_name = (argc > 3) ? argv[3] : "Main";
    /* mscorlib as a SECOND image: without it every `call` into the framework is an external
     * method with no body, which is the honest boundary for a one-image interpreter and a
     * useless one for a program that uses StringBuilder. */
    const char *ref_path = (argc > 4) ? argv[4]
                                      : "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";

    size_t alen = 0;
    uint8_t *abuf = slurp(asm_path, &alen);
    if (!abuf) { fprintf(stderr, "cannot read %s\n", asm_path); return 2; }

    wet_netmeta m;
    if (!wet_netmeta_parse(abuf, alen, &m)) {
        fprintf(stderr, "not managed: %s\n", m.why);
        return 2;
    }
    int cap = (int)m.nrows_typedef + 8;
    wet_netmeta_type *ts = (wet_netmeta_type *)calloc((size_t)cap, sizeof *ts);
    if (!ts) return 2;
    int nt = wet_netmeta_types(abuf, alen, ts, cap);

    uint32_t row = 0;
    for (int i = 0; i < nt && !row; i++) {
        if (strcmp(ts[i].name, want_type)) continue;
        wet_netmeta_method ms[256];
        int nm = wet_netmeta_methods(abuf, alen, &ts[i], ms, 256);
        for (int k = 0; k < nm; k++) {
            if (strcmp(ms[k].name, want_name)) continue;
            const uint8_t *blob = NULL;
            size_t blen = 0;
            wet_sig_method sm;
            memset(&sm, 0, sizeof sm);
            if (!wet_netmeta_blob(abuf, alen, ms[k].sig_idx, &blob, &blen)) continue;
            if (!wet_sig_parse_method(blob, blen, &sm)) continue;
            if (sm.nparams) continue;               /* an entry point takes none here */
            row = ms[k].row;
            break;
        }
    }
    free(ts);
    if (!row) {
        fprintf(stderr, "no %s.%s() in %s\n", want_type, want_name, asm_path);
        free(abuf);
        return 2;
    }

    size_t rlen = 0;
    uint8_t *rbuf = slurp(ref_path, &rlen);

    wet_ilvm vm;
    memset(&vm, 0, sizeof vm);
    vm.buf = abuf;
    vm.len = alen;
    if (rbuf) wet_ilvm_add_image(&vm, rbuf, rlen);
    /* Every assembly the program's AssemblyRef table NAMES, opened from the same directory as
     * mscorlib. Without this the only framework image is mscorlib, so `Queue<T>` and `Stack<T>`
     * -- which live in System.dll in .NET Framework -- were "a type outside this assembly" even
     * though the program says exactly where it is. Bounded by the image slots the VM has; a
     * reference that is not next to mscorlib is skipped, which leaves the refusal it had before. */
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
        for (int i = 0; i < nr; i++) {
            char path[2048];
            size_t rl2 = 0;
            if (!strcmp(refs[i], "mscorlib")) continue;   /* already image 1 */
            snprintf(path, sizeof path, "%.480s/%.200s.dll", dir, refs[i]);
            uint8_t *b2 = slurp(path, &rl2);
            if (!b2) continue;
            if (wet_ilvm_add_image(&vm, b2, rl2) && getenv("WET_TRACE"))
                fprintf(stderr, "[images] loaded %s (%zu bytes)\n", refs[i], rl2);
        }
    }
    /* A program, not a probe: the guard is generous. WET_BUDGET lowers it, which is how a hang
     * gets a location instead of a timeout. */
    vm.budget = 400000000;
    if (getenv("WET_BUDGET")) vm.budget = atoi(getenv("WET_BUDGET"));
    DWORD wd_ms = 30000;
    if (getenv("WET_TIMEOUT_MS")) wd_ms = (DWORD)atoi(getenv("WET_TIMEOUT_MS"));
    if (wd_ms) CreateThread(NULL, 0, watchdog, (LPVOID)(uintptr_t)wd_ms, 0, NULL);
    wet_ilv rv;
    memset(&rv, 0, sizeof rv);
    int rr = wet_ilvm_call(&vm, row, NULL, 0, &rv);
    if (rr && vm.exc_escaped) {
        /* An unhandled exception left Main. The CLR prints it and exits non-zero; calling that
         * success would let a program that produced no output look like a program that agreed. */
        fprintf(stderr, "UNHANDLED: %s\n", vm.exc_name[0] ? vm.exc_name : "(unnamed)");
        wet_ilvm_free(&vm);
        free(abuf);
        free(rbuf);
        return 1;
    }
    if (!rr) {
        fprintf(stderr, "REFUSED: %s\n", vm.error ? vm.error : "(no reason)");
        wet_ilvm_free(&vm);
        free(abuf);
        free(rbuf);
        return 1;
    }
    wet_ilvm_free(&vm);
    free(abuf);
    free(rbuf);
    return 0;
}
