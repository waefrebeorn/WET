/* wet_cil.c -- CIL method body headers and instruction decoding (ECMA-335 II.25.4, III).
 *
 * The opcode table lives in wet_cil_tables.h and is generated from the CLR's own
 * opcode.def. Everything here is bounds-checked against the file buffer AND against the
 * body's code size, because a decoder that trusts its input desynchronises silently and
 * then reports plausible nonsense.
 */
#include "wet_cil.h"
#include "wet_netmeta.h"
#include "wet_cil_tables.h"
#include "wet_cil_stack.h"
#include "wet_sig.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static int rd16(const uint8_t *b, size_t n, size_t o, uint32_t *v) {
    if (o + 2 > n) return 0;
    *v = (uint32_t)b[o] | ((uint32_t)b[o + 1] << 8);
    return 1;
}
static int rd32(const uint8_t *b, size_t n, size_t o, uint32_t *v) {
    if (o + 4 > n) return 0;
    *v = (uint32_t)b[o] | ((uint32_t)b[o + 1] << 8) | ((uint32_t)b[o + 2] << 16) |
         ((uint32_t)b[o + 3] << 24);
    return 1;
}
static int rd64(const uint8_t *b, size_t n, size_t o, uint64_t *v) {
    uint32_t lo, hi;
    if (!rd32(b, n, o, &lo) || !rd32(b, n, o + 4, &hi)) return 0;
    *v = (uint64_t)lo | ((uint64_t)hi << 32);
    return 1;
}

int wet_cil_body_info(const uint8_t *buf, size_t len, uint32_t rva, wet_cil_body *out) {
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    out->why = "not read";
    if (!rva) { out->why = "abstract method (rva 0)"; return 0; }
    size_t off = 0;
    if (!wet_netmeta_rva_to_off(buf, len, rva, &off)) { out->why = "rva outside the image"; return 0; }

    uint32_t first = 0;
    if (!rd16(buf, len, off, &first) && off + 1 > len) { out->why = "truncated body"; return 0; }
    first = buf[off];
    if ((first & 3) == 2) {                    /* tiny: II.25.4.2 */
        out->fat = 0;
        out->code_size = first >> 2;
        out->maxstack = 8;
        out->code_off = off + 1;
    } else if ((first & 3) == 3) {             /* fat: 12-byte header minimum */
        uint32_t w = 0, maxstack = 0, codesize = 0, locals = 0;
        if (!rd16(buf, len, off, &w)) { out->why = "truncated fat header"; return 0; }
        uint32_t hdr_dwords = (w >> 12) & 0xF;
        if (hdr_dwords < 3) { out->why = "fat header smaller than 3 dwords"; return 0; }
        if (!rd16(buf, len, off + 2, &maxstack) || !rd32(buf, len, off + 4, &codesize) ||
            !rd32(buf, len, off + 8, &locals)) {
            out->why = "truncated fat header"; return 0;
        }
        out->fat = 1;
        out->maxstack = maxstack;
        out->code_size = codesize;
        out->locals_tok = locals;
        out->code_off = off + (size_t)hdr_dwords * 4;
    } else {
        out->why = "not a method body (header flag 0 or 1)";
        return 0;
    }
    if (out->code_off + out->code_size > len) { out->why = "body runs past the file"; return 0; }
    out->ok = 1;
    out->why = "ok";
    return 1;
}

