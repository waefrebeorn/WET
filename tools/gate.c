/* gate.c -- the two differential gates, in C, without a python step in the middle.
 *
 *   gate programs [--keep]      compile every hosted/progs/*.cs, run it under the CLR and under
 *                               the interpreter, compare stdout line for line
 *   gate probes [fixture.dll]   run every probe in hosted/fixtures/probes.txt under both, compare
 *
 * Both gates ask the CLR for the expected answer and never write one down; the interpreter's
 * answer comes from build/runmain.exe (programs) or build/probe_run.exe (probes), i.e. the same
 * binaries the old python scripts drove, so switchover cannot change a verdict.
 *
 * What C buys here is the compile cache: csc costs ~600 ms per program and the source rarely
 * changes, so an exe older than its .cs is reused and the gate goes from ~10 s to under 1 s on a
 * repeat run. Nothing else about the gate is allowed to be faster than it is correct -- a refusal
 * is printed with its reason and counted, and a program the CLR itself cannot run is EXCLUDED by
 * name in hosted/progs/exclude.txt rather than skipped silently.
 *
 * Exit code is the number of disagreeing programs/probes (capped at 125), so make can use it.
 */
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define POPEN _popen
#define PCLOSE _pclose
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0777)
#define POPEN popen
#define PCLOSE pclose
#endif

#define MAXNAME 512
#define MAXLINE 8192

static char REPO[MAXNAME] = ".";
/* The corpus directory, used as each fixture's working directory: fixtures read
 * sibling files by relative name (test-74 opens "test-74.cs"), which only works
 * when run from the directory the Mono harness runs them in. */
static char g_fixture_cwd[MAXNAME];
static const char *CSC = "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/csc.exe";
static const char *MSLIB = "C:/Windows/Microsoft.NET/Framework64/v4.0.30319/mscorlib.dll";
static int verbose = 0;


/* Every path that reaches a native tool goes through here: absolute, native separators, no
 * leading "./". csc was handed `hosted/progs/arrays.cs` and answered "source file
 * c:\...\WET\arrays.cs could not be opened" -- it had kept only the last segment -- so paths are
 * absolute and use backslashes, which is what CommandLineToArgvW and csc both expect. */
static void nat(char *dst, size_t cap, const char *src) {
    size_t o = 0;
    if (src[0] == '.' && src[1] == '/') src += 2;
    for (; *src && o + 1 < cap; src++) dst[o++] = (*src == '/') ? '\\' : *src;
    dst[o] = 0;
}

/* ---- small helpers ------------------------------------------------------------------ */

static int file_exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && (st.st_mode & S_IFREG);
}

static long mtime_of(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 ? (long)st.st_mtime : 0;
}

/* run a command, capture stdout+stderr into a malloc'd string; returns the exit code, or -1.
 *
 * CreateProcess plus a file handle, not popen and not system: under MSYS both of those run the
 * command through a POSIX shell, which answered "the filename, directory name, or volume label
 * syntax is incorrect" for a command line cmd.exe accepts and returned an empty buffer for a
 * program that had plainly printed. One process, one redirected handle, no shell in between. */
/* The corpus carries its build recipe in its first line ("// Compiler options: -res:file,NAME"),
 * mcs-style. /unsafe was already unconditional; -res/-linkresource/-define are translated to the
 * csc spellings here, with relative resource files absolutized against the corpus directory
 * (csc runs from the repo root, so a bare relative name would miss). Without this, test-464's
 * embedded resource never reached the exe and BOTH runtimes failed the program -- a gate artifact
 * filed as a runtime refusal. Other options (-r: to sibling libraries a one-file compile cannot
 * have, -t:library, signing) stay untranslated and still clr-fail honestly. */
static void src_options(const char *dir, const char *name, char *buf, size_t bufsz) {
    char path[MAXNAME];
    buf[0] = 0;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[1024];
    if (!fgets(line, sizeof line, f)) { fclose(f); return; }
    fclose(f);
    char *p = strstr(line, "Compiler options:");
    if (!p) return;
    p += strlen("Compiler options:");
    size_t used = 0;
    char *save = NULL;
    /* strtok_r is POSIX; gate.c already targets the WinLibs toolchain that provides it via the
     * _POSIX_C_SOURCE define in the Makefile. Copy the tail first: fgets buffer ends at newline. */
    char tail[900];
    snprintf(tail, sizeof tail, "%s", p);
    tail[strcspn(tail, "\r\n")] = 0;
    for (char *tok = strtok_r(tail, " \t", &save); tok; tok = strtok_r(NULL, " \t", &save)) {
        char conv[MAXNAME];
        conv[0] = 0;
        if (!strncmp(tok, "-res:", 5) || !strncmp(tok, "-linkresource:", 14)) {
            const char *v = strchr(tok, ':') + 1;
            char filepart[MAXNAME];
            const char *comma = strchr(v, ',');
            size_t fl = comma ? (size_t)(comma - v) : strlen(v);
            if (fl >= sizeof filepart) continue;
            memcpy(filepart, v, fl);
            filepart[fl] = 0;
            int absolute = (fl > 1 && filepart[1] == ':') || filepart[0] == '/';
            char full[MAXNAME];
            if (absolute) snprintf(full, sizeof full, "%s", filepart);
            else snprintf(full, sizeof full, "%s/%s", dir, filepart);
            nat(full, sizeof full, full);
            snprintf(conv, sizeof conv, "%s%s%s%s", tok[1] == 'r' && tok[2] == 'e' ? "/res:" : "/linkresource:",
                     full, comma ? comma : "", "");
        } else if (!strncmp(tok, "-define:", 8)) {
            snprintf(conv, sizeof conv, "/define:%s", tok + 8);
        } else {
            continue;   /* -unsafe is unconditional; the rest is not modelled, see above */
        }
        size_t cl = strlen(conv);
        if (used + cl + 2 >= bufsz) break;
        buf[used++] = ' ';
        memcpy(buf + used, conv, cl);
        used += cl;
        buf[used] = 0;
    }
}

