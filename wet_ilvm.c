/* wet_ilvm.c -- a minimal CIL interpreter.
 *
 * Executes the opcode subset that arithmetic helpers are written in: constants, arguments,
 * locals, integer and double arithmetic, comparisons, all the branch forms, switch, dup,
 * pop and recursive `call` into methods of the same assembly.
 *
 * Values are int64 or double with an I4 flag, because CIL's int32 operations wrap at 32
 * bits and sign-compare -- keeping everything in int64 would make Math.Abs(INT_MIN) and
 * every `blt` on negative numbers wrong.
 */
#include "wet_ilvm.h"
#include "wet_sig.h"

#include <stdlib.h>
#include <string.h>

#define STACKMAX 64
#define LOCALMAX 32
#define CALLMAX 24

typedef struct {
    const uint8_t *buf;
    size_t len;
    wet_ilv st[STACKMAX];
    int sp;
    wet_ilv loc[LOCALMAX];
    int nloc;
    int nargs;
} frame;

static void fail(wet_ilvm *vm, const char *msg) {
    if (!vm->error) vm->error = msg;
}

static int i4(int64_t v) { return (int64_t)(int32_t)(uint32_t)v; }

static int is_real(const wet_ilv *v) { return v->kind == ILV_R8; }
static double as_d(const wet_ilv *v) { return (v->kind == ILV_R8) ? v->d : (double)v->i; }
static int64_t as_i(const wet_ilv *v) { return (v->kind == ILV_R8) ? (int64_t)v->d : v->i; }

static void push_i4(frame *f, int64_t v) {
    f->st[f->sp].kind = ILV_I4;
    f->st[f->sp].i = i4(v);
    f->st[f->sp].d = 0;
    f->sp++;
}
static void push_i8(frame *f, int64_t v) {
    f->st[f->sp].kind = ILV_I8;
    f->st[f->sp].i = v;
    f->st[f->sp].d = 0;
    f->sp++;
}
static void push_r8(frame *f, double d) {
    f->st[f->sp].kind = ILV_R8;
    f->st[f->sp].i = 0;
    f->st[f->sp].d = d;
    f->sp++;
}

/* ---- method lookup by row ------------------------------------------------------- */

static int method_by_row(wet_ilvm *vm, uint32_t row, wet_netmeta_method *m) {
    wet_netmeta meta;
    if (!wet_netmeta_parse(vm->buf, vm->len, &meta)) return 0;
    int cap = (int)meta.nrows_typedef + 8;
    if (cap > 8192) cap = 8192;                 /* bounded scan; test assemblies fit */
    wet_netmeta_type *types = (wet_netmeta_type *)malloc((size_t)cap * sizeof *types);
    if (!types) return 0;
    int nt = wet_netmeta_types(vm->buf, vm->len, types, cap);
    int found = 0;
    for (int i = 0; i < nt && !found; i++) {
        if (!types[i].methods_last) continue;
        if (row < types[i].methods_first || row > types[i].methods_last) continue;
        wet_netmeta_method ms[256];
        int nm = wet_netmeta_methods(vm->buf, vm->len, &types[i], ms, 256);
        for (int k = 0; k < nm; k++)
            if (ms[k].row == row) { *m = ms[k]; found = 1; break; }
    }
    free(types);
    return found;
}

/* ---- the interpreter ------------------------------------------------------------ */

static int run(wet_ilvm *vm, uint32_t row, const wet_ilv *args, int nargs, wet_ilv *result);

static int do_call(wet_ilvm *vm, frame *f, uint32_t token, wet_ilv *out) {
    uint32_t table = (token >> 24) & 0xFF, row = token & 0x00FFFFFFu;
    if (table != 0x06) {
        fail(vm, "call to a non-MethodDef token");
        return 0;
    }
    wet_netmeta_method m;
    if (!method_by_row(vm, row, &m)) { fail(vm, "call target not found"); return 0; }
    const uint8_t *blob = NULL;
    size_t blen = 0;
    wet_sig_method sg;
    if (!wet_netmeta_blob(vm->buf, vm->len, m.sig_idx, &blob, &blen) ||
        !wet_sig_parse_method(blob, blen, &sg)) {
        fail(vm, "call target signature unreadable");
        return 0;
    }
    int np = (int)sg.nparams;
    if (f->sp < np) { fail(vm, "call with too few arguments on the stack"); return 0; }
    wet_ilv argv[16];
    if (np > 16) { fail(vm, "call with more than 16 arguments"); return 0; }
    for (int i = 0; i < np; i++) argv[i] = f->st[f->sp - np + i];
    f->sp -= np;
    wet_ilv rv;
    memset(&rv, 0, sizeof rv);
    if (!run(vm, row, argv, np, &rv)) return 0;
    if (strcmp(sg.ret, "void")) *out = rv; else memset(out, 0, sizeof *out);
    return 1;
}