int wet_cil_decode(const uint8_t *buf, size_t len, const wet_cil_body *body, uint32_t offset,
                   wet_cil_ins *out) {
    if (!buf || !body || !body->ok || offset >= body->code_size) return 0;
    size_t p = body->code_off + offset;
    size_t end = body->code_off + body->code_size;
    if (p >= len) return 0;

    /* FAST PATH: an operand-less single-byte opcode (ldarg.0-3, ldloc.0-3, stloc.0-3, add, sub,
     * mul, ldnull, ldind.*, ret, nop, ...) needs no memset, no switch and no bounds arithmetic
     * beyond the byte already read. These are the bulk of executed instructions in a loop-heavy
     * body -- the binder's name-hashing loop is one -- and the general path below clears a 40-byte
     * struct and walks a switch for each of them. */
    {
        uint32_t b0 = buf[p];
        if (b0 != 0xFE && CIL_OP_KIND[b0] == WET_CIL_NONE) {
            if (out) {
                out->offset = offset;
                out->size = 1;
                out->prefix = 0;
                out->op = (uint8_t)b0;
                out->kind = (uint8_t)WET_CIL_NONE;
                out->imm = 0;
                out->token = 0;
                out->target = 0;
                out->nswitch = 0;
            }
            return 1;
        }
    }

    /* Decode straight into the caller's struct: the general path used to memset a 40-byte
     * temporary and copy it out on EVERY instruction, which is measurable next to the handful of
     * stores an instruction actually needs. */
    wet_cil_ins dummy;
    wet_cil_ins *t = out ? out : &dummy;
    t->offset = offset;
    t->imm = 0;
    t->token = 0;
    t->target = 0;
    t->nswitch = 0;
    uint32_t b = buf[p++];
    uint32_t kind;
    if (b == 0xFE) {
        if (p >= end) return 0;
        uint32_t b2 = buf[p++];
        kind = CIL_OP_KIND_FE[b2];
        t->prefix = 0xFE;
        t->op = (uint8_t)b2;
    } else {
        kind = CIL_OP_KIND[b];
        t->prefix = 0;
        t->op = (uint8_t)b;
    }
    t->kind = (uint8_t)kind;

    int bad = 0;
    switch (kind) {
    case WET_CIL_NONE: break;
    case WET_CIL_I1:
    case WET_CIL_SHORTVAR:
        if (p + 1 > end) { bad = 1; break; }
        t->imm = (int8_t)buf[p];
        if (kind == WET_CIL_SHORTVAR) t->imm = buf[p];
        p += 1;
        break;
    case WET_CIL_I4:
    case WET_CIL_R4:
    case WET_CIL_TOKEN:
    case WET_CIL_BR: {
        uint32_t v = 0;
        if (p + 4 > end || !rd32(buf, len, p, &v)) { bad = 1; break; }
        if (kind == WET_CIL_TOKEN) t->token = v;
        else if (kind == WET_CIL_BR) t->imm = (int32_t)v;
        else t->imm = (int32_t)v;
        p += 4;
        break;
    }
    case WET_CIL_I8:
    case WET_CIL_R8: {
        uint64_t v = 0;
        if (p + 8 > end || !rd64(buf, len, p, &v)) { bad = 1; break; }
        t->imm = (int64_t)v;
        p += 8;
        break;
    }
    case WET_CIL_VAR: {
        uint32_t v = 0;
        if (p + 2 > end || !rd16(buf, len, p, &v)) { bad = 1; break; }
        t->imm = v;
        p += 2;
        break;
    }
    case WET_CIL_SHORTBR: {
        if (p + 1 > end) { bad = 1; break; }
        t->imm = (int8_t)buf[p];
        p += 1;
        break;
    }
    case WET_CIL_SWITCH: {
        uint32_t n = 0;
        if (p + 4 > end || !rd32(buf, len, p, &n)) { bad = 1; break; }
        p += 4;
        if (p + (size_t)n * 4 > end) { bad = 1; break; }
        t->nswitch = n;
        /* the switch's own deltas are decoded by the caller through the body: keep the
         * FIRST delta as imm so a consumer can still branch on it */
        if (n) {
            uint32_t d = 0;
            (void)rd32(buf, len, p, &d);
            t->imm = (int32_t)d;
        }
        p += (size_t)n * 4;
        break;
    }
    default: bad = 1; break;
    }
    if (bad) return 0;

    t->size = (uint32_t)(p - (body->code_off + offset));
    if (body->code_off + offset + t->size > end) return 0;
    if (kind == WET_CIL_BR || kind == WET_CIL_SHORTBR) {
        int64_t tg = (int64_t)(offset + t->size) + t->imm;
        t->target = (tg < 0) ? 0xFFFFFFFFu : (uint32_t)tg;
    }
    return t->size;
}

int wet_cil_walk(const uint8_t *buf, size_t len, const wet_cil_body *body, wet_cil_visit fn,
                 void *ud) {
    uint32_t off = 0;
    int count = 0;
    while (off < body->code_size) {
        wet_cil_ins ins;
        int n = wet_cil_decode(buf, len, body, off, &ins);
        if (n <= 0) return -1;
        if (fn && fn(&ins, ud) < 0) return -2;
        off += (uint32_t)n;
        count++;
    }
    return count;
}

const char *wet_cil_opname(const wet_cil_ins *ins) {
    if (!ins) return "?";
    if (ins->prefix == 0xFE) return CIL_OP_NAME_FE[ins->op];
    return CIL_OP_NAME[ins->op];
}


/* ---- exception handling clauses (II.25.4.6) ------------------------------------
 *
 * The fat header's flags bit 0x08 means "more sections" and one follows the code at a
 * 4-byte boundary. A section is: Kind(1), DataSize(3, little endian, including the 4-byte
 * header), then clauses. Kind 0x01 is an EH table with SMALL clauses (12 bytes each);
 * Kind 0x45 (0x01|0x40|0x04) is the fat form with 24-byte clauses.
 */