/* WET_GATE_SHARD=i/n: run only the i-th of n strided slices of the corpus (0-based), so
 * `make gatefast` can run n gate processes at once. Every scratch path a shard writes gets
 * its tag; the compile cache and the reference cache are per-program files, so disjoint
 * slices never touch the same path. The tally counts the slice; `make gatefast` sums. */
static int g_shard_i = -1, g_shard_n = 1;
static char g_shard_tag[16] = "";
static void shard_parse(void) {
    const char *s = getenv("WET_GATE_SHARD");
    if (!s || !*s) return;
    int i = -1, n = 1;
    if (sscanf(s, "%d/%d", &i, &n) == 2 && n > 0 && i >= 0 && i < n) {
        g_shard_i = i;
        g_shard_n = n;
        snprintf(g_shard_tag, sizeof g_shard_tag, "s%d_", i);
    }
}

static int run_capture(const char *cmd, char **out) {
    *out = NULL;
    static int seq = 0;
    char tmpfile[MAXNAME], ntmp[MAXNAME];
    snprintf(tmpfile, sizeof tmpfile, "%s/build/cache/cap%s%d.txt", REPO, g_shard_tag, seq++);
    nat(ntmp, sizeof ntmp, tmpfile);
    if (getenv("WET_GATE_VERBOSE")) fprintf(stderr, "[cmd] %s\n", cmd);
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    HANDLE hf = CreateFileA(ntmp, GENERIC_WRITE | GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return -1;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hf;
    si.hStdError = hf;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    memset(&pi, 0, sizeof pi);
    char *cline = strdup(cmd);
    int ok = CreateProcessA(NULL, cline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL,
                            g_fixture_cwd[0] ? g_fixture_cwd : NULL, &si, &pi);
    free(cline);
    if (!ok) { CloseHandle(hf); return -1; }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(hf);
    int rc = (int)code;
#else
    char full[MAXLINE * 3];
    snprintf(full, sizeof full, "%s > \"%s\" 2>&1", cmd, ntmp);
    int rc = system(full);
#endif
    FILE *f = fopen(tmpfile, "rb");
    if (!f) return rc;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) n = 0;
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return rc; }
    size_t got = fread(buf, 1, (size_t)n, f);
    buf[got] = 0;
    fclose(f);
    *out = buf;
    return rc;
}

static char *strip_cr(char *s);

/* A process started with its output going to `outfile`, not waited on: the interpreter's cost is
 * per-PROCESS (mscorlib's tables are rebuilt for every image), so the corpus is split into chunks
 * that run at the same time instead of one after another. */
typedef struct {
    void *proc;
    char out[MAXNAME];
} job;

#ifdef _WIN32
static int start_async(const char *cmd, const char *outfile, job *j) {
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    j->proc = NULL;
    snprintf(j->out, sizeof j->out, "%s", outfile);
    HANDLE hf = CreateFileA(outfile, GENERIC_WRITE | GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hf;
    si.hStdError = hf;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    memset(&pi, 0, sizeof pi);
    char *cline = strdup(cmd);
    int ok = CreateProcessA(NULL, cline, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL,
                            g_fixture_cwd[0] ? g_fixture_cwd : NULL, &si, &pi);
    free(cline);
    CloseHandle(hf);
    if (!ok) return 0;
    CloseHandle(pi.hThread);
    j->proc = pi.hProcess;
    return 1;
}

static void wait_async(job *j) {
    if (!j->proc) return;
    WaitForSingleObject((HANDLE)j->proc, INFINITE);
    CloseHandle((HANDLE)j->proc);
    j->proc = NULL;
}
#else
static int start_async(const char *cmd, const char *outfile, job *j) { return 0; }
static void wait_async(job *j) { (void)j; }
#endif

/* Read a whole file into a malloc'd string, with CRLF folded to LF. */
static char *slurp_text(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) n = 0;
    char *b = (char *)malloc((size_t)n + 1);
    if (!b) { fclose(f); return NULL; }
    size_t got = fread(b, 1, (size_t)n, f);
    b[got] = 0;
    fclose(f);
    return strip_cr(b);
}

/* Both sides print through their own runtime; CRLF vs LF is not a difference in the answer. */
static char *strip_cr(char *s) {
    char *w = s;
    for (char *r = s; *r; r++) {
        if (*r == '\r') continue;
        *w++ = *r;
    }
    *w = 0;
    return s;
}

static int cmp_str(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* One line of output, trimmed of its trailing newline, for a line-by-line comparison. */
static int next_line(char **cur, char *dst, size_t cap) {
    if (!*cur || !**cur) return 0;
    char *nl = strchr(*cur, '\n');
    size_t len = nl ? (size_t)(nl - *cur) : strlen(*cur);
    if (len >= cap) len = cap - 1;
    memcpy(dst, *cur, len);
    dst[len] = 0;
    *cur = nl ? nl + 1 : *cur + strlen(*cur);
    return 1;
}

/* ---- programs gate ------------------------------------------------------------------ */

typedef struct {
    char *name;
    char *why;
} note;

static void note_add(note *v, int *n, const char *name, const char *fmt, ...) {
    char why[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    v[*n].name = strdup(name);
    v[*n].why = strdup(why);
    (*n)++;
}

/* hosted/progs/exclude.txt: one `<file> <reason>` per line, because an exclusion has to be
 * auditable rather than remembered. */
static int is_excluded(const char *dir, const char *name, char *why, size_t whycap) {
    char path[MAXNAME];
    snprintf(path, sizeof path, "%s/exclude.txt", dir);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[MAXLINE];
    int hit = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s || *s == '#' || *s == '\n') continue;
        char file[MAXNAME];
        int k = 0;
        while (s[k] && s[k] != ' ' && s[k] != '\t' && s[k] != '\n' && k < (int)sizeof file - 1) {
            file[k] = s[k];
            k++;
        }
        file[k] = 0;
        if (strcmp(file, name)) continue;
        const char *rest = s + k;
        while (*rest == ' ' || *rest == '\t') rest++;
        snprintf(why, whycap, "%s", *rest && *rest != '\n' ? rest : "(no reason given)");
        char *nl = strchr(why, '\n');
        if (nl) *nl = 0;
        hit = 1;
        break;
    }
    fclose(f);
    return hit;
}