static int run(wet_ilvm *vm, uint32_t row, const wet_ilv *args, int nargs, wet_ilv *result) {
    if (vm->depth >= CALLMAX) { fail(vm, "call depth exceeded"); return 0; }
    vm->depth++;

    wet_netmeta_method m;
    if (!method_by_row(vm, row, &m)) { fail(vm, "method row not found"); vm->depth--; return 0; }
    wet_cil_body body;
    if (!wet_cil_body_info(vm->buf, vm->len, m.rva, &body)) {
        fail(vm, "method has no body (abstract or native)");
        vm->depth--;
        return 0;
    }

    frame f;
    memset(&f, 0, sizeof f);
    f.buf = vm->buf;
    f.len = vm->len;
    f.nargs = nargs;
    if (nargs > LOCALMAX) { fail(vm, "too many arguments"); vm->depth--; return 0; }
    for (int i = 0; i < nargs; i++) f.loc[i] = args[i];
    f.nloc = nargs;

    /* locals beyond the arguments come from the LocalVarSig; the count is what matters */
    if (body.fat && body.locals_tok) {
        uint32_t srow = body.locals_tok & 0x00FFFFFFu;
        const uint8_t *blob = NULL;
        size_t blen = 0;
        if (wet_netmeta_standalonesig_blob(vm->buf, vm->len, srow, &blob, &blen)) {
            wet_sig_locals lv;
            int n = wet_sig_parse_locals(blob, blen, &lv);
            if (n > f.nloc) {
                if (n > LOCALMAX) n = LOCALMAX;
                for (int i = f.nloc; i < n; i++) {
                    f.loc[i].kind = ILV_I4;
                    f.loc[i].i = 0;
                }
                f.nloc = n;
            }
        }
    }

    uint32_t pc = 0;
    wet_ilv ret;
    memset(&ret, 0, sizeof ret);
    int have_ret = 0;
    int ok = 1;

    while (pc < body.code_size && ok) {
        if (--vm->budget <= 0) { fail(vm, "instruction budget exhausted"); ok = 0; break; }
        wet_cil_ins in;
        int sz = wet_cil_decode(vm->buf, vm->len, &body, pc, &in);
        if (sz <= 0) { fail(vm, "decode failure"); ok = 0; break; }
        uint32_t next = pc + (uint32_t)sz;
        uint8_t op = in.op;

#define NEED(n) do { if (f.sp < (n)) { fail(vm, "stack underflow"); ok = 0; break; } } while (0)
        if (in.prefix == 0) {
            switch (op) {
            case 0x00: break;                                      /* nop          */
            case 0x01: break;                                      /* break: no-op */
            case 0x02: case 0x03: case 0x04: case 0x05:            /* ldarg.0-3    */
                f.st[f.sp++] = f.loc[op - 0x02];
                break;
            case 0x06: case 0x07: case 0x08: case 0x09:            /* ldloc.0-3    */
                f.st[f.sp++] = f.loc[op - 0x06];
                break;
            case 0x0A: case 0x0B: case 0x0C: case 0x0D:            /* stloc.0-3    */
                NEED(1);
                f.loc[op - 0x0A] = f.st[--f.sp];
                break;
            case 0x0E: { NEED(1); f.st[f.sp++] = f.loc[(int)in.imm]; break; }   /* ldarg.s */
            case 0x11: { NEED(1); f.st[f.sp++] = f.loc[(int)in.imm]; break; }   /* ldloc.s */
            case 0x13: { NEED(1); f.loc[(int)in.imm] = f.st[--f.sp]; break; }   /* stloc.s */
            case 0x10: { NEED(1); f.loc[(int)in.imm] = f.st[--f.sp]; break; }   /* starg.s */
            case 0x14: push_i4(&f, 0); break;                                  /* ldnull  */
            case 0x15: push_i4(&f, -1); break;
            case 0x16: case 0x17: case 0x18: case 0x19: case 0x1A:
            case 0x1B: case 0x1C: case 0x1D: case 0x1E:
                push_i4(&f, (int64_t)(op - 0x16));
                break;
            case 0x1F: push_i4(&f, in.imm); break;                             /* ldc.i4.s */
            case 0x20: push_i4(&f, in.imm); break;                             /* ldc.i4   */
            case 0x21: push_i8(&f, in.imm); break;                             /* ldc.i8   */
            case 0x22: push_r8(&f, (double)(float)in.imm); break;              /* ldc.r4   */
            case 0x23: {
                double d;
                memcpy(&d, &in.imm, sizeof d);
                push_r8(&f, d);
                break;
            }
            case 0x25: NEED(1); f.st[f.sp] = f.st[f.sp - 1]; f.sp++; break;    /* dup      */
            case 0x26: NEED(1); f.sp--; break;                                 /* pop      */
            case 0x28: {                                                       /* call     */
                wet_ilv rv;
                if (!do_call(vm, &f, in.token, &rv)) { ok = 0; break; }
                /* push only when the callee returns something */
                if (rv.kind != ILV_VOID) f.st[f.sp++] = rv;
                break;
            }
            case 0x2A:                                                         /* ret      */
                if (f.sp > 0) ret = f.st[f.sp - 1];
                else { ret.kind = ILV_VOID; ret.i = 0; ret.d = 0; }
                have_ret = 1;
                ok = 2;                    /* sentinel: normal completion */
                break;
            case 0x2B: pc = in.target; continue;                               /* br.s     */
            case 0x38: pc = in.target; continue;                               /* br       */
            case 0x2C: case 0x39: { NEED(1); int64_t v = as_i(&f.st[--f.sp]);
                                    pc = v ? next : in.target; continue; }     /* brfalse  */
            case 0x2D: case 0x3A: { NEED(1); int64_t v = as_i(&f.st[--f.sp]);
                                    pc = v ? in.target : next; continue; }     /* brtrue   */
            case 0x2E: case 0x2F: case 0x30: case 0x31: case 0x32: case 0x33:
            case 0x34: case 0x35: case 0x36: case 0x37:
            case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F: case 0x40:
            case 0x41: case 0x42: case 0x43: case 0x44: {
                NEED(2);
                wet_ilv b = f.st[--f.sp], a = f.st[--f.sp];
                int take;
                uint8_t k = (op >= 0x3B) ? (op - 0x3B + 0x2E) : op;   /* fold the long forms */
                int uns = 0;
                if (is_real(&a) || is_real(&b)) {
                    double x = as_d(&a), y = as_d(&b);
                    switch (k) {
                    case 0x2E: take = (x == y); break;
                    case 0x2F: take = (x >= y); break;
                    case 0x30: take = (x > y); break;
                    case 0x31: take = (x <= y); break;
                    case 0x32: take = (x < y); break;
                    case 0x33: take = (x != y); break;
                    default: take = 0; uns = 1; break;
                    }
                } else {
                    int64_t x = as_i(&a), y = as_i(&b);
                    int wide = (a.kind == ILV_I8 || b.kind == ILV_I8);
                    if (!wide) { x = i4(x); y = i4(y); }
                    switch (k) {
                    case 0x2E: take = (x == y); break;
                    case 0x2F: take = (x >= y); break;
                    case 0x30: take = (x > y); break;
                    case 0x31: take = (x <= y); break;
                    case 0x32: take = (x < y); break;
                    case 0x33: take = (x != y); break;
                    case 0x34: take = (x >= y); break;               /* bge.un  */
                    case 0x35: take = (x > y); break;                /* bgt.un  */
                    case 0x36: take = (x <= y); break;               /* ble.un  */
                    case 0x37: take = (x < y); break;                /* blt.un  */
                    default: take = 0; uns = 1; break;
                    }
                }
                if (uns) { fail(vm, "unsupported branch form"); ok = 0; break; }
                pc = take ? in.target : next;
                continue;
            }
            case 0x45: {                                                       /* switch   */
                NEED(1);
                int64_t sel = as_i(&f.st[--f.sp]);
                uint32_t base = next;
                uint32_t p = (uint32_t)body.code_off + next - in.nswitch * 4;
                if (sel >= 0 && (uint32_t)sel < in.nswitch) {
                    uint32_t q = p + (uint32_t)sel * 4;
                    uint32_t d = (uint32_t)vm->buf[q] | ((uint32_t)vm->buf[q + 1] << 8) |
                                 ((uint32_t)vm->buf[q + 2] << 16) | ((uint32_t)vm->buf[q + 3] << 24);
                    pc = base + (uint32_t)(int32_t)d;
                } else {
                    pc = base;
                }
                continue;
            }
            case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E:
            case 0x5F: case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: {
                NEED(2);
                wet_ilv b = f.st[--f.sp], a = f.st[--f.sp];
                if (is_real(&a) || is_real(&b)) {
                    double x = as_d(&a), y = as_d(&b);
                    switch (op) {
                    case 0x58: push_r8(&f, x + y); break;
                    case 0x59: push_r8(&f, x - y); break;
                    case 0x5A: push_r8(&f, x * y); break;
                    case 0x5B: push_r8(&f, x / y); break;
                    case 0x5D: push_r8(&f, x - y * (double)(int64_t)(x / y)); break;
                    default: fail(vm, "unsupported floating-point operator"); ok = 0; break;
                    }
                } else {
                    int wide = (a.kind == ILV_I8 || b.kind == ILV_I8);
                    int64_t x = as_i(&a), y = as_i(&b);
                    if (!wide) { x = i4(x); y = i4(y); }
                    int64_t r = 0;
                    switch (op) {
                    case 0x58: r = x + y; break;
                    case 0x59: r = x - y; break;
                    case 0x5A: r = x * y; break;
                    case 0x5B: if (!y) { fail(vm, "division by zero"); ok = 0; break; } r = x / y; break;
                    case 0x5C: { /* div.un */
                        if (!y) { fail(vm, "division by zero"); ok = 0; break; }
                        uint64_t ux = (uint64_t)x, uy = (uint64_t)y;
                        r = wide ? (int64_t)(ux / uy) : (int64_t)(uint32_t)((uint32_t)ux / (uint32_t)uy);
                        break;
                    }
                    case 0x5D: if (!y) { fail(vm, "remainder by zero"); ok = 0; break; } r = x % y; break;
                    case 0x5E: { /* rem.un */
                        if (!y) { fail(vm, "remainder by zero"); ok = 0; break; }
                        uint64_t ux = (uint64_t)x, uy = (uint64_t)y;
                        r = wide ? (int64_t)(ux % uy) : (int64_t)(uint32_t)((uint32_t)ux % (uint32_t)uy);
                        break;
                    }
                    case 0x5F: r = x & y; break;
                    case 0x60: r = x | y; break;
                    case 0x61: r = x ^ y; break;
                    case 0x62: r = (int64_t)((uint64_t)x << (y & (wide ? 63 : 31))); break;
                    case 0x63: r = x >> (y & (wide ? 63 : 31)); break;
                    case 0x64: { uint64_t ux = (uint64_t)x;
                                 r = (int64_t)(ux >> (y & (wide ? 63 : 31))); break; }
                    default: break;
                    }
                    if (!ok) break;
                    if (wide) push_i8(&f, r); else push_i4(&f, r);
                }
                break;
            }
            case 0x65: NEED(1); { wet_ilv a = f.st[f.sp-1];
                                  if (is_real(&a)) { f.st[f.sp-1].d = -a.d; }
                                  else if (a.kind == ILV_I8) f.st[f.sp-1].i = -a.i;
                                  else f.st[f.sp-1].i = i4(-a.i);
                                  break; }                                     /* neg      */
            case 0x66: NEED(1); { wet_ilv a = f.st[f.sp-1];
                                  if (a.kind == ILV_I8) f.st[f.sp-1].i = ~a.i;
                                  else f.st[f.sp-1].i = i4(~a.i);
                                  break; }                                     /* not      */
            case 0x67: case 0x68: case 0x69: case 0x6A: case 0x6B: case 0x6C:
            case 0x6D: case 0x6E: case 0xD1: case 0xD2: case 0xD3: case 0xE0: {
                NEED(1);
                wet_ilv a = f.st[--f.sp];
                if (is_real(&a)) {
                    switch (op) {
                    case 0x69: push_i4(&f, (int64_t)(int32_t)(int64_t)a.d); break;   /* conv.i4 */
                    case 0x6A: push_i8(&f, (int64_t)a.d); break;                     /* conv.i8 */
                    case 0x6C: push_r8(&f, a.d); break;                              /* conv.r8 */
                    case 0x6B: push_r8(&f, (double)(float)a.d); break;               /* conv.r4 */
                    case 0x6D: push_i4(&f, (int64_t)(uint32_t)(int64_t)a.d); break;  /* conv.u4 */
                    default: push_i8(&f, (int64_t)a.d); break;
                    }
                } else {
                    switch (op) {
                    case 0x67: push_i4(&f, (int64_t)(int8_t)a.i); break;             /* i1 */
                    case 0x68: push_i4(&f, (int64_t)(int16_t)a.i); break;            /* i2 */
                    case 0x69: push_i4(&f, i4(a.i)); break;                          /* i4 */
                    case 0x6A: push_i8(&f, a.i); break;                              /* i8 */
                    case 0x6B: push_r8(&f, (double)(float)a.i); break;               /* r4 */
                    case 0x6C: push_r8(&f, (double)a.i); break;                      /* r8 */
                    case 0x6D: push_i4(&f, (int64_t)(uint32_t)a.i); break;           /* u4 */
                    case 0x6E: push_i8(&f, a.i); break;                              /* u8 */
                    case 0xD1: push_i4(&f, (int64_t)(uint16_t)a.i); break;           /* u2 */
                    case 0xD2: push_i4(&f, (int64_t)(uint8_t)a.i); break;            /* u1 */
                    case 0xD3: push_i8(&f, a.i); break;                              /* i  */
                    case 0xE0: push_i4(&f, (int64_t)(uint32_t)a.i); break;           /* u  */
                    default: break;
                    }
                }
                break;
            }
            case 0x6F: case 0x73:                                              /* callvirt, newobj */
                fail(vm, "object model calls are not implemented");
                ok = 0;
                break;
            default:
                fail(vm, "unsupported opcode");
                ok = 0;
                break;
            }
        } else {
            switch (op) {
            case 0x01: case 0x02: case 0x03: case 0x04: {                      /* ceq cgt clt */
                NEED(2);
                wet_ilv b = f.st[--f.sp], a = f.st[--f.sp];
                int take;
                if (is_real(&a) || is_real(&b)) {
                    double x = as_d(&a), y = as_d(&b);
                    take = (op == 0x01) ? (x == y) : (op == 0x02) ? (x > y)
                         : (op == 0x03) ? (x > y) : (x < y);
                } else {
                    int64_t x = as_i(&a), y = as_i(&b);
                    int wide = (a.kind == ILV_I8 || b.kind == ILV_I8);
                    if (!wide) { x = i4(x); y = i4(y); }
                    if (op == 0x01) take = (x == y);
                    else if (op == 0x02) take = (x > y);
                    else if (op == 0x03) take = ((uint64_t)x > (uint64_t)y);
                    else if (op == 0x04) take = (x < y);
                    else take = ((uint64_t)x < (uint64_t)y);
                }
                push_i4(&f, take ? 1 : 0);
                break;
            }
            case 0x09: NEED(1); f.st[f.sp++] = f.loc[(int)in.imm]; break;      /* ldarg  */
            case 0x0C: NEED(1); f.st[f.sp++] = f.loc[(int)in.imm]; break;      /* ldloc  */
            case 0x0E: NEED(1); f.loc[(int)in.imm] = f.st[--f.sp]; break;      /* stloc  */
            default:
                fail(vm, "unsupported prefixed opcode");
                ok = 0;
                break;
            }
        }
#undef NEED
        if (ok == 1) pc = next;
        if (ok == 2) { ok = 1; break; }
    }

    vm->depth--;
    if (ok != 1 && ok != 2 && !vm->error) { fail(vm, "run failed"); return 0; }
    /* a body may also end by falling off the end; CIL requires ret, so treat that as an
     * error rather than inventing a value */
    if (!have_ret) { fail(vm, "body ended without ret"); return 0; }
    if (result) *result = ret;
    return 1;
}

int wet_ilvm_call(wet_ilvm *vm, uint32_t method_row, const wet_ilv *args, int nargs,
                  wet_ilv *result) {
    if (!vm || !vm->buf) return 0;
    if (vm->budget <= 0) vm->budget = 100000;
    return run(vm, method_row, args, nargs, result);
}