int wet_cil_eh_parse(const uint8_t *buf, size_t len, const wet_cil_body *body, wet_cil_eh *out,
                     int max) {
    if (!buf || !body || !body->ok || !out || max <= 0) return 0;
    /* MORE SECTIONS IS A FAT-FORMAT FLAG, AND ONLY A FAT-FORMAT FLAG.
     *
     * The tiny header is ONE byte: `Size<<2 | CorILMethod_TinyFormat(0x02)`, with the code length in
     * bits 2..7 and no flag positions left over -- CorILMethod_MoreSects (0x08) cannot be expressed
     * there at all (ECMA-335 II.25.4.2, and II.25.4.6 says the EH table follows "if the header's
     * Flags has MoreSects set", which only the fat header can do).
     *
     * Testing `flags & 0x08` on that byte read the SIZE as a flag: a 5- or 7-byte method came out as
     * "more sections", and the parser then read an EH section header out of the opcodes that follow,
     * producing clauses like `try=il_8A1C..il_8A27 handler=il_0200 kind=0 catch token=0x34782802`.
     * Measured on test-async-80, where mscorlib's Task.Run is a 7-byte tiny method and the garbage
     * clause refused the unwind ("catch clause names a token this interpreter cannot match").
     *
     * An earlier note here claimed a small header could carry sections because eight dtest-005
     * frames unwound with clauses=0; those frames have no EH table at all, so the claim was wrong --
     * a wrong clause list is worse than an empty one. */
    if (!body->fat) return 0;
    /* re-read the header's flags: they are not kept in wet_cil_body */
    size_t hdr = body->code_off;
    if (hdr < 12) return 0;
    uint32_t flags = ((uint32_t)buf[hdr - 12] | ((uint32_t)buf[hdr - 11] << 8)) & 0x0FFF;
    if (!(flags & 0x08)) return 0;
    size_t sec = body->code_off + (((size_t)body->code_size + 3) & ~(size_t)3);
    if (sec + 4 > len) return 0;
    uint8_t kind = buf[sec];
    uint32_t dsize = (uint32_t)buf[sec + 1] | ((uint32_t)buf[sec + 2] << 8) |
                     ((uint32_t)buf[sec + 3] << 16);
    if (!(kind & 0x01) || dsize < 4 || sec + dsize > len) return 0;
    int fat = (kind & 0x40) != 0;
    size_t csz = fat ? 24u : 12u;
    uint32_t body_bytes = dsize - 4;
    int n = 0;
    for (uint32_t i = 0; i + csz <= body_bytes && n < max; i += csz, n++) {
        const uint8_t *c = buf + sec + 4 + i;
        wet_cil_eh *e = &out[n];
        uint32_t cf;
        if (fat) {
            cf = (uint32_t)c[0] | ((uint32_t)c[1] << 8) | ((uint32_t)c[2] << 16) |
                 ((uint32_t)c[3] << 24);
            e->try_off = (uint32_t)c[4] | ((uint32_t)c[5] << 8) | ((uint32_t)c[6] << 16) |
                         ((uint32_t)c[7] << 24);
            e->try_len = (uint32_t)c[8] | ((uint32_t)c[9] << 8) | ((uint32_t)c[10] << 16) |
                         ((uint32_t)c[11] << 24);
            e->handler_off = (uint32_t)c[12] | ((uint32_t)c[13] << 8) | ((uint32_t)c[14] << 16) |
                             ((uint32_t)c[15] << 24);
            e->handler_len = (uint32_t)c[16] | ((uint32_t)c[17] << 8) | ((uint32_t)c[18] << 16) |
                             ((uint32_t)c[19] << 24);
            e->class_token = (uint32_t)c[20] | ((uint32_t)c[21] << 8) | ((uint32_t)c[22] << 16) |
                             ((uint32_t)c[23] << 24);
        } else {
            cf = (uint32_t)c[0] | ((uint32_t)c[1] << 8);
            e->try_off = (uint32_t)c[2] | ((uint32_t)c[3] << 8);
            e->try_len = c[4];
            e->handler_off = (uint32_t)c[5] | ((uint32_t)c[6] << 8);
            e->handler_len = c[7];
            e->class_token = (uint32_t)c[8] | ((uint32_t)c[9] << 8) | ((uint32_t)c[10] << 16) |
                             ((uint32_t)c[11] << 24);
        }
        switch (cf & 0x7) {
        case 0: e->kind = 0; break;              /* catch          */
        case 1: e->kind = 1; e->filter_off = e->class_token; break;  /* filter */
        case 2: e->kind = 2; break;              /* finally        */
        case 4: e->kind = 3; break;              /* fault          */
        default: e->kind = 0; break;
        }
            if (e->kind == 0) e->filter_off = 0;
    }
    if (getenv("WET_EHDBG"))
        fprintf(stderr, "[ehdbg] code_off=%zu code_size=%zu fat=%d flags=0x%X sec=%zu kind=0x%02X "
                        "dsize=%u n=%d\n", (size_t)body->code_off, (size_t)body->code_size,
                (int)body->fat, (unsigned)flags, sec, (unsigned)kind, (unsigned)dsize, n);
    return n;
}