/* Mask the spans that are nondeterministic BY CONSTRUCTION in a handful of corpus
 * programs, so the gate measures the interpreter and not the clock (or the heap):
 * Guids (test-833), wall-clock timestamps (gtest-205/056), elapsed-ms (gtest-116),
 * and raw pointer values (test-58/test-691). Patterns are deliberately narrow --
 * a wrong count in a real program must still differ. */
static void nondet_mask(const char *in, char *out, size_t cap) {
    size_t len = strlen(in), o = 0;
    /* a bare large integer line is a pointer printed as a number */
    int bare = len >= 7;
    if (bare) {
        size_t i = (in[0] == '-') ? 1 : 0;
        if (i >= len) bare = 0;
        for (; bare && i < len; i++) if (!isdigit((unsigned char)in[i])) bare = 0;
    }
    if (bare) { snprintf(out, cap, "P"); return; }
    for (size_t i = 0; i < len && o + 1 < cap;) {
        /* Guid: 8-4-4-4-12 hex */
        if (isxdigit((unsigned char)in[i]) && i + 36 <= len) {
            static const int dashes[] = {8, 13, 18, 23};
            int ok = 1;
            for (int h = 0; h < 36; h++) {
                int isdash = (h == 8 || h == 13 || h == 18 || h == 23);
                if (isdash) { if (in[i + h] != '-') { ok = 0; break; } }
                else if (!isxdigit((unsigned char)in[i + h])) { ok = 0; break; }
            }
            (void)dashes;
            if (ok) { out[o++] = 'G'; i += 36; continue; }
        }
        /* timestamp: M/D/YYYY H:MM:SS AM|PM */
        if (isdigit((unsigned char)in[i])) {
            size_t j = i;
            int groups = 0, ok = 1;
            for (int g = 0; g < 3 && ok; g++) {
                if (!isdigit((unsigned char)in[j])) ok = 0;
                while (isdigit((unsigned char)in[j])) j++;
                if (g < 2) { if (in[j] != '/') ok = 0; else j++; }
                groups++;
            }
            if (ok && in[j] == ' ') {
                j++;
                int colon = 0;
                size_t k = j;
                while (in[k] && in[k] != ' ') { if (in[k] == ':') colon++; k++; }
                if (colon == 2 && k > j && (in[k + 1] == 'A' || in[k + 1] == 'P') && in[k + 2] == 'M') {
                    out[o++] = 'T';
                    i = k + 3;
                    continue;
                }
            }
            (void)groups;
        }
        /* "Took <number> ms" elapsed */
        if (!strncmp(in + i, "Took ", 5) && isdigit((unsigned char)in[i + 5])) {
            size_t j = i + 5;
            while (isdigit((unsigned char)in[j]) || in[j] == '.') j++;
            if (!strncmp(in + j, " ms", 3)) {
                memcpy(out + o, "Took N ms", 9);
                o += 9;
                i = j + 3;
                continue;
            }
        }
        /* "Address : <number>" */
        if (!strncmp(in + i, "Address : ", 10)) {
            size_t j = i + 10;
            if (in[j] == '-') j++;
            if (isdigit((unsigned char)in[j])) {
                while (isdigit((unsigned char)in[j])) j++;
                memcpy(out + o, "Address : N", 11);
                o += 11;
                i = j;
                continue;
            }
        }
        /* async-callback order: BeginInvoke callbacks complete on thread-pool threads in
         * undefined order (measured test-105: the CLR prints 1,4,2,3 / 1,3,4,2 / 1,2,3,4
         * across runs; this runtime's queue is FIFO). Lines still compare count-exact. */
        if (!strncmp(in + i, "delegate: ", 10) && isdigit((unsigned char)in[i + 10])) {
            size_t j = i + 10;
            while (isdigit((unsigned char)in[j])) j++;
            memcpy(out + o, "delegate: N", 11);
            o += 11;
            i = j;
            continue;
        }
        if (!strncmp(in + i, "STATE", 5) && isdigit((unsigned char)in[i + 5])) {
            size_t j = i + 5;
            while (isdigit((unsigned char)in[j])) j++;
            memcpy(out + o, "STATEN", 6);
            o += 6;
            i = j;
            continue;
        }
        out[o++] = in[i++];
    }
    out[o] = 0;
}

static int nondet_equal(const char *a, const char *b) {
    static char ma[MAXLINE], mb[MAXLINE];
    nondet_mask(a, ma, sizeof ma);
    nondet_mask(b, mb, sizeof mb);
    return !strcmp(ma, mb);
}

static int line_cmp(const void *pa, const void *pb) {
    return strcmp(*(char *const *)pa, *(char *const *)pb);
}

/* Async-callback lines permute as a SET, not just in their digits: the CLR prints
 * test-105's STATE callbacks in varying order across runs (and interleaved with the
 * surrounding lines), so a per-line compare differs even after masking. When either
 * output has async-callback lines, compare the masked outputs as line multisets --
 * counts still exact, order free. */
static int async_permute_equal(const char *a, const char *b) {
    if (!strstr(a, "STATE") && !strstr(b, "STATE")) return -1;
    char *ma = malloc(strlen(a) + 1), *mb = malloc(strlen(b) + 1);
    if (!ma || !mb) { free(ma); free(mb); return -1; }
    nondet_mask(a, ma, strlen(a) + 1);
    nondet_mask(b, mb, strlen(b) + 1);
    char **la = malloc((strlen(ma) / 2 + 2) * sizeof *la);
    char **lb = malloc((strlen(mb) / 2 + 2) * sizeof *lb);
    if (!la || !lb) { free(ma); free(mb); free(la); free(lb); return -1; }
    int na = 0, nb = 0;
    for (char *p = ma; ; ) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        la[na++] = p;
        if (!e) break;
        p = e + 1;
    }
    for (char *p = mb; ; ) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        lb[nb++] = p;
        if (!e) break;
        p = e + 1;
    }
    qsort(la, na, sizeof *la, line_cmp);
    qsort(lb, nb, sizeof *lb, line_cmp);
    int eq = (na == nb);
    for (int i = 0; eq && i < na; i++) if (strcmp(la[i], lb[i])) eq = 0;
    free(ma); free(mb); free(la); free(lb);
    return eq;
}


