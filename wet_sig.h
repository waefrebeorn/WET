/* wet_sig.h -- metadata signature blobs (ECMA-335 II.23.2).
 *
 * Third slice of "sense B": the .NET metadata BLOB heap is where every type, method and
 * local-variable signature lives, in a compressed binary encoding. Until these decode,
 * a reader knows where code is but not what it does: the signature is what says a method
 * takes (int, string) and returns void, and what the locals in a body are.
 *
 * BlobLayout: compressed unsigned integers (II.23.2) then a recursive Type grammar.
 */
#ifndef WET_SIG_H
#define WET_SIG_H

#include <stddef.h>
#include <stdint.h>

#define WET_SIG_NAME_MAX 128

typedef struct {
    const uint8_t *p;
    size_t n;
    size_t i;
    int err;                 /* sticky: 0 ok, 1 truncated, 2 malformed */
} wet_sig;

typedef struct {
    uint8_t  cc;                    /* calling convention byte (II.23.2.2)          */
    uint32_t nparams;               /* declared parameter count                     */
    uint32_t generic_arity;         /* only when cc has GENERIC                     */
    char     ret[WET_SIG_NAME_MAX];
    char     params[8][WET_SIG_NAME_MAX];   /* first 8, enough to check the common case */
    uint32_t vararg_n;              /* types after the 0x41 sentinel (II.23.2.1)     */
} wet_sig_method;

typedef struct {
    uint32_t count;
    char     names[16][WET_SIG_NAME_MAX];
} wet_sig_locals;

/* Compressed unsigned integer: 1, 2 or 4 bytes (II.23.2). Returns 0 on failure. */
int wet_sig_compressed(wet_sig *r, uint32_t *out);

/* One Type from the stream, written as a readable name. Recursive; `depth` guards
 * malformed self-reference. Returns 0 on failure. */
int wet_sig_type(wet_sig *r, char *dst, size_t cap, int depth);

/* MethodDefSig. Returns 1 on success. */
int wet_sig_parse_method(const uint8_t *blob, size_t n, wet_sig_method *out);

/* LocalVarSig. Returns the number of locals written (<= max), or -1 on failure. */
int wet_sig_parse_locals(const uint8_t *blob, size_t n, wet_sig_locals *out);

#endif /* WET_SIG_H */