/* ---- abstract stack verification ------------------------------------------------
 *
 * The stack effect of most opcodes is a constant (CIL_POP / CIL_PUSH). Five are not:
 * call, callvirt, calli and newobj take their pop count from the callee's signature, and
 * ret pops the caller's own return value. A body that cannot be verified this way is not
 * runnable, so this is the last static gate before anything executes IL.
 */

typedef struct { uint32_t off; int depth; } vframe;

static int no_fallthrough(const wet_cil_ins *ins) {
    /* prefixed terminals: endfilter (FE 11) and rethrow (FE 1A) end the block */
    if (ins->prefix == 0xFE) return ins->op == 0x11 || ins->op == 0x1A;
    if (ins->prefix) return 0;
    switch (ins->op) {
    case 0x2A:                                  /* ret          */
    case 0x27:                                  /* jmp          */
    case 0x38: case 0x39: case 0x3A:            /* br brfalse brtrue */
    case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F: case 0x40: case 0x41:
    case 0x42: case 0x43: case 0x44:            /* the long conditional branches */
    case 0xDD:                                  /* leave        */
    case 0xDE:                                  /* leave.s      */
    case 0x7A:                                  /* throw        */
    case 0xDC:                                  /* endfinally   */
        return 1;
    default: return 0;
    }
}

/* Branch classification. Only br.s (0x2B) and br (0x38) transfer unconditionally; the
 * conditional forms from 0x2C-0x37 and 0x39-0x44 both jump AND fall through, and treating
 * them as terminal was worth 962 unverifiable bodies in mscorlib. */
static int is_uncond_branch(uint8_t op) { return op == 0x2B || op == 0x38; }
static int is_cond_branch(uint8_t op) {
    return (op >= 0x2C && op <= 0x37) || (op >= 0x39 && op <= 0x44);
}