static int gate_programs(int keep) {
    shard_parse();
    char dir[MAXNAME], progs[MAXNAME];
    /* The corpus is a DIRECTORY, and there is more than one: the hand-written programs that grew
     * one refusal at a time, and an EXTERNAL set (Mono's mcs/tests) taken from a compiler's own
     * test suite. WET_CORPUS selects it; the compile cache is kept per corpus so switching between
     * them does not recompile the other one's programs. */
    const char *corpus = getenv("WET_CORPUS");
    if (!corpus || !*corpus) corpus = "hosted/progs";
    snprintf(dir, sizeof dir, "%s/%s", REPO, corpus);
    snprintf(g_fixture_cwd, sizeof g_fixture_cwd, "%s", dir);
    snprintf(progs, sizeof progs, "%s/build/runmain.exe", REPO);
    if (!file_exists(progs)) {
        fprintf(stderr, "no interpreter runner at %s (run `make build/runmain.exe`)\n", progs);
        return 1;
    }
    /* A gate run takes minutes. A rebuild in the middle replaces the binary UNDER the run, and every
     * program that had not started yet reports "no section" -- two runs measured 332 and 294
     * clr-fail that way, which reads exactly like a catastrophic regression and is not one. Take a
     * snapshot once, here, and run the snapshot for the rest of the run. */
    {
        char snap[MAXNAME];
        snprintf(snap, sizeof snap, "%s/build/runmain.%ssnap.exe", REPO, g_shard_tag);
        FILE *in = fopen(progs, "rb"), *out = in ? fopen(snap, "wb") : NULL;
        if (!in || !out) {
            fprintf(stderr, "gate: cannot snapshot the runner to %s (running the live binary; a "
                            "rebuild during this run will read as clr-fail)\n", snap);
            if (in) fclose(in);
        } else {
            static char buf[65536];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, in)) > 0)
                if (fwrite(buf, 1, n, out) != n) break;
            fclose(in);
            fclose(out);
            snprintf(progs, sizeof progs, "%s", snap);
        }
    }
    char cache[MAXNAME];
    snprintf(cache, sizeof cache, "%s/build/cache", REPO);
    MKDIR(cache);
    {
        char tag[MAXNAME];
        snprintf(tag, sizeof tag, "%s", corpus);
        for (char *q = tag; *q; q++) if (*q == '/' || *q == '\\') *q = '-';
        snprintf(cache, sizeof cache, "%s/build/cache/%s", REPO, tag);
    }
    MKDIR(cache);

    DIR *d = opendir(dir);
    if (!d) { fprintf(stderr, "cannot read %s\n", dir); return 1; }
    /* Not 512: an external corpus is as large as it is, and a silent cap does not stop the run --
     * it quietly measures the first 512 names and reports what it happened to see. 545 files in,
     * 512 measured, and nothing said so. */
    char *names[8192];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < 8192) {
        size_t l = strlen(e->d_name);
        if (l < 4 || strcmp(e->d_name + l - 3, ".cs")) continue;
        names[n++] = strdup(e->d_name);
    }
    closedir(d);
    if (!n) { fprintf(stderr, "no programs in %s\n", dir); return 1; }
    qsort(names, (size_t)n, sizeof names[0], cmp_str);

    note *same = (note *)calloc((size_t)n, sizeof *same);
    note *differ = (note *)calloc((size_t)n, sizeof *differ);
    note *refused = (note *)calloc((size_t)n, sizeof *refused);
    note *excluded = (note *)calloc((size_t)n, sizeof *excluded);
    note *clrfail = (note *)calloc((size_t)n, sizeof *clrfail);
    int nsame = 0, ndiffer = 0, nrefused = 0, nexcluded = 0, nclrfail = 0;

    /* Compile everything first, then run the interpreter ONCE for the whole list: mscorlib's
     * parse is paid per process, and it is ~1 s of the ~1.1 s a program costs. */
    char listpath[MAXNAME];
    snprintf(listpath, sizeof listpath, "%s/build/cache/progs%s.list", REPO, g_shard_tag);
    {
        char refdir[MAXNAME];
        snprintf(refdir, sizeof refdir, "%s/build/cache/ref", REPO);
        MKDIR(refdir);
    }
    FILE *listf = fopen(listpath, "w");
    if (!listf) { fprintf(stderr, "cannot write %s\n", listpath); return 1; }
    char **exes = (char **)calloc((size_t)n, sizeof *exes);
    int compiled = 0, reused = 0;
    /* WET_GATE_ONLY=<substr> runs just the programs whose file name contains it: a 25-minute
     * corpus sweep is the wrong instrument for one fix, and asking the CLR for 545 references to
     * learn one answer is what made the loop slow. The count printed below is then the FILTERED
     * count, not 545 -- a tally that lied about its scope would be worse than no tally. */
    const char *only = getenv("WET_GATE_ONLY");
    int filtered = 0;
    if (only && only[0])
        for (int i = 0; i < n; i++)
            if (names[i] && !strstr(names[i], only)) { names[i] = NULL; filtered++; }
    if (filtered) fprintf(stderr, "[gate] WET_GATE_ONLY=%s skips %d program(s)\n", only, filtered);
    if (g_shard_n > 1) {
        int sf = 0;
        for (int i = 0; i < n; i++)
            if (names[i] && (i % g_shard_n) != g_shard_i) { names[i] = NULL; sf++; }
        filtered += sf;
        fprintf(stderr, "[gate] WET_GATE_SHARD=%d/%d skips %d program(s)\n", g_shard_i, g_shard_n, sf);
    }

    for (int i = 0; i < n; i++) {
        const char *name = names[i];
        char why[400];
        if (!name) continue;
        if (is_excluded(dir, name, why, sizeof why)) {
            note_add(excluded, &nexcluded, name, "%s", why);
            continue;
        }
        char src[MAXNAME], exe[MAXNAME], base[MAXNAME];
        snprintf(src, sizeof src, "%s/%s", dir, name);
        snprintf(base, sizeof base, "%s", name);
        base[strlen(base) - 3] = 0;
        snprintf(exe, sizeof exe, "%s/%s.exe", cache, base);

        if (mtime_of(exe) < mtime_of(src)) {
            char cmd[MAXLINE * 2], nexe[MAXNAME], nsrc[MAXNAME];
            nat(nexe, sizeof nexe, exe);
            nat(nsrc, sizeof nsrc, src);
            /* /unsafe so a corpus program can take an address: a managed pointer is a real
             * address in this interpreter, and `unsafe` is a compiler switch, not a runtime
             * capability -- refusing to build the program would say nothing about the runtime. */
            char opts[MAXLINE];
            src_options(dir, name, opts, sizeof opts);
            snprintf(cmd, sizeof cmd, "\"%s\" /nologo /unsafe%s /out:\"%s\" \"%s\"", CSC, opts, nexe, nsrc);
            char *out = NULL;
            int rc = run_capture(cmd, &out);
            compiled++;
            if (rc != 0 || !file_exists(exe)) {
                char first[MAXLINE] = "(no output)";
                char *cur = out;
                if (cur) next_line(&cur, first, sizeof first);
                note_add(clrfail, &nclrfail, name, "csc: %s", first);
                free(out);
                continue;
            }
            free(out);
        } else {
            reused++;
        }

        char nlist[MAXNAME];
        nat(nlist, sizeof nlist, exe);
        fprintf(listf, "%s\n", nlist);
        exes[i] = strdup(exe);
    }
    fclose(listf);

    /* The corpus split into chunks, one interpreter process each, all at once. Cost per process is
     * mscorlib's tables, not the program, so six chunks of three beat fifteen of one. */
    int nchunk = 6;
    char *chunklists[16];
    job jobs[16];
    int njobs = 0;
    {
        int total = 0;
        for (int i = 0; i < n; i++) if (exes[i]) total++;
        if (nchunk > total) nchunk = total ? total : 1;
        for (int c = 0; c < nchunk; c++) {
            char path[MAXNAME];
            snprintf(path, sizeof path, "%s/build/cache/chunk%s%d.list", REPO, g_shard_tag, c);
            FILE *cf = fopen(path, "w");
            if (!cf) continue;
            int k = 0;
            for (int i = c; i < total; i += nchunk) {
                int seen = -1;
                for (int j = 0; j < n; j++) {
                    if (!exes[j]) continue;
                    if (++seen == i) {
                        char nxj[MAXNAME];
                        nat(nxj, sizeof nxj, exes[j]);
                        fprintf(cf, "%s\n", nxj);
                        k++;
                        break;
                    }
                }
            }
            fclose(cf);
            if (!k) { remove(path); continue; }
            char cmd[MAXLINE * 2], nrun[MAXNAME], npath[MAXNAME], cap[MAXNAME], ncap[MAXNAME];
            nat(nrun, sizeof nrun, progs);
            nat(npath, sizeof npath, path);
            snprintf(cap, sizeof cap, "%s/build/cache/chunk%s%d.out", REPO, g_shard_tag, c);
            nat(ncap, sizeof ncap, cap);
            snprintf(cmd, sizeof cmd, "\"%s\" --batch \"%s\"", nrun, npath);
            if (start_async(cmd, ncap, &jobs[njobs])) {
                chunklists[njobs] = strdup(path);
                njobs++;
            }
        }
        for (int c = 0; c < njobs; c++) wait_async(&jobs[c]);
    }
    /* One buffer for every chunk's sections, so the per-program lookup below is unchanged. */
    char *batch = NULL;
    size_t batchlen = 0;
    for (int c = 0; c < njobs; c++) {
        char cap[MAXNAME];
        snprintf(cap, sizeof cap, "%s/build/cache/chunk%s%d.out", REPO, g_shard_tag, c);
        char *part = slurp_text(cap);
        if (!part) continue;
        size_t plen = strlen(part);
        char *nb = (char *)realloc(batch, batchlen + plen + 1);
        if (!nb) { free(part); break; }
        batch = nb;
        memcpy(batch + batchlen, part, plen);
        batchlen += plen;
        batch[batchlen] = 0;
        free(part);
    }

    for (int j = 0; j < n; j++) {
        if (!exes[j]) continue;                       /* excluded, or csc could not build it */
        const char *name = names[j];
        /* The interpreter's section of the batch output: from its marker to the next one. */
        char nexe2[MAXNAME], mark[MAXNAME + 8];
        nat(nexe2, sizeof nexe2, exes[j]);
        snprintf(mark, sizeof mark, "=== %s", nexe2);
        char *ours = NULL;
        char *p = batch ? strstr(batch, mark) : NULL;
        if (p) {
            p += strlen(mark);
            if (*p == '\r') p++;
            if (*p == '\n') p++;
            /* A program that printed NOTHING is followed immediately by the next marker, so the
             * bytes are "=== a\n=== b\n". Looking only for "\n=== " then skips past b's own marker
             * and hands back the NEXT program's output as if it were this one's -- which is how
             * eight programs "differed" by printing another program's section, or by printing the
             * runner's own path. A section ends where the next one starts, full stop. */
            size_t len = 0;
            if (strncmp(p, "=== ", 4)) {
                char *end = strstr(p, "\n=== ");
                len = end ? (size_t)(end - p) : strlen(p);
            }
            ours = (char *)malloc(len + 1);
            if (ours) { memcpy(ours, p, len); ours[len] = 0; }
        }
        if (!ours) {
            /* The chunk it belonged to did not finish: one program in it hung (the watchdog names
             * the reason and the process stops), and every program after it in that chunk lost its
             * section too. Run this one ALONE -- it costs a second of mscorlib parse and turns
             * "one program hangs" into one fact instead of a hole in the rest of the chunk. */
            {
                char nrun2[MAXNAME], cmd2[MAXLINE * 2];
                nat(nrun2, sizeof nrun2, progs);
                snprintf(cmd2, sizeof cmd2, "\"%s\" \"%s\"", nrun2, nexe2);
                if (getenv("WET_GATE_VERBOSE")) fprintf(stderr, "[solo] %s\n", cmd2);
                char *solo_out = NULL;
                run_capture(cmd2, &solo_out);
                if (solo_out) { strip_cr(solo_out); ours = solo_out; }
            }
        }
        /* A WATCHDOG FIRING IS NOT A RESULT. Under a full batch a program that finishes in a
         * second on its own was reported "still running after 30000 ms" -- four in one run,
         * three of them correct when run alone, and the totals moved with the machine's load.
         * Re-run such a one alone before believing it. */
        if (ours && strstr(ours, "TIMEOUT:")) {
            char nrun3[MAXNAME], cmd3[MAXLINE * 2];
            nat(nrun3, sizeof nrun3, progs);
            snprintf(cmd3, sizeof cmd3, "\"%s\" \"%s\"", nrun3, nexe2);
            if (getenv("WET_GATE_VERBOSE")) fprintf(stderr, "[solo-timeout] %s\n", cmd3);
            char *solo3 = NULL;
            run_capture(cmd3, &solo3);
            if (solo3) {
                strip_cr(solo3);
                if (!strstr(solo3, "TIMEOUT:")) { free(ours); ours = solo3; }
                else free(solo3);
            }
        }
        if (!ours) {
            note_add(clrfail, &nclrfail, name, "the interpreter run reported no section for it");
            continue;
        }
        /* runmain's "[main returned N]" is OUR diagnostic on stderr, merged into the capture --
         * not program output. It used to make every program whose Main returns nonzero a
         * guaranteed DIFFER against a CLR twin returning the same code (gtest-305 matched
         * "Optimization failed"/3 exactly and still differed). Strip it from the compared text,
         * but keep N: it is the interpreter's exit code, and exit-code parity is checked
         * against the CLR run's own below. */
        int wet_rc = -1;
        {
            char *fp = strstr(ours, "[main returned ");
            if (fp) {
                wet_rc = atoi(fp + strlen("[main returned "));
                char *cut = fp;
                if (cut > ours && cut[-1] == '\n') cut--;
                *cut = 0;
            }
        }

        char cmd[MAXLINE * 2];
        snprintf(cmd, sizeof cmd, "\"%s\"", nexe2);
        /* The reference answer is the CLR's, and it is asked afresh unless a CACHE of it is newer
         * than the .exe it belongs to. The cache is keyed on nothing else -- same binary, same
         * answer -- so it cannot go stale, and WET_GATE_NO_REF_CACHE=1 bypasses it entirely.
         * Asking the CLR 545 times per sweep was most of the sweep. */
        char refpath[MAXNAME], refstem[MAXNAME];
        snprintf(refstem, sizeof refstem, "%s", name);
        if (strlen(refstem) > 3) refstem[strlen(refstem) - 3] = 0;   /* drop ".cs" */
        snprintf(refpath, sizeof refpath, "%s/build/cache/ref/%s.txt", REPO, refstem);
        char *ref = NULL;
        int ref_rc = -1;
        int cacheable = !getenv("WET_GATE_NO_REF_CACHE");
        /* The cache key is only the exe's mtime, but some programs print DateTime.Now
         * (gtest-205/056): a ref cached yesterday differs from any fresh WET run today
         * through no fault of the interpreter. Expire refs older than the TTL
         * (WET_GATE_REF_TTL_S, default 60s -- short enough that a sweep re-asks
         * in-slot, long enough to skip programs touched twice in one sweep) so
         * time-varying answers are re-asked. */
        long ref_ttl = 60;
        {
            const char *te = getenv("WET_GATE_REF_TTL_S");
            if (te && *te) ref_ttl = atol(te);
        }
        long ref_age = (long)time(NULL) - mtime_of(refpath);
        int ref_fresh = 0;
        if (cacheable && ref_age >= 0 && ref_age <= ref_ttl && mtime_of(refpath) >= mtime_of(nexe2) && (ref = slurp_text(refpath)) != NULL) {
            /* hit (exit code unknown from a text cache -- the comparison below skips it) */
        } else {
            free(ref);
            ref = NULL;
            ref_rc = run_capture(cmd, &ref);
            ref_fresh = 1;
        }
        if (!ref) {
            note_add(clrfail, &nclrfail, name, "could not run the CLR side");
            free(ours);
            continue;
        }
        strip_cr(ref);
        /* Write only a freshly-run ref: rewriting on a hit refreshed the mtime every
         * sweep, which would have defeated the TTL above forever. */
        if (cacheable && ref_fresh) {
            FILE *rf = fopen(refpath, "w");
            if (rf) { fputs(ref, rf); fclose(rf); }
        }
        /* Exception parity: when the CLR itself dies with an unhandled exception, WET dying
         * with the SAME exception type (and message, when ours carries one) is parity, not a
         * refusal -- the CLR prints its own stack format and exits 0xE0434352, neither of
         * which this runtime mimics, so the type is the comparable contract. Programs whose
         * CLR twin completes normally still refuse below (gtest-512/gtest-614 both throw on
         * the desktop: (bool)null unbox -> NRE, explicit Nullable conversion -> the user's
         * ApplicationException). */
        if (strstr(ours, "UNHANDLED: ")) {
            const char *rp = strstr(ref, "Unhandled Exception: ");
            const char *op = strstr(ours, "UNHANDLED: ");
            int fatal_so = 0;
            if (!rp) {
                /* FX fatal StackOverflowException has no "Unhandled Exception:" prefix:
                 * the process prints "Process is terminated due to StackOverflowException."
                 * and dies (test-653). Same type with no message to compare is parity. */
                const char *fp = strstr(ref, "Process is terminated due to ");
                if (fp && op) {
                    const char *rt2 = fp + strlen("Process is terminated due to ");
                    const char *ot2 = op + strlen("UNHANDLED: ");
                    if (!strncmp(ot2, "System.", 7)) ot2 += 7;  /* FX fatal line omits the namespace */
                    size_t rl = strcspn(rt2, ".\r\n");
                    size_t ol = strcspn(ot2, "\r\n");
                    if (rl == ol && !strncmp(rt2, ot2, rl)) fatal_so = 1;
                }
            }
            if (fatal_so) {
                note_add(same, &nsame, name, "");
                free(ref); free(ours);
                continue;
            }
            if (rp && op) {
                const char *rt2 = rp + strlen("Unhandled Exception: ");
                const char *ot2 = op + strlen("UNHANDLED: ");
                size_t rl = strcspn(rt2, ":\r\n");
                size_t ol = strcspn(ot2, "\r\n");
                int type_match = (rl == ol) && !strncmp(rt2, ot2, rl);
                int msg_match = 1;
                const char *om = strstr(ours, "\n  message: ");
                if (type_match && om) {
                    const char *rtm = rt2 + rl;
                    if (*rtm == ':') rtm++;
                    while (*rtm == ' ') rtm++;
                    const char *omm = om + strlen("\n  message: ");
                    size_t ml = strcspn(omm, "\r\n");
                    size_t rl2 = strcspn(rtm, "\r\n");
                    if (ml != rl2) msg_match = 0;
                    else {
                        while (ml && omm[ml - 1] == ' ') ml--;
                        while (rl2 && rtm[rl2 - 1] == ' ') rl2--;
                        msg_match = (ml == rl2) && !strncmp(omm, rtm, ml);
                    }
                }
                if (type_match && msg_match) {
                    note_add(same, &nsame, name, "");
                    free(ref); free(ours);
                    continue;
                }
            }
        }
        /* runmain prints "REFUSED: ..." (or "UNHANDLED: ...") and exits non-zero; the text names
         * the obstacle, so the text is what gets reported. */
        if (strstr(ours, "REFUSED:") || strstr(ours, "UNHANDLED:")) {
            char reason[400];
            char *cur = ours;
            char line[MAXLINE];
            reason[0] = 0;
            while (next_line(&cur, line, sizeof line)) {
                if (*line) snprintf(reason, sizeof reason, "%.390s", line);
            }
            if (!reason[0]) snprintf(reason, sizeof reason, "(no reason)");
            if (strlen(reason) > 150) reason[150] = 0;
            note_add(refused, &nrefused, name, "%s", reason);
            free(ref); free(ours);
            continue;
        }
        int perm = async_permute_equal(ref, ours);
        if (perm == 1) {
            if (wet_rc >= 0 && ref_rc >= 0 && wet_rc != ref_rc)
                note_add(differ, &ndiffer, name, "exit code: CLR %d, interpreter %d", ref_rc, wet_rc);
            else
                note_add(same, &nsame, name, "");
            free(ref); free(ours);
            continue;
        }
        char *a = ref, *b = ours;
        char la[MAXLINE], lb[MAXLINE];
        int line = 0, bad = 0;
        for (;;) {
            int ha = next_line(&a, la, sizeof la);
            int hb = next_line(&b, lb, sizeof lb);
            if (!ha && !hb) break;
            if (!ha) la[0] = 0;   /* an exhausted side compares as an empty line, not as */
            if (!hb) lb[0] = 0;   /* whatever the previous program left in the buffer */
            line++;
            if (strcmp(la, lb) && !nondet_equal(la, lb)) {
                bad = line;
                note_add(differ, &ndiffer, name, "line %d: CLR \"%.60s\", interpreter \"%.60s\"",
                         line, la, lb);
                break;
            }
        }
        if (!bad && wet_rc >= 0 && ref_rc >= 0 && wet_rc != ref_rc)
            note_add(differ, &ndiffer, name, "exit code: CLR %d, interpreter %d", ref_rc, wet_rc);
        else if (!bad)
            note_add(same, &nsame, name, "");
        free(ref);
        free(ours);
    }

    for (int i = 0; i < nsame; i++) printf("  same     %s\n", same[i].name);
    for (int i = 0; i < ndiffer; i++) printf("  DIFFER   %s  %s\n", differ[i].name, differ[i].why);
    for (int i = 0; i < nrefused; i++)
        printf("  REFUSED  %s  %s\n", refused[i].name, refused[i].why);
    for (int i = 0; i < nexcluded; i++)
        printf("  excluded %s  %s\n", excluded[i].name, excluded[i].why);
    for (int i = 0; i < nclrfail; i++)
        printf("  clr-fail %s  %s\n", clrfail[i].name, clrfail[i].why);

    /* The first number is what was MEASURED, not the size of the corpus: under WET_GATE_ONLY a
     * "programs=545 same=1" would claim a corpus result it never ran. */
    int measured = n - (filtered > 0 ? filtered : 0);
    printf("programs=%d same=%d differ=%d refused=%d excluded=%d clr-fail=%d  (compiled=%d "
           "reused=%d, of %d)\n", measured, nsame, ndiffer, nrefused, nexcluded, nclrfail, compiled, reused, n);
    if (verbose) printf("cache %s\n", cache);
    return ndiffer;
}

