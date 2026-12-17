/* wet_ilvm.h -- public C API for the CIL interpreter (opaque handle).
 *
 * The VM's layout lives in the PRIVATE wet_ilvm_internal.h; this header exposes only the
 * value type, the host function-pointer hook, and the entry points, with a minimal include
 * set (no wet_cil.h / wet_netmeta.h / wb_tagheap.h -- those are implementation details).
 * Consumers that need the VM's fields (the internal tools) include wet_ilvm_internal.h.
 */
#ifndef WET_ILVM_H
#define WET_ILVM_H

#include <stddef.h>
#include <stdint.h>

typedef enum { ILV_VOID = 0, ILV_I4, ILV_I8, ILV_R8, ILV_REF, ILV_ADDR, ILV_RAW } wet_ilv_kind;

typedef struct {
    wet_ilv_kind kind;
    int64_t i;          /* I4 values are kept sign-extended from 32 bits; ILV_REF keeps a
                         * pointer here so dup/pop/branch tests need no second code path */
    double d;
} wet_ilv;

/* On-demand assembly loading: the host hands the VM bytes for the assembly a TypeRef's
 * ResolutionScope names, when it was not already loaded. */
typedef uint8_t *(*wet_asm_fetch)(void *ud, const char *asmname, size_t *len);

/* Opaque: the interpreter state. Defined in wet_ilvm_internal.h. */
typedef struct wet_ilvm wet_ilvm;

/* Register another assembly whose types and methods calls may resolve into. Image 0 is the
 * one the vm was initialised with. Returns the image index (>= 1), or -1 when full.
 * Without this, a `call` into another assembly is refused -- which is the honest boundary
 * for a one-image interpreter, not a limitation to paper over. */
int wet_ilvm_add_image(wet_ilvm *vm, const uint8_t *buf, size_t len);

/* On-demand assembly loading. The CLR resolves a TypeRef through its ResolutionScope and loads the
 * named assembly when it is not already in the AppDomain -- which is how an attribute whose type
 * lives in System.dll can be READ by Microsoft.CSharp when the program never referenced System.dll.
 * A runtime that only looks at the images it was handed can only refuse that read, so it must be
 * able to ask its host for one more file. The host returns a malloc'd copy it does not keep (the
 * VM owns and frees it) and NULL when the assembly cannot be found. */
void wet_ilvm_set_asm_loader(wet_ilvm *vm, wet_asm_fetch fn, void *ud);

/* Execute a MethodDef row with the given arguments. Returns 1 on success; on failure
 * `vm->error` names the reason ("unsupported opcode 0x..", "budget", ...). */
int wet_ilvm_call(wet_ilvm *vm, uint32_t method_row, const wet_ilv *args, int nargs,
                  wet_ilv *result);

/* The escaping exception's full FX Exception.ToString text (for hosts printing an
 * unhandled exception the CLR way). Returns 0 when there is none. */
int wet_ilvm_exc_text(wet_ilvm *vm, char *out, size_t cap);

/* Free the field/type cache and everything the interpreter allocated. Safe to call twice;
 * a vm used after this rebuilds its cache. */
void wet_ilvm_set_asm_path(wet_ilvm *vm, const char *path);
void wet_ilvm_free(wet_ilvm *vm);

#endif /* WET_ILVM_H */