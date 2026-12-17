/* wet_ilvm_intr.c -- the runtime's own members that exist as InternalCalls with no IL.
 *
 * The array accessors (Get/Set/Address/Rank/Length/GetLength/Clear on the runtime's own array
 * representation), String.FastAllocateString (the BCL's own string allocation, which only the
 * runtime can do) and System.Environment.GetResourceString (a key looked up in every loaded
 * image's .resources stream) are implemented here: the BCL calls them natively and this runtime
 * answers them directly instead of running IL for them.
 *
 * Array.Copy and Array.InternalCreate stay in wet_ilvm.c: they copy struct values and mint an
 * array from a type handle, which needs the interpreter's type-handle unwrapper and element
 * kind/size walkers.
 *
 * wet_ilvm.c keeps the interpreter loop, the BCL type implementations and the reflection
 * surface. The object/array primitives these members share -- obj_of, mdarr_index, addr_of,
 * obj_new, ref_of, mk_str, is_str -- and intrin_raise stay in wet_ilvm.c, where the
 * interpreter loop uses them, and are declared in wet_ilvm_internal.h so both modules are
 * one definition each.
 */

#include <stdio.h>
#include <string.h>

#include "wet_ilvm_internal.h"

/* ---- the runtime's own array members -------------------------------------------------
 * `int32[0...,0...]::Get/Set/.ctor` are InternalCalls on a type with no metadata row, so they
 * are keyed under "<array>". argv[0] is the array (hasthis), then the indices.
 */
int i_arr_get(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) return intrin_raise(vm, rt, "System.NullReferenceException");
    int rank = nargs - 1;              /* argv[0] is the array; the rest are indices */
    int64_t k = mdarr_index(vm, arr, &a[1], rank);
    if (k < 0) return intrin_raise(vm, rt, "System.IndexOutOfRangeException");
    *out = arr->v[k];
    if (wet_tr())
        fprintf(stderr, "[arrget] ek=0x%02X rank=%d k=%lld slotkind=%d slotrow=%u\n",
                (unsigned)arr->ek, rank, (long long)k, (int)out->kind,
                obj_of(out) ? obj_of(out)->type_row : 0);
    return 1;
}

int i_arr_set(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    (void)out;
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) return intrin_raise(vm, rt, "System.NullReferenceException");
    int rank = nargs - 2;              /* argv[0] the array, argv[nargs-1] the value */
    if (rank < 1) { fail(vm, "array Set with no index"); return 0; }
    int64_t k = mdarr_index(vm, arr, &a[1], rank);
    if (k < 0) return intrin_raise(vm, rt, "System.IndexOutOfRangeException");
    arr->v[k] = a[nargs - 1];
    if (wet_tr())
        fprintf(stderr, "[arrset] ek=0x%02X rank=%d k=%lld valkind=%d valrow=%u valn=%d\n",
                (unsigned)arr->ek, rank, (long long)k, (int)arr->v[k].kind,
                obj_of(&arr->v[k]) ? obj_of(&arr->v[k])->type_row : 0,
                obj_of(&arr->v[k]) ? obj_of(&arr->v[k])->n : 0);
    return 1;
}

int i_arr_clear(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)out;
    if (n < 3) { fail(vm, "Array.Clear with fewer than three arguments"); return 0; }
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "Array.Clear on something that is not an array"); return 0; }
    int64_t idx = as_i(&a[1]), len = as_i(&a[2]);
    if (idx < 0 || len < 0 || idx + len > arr->n) {
        fail(vm, "Array.Clear range outside the array");
        return 0;
    }
    for (int64_t i = idx; i < idx + len; i++) {
        memset(&arr->v[i], 0, sizeof arr->v[i]);
        arr->v[i].kind = ILV_REF;
    }
    (void)rt;
    return 1;
}

int i_arr_rank(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    (void)rt; (void)nargs;
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "Rank on a non-array"); return 0; }
    out->kind = ILV_I4;
    out->i = (arr->rank > 1) ? arr->rank : 1;
    return 1;
}

int i_arr_getlength(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    (void)nargs;
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "GetLength on a non-array"); return 0; }
    int64_t d = as_i(&a[1]);
    int rank = (arr->rank > 1) ? arr->rank : 1;
    if (d < 0 || d >= rank) return intrin_raise(vm, rt, "System.IndexOutOfRangeException");
    out->kind = ILV_I4;
    out->i = (arr->dims && rank > 1) ? arr->dims[d] : arr->n;
    return 1;
}

int i_arr_length(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    (void)rt; (void)nargs;
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) { fail(vm, "Length on a non-array"); return 0; }
    out->kind = ILV_I4;
    out->i = arr->n;              /* the TOTAL element count, as System.Array.Length is */
    return 1;
}