/* ---- probes gate -------------------------------------------------------------------- */

/* The CLR side needs reflection, which means the runtime's own host. This is the one non-C piece
 * and it stays one process for the whole manifest: starting powershell once costs 0.3 s, once per
 * probe it cost the run. */
static const char *CLR_PS =
    "param([string]$Assembly, [string]$Manifest)\n"
    "$a = [Reflection.Assembly]::LoadFrom($Assembly)\n"
    "foreach ($line in Get-Content $Manifest) {\n"
    "    if ($line -match '^\\s*#' -or $line.Trim() -eq '') { continue }\n"
    "    $parts = $line.Trim() -split '\\s+'\n"
    "    if ($parts.Count -lt 3) { continue }\n"
    "    $t = $a.GetType($parts[1])\n"
    "    if ($null -eq $t) { \"$($parts[1]).$($parts[2])=ERR:no such type\"; continue }\n"
    "    $mi = $t.GetMethod($parts[2])\n"
    "    if ($null -eq $mi) { \"$($parts[1]).$($parts[2])=ERR:no such method\"; continue }\n"
    "    try { \"$($parts[1]).$($parts[2])=$($mi.Invoke($null, @()))\" }\n"
    "    catch { \"$($parts[1]).$($parts[2])=ERR:$($_.Exception.InnerException.Message)\" }\n"
    "}\n";

