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
