/* wet_cil.h -- CIL method bodies: header, instruction decoding (ECMA-335 III).
 *
 * The second slice of "sense B" in docs/net-parity.md. The metadata reader already
 * resolves MethodDef rows and their RVAs; this decodes what the RVA points at: the
 * method body header (tiny or fat, II.25.4) and the CIL instruction stream.
 *
 * Decoding is the part that is easy to get subtly wrong, because one wrong operand width
 * desynchronises everything after it. The opcode table in wet_cil_tables.h is generated
 * from the CLR's own opcode.def rather than typed by hand.
 */
#ifndef WET_CIL_H
#define WET_CIL_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    WET_CIL_NONE = 0,
    WET_CIL_I1,        /* 1-byte immediate                                     */
    WET_CIL_I4,        /* 4-byte immediate                                     */
    WET_CIL_I8,        /* 8-byte immediate                                     */
    WET_CIL_R4,        /* 4-byte float                                         */
    WET_CIL_R8,        /* 8-byte float                                         */
    WET_CIL_TOKEN,     /* 4-byte metadata token / string / type / field / sig  */
    WET_CIL_SHORTBR,   /* 1-byte signed branch delta                           */
    WET_CIL_BR,        /* 4-byte signed branch delta                           */
    WET_CIL_SWITCH,    /* 4-byte count + count * 4-byte deltas                 */
    WET_CIL_VAR,       /* 2-byte local/argument index (FE 09..FE 0E)           */
    WET_CIL_SHORTVAR   /* 1-byte local/argument index (.s forms)               */
} wet_cil_kind;

typedef struct {
    uint32_t offset;      /* offset within the code stream                        */
    uint32_t size;        /* bytes this instruction occupies                      */
    uint8_t  prefix;      /* 0, or 0xFE for the two-byte map                      */
    uint8_t  op;          /* the opcode byte                                      */
    uint8_t  kind;        /* wet_cil_kind                                         */
    int64_t  imm;         /* immediate value, or the branch delta                 */
    uint32_t token;       /* metadata token for WET_CIL_TOKEN                     */
    uint32_t target;      /* absolute target offset (branches/leave); 0 otherwise */
    uint32_t nswitch;     /* case count for WET_CIL_SWITCH                        */
} wet_cil_ins;

typedef struct {
    int      ok;
    const char *why;
    int      fat;             /* 1 = fat header                                       */
    uint32_t maxstack;
    uint32_t code_size;       /* bytes of CIL                                         */
    size_t   code_off;        /* file offset of the first instruction                 */
    size_t   locals_tok_off;  /* file offset of the LocalVarSig token (fat only)      */
    uint32_t locals_tok;
} wet_cil_body;

/* Locate and describe the method body at `rva`. Returns 1 on success. */
int wet_cil_body_info(const uint8_t *buf, size_t len, uint32_t rva, wet_cil_body *out);

/* Decode one instruction at `code_off + offset`. Returns the bytes consumed, or 0 when
 * the stream is malformed (with `out->kind` left at WET_CIL_NONE and `why` set by the
 * caller's own check). `out` may be NULL to only measure. */
int wet_cil_decode(const uint8_t *buf, size_t len, const wet_cil_body *body, uint32_t offset,
                   wet_cil_ins *out);

/* Walk a whole body, calling `fn` for each instruction. Returns the instruction count,
 * or -1 when decoding fails. */
typedef int (*wet_cil_visit)(const wet_cil_ins *ins, void *ud);
int wet_cil_walk(const uint8_t *buf, size_t len, const wet_cil_body *body, wet_cil_visit fn,
                 void *ud);

const char *wet_cil_opname(const wet_cil_ins *ins);

/* An exception handling clause (ECMA-335 II.25.4.6). Priority of `kind`:
 * 0 = catch, 1 = filter, 2 = finally, 3 = fault. */
typedef struct {
    uint8_t  kind;
    uint32_t try_off, try_len;
    uint32_t handler_off, handler_len;
    uint32_t filter_off;      /* filters  */
    uint32_t class_token;     /* catches  */
} wet_cil_eh;

/* Parse the fat header's extra section. Returns the clause count written (<= max), or 0
 * when the body has no exception table. */
int wet_cil_eh_parse(const uint8_t *buf, size_t len, const wet_cil_body *body, wet_cil_eh *out,
                     int max);

/* Stack-effect of a callee token. Returns 0 when the token cannot be resolved. */
typedef int (*wet_cil_callee)(uint32_t token, uint32_t *pop, uint32_t *push, void *ud);

/* Abstract-verify the evaluation stack: every path from offset 0 must keep the depth
 * non-negative, every merge point must agree, and the body must end with depth 0.
 * `returns_value` is 1 when the method's signature returns a value (that is what `ret`
 * pops). Returns 1 when the body verifies, 0 otherwise with `bad_off` set. */
int wet_cil_verify_stack(const uint8_t *buf, size_t len, const wet_cil_body *body,
                         int returns_value, wet_cil_callee callee, void *ud,
                         uint32_t *bad_off);

/* The full form: seeds every handler entry from the exception table (a catch or filter
 * handler starts with the exception object on the stack, a finally or fault starts empty),
 * so handler bodies are verified too instead of being skipped. */
int wet_cil_verify_stack_eh(const uint8_t *buf, size_t len, const wet_cil_body *body,
                            int returns_value, wet_cil_callee callee, void *ud,
                            const wet_cil_eh *eh, int n_eh, uint32_t *bad_off);

#endif /* WET_CIL_H */
