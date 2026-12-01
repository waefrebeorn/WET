/* wet_clilayout.h -- managed size and alignment of types (ECMA-335 I.8.6.1.2).
 *
 * This is the phase before value types can be stored: a struct field cannot be laid out until
 * its size is known, and a size needs the field's *signature*, not just its name. The rules
 * implemented here are the sequential case -- fields in declaration order, each at its natural
 * alignment, the whole rounded up to the struct's alignment -- which is what the CLR uses for
 * every blittable struct.
 *
 * The oracle is `Marshal.SizeOf` on the same struct in a C# fixture, so this is only claimed
 * for structs whose fields are all blittable primitives, references or nested structs of the
 * same kind. bool/char marshal differently from their managed size (4 and 4, against 1 and 2)
 * so a struct holding them is refused rather than reported with a number that would not match.
 */
#ifndef WET_CLILAYOUT_H
#define WET_CLILAYOUT_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int size;         /* managed size in bytes                          */
    int align;        /* natural alignment                              */
    int is_value;     /* 1 for a value type, 0 for a reference type     */
    int refused;      /* 1 when no honest answer exists; see why[]      */
    int marshal_differs;  /* 1 when a bool/char field makes Marshal.SizeOf a different
                           * question from this one (managed size) */
    char why[96];
} wet_layout;

/* Layout of a FieldDef row's type (reads its #Blob signature). 1 on success. */
int wet_layout_field(const uint8_t *buf, size_t len, uint32_t field_row, wet_layout *out);

/* Layout of a TypeDef row as a value: its instance fields in declaration order, or 8 bytes and
 * is_value=0 when it is a reference type. 1 on success (check out->refused). */
int wet_layout_type(const uint8_t *buf, size_t len, uint32_t typedef_row, wet_layout *out);

/* 1 when the TypeDef is a value type (extends System.ValueType or System.Enum from outside
 * this image), 0 otherwise. */
int wet_layout_is_value_type(const uint8_t *buf, size_t len, uint32_t typedef_row);

#endif /* WET_CLILAYOUT_H */