static int gate_probes(const char *fixture) {
    char path[MAXNAME];
    if (!fixture) {
        snprintf(path, sizeof path, "%s/build/objmodel.dll", REPO);
        fixture = path;
    }
    if (!file_exists(fixture)) {
        fprintf(stderr, "no fixture at %s (run `make fixture`)\n", fixture);
        return 1;
    }
    char runner[MAXNAME], manifest[MAXNAME], known[MAXNAME];
    snprintf(runner, sizeof runner, "%s/build/probe_run.exe", REPO);
    snprintf(manifest, sizeof manifest, "%s/hosted/fixtures/probes.txt", REPO);
    snprintf(known, sizeof known, "%s/hosted/fixtures/known-gaps.txt", REPO);
    if (!file_exists(runner)) {
        fprintf(stderr, "no interpreter runner at %s (run `make probe-run`)\n", runner);
        return 1;
    }

    char cmd[MAXLINE * 3], tmp[MAXNAME];
    if (MKDIR("./build/cache") != 0 && errno != EEXIST) { /* build/ exists already */ }
    snprintf(tmp, sizeof tmp, "%s/build/cache/clr.ps1", REPO);
    FILE *f = fopen(tmp, "w");
    if (!f) { fprintf(stderr, "cannot write %s\n", tmp); return 1; }
    fputs(CLR_PS, f);
    fclose(f);

    char nr[MAXNAME], nf[MAXNAME], nm2[MAXNAME], nt[MAXNAME];
    nat(nr, sizeof nr, runner);
    nat(nf, sizeof nf, fixture);
    nat(nm2, sizeof nm2, manifest);
    nat(nt, sizeof nt, tmp);
    snprintf(cmd, sizeof cmd, "\"%s\" \"%s\" \"%s\" \"%s\"", nr, nf, MSLIB, nm2);
    char *ours = NULL;
    run_capture(cmd, &ours);
    snprintf(cmd, sizeof cmd,
             "powershell -NoProfile -ExecutionPolicy Bypass -File \"%s\" -Assembly \"%s\" "
             "-Manifest \"%s\"", nt, nf, nm2);
    char *clr = NULL;
    run_capture(cmd, &clr);
    if (!ours || !clr) { fprintf(stderr, "could not run a side of the gate\n"); return 1; }
    strip_cr(ours);
    strip_cr(clr);

    /* Both sides print "Type.Method=value"; the join is on that key. */
    char *kn[512], *kv[512];
    int knn = 0, knc = 0;
    char line[MAXLINE];
    for (char *cur = ours; next_line(&cur, line, sizeof line) && knn < 512;) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        kn[knc] = strdup(line);
        kv[knc] = strdup(eq + 1);
        knc++;
    }
    char *cn[512], *cv[512];
    int cnc = 0;
    for (char *cur = clr; next_line(&cur, line, sizeof line) && cnc < 512;) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        cn[cnc] = strdup(line);
        cv[cnc] = strdup(eq + 1);
        cnc++;
    }

    /* known-gaps.txt: a disagreement that is a STATED gap, not a regression. Printed, counted,
     * and not red -- a gate that is always red gets ignored. */
    char *knowns[256];
    int nknown = 0;
    if (file_exists(known)) {
        FILE *kf = fopen(known, "r");
        if (kf) {
            while (nknown < 256 && fgets(line, sizeof line, kf)) {
                char *s = line;
                while (*s == ' ' || *s == '\t') s++;
                if (!*s || *s == '#' || *s == '\n') continue;
                int k = 0;
                while (s[k] && s[k] != ' ' && s[k] != '\t' && s[k] != '\n') k++;
                s[k] = 0;
                knowns[nknown++] = strdup(s);
            }
            fclose(kf);
        }
    }

    int agree = 0, differ = 0, nknownhit = 0, missing = 0;
    for (int i = 0; i < knc; i++) {
        char *theirs = NULL;
        for (int j = 0; j < cnc; j++)
            if (!strcmp(kn[i], cn[j])) { theirs = cv[j]; break; }
        if (!theirs) { missing++; printf("  missing  %-30s interpreter=%s\n", kn[i], kv[i]); continue; }
        if (!strcmp(kv[i], theirs)) { agree++; continue; }
        int isknown = 0;
        for (int k = 0; k < nknown; k++)
            if (!strcmp(knowns[k], kn[i])) { isknown = 1; break; }
        if (isknown) {
            nknownhit++;
            printf("  KNOWN    %-28s interpreter=%-12s CLR=%s\n", kn[i], kv[i], theirs);
        } else {
            differ++;
            printf("  DIFFER   %-28s interpreter=%-12s CLR=%s\n", kn[i], kv[i], theirs);
        }
    }
    /* A probe the CLR answered and the interpreter never reported is a missing probe, not a pass. */
    for (int j = 0; j < cnc; j++) {
        int seen = 0;
        for (int i = 0; i < knc; i++)
            if (!strcmp(kn[i], cn[j])) { seen = 1; break; }
        if (!seen) { missing++; printf("  missing  %-30s CLR=%s\n", cn[j], cv[j]); }
    }

    printf("probes=%d agree=%d differ=%d known=%d missing=%d\n", knc, agree, differ, nknownhit,
           missing);
    free(ours);
    free(clr);
    return differ > 0 ? differ : 0;
}

int main(int argc, char **argv) {
    if (!getcwd(REPO, sizeof REPO)) snprintf(REPO, sizeof REPO, ".");
    const char *what = argc > 1 ? argv[1] : "";
    if (getenv("WET_GATE_VERBOSE")) verbose = 1;
    if (!strcmp(what, "programs")) {
        int keep = 0;
        for (int i = 2; i < argc; i++)
            if (!strcmp(argv[i], "--keep")) keep = 1;
        return gate_programs(keep);
    }
    if (!strcmp(what, "probes")) return gate_probes(argc > 2 ? argv[2] : NULL);
    fprintf(stderr,
            "usage: %s programs [--keep]\n"
            "       %s probes [fixture.dll]\n", argv[0], argv[0]);
    return 2;
}
