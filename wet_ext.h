/* wet_ext.h -- the seams the gap modules plug into.
 *
 * docs/wet-modules.md groups the 183 refusals into eight classes; this header is the cut between the
 * dispatcher and the modules that will own each class. Nothing here changes behaviour yet: it fixes
 * the signatures so the extraction is mechanical, and so a module can be written and tested against a
 * seam instead of against 20k lines.
 *
 * The one rule every entry point shares: an answer is yes, no, or unknown, and unknown is NEVER
 * collapsed into no. Three separate bugs in the cast path came from that collapse, and one of them
 * (a `TKey[]` with an unbound element answered "no") printed dictionary keys as control characters.
 */
#ifndef WET_EXT_H
#define WET_EXT_H

#include <stdint.h>
#include <stddef.h>

struct wet_ilvm;
struct wet_rt;
struct wobj;
typedef struct wet_ilv wet_ilv;

/* ---- wet_cast.c: one cast decision (classes 3 and 4) ---------------------- */
enum { WET_CAST_NO = 0, WET_CAST_YES = 1, WET_CAST_UNKNOWN = -1 };

typedef struct {
    char why[192];      /* printed verbatim by a refusal: it names what was READ, never what was hoped */
    uint32_t token;     /* the target, as written in the IL */
    uint32_t own_row;   /* the receiver's type row, 0 when it has none */
    int8_t own_img;
} wet_cast_why;

/* Decide `o is <token>`: YES, NO or UNKNOWN. A NO is an answer (isinst -> null, castclass ->
 * InvalidCastException); UNKNOWN is a refusal that must say why in `w->why`. */
int wet_cast_decide(struct wet_ilvm *vm, struct wobj *o, uint32_t token, wet_cast_why *w);

/* ---- wet_refl.c: member objects (class 1, 57 programs) ------------------- */
enum { WET_MEMBER_METHOD = 1, WET_MEMBER_FIELD, WET_MEMBER_PROPERTY,
       WET_MEMBER_EVENT, WET_MEMBER_CTOR, WET_MEMBER_TYPE };

/* One shape for every MemberInfo the runtime hands out, so Name/DeclaringType/MemberType/Equals/print
 * all answer from the same fields. Producer/consumer split keeps Type.GetMethods honest: it can only
 * return members the metadata actually has. */
typedef struct {
    int kind;               /* WET_MEMBER_* */
    uint32_t type_row;      /* declaring type */
    int8_t type_img;
    uint32_t row;           /* MethodDef / FieldDef / Property / Event row, 0 for a type */
    uint32_t sig;           /* signature blob index, 0 when the table has none */
    char name[128];         /* read from metadata, never synthesised */
} wet_member_desc;

int wet_member_list(struct wet_ilvm *vm, struct wet_rt *rt, uint32_t type_row, int8_t type_img,
                    int want_kind, const char *name_filter, int nargs,
                    wet_member_desc *out, int cap);
int wet_member_object(struct wet_ilvm *vm, struct wet_rt *rt, const wet_member_desc *d, wet_ilv *out);

/* ---- wet_native.c: InternalCall surface (class 2, 19 programs) ----------- */
/* kind describes the answer, so a native can never return a shape its signature does not have. */
enum { WET_NAT_I4 = 1, WET_NAT_I8, WET_NAT_R8, WET_NAT_REF, WET_NAT_VOID, WET_NAT_BOOL };

typedef struct {
    int kind;
    int64_t i;
    double d;
    const char *ref_name;   /* WET_NAT_REF: a known name or NULL for null */
} wet_native_result;

/* Answer a native by name. 1 = answered, 0 = not this table's (keeps today's refusal), -1 = the
 * native exists but this runtime cannot answer it honestly, with `why` filled in. */
int wet_native_call(struct wet_ilvm *vm, struct wet_rt *rt, const char *type, const char *name,
                    int nargs, const wet_ilv *argv, wet_native_result *out, char *why, size_t whycap);

/* ---- wet_arr.c: array model (class 8, part) ------------------------------ */
/* The index a call actually passed: `Array.GetValue(i)` on a one-dimensional array is `i`, and on a
 * rank-2 array it is `i + j*GetLength(0)` in this model's row-major layout. Centralising it is what
 * stops "an array index outside its bounds" from a call that passed a valid index. */
int64_t wet_arr_index(struct wet_ilvm *vm, struct wobj *arr, const wet_ilv *idx, int nidx);

#endif /* WET_EXT_H */