int wet_cil_verify_stack_eh(const uint8_t *buf, size_t len, const wet_cil_body *body,
                            int returns_value, wet_cil_callee callee, void *ud,
                            const wet_cil_eh *eh, int n_eh, uint32_t *bad_off) {
    if (!body || !body->ok) return 0;
    uint32_t n = body->code_size;
    if (!n) return 0;
    if (bad_off) *bad_off = 0;

    int *depth = (int *)malloc((size_t)n * sizeof(int));
    uint8_t *seen = (uint8_t *)calloc((size_t)n, 1);
    uint32_t *queue = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
    if (!depth || !seen || !queue) { free(depth); free(seen); free(queue); return 0; }
    for (uint32_t i = 0; i < n; i++) depth[i] = -1;

    uint32_t qh = 0, qt = 0;
    depth[0] = 0;
    seen[0] = 1;
    queue[qt++] = 0;

    /* Seed every handler entry: a catch or filter handler is entered with the exception
     * object on the stack (depth 1), a finally or fault with an empty stack. Without this a
     * handler body is simply never visited, which makes the verification boundary a lie. */
    for (int i = 0; i < n_eh; i++) {
        const wet_cil_eh *e = &eh[i];
        uint32_t starts[2];
        int d[2], ns = 0;
        if ((e->kind == 1) && e->filter_off < n) { starts[ns] = e->filter_off; d[ns++] = 1; }
        if (e->handler_off < n) { starts[ns] = e->handler_off; d[ns++] = (e->kind <= 1) ? 1 : 0; }
        for (int k = 0; k < ns; k++) {
            uint32_t t = starts[k];
            if (!seen[t]) { seen[t] = 1; depth[t] = d[k]; queue[qt++] = t; }
            else if (depth[t] != d[k]) { if (bad_off) *bad_off = t; }
        }
    }
    int ok = 1;

    while (qh < qt && ok) {
        uint32_t off = queue[qh++];
        wet_cil_ins ins;
        int sz = wet_cil_decode(buf, len, body, off, &ins);
        if (sz <= 0) { ok = 0; if (bad_off) *bad_off = off; break; }

        int cur = depth[off];
        uint32_t pop, push;
        if (ins.prefix == 0) { pop = CIL_POP[ins.op]; push = CIL_PUSH[ins.op]; }
        else { pop = CIL_POP_FE[ins.op]; push = CIL_PUSH_FE[ins.op]; }

        if (pop == 250 || push == 251) {        /* VARPOP / VARPUSH */
            uint32_t cp = 0, cu = 0;
            int special = 1;
            if (ins.prefix == 0 && (ins.op == 0x2A)) {          /* ret */
                cp = (uint32_t)(returns_value ? 1 : 0);
                cu = 0;
            } else if (ins.prefix == 0 &&
                       (ins.op == 0x28 || ins.op == 0x6F || ins.op == 0x29 || ins.op == 0x73)) {
                if (!callee || !callee(ins.token, &cp, &cu, ud)) special = 0;
            } else {
                special = 0;
            }
            if (!special) { ok = 0; if (bad_off) *bad_off = off; break; }
            if (ins.prefix == 0 && ins.op == 0x73) {
                /* newobj's signature is an instance .ctor: it CONSUMES the arguments and
                 * CREATES the object, so `this` is neither popped nor taken from the stack */
                if (cp > 0) cp -= 1;
                cu = 1;
            }
            pop = cp;
            push = cu;
        }

        if (cur < (int)pop) { ok = 0; if (bad_off) *bad_off = off; break; }
        int next = cur - (int)pop + (int)push;
        if (next < 0) { ok = 0; if (bad_off) *bad_off = off; break; }

        uint32_t nextoff = off + (uint32_t)sz;
        int uncond = (ins.prefix == 0) && (is_uncond_branch(ins.op) || ins.op == 0x45);
        int cond = (ins.prefix == 0) && is_cond_branch(ins.op);
        int falls = !no_fallthrough(&ins) && !uncond;

        /* a `ret` must leave the stack EMPTY: that is the type-safety rule this check
         * exists for, and without it the verifier accepts any body that ends in ret */
        if (ins.prefix == 0 && ins.op == 0x2A && next != 0) {
            ok = 0;
            if (bad_off) *bad_off = off;
            break;
        }

        /* merge helper */
        #define MERGE(t, d)                                                          \
            do {                                                                     \
                uint32_t _t = (t); int _d = (d);                                     \
                if (_t >= n) { ok = 0; if (bad_off) *bad_off = off; break; }         \
                if (!seen[_t]) { seen[_t] = 1; depth[_t] = _d; queue[qt++] = _t; }   \
                else if (depth[_t] != _d) { ok = 0; if (bad_off) *bad_off = off; }   \
            } while (0)

        if (ins.prefix == 0 && (ins.kind == WET_CIL_BR || ins.kind == WET_CIL_SHORTBR ||
                                ins.op == 0xDD || ins.op == 0xDE || cond)) {
            /* leave clears the stack on the way to the handler: its target starts empty */
            int target_depth = (ins.op == 0xDD || ins.op == 0xDE) ? 0 : next;
            MERGE(ins.target, target_depth);
        } else if (ins.prefix == 0 && ins.op == 0x45) {         /* switch */
            /* ins.size already covers the 4-byte count AND the deltas, so the target
             * base is simply the next instruction and the table starts 4*nswitch earlier */
            uint32_t base = nextoff;
            uint32_t p = body->code_off + nextoff - ins.nswitch * 4;
            for (uint32_t i = 0; i < ins.nswitch && ok; i++) {
                uint32_t d = (uint32_t)buf[p] | ((uint32_t)buf[p + 1] << 8) |
                             ((uint32_t)buf[p + 2] << 16) | ((uint32_t)buf[p + 3] << 24);
                p += 4;
                MERGE(base + (uint32_t)(int32_t)d, next);
            }
        }

        if (falls && ok) MERGE(nextoff, next);
        #undef MERGE

        if (falls && nextoff == n && next != 0) {
            /* running off the end with a non-empty stack is a malformed body */
            ok = 0;
            if (bad_off) *bad_off = off;
        }
    }

    free(depth); free(seen); free(queue);
    return ok;
}

int wet_cil_verify_stack(const uint8_t *buf, size_t len, const wet_cil_body *body,
                         int returns_value, wet_cil_callee callee, void *ud, uint32_t *bad_off) {
    return wet_cil_verify_stack_eh(buf, len, body, returns_value, callee, ud, NULL, 0, bad_off);
}
