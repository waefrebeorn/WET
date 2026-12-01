/* wet_netmeta.h -- ECMA-335 metadata reading, the substrate under ".NET parity".
 *
 * WET's docs (docs/net-parity.md) split "a .NET replacement" into two claims: A, a
 * WPF-shaped app framework, and B, the runtime substrate defined by ECMA-335. This
 * reader is the first piece of B: it opens a managed PE image and answers questions
 * about its metadata (Partition II, clause 22) without executing anything.
 *
 * Read-only, no allocation: the caller owns the file bytes and the output structures.
 */
#ifndef WET_NETMETA_H
#define WET_NETMETA_H

#include <stddef.h>
#include <stdint.h>

#define WET_NET_NAME_MAX 192

typedef struct {
    int ok;                       /* parse succeeded */
    const char *why;              /* human reason, "ok" on success */
    int il_only;                  /* 1 when the image is not x86-specific (AnyCPU/x64) */
    uint32_t corflags;
    uint32_t nstreams;
    uint32_t ntables_present;
    uint32_t nrows_typedef, nrows_methoddef, nrows_typeref, nrows_field, nrows_param;
    uint32_t nrows_memberref, nrows_assembly, nrows_typespec, nrows_nestedclass;
    uint32_t strings_size, blob_size;
    char assembly_name[128];
} wet_netmeta;

typedef struct {
    uint32_t row;                 /* 1-based TypeDef row */
    uint32_t flags;
    char ns[WET_NET_NAME_MAX];
    char name[WET_NET_NAME_MAX];
    uint32_t enclosing;           /* enclosing TypeDef row from NestedClass (0x29), or 0 */
    uint32_t methods_first;       /* first MethodDef row */
    uint32_t methods_last;        /* last MethodDef row (inclusive), 0 when none */
} wet_netmeta_type;

typedef struct {
    uint32_t row;
    uint32_t rva;                 /* 0 = abstract, no IL body */
    uint32_t flags;               /* MethodAttributes */
    uint32_t impl_flags;          /* MethodImplAttributes */
    uint32_t param_first, param_last;   /* Param rows owned by this method */
    uint32_t sig_idx;                   /* #Blob index of the MethodDefSig */
    char name[WET_NET_NAME_MAX];
} wet_netmeta_method;

/* Parse the PE + CLI header + #~ table stream. Returns 1 on success. */
int wet_netmeta_parse(const uint8_t *buf, size_t len, wet_netmeta *out);

/* Fill up to `max` TypeDef rows starting at 1. Returns the number written, or -1. */
int wet_netmeta_types(const uint8_t *buf, size_t len, wet_netmeta_type *out, int max);

/* Fill up to `max` MethodDef rows belonging to `type`. Returns the number written, or -1. */
int wet_netmeta_methods(const uint8_t *buf, size_t len, const wet_netmeta_type *type,
                        wet_netmeta_method *out, int max);

/* Map an RVA to a file offset through the section table. Returns 1 on success. */
int wet_netmeta_rva_to_off(const uint8_t *buf, size_t len, uint32_t rva, size_t *out);

/* A blob from the #Blob heap by index: compressed length, then bytes (II.24.2.4). */
int wet_netmeta_blob(const uint8_t *buf, size_t len, uint32_t idx, const uint8_t **out,
                     size_t *outlen);

/* Param.Sequence for a Param row: 0 means the row describes the RETURN value, 1..n are
 * the parameters in order (II.22). Returns 1 on success. */
int wet_netmeta_param_sequence(const uint8_t *buf, size_t len, uint32_t row, uint32_t *seq);

/* The signature blob behind a method token: MethodDef (0x06) or MemberRef (0x0A).
 * Returns 1 on success. */
int wet_netmeta_method_sig_blob(const uint8_t *buf, size_t len, uint32_t token,
                                const uint8_t **out, size_t *outlen);

/* The blob of a StandAloneSig row (0x11). Returns 1 on success. */
int wet_netmeta_standalonesig_blob(const uint8_t *buf, size_t len, uint32_t row,
                                   const uint8_t **out, size_t *outlen);

/* A NUL-terminated string from the #Strings heap, or "" when out of range. */
const char *wet_netmeta_heap_string(const uint8_t *buf, size_t len, uint32_t idx);

#endif /* WET_NETMETA_H */
