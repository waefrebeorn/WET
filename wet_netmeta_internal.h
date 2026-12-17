/* wet_netmeta_internal.h -- PRIVATE shared declarations for wet_netmeta.c and
 * wet_netmeta_parse.c. Not part of the public API (wet_netmeta.h is): the metadata
 * structures, coded-index tables and index-width helpers both the uncached parser and
 * the accessors use, plus the prototypes of the primitives they call across the
 * translation-unit boundary. */
#ifndef WET_NETMETA_INTERNAL_H
#define WET_NETMETA_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

/* ---- little-endian reads, all bounds checked ------------------------------------ */
int rd_u8(const uint8_t *b, size_t n, size_t o, uint32_t *v);
int rd_u16(const uint8_t *b, size_t n, size_t o, uint32_t *v);
int rd_u32(const uint8_t *b, size_t n, size_t o, uint32_t *v);

/* ---- coded index descriptors ---------------------------------------------------- */

typedef struct {
    uint8_t bits;
    uint8_t ntables;
    uint8_t tables[8];
} wet_coded;

enum {
    T_MODULE = 0x00, T_TYPEREF = 0x01, T_TYPEDEF = 0x02, T_FIELDPTR = 0x03, T_FIELD = 0x04,
    T_METHODPTR = 0x05, T_METHODDEF = 0x06, T_PARAMPTR = 0x07, T_PARAM = 0x08,
    T_INTERFACEIMPL = 0x09, T_MEMBERREF = 0x0A, T_CONSTANT = 0x0B, T_CUSTOMATTRIBUTE = 0x0C,
    T_FIELDMARSHAL = 0x0D, T_DECLSECURITY = 0x0E, T_CLASSLAYOUT = 0x0F, T_FIELDLAYOUT = 0x10,
    T_STANDALONESIG = 0x11, T_EVENTMAP = 0x12, T_EVENTPTR = 0x13, T_EVENT = 0x14,
    T_PROPERTYMAP = 0x15, T_PROPERTYPTR = 0x16, T_PROPERTY = 0x17, T_METHODSEMANTICS = 0x18,
    T_METHODIMPL = 0x19, T_MODULEREF = 0x1A, T_TYPESPEC = 0x1B, T_IMPLMAP = 0x1C,
    T_FIELD_RVA = 0x1D, T_ENCLOG = 0x1E, T_ENCMAP = 0x1F, T_ASSEMBLY = 0x20,
    T_ASSEMBLYPROCESSOR = 0x21, T_ASSEMBLYOS = 0x22, T_ASSEMBLYREF = 0x23,
    T_ASSEMBLYREFPROCESSOR = 0x24, T_ASSEMBLYREFOS = 0x25, T_FILE = 0x26,
    T_EXPORTEDTYPE = 0x27, T_MANIFESTRESOURCE = 0x28, T_NESTEDCLASS = 0x29,
    T_GENERICPARAM = 0x2A, T_METHODSPEC = 0x2B, T_GENERICPARAMCONSTRAINT = 0x2C
};

static const wet_coded CODED_TYPEREF_OR_DEF = {2, 3, {T_TYPEDEF, T_TYPEREF, T_TYPESPEC}};
static const wet_coded CODED_HASCONSTANT = {2, 3, {T_FIELD, T_PARAM, T_PROPERTY}};
static const wet_coded CODED_HASFIELDMARSHAL = {1, 2, {T_FIELD, T_PARAM}};
static const wet_coded CODED_HASDECLSECURITY = {2, 3, {T_TYPEDEF, T_METHODDEF, T_ASSEMBLY}};
static const wet_coded CODED_MEMBERREFPARENT = {3, 4, {T_TYPEDEF, T_TYPEREF, T_MODULE, T_METHODDEF}};
static const wet_coded CODED_HASSEMANTICS = {1, 2, {T_EVENT, T_PROPERTY}};
static const wet_coded CODED_METHODDEF_OR_REF = {1, 2, {T_METHODDEF, T_MEMBERREF}};
static const wet_coded CODED_MEMBERFORWARDED = {1, 2, {T_FIELD, T_METHODDEF}};
static const wet_coded CODED_IMPLEMENTATION = {2, 3, {T_FILE, T_ASSEMBLYREF, T_EXPORTEDTYPE}};
static const wet_coded CODED_CUSTOMATTRIBUTETYPE = {3, 2, {T_METHODDEF, T_MEMBERREF}};
static const wet_coded CODED_TYPEORMETHODDEF = {1, 2, {T_TYPEDEF, T_METHODDEF}};
/* ResolutionScope is its own coded index (II.24.2.6): 2 tag bits over Module, ModuleRef,
 * AssemblyRef, TypeRef. Reusing MemberRefParent's width here is wrong -- it has 3 tag
 * bits, so with enough MemberRef rows it becomes 4 bytes and shifts every TypeRef name. */
static const wet_coded CODED_RESOLUTIONSCOPE = {2, 4, {T_MODULE, T_MODULEREF, T_ASSEMBLYREF, T_TYPEREF}};

/* HasCustomAttribute has 22 candidate tables (II.22). Only its WIDTH matters here, so
 * the list is truncated to the first eight and the width rule is applied over all 22
 * separately in hca_wid(). */
static const uint8_t HCA_TABLES[22] = {
    T_METHODDEF, T_FIELD,  T_TYPEREF,     T_TYPEDEF,   T_PARAM,      T_INTERFACEIMPL,
    T_MEMBERREF, T_MODULE, T_DECLSECURITY, T_PROPERTY, T_EVENT,      T_STANDALONESIG,
    T_MODULEREF, T_TYPESPEC, T_ASSEMBLY,  T_ASSEMBLYREF, T_FILE,    T_EXPORTEDTYPE,
    T_MANIFESTRESOURCE, T_GENERICPARAM,   T_GENERICPARAMCONSTRAINT, T_METHODSPEC};

/* ---- table parsing -------------------------------------------------------------- */

typedef struct {
    uint32_t nrows[64];
    size_t rowsize[64];
    size_t off[64];
    int wide_str, wide_guid, wide_blob;
    const uint8_t *str, *blob, *guid, *us;
    size_t strsz, blobsz, guidsz, ussz;
} deftables;

/* ---- PE + CLI header ------------------------------------------------------------ */

/* ---- PE + CLI header ------------------------------------------------------------ */

typedef struct { uint32_t va, vsize, rawptr, rawsize; } pesec;

/* Index widths: the parser's row layout and the accessors' row reads share them. */
size_t idxsz(const deftables *d, int t);
size_t codedsz(const deftables *d, const wet_coded *c);
size_t hca_wid(const deftables *d);

/* Map an RVA to a file offset through the section table (also used by the entry-point
 * and resources readers in wet_netmeta.c). */
int rva_to_off(const pesec *secs, int nsec, uint32_t rva, size_t filesz, size_t *out);

typedef struct {
    deftables d;
    const uint8_t *tbl;
    size_t tblsz;
    const uint8_t *buf;
    size_t len;
    uint16_t machine;
    uint32_t nstreams;
} netimg;

/* The uncached parse: fills img and returns 1 on success, 0 with a reason in *why. */
int net_parse(const uint8_t *b, size_t n, netimg *img, const char **why);
const netimg *net_load(const uint8_t *b, size_t n, const char **why);
void net_cache_clear_last(void);
const char *heap_str(const netimg *img, uint32_t idx);
uint32_t rd_idx(const uint8_t *tbl, size_t sz, size_t o, int wide, int *ok);
void copy_name(char *dst, size_t cap, const char *src);
#endif /* WET_NETMETA_INTERNAL_H */