int i_arr_address(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int nargs, wet_ilv *out) {
    /* `m[1,2] = 7` on a multi-dimensional array compiles to `::Address(i,j)` followed by
     * stind.i4, so the address has to exist. It does: an array element IS a wet_ilv slot, which
     * is exactly what ILV_ADDR points at (see addr_of), so a byref into an array is the same
     * representation as a byref to a field or a local -- no new value kind and no raw bytes. */
    wobj *arr = obj_of(&a[0]);
    if (!arr || arr->kind != WOBJ_ARR) return intrin_raise(vm, rt, "System.NullReferenceException");
    int rank = nargs - 1;
    int64_t k = mdarr_index(vm, arr, &a[1], rank);
    if (k < 0) return intrin_raise(vm, rt, "System.IndexOutOfRangeException");
    *out = addr_of(&arr->v[k]);
    return 1;
}

/* String.FastAllocateString(int): the BCL's own string allocation, `internal static`, called
 * by mscorlib's IL wherever a string is built (FormatHelper's StringBuilder, Exception's
 * message assembly). It is an InternalCall because only the runtime can make a String object,
 * which is exactly what this is; the characters are zero until the caller writes them, as the
 * CLR leaves them. */
int i_str_fastalloc(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    int64_t len = as_i(&a[0]);
    if (len < 0) return intrin_raise(vm, rt, "System.OutOfMemoryException");
    if (len > STR_MAX) { fail(vm, "FastAllocateString longer than the intrinsic buffer"); return 0; }
    wobj *s = obj_new(vm, rt, WOBJ_STR, 0, (int32_t)len, 0);
    if (!s) { fail(vm, "out of memory"); return 0; }
    *out = ref_of(s);
    return 1;
}

/* ---- System.Environment.GetResourceString ------------------------------------------
 * The BCL builds default exception messages out of mscorlib's embedded .resources stream
 * ("Specified argument was out of the range of valid values."), so a program that throws
 * `new ArgumentOutOfRangeException("x")` refused at GetResourceFromDefault -- an InternalCall
 * with no IL anywhere. The stream is in the image, so the answer is the image's own text.
 *
 * The key is looked up in every loaded image, because the caller may be mscorlib's IL asking
 * about its own resources. A key that is in no image is refused BY NAME rather than answered
 * with an empty string, and a stream that cannot be read is reported as that, not as "missing".
 */
int i_env_resstring(wet_ilvm *vm, wet_rt *rt, wet_ilv *a, int n, wet_ilv *out) {
    (void)n;
    if (!is_str(&a[0])) {
        fail(vm, "Environment.GetResourceString with a non-string key: this intrinsic does not "
                 "dispatch ToString");
        return 0;
    }
    const wobj *s = obj_of(&a[0]);
    char key[512];
    if (s->n < 0 || (size_t)s->n >= sizeof key) {
        fail(vm, "Environment.GetResourceString with a key longer than 511 characters");
        return 0;
    }
    for (int32_t i = 0; i < s->n; i++) key[i] = (char)(s->v[i].i & 0x7F);
    key[s->n] = 0;
    char val[2048];
    int unreadable = 0;
    for (int k = 0; k < vm->nimg; k++) {
        const uint8_t *b = (k == vm->cur) ? vm->buf : vm->img[k].buf;
        size_t bl = (k == vm->cur) ? vm->len : vm->img[k].len;
        if (!b) continue;
        int r = wet_netmeta_resource_string(b, bl, key, val, sizeof val);
        if (r == 1) {
            int len = (int)strlen(val);
            int64_t u[2048];
            for (int i = 0; i < len; i++) u[i] = (unsigned char)val[i];
            *out = mk_str(vm, rt, u, len);
            return 1;
        }
        if (wet_env_flag("WET_RSTR"))
            fprintf(stderr, "[rstr] key='%s' img=%d r=%d\n", key, k, r);
        if (r < 0) unreadable = 1;
    }
    if (unreadable) {
        fail(vm, "Environment.GetResourceString: a loaded image has a resource stream this "
                 "reader cannot parse (not a RuntimeResourceSet, or truncated)");
        return 0;
    }
    /* A key that is in no loaded image answers NULL, which is what the reference does: the
     * intrinsic is the native `Environment.GetResourceString`, whose documented answer for a
     * missing key is null, and the framework's own callers fall back to the exception type's
     * default message. MEASURED: mscorlib.resources does not contain "Arg_OutOfMemoryException"
     * at all (the string is absent from the 353031-byte blob), so a refusal here would refuse a
     * question the BCL answers with null. */
    if (wet_env_flag("WET_RSTR"))
        fprintf(stderr, "[rstr] key='%s' missing in every image -> null\n", key);
    memset(out, 0, sizeof *out);
    out->kind = ILV_REF;
    out->i = 0;
    return 1;
}

