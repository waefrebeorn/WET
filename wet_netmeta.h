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
    uint32_t fields_first;        /* first FieldDef row */
    uint32_t fields_last;         /* last FieldDef row (inclusive), 0 when none */
} wet_netmeta_type;

/* A FieldDef row (II.22.15: Flags, Name, Signature). 0x0010 marks a static field and
 * 0x0040 a literal; the object model needs at least those two. */
typedef struct {
    uint32_t row;
    uint32_t flags;
    uint32_t sig_idx;
    char name[WET_NET_NAME_MAX];
} wet_netmeta_field;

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

/* Drop the parse-cache entry for a buffer that is about to be freed (see wet_netmeta.c). */
void wet_netmeta_cache_forget(const uint8_t *buf);

/* Fill up to `max` TypeDef rows starting at 1. Returns the number written, or -1. */
int wet_netmeta_types(const uint8_t *buf, size_t len, wet_netmeta_type *out, int max);
/* The same table, computed once per buffer (see wet_netmeta.c). Never free the pointer. */
int wet_netmeta_types_cached(const uint8_t *buf, size_t len, const wet_netmeta_type **out);
const wet_netmeta_type *wet_netmeta_types_get(const uint8_t *buf, size_t len);
int wet_netmeta_find_type(const uint8_t *buf, size_t len, const char *ns, const char *nm, uint32_t *row_out);
void wet_netmeta_reset_caches(void);

/* Fill up to `max` MethodDef rows belonging to `type`. Returns the number written, or -1. */
int wet_netmeta_methods(const uint8_t *buf, size_t len, const wet_netmeta_type *type,
                        wet_netmeta_method *out, int max);

/* One TypeDef row and one MethodDef row by number (a delegate carries a MethodDef row; an
 * override walk holds a base type's row). */
int wet_netmeta_type_at(const uint8_t *buf, size_t len, uint32_t row, wet_netmeta_type *out);
int wet_netmeta_method_at(const uint8_t *buf, size_t len, uint32_t row, wet_netmeta_method *out);
/* The method name's bytes inside the image buffer (NUL-terminated), or NULL. */
const char *wet_netmeta_method_name_ptr(const uint8_t *buf, size_t len, uint32_t row);

/* The type's full name as the CLR spells it, which differs from token_name for a NESTED type:
 * "App+MyClass", not "MyClass" -- NestedClass (0x29) is the only place that says which type
 * encloses which. */
int wet_netmeta_type_full_name(const uint8_t *buf, size_t len, uint32_t row, char *out, size_t cap);

/* The assembly's entry point from the CLI header's EntryPointToken: fills the FULL name of the type
 * that owns it and the method name. 1 on success, 0 when the image has no managed entry point, -1
 * when the headers cannot be read. A program need not call its entry `Program.Main`. */
int wet_netmeta_entry_point(const uint8_t *buf, size_t len, char *type_full, size_t tcap,
                            char *method, size_t mcap, uint32_t *method_row);

/* FieldRVA for a Field row: the RVA of that field's initial data blob. 1 on success, 0 when the
 * field has no blob (most fields do not) or the table is missing. */
int wet_netmeta_field_rva(const uint8_t *buf, size_t len, uint32_t field_row, uint32_t *rva);
/* The field's Signature blob: where its type, and any modreq/modopt, actually live. */
int wet_netmeta_field_sig_blob(const uint8_t *buf, size_t len, uint32_t field_row,
                               const uint8_t **out, size_t *outn);
/* The field's own name, straight from its FieldDef row. */
int wet_netmeta_field_name(const uint8_t *buf, size_t len, uint32_t field_row,
                           char *out, size_t outn);

/* Map an RVA to a file offset through the section table. Returns 1 on success. */
int wet_netmeta_rva_to_off(const uint8_t *buf, size_t len, uint32_t rva, size_t *out);

/* The CLI header's Resources directory (II.24.2.3 entry 2). Returns 0 when the image carries
 * none. `wet_netmeta_resource_string` answers a key from the RuntimeResourceSet stream: 1 found,
 * 0 not in this image, -1 unreadable (a corrupt or unexpected stream, said out loud). */
int wet_netmeta_resources(const uint8_t *buf, size_t len, uint32_t *rva, uint32_t *size);
int wet_netmeta_manifest_resource_count(const uint8_t *buf, size_t len);
int wet_netmeta_manifest_resource(const uint8_t *buf, size_t len, uint32_t row,
                                  uint32_t *roff, uint32_t *flags, char *name, size_t cap,
                                  uint32_t *impl_tag, uint32_t *impl_row);
uint32_t wet_netmeta_manifest_resource_find(const uint8_t *buf, size_t len, const char *name);

int wet_netmeta_resource_string(const uint8_t *buf, size_t len, const char *key, char *out,
                                size_t cap);

/* A blob from the #Blob heap by index: compressed length, then bytes (II.24.2.4). */
int wet_netmeta_blob(const uint8_t *buf, size_t len, uint32_t idx, const uint8_t **out,
                     size_t *outlen);

/* Param.Sequence for a Param row: 0 means the row describes the RETURN value, 1..n are
 * the parameters in order (II.22). Returns 1 on success. */
int wet_netmeta_param_sequence(const uint8_t *buf, size_t len, uint32_t row, uint32_t *seq);
/* A Param row's name and flags. Returns 1 when the row exists. */
int wet_netmeta_param_at(const uint8_t *buf, size_t len, uint32_t row, char *name, size_t cap,
                         uint32_t *flags, uint32_t *seq);

/* One PROPERTY of a TypeDef: the three tables that describe a property (II.22.34: Property 0x17
 * plus PropertyMap 0x15 for the owning run, MethodSemantics 0x18 for get_/set_). `blob` is the
 * PropertySig index in the blob heap; `getter`/`setter` are MethodDef rows, 0 when absent. */
typedef struct {
    uint32_t row, flags, blob, getter, setter;
    char name[WET_NET_NAME_MAX];
} wet_netmeta_prop;

/* The properties of TypeDef row `typedef_row`, in table order. Returns 1 on success (including a
 * type with none), 0 on a parse failure. */
int wet_netmeta_props_of_type(const uint8_t *buf, size_t len, uint32_t typedef_row,
                              wet_netmeta_prop *out, int cap, int *n_out);
/* ONE Property row (0x17) with its MethodSemantics, by row number. */
/* An EVENT (EventMap 0x12 + Event 0x14, II.22.12/II.22.14). Its add/remove/fire methods come from
 * MethodSemantics with HasSemantics tag 0 (tag 1 is a property), flags 0x0008/0x0010/0x0020. */
typedef struct {
    uint32_t row;
    uint32_t flags;               /* EventAttributes */
    uint32_t add, rem, fire;      /* MethodDef rows, 0 when the run does not have one */
    char name[WET_NET_NAME_MAX];
} wet_netmeta_event;

int wet_netmeta_events_of_type(const uint8_t *buf, size_t len, uint32_t typedef_row,
                               wet_netmeta_event *out, int cap, int *n_out);
int wet_netmeta_event_at(const uint8_t *buf, size_t len, uint32_t erow, wet_netmeta_event *out);
int wet_netmeta_prop_at(const uint8_t *buf, size_t len, uint32_t prow, wet_netmeta_prop *out);
/* The type a PropertySig names (the getter's return type), as a readable name. */
int wet_netmeta_prop_type_name(const uint8_t *buf, size_t len, uint32_t blobidx, char *out,
                               size_t cap);

/* The signature blob behind a method token: MethodDef (0x06) or MemberRef (0x0A).
 * Returns 1 on success. */
int wet_netmeta_method_sig_blob(const uint8_t *buf, size_t len, uint32_t token,
                                const uint8_t **out, size_t *outlen);

/* The blob of a StandAloneSig row (0x11). Returns 1 on success. */
int wet_netmeta_standalonesig_blob(const uint8_t *buf, size_t len, uint32_t row,
                                   const uint8_t **out, size_t *outlen);

/* A MethodSpec row (0x2B): the generic method it instantiates and the instantiation blob.
 * `method_tok` comes back as a MethodDef (0x06...) or MemberRef (0x0A...) token, ready to be
 * resolved again; `inst` points at the GenArg* list that binds the method's `!!T`s. */
int wet_netmeta_methodspec(const uint8_t *buf, size_t len, uint32_t row,
                           uint32_t *method_tok, const uint8_t **inst, size_t *instlen);

/* An explicit interface implementation: find the MethodImpl row (0x19) whose Class is
 * `class_row` and whose MethodDeclaration is `decl_tok` (a MethodDef token), and return its
 * MethodBody token. Returns 1 on a match. `IFace.Do(x) { }` is emitted this way: the body's
 * metadata name is `Ns.IFace.Do`, so a lookup by the interface method's name cannot find it. */
int wet_netmeta_methodimpl_body(const uint8_t *buf, size_t len, uint32_t class_row,
                                uint32_t decl_tok, uint32_t *body_tok);

/* The simple names of the assemblies this image REFERENCES (table 0x23 AssemblyRef), in row
 * order, so a loader can open the assemblies a program actually names instead of guessing.
 * Returns the number stored; `cap` bounds it. */
int wet_netmeta_assembly_name(const uint8_t *buf, size_t len, char *out, size_t cap);
/* The ModuleDef row's Name (the module's file name, e.g. "test-513.exe"): what
 * RuntimeAssembly._GetModule compares its argument against. */
int wet_netmeta_module_name(const uint8_t *buf, size_t len, char *out, size_t cap);
/* The assembly's PublicKey blob from its own Assembly row (see the .c for the columns). 0 when the
 * assembly carries none, with *n = 0 -- Assembly.GetPublicKey answers null then. */
int wet_netmeta_assembly_publickey(const uint8_t *buf, size_t len, uint8_t *out, size_t cap,
                                   size_t *n);
/* Major, Minor, Build, Revision from the Assembly row (each a u16 behind HashAlgId). */
int wet_netmeta_assembly_versions(const uint8_t *buf, size_t len, uint16_t *maj, uint16_t *min,
                                  uint16_t *bld, uint16_t *rev);
/* The assembly's Culture column; "neutral" (a zero index) answers an empty string. */
int wet_netmeta_assembly_culture(const uint8_t *buf, size_t len, char *out, size_t cap);
/* The Assembly row's HashAlgId (its first column). */
int wet_netmeta_assembly_hashalg(const uint8_t *buf, size_t len, uint32_t *alg);
/* The Assembly row's Flags column (AssemblyNameFlags). */
int wet_netmeta_assembly_flags(const uint8_t *buf, size_t len, uint32_t *fl);
/* (major << 16) | minor from the #~ stream header -- what Module.MDStreamVersion answers (the root's
 * version is a different number: 1.1 against the stream's 2.0). */
int wet_netmeta_mdstream_version(const uint8_t *buf, size_t len, uint32_t *ver);
/* PortableExecutableKinds and ImageFileMachine for an image (Module.GetPEKind). */
int wet_netmeta_pe_kind(const uint8_t *buf, size_t len, uint32_t *kind, uint32_t *machine);

/* The assembly DISPLAY name (`Assembly.FullName`): "Name, Version=M.m.b.r, Culture=neutral,
 * PublicKeyToken=null", exactly the shape the CLR prints. Returns 0 when the manifest declares a
 * PUBLIC KEY, because the token is SHA1 of it and that hash is not modelled here -- a refusal
 * instead of a plausible wrong token. */
int wet_netmeta_assembly_fullname(const uint8_t *buf, size_t len, char *out, size_t cap);
int wet_netmeta_typeref_asm(const uint8_t *buf, size_t len, uint32_t row, char *out,
                            size_t cap);
int wet_netmeta_asmrefs(const uint8_t *buf, size_t len, char names[][WET_NET_NAME_MAX], int cap);

/* How many generic parameters a TypeDef row (0x2A GenericParam, Owner tag 0) declares: 0 for a
 * non-generic type, N for `List`1`-style arity. This is what `Type.IsGenericType` turns on. */
int wet_netmeta_type_generic_params(const uint8_t *buf, size_t len, uint32_t typedef_row);

/* One generic parameter (0x2A GenericParam) as the reflection surface needs it: its NAME, the
 * ROW it occupies (GenericParamConstraint points at the row, not at an index), its Number and its
 * flags (variance in the low two bits, special constraints above). */
typedef struct {
    char     name[WET_NET_NAME_MAX];
    uint32_t row;
    uint16_t number;
    uint16_t flags;
} wet_netmeta_gparam;

/* The generic parameters of a TypeDef (`kind` 0) or a MethodDef (`kind` 1), in Number order --
 * row order is what the writer emitted, and that is an accident of one compiler, not of the
 * format. Returns the count, filling up to `cap` entries. */
int wet_netmeta_generic_params(const uint8_t *buf, size_t len, int kind, uint32_t owner_row,
                               wet_netmeta_gparam *out, int cap);

/* One GenericParam row decoded directly: owner kind (0 = TypeDef, 1 = MethodDef), owner row and
 * the parameter's Number. `ContainsGenericParameters` over a parameter handle needs the Number
 * to consult the live binding frames -- the row alone does not say which position it is. */
int wet_netmeta_generic_param_row(const uint8_t *buf, size_t len, uint32_t gparam_row,
                                  int *kind, uint32_t *owner_row, uint16_t *number);

/* The constraints of the generic parameter at GenericParam row `gpr`, as metadata tokens (0x02
 * TypeDef / 0x01 TypeRef / 0x1B TypeSpec). This is what
 * `Type.GetGenericParameterConstraints()` answers with. */
int wet_netmeta_generic_constraints(const uint8_t *buf, size_t len, uint32_t gpr,
                                    uint32_t *toks, int cap);

/* Which METHOD owns a Param row, and that parameter's Sequence number (0 = the return value).
 * Param rows carry no owner: the MethodDef's ParamList names the FIRST row of its block, and the
 * block runs to the next method's ParamList. Returns 1 on success. */
int wet_netmeta_param_owner(const uint8_t *buf, size_t len, uint32_t param_row, uint32_t *method_row,
                            int *seq);

/* One generic parameter, read by the GenericParam ROW -- the identity a Type object for a
 * parameter carries, because a parameter has no TypeDef row to be named by. */
int wet_netmeta_gparam_row(const uint8_t *buf, size_t len, uint32_t row, wet_netmeta_gparam *out);

/* The owner of a GenericParam row: *kind 0 = TypeDef, 1 = MethodDef; *owner_row its row. */
int wet_netmeta_gparam_owner(const uint8_t *buf, size_t len, uint32_t row, int *kind,
                             uint32_t *owner_row);

/* The interfaces a TypeDef row (0x09 InterfaceImpl) declares, as raw metadata tokens
 * (0x02 TypeDef / 0x01 TypeRef / 0x1B TypeSpec -- an interface instantiation). Returns the count
 * and fills up to `cap` tokens; a count larger than `cap` means only `cap` were stored. */
int wet_netmeta_interfaces(const uint8_t *buf, size_t len, uint32_t class_row,
                           uint32_t *toks, int cap);

/* The generic parameters an OPEN generic type answers in brackets, as `Type.ToString()` spells
 * them: a comma-joined list of the NAMES ("T,U"), outermost declaring type first, because
 * `typeof(Foo<>.Bar<>)` prints "Foo`1+Bar`1[T,U]" -- the nested type's list is its own
 * parameters appended to the enclosing type's. Returns the count, or 0 when the row declares
 * none. `Name`/`FullName` do NOT carry this list; only ToString does. */
int wet_netmeta_open_type_args(const uint8_t *buf, size_t len, uint32_t typedef_row,
                               char *out, size_t cap);

/* The FLAGS of one type parameter, by its Number (`GenericParam`, II.22.20): the variance is
 * `flags & 3` -- 1 Covariant (`out`), 2 Contravariant (`in`) -- and the special constraints are
 * 0x1C. -1 when the type declares no such parameter. An instantiation test that ignores this
 * reads `IIn<in T>` and `IOut<out T>` as the same question and answers both `true`. */
int wet_netmeta_type_param_flags(const uint8_t *buf, size_t len, uint32_t typedef_row, int index);

/* The signature blob of a TypeSpec row (0x1B). `constrained. !!T` names its type through one:
 * the blob begins with ELEMENT_TYPE_MVAR, not with a TypeDef handle. */
int wet_netmeta_typespec_blob(const uint8_t *buf, size_t len, uint32_t row,
                              const uint8_t **out, size_t *outlen);

/* A NUL-terminated string from the #Strings heap, or "" when out of range. */
const char *wet_netmeta_heap_string(const uint8_t *buf, size_t len, uint32_t idx);

/* ---- the object model's half of the reader -------------------------------------- */

/* FieldDef rows owned by a type. Returns the number written, or -1. */
int wet_netmeta_fields(const uint8_t *buf, size_t len, const wet_netmeta_type *type,
                       wet_netmeta_field *out, int max);

/* The TypeDef row a type extends, or 0 when it extends nothing or a type outside this
 * image. Only the TypeDef tag resolves: an external base would need another assembly. */
uint32_t wet_netmeta_type_extends(const uint8_t *buf, size_t len, uint32_t typedef_row);
uint32_t wet_netmeta_type_extends_open(const uint8_t *buf, size_t len, uint32_t typedef_row);
/* The Extends column as written, TAG INCLUDED (0=TypeDef row, 1=TypeRef, 2=TypeSpec), so a
 * generic base (`class B<T2> : A<T2>`) can be followed with the arguments it was instantiated
 * with. `wet_netmeta_type_extends` answers 0 for that case on purpose (it wants a TypeDef row);
 * a base-chain walk that must SUBSTITUTE `!n` needs the TypeSpec, and nothing else exposes it. */
uint32_t wet_netmeta_type_extends_tok(const uint8_t *buf, size_t len, uint32_t typedef_row);

/* One TypeDef row by number (the list form reads every row; an enum's literal table needs one). */
int wet_netmeta_type_row(const uint8_t *buf, size_t len, uint32_t row, wet_netmeta_type *out);

/* A Field's integer constant from table 0x0B. Returns 1 and the value; enum literals are the
 * only place a name and a value live in the same place. */
int wet_netmeta_field_constant(const uint8_t *buf, size_t len, uint32_t field_row, uint8_t *etype,
                               int64_t *value);
/* A FIELD's constant, raw blob (HasConstant tag 0). `field_constant` decodes integers only. */
int wet_netmeta_field_constant_raw(const uint8_t *buf, size_t len, uint32_t field_row, uint8_t *etype,
                                   const uint8_t **bp_out, size_t *bn_out);
/* A PARAMETER's constant from table 0x0B (HasConstant tag 1). Returns 1 and the element type plus
 * the raw blob; `[DefaultParameterValue(1)]` lives here and nowhere else. */
int wet_netmeta_param_constant(const uint8_t *buf, size_t len, uint32_t param_row, uint8_t *etype,
                               const uint8_t **bp_out, size_t *bn_out);

/* Does the TypeDef carry a CustomAttribute of this full type name (e.g. "System.FlagsAttribute")? */
int wet_netmeta_type_has_attr(const uint8_t *buf, size_t len, uint32_t typedef_row,
                              const char *attr_name);

/* The same question for any CustomAttribute parent (tag 14 = Assembly, row 1 for the module's own). */
int wet_netmeta_parent_has_attr(const uint8_t *buf, size_t len, uint32_t parent_tag,
                                uint32_t parent_row, const char *attr_name);

/* The same walk, also returning the matched row's #Blob index (the CA value), so a caller can read
 * what the attribute actually says instead of only whether it is there. */
/* Every CustomAttribute row for one parent (tag,row) -- the unfiltered list behind
 * MetadataImport.EnumCustomAttributes. Returns the count written to `rows`. */
int wet_netmeta_parent_attrs(const uint8_t *buf, size_t len, uint32_t parent_tag, uint32_t parent_row,
                             uint32_t *rows, int cap);

int wet_netmeta_parent_attr_blob(const uint8_t *buf, size_t len, uint32_t parent_tag,
                                 uint32_t parent_row, const char *attr_name, uint32_t *value_idx);

/* TypeDef layout kind: 0 = auto, 1 = sequential, 2 = explicit (TypeAttributes LayoutMask). */
int wet_netmeta_layout_kind(const uint8_t *buf, size_t len, uint32_t typedef_row);

/* One CustomAttribute row: its row number, its constructor as a TOKEN, its value blob. */
typedef struct {
    uint32_t row;
    uint32_t ctor_tok;      /* 0x06xxxxxx MethodDef or 0x0Axxxxxx MemberRef */
    uint32_t value_idx;     /* #Blob index of the CA value blob */
} wet_netmeta_ca;

/* ONE CustomAttribute row by row number: its ctor token and value blob index. */
/* The parent of a CustomAttribute row, decoded from its coded index into a metadata token. */
int wet_netmeta_cattr_parent(const uint8_t *buf, size_t len, uint32_t row, uint32_t *parent_tok);
uint32_t wet_netmeta_ca_rows(const uint8_t *buf, size_t len);
int wet_netmeta_parent_of_token(const uint8_t *buf, size_t len, uint32_t tok, uint32_t *parent_tok);
int wet_netmeta_token_valid(const uint8_t *buf, size_t len, uint32_t tok);

int wet_netmeta_cattr_at(const uint8_t *buf, size_t len, uint32_t row, uint32_t *ctor_tok,
                         uint32_t *value_idx);

int wet_netmeta_customattrs(const uint8_t *buf, size_t len, uint32_t typedef_row,
                            wet_netmeta_ca *out, int max);
/* The same with the parent named explicitly: HasCustomAttribute tag + row. */
int wet_netmeta_customattrs_of(const uint8_t *buf, size_t len, uint32_t parent_tag,
                               uint32_t parent_row, wet_netmeta_ca *out, int max);

/* One DeclarativeSecurity row (II.22.11): a SecurityAction plus the PermissionSet blob that
 * gathers every attribute of that action on the parent. FX decodes these back into attribute
 * instances for GetCustomAttributes; the CustomAttribute table alone does not hold them. */
typedef struct {
    uint32_t row;
    uint16_t action;
    uint32_t blob_idx;
} wet_netmeta_declsec;

/* All DeclSecurity rows for one parent. ds_tag is the HasDeclSecurity coding (2 bits):
 * 0 TypeDef, 1 MethodDef, 2 Assembly. */
int wet_netmeta_declsec_of(const uint8_t *buf, size_t len, uint32_t ds_tag,
                           uint32_t parent_row, wet_netmeta_declsec *out, int max);

/* ONE ImplMap row by forwarded METHOD (II.22.19: MappingFlags u16, MemberForwarded
 * coded {FieldDef 0, MethodDef 1} 1 bit, ImportName string, ImportScope -> ModuleRef).
 * FX writes no CustomAttribute row for a P/Invoke: DllImportAttribute (and
 * PreserveSig) are SYNTHESIZED from this table by PseudoCustomAttribute, which is
 * why a metadata walk for the attribute alone finds nothing (measured
 * zzgen176/gtest-180). dll/entry point into the image's #Strings heap. */
typedef struct {
    uint16_t flags;              /* MappingFlags: CharSet mask 0x6, ExactSpelling 0x1, SetLastError 0x40 */
    char dll[WET_NET_NAME_MAX];  /* ImportScope's ModuleRef name ("bah") -- OWNED: heap_string's
                                  * static scratch would alias dll and entry onto one buffer */
    char entry[WET_NET_NAME_MAX];/* ImportName */
} wet_netmeta_pinvoke;
int wet_netmeta_pinvoke_of(const uint8_t *buf, size_t len, uint32_t meth_row,
                           wet_netmeta_pinvoke *out);

/* FieldLayout.Offset for a FieldDef row; *found is 0 when the table has no row for it. */
int wet_netmeta_field_layout_offset(const uint8_t *buf, size_t len, uint32_t field_row,
                                   uint32_t *off, int *found);

/* ClassLayout (PackingSize, ClassSize, Parent) for a TypeDef row. */
int wet_netmeta_field_marshal(const uint8_t *buf, size_t len, uint32_t field_row, uint8_t *native,
                              uint32_t *size_const, int *found);
/* The FieldMarshal blob itself (native type signature bytes), for MetadataImport._GetFieldMarshal. */
int wet_netmeta_field_marshal_blob(const uint8_t *buf, size_t len, uint32_t field_row,
                                   const uint8_t **blob, size_t *blen, int *found);
/* Same blob addressed by the full HasFieldMarshal coded index ((row << 1) | tag, tag 0 = Field,
 * 1 = Param): parameter [MarshalAs] lives under a Param parent (gtest-408). */
int wet_netmeta_fieldmarshal_for(const uint8_t *buf, size_t len, uint32_t coded_parent,
                                 const uint8_t **blob, size_t *blen, int *found);
int wet_netmeta_class_layout(const uint8_t *buf, size_t len, uint32_t typedef_row,
                            uint32_t *packing, uint32_t *class_size, int *found);

/* Extends as a full token (table << 24 | row): 0x02 is a base in this image, 0x01 one in
 * another assembly. 0 when the type extends nothing. */
uint32_t wet_netmeta_type_extends_token(const uint8_t *buf, size_t len, uint32_t typedef_row);
uint32_t wet_netmeta_type_flags(const uint8_t *buf, size_t len, uint32_t typedef_row);

/* A TypeRef row's namespace and name (II.22.38: ResolutionScope, Name, Namespace).
 * Returns 1 on success. */
int wet_netmeta_typeref_scope(const uint8_t *buf, size_t len, uint32_t row, uint32_t *table,
                              uint32_t *idx);
int wet_netmeta_typeref_name(const uint8_t *buf, size_t len, uint32_t row, char *ns,
                             size_t nscap, char *name, size_t cap);

/* "Namespace.Name" for a TypeDef (0x02) or TypeRef (0x01) token. Returns 1 on success. */
int wet_netmeta_token_name(const uint8_t *buf, size_t len, uint32_t token, char *dst,
                           size_t cap);

/* A MemberRef row (II.22.25: Class, Name, Signature). `class_tok` is the parent token as
 * (table << 24) | row from the MemberRefParent coded index, so a caller can tell a TypeDef
 * parent from a TypeRef one. Returns 1 on success. */
int wet_netmeta_memberref(const uint8_t *buf, size_t len, uint32_t row, uint32_t *class_tok,
                          char *name, size_t cap, uint32_t *sig_idx);

/* A literal from the #US user-string heap as UTF-16 code units (II.24.2.4). Returns the
 * number of units written, or -1 when the index is out of range. The heap stores a
 * trailing byte that is not part of the string. */
int wet_netmeta_us_string(const uint8_t *buf, size_t len, uint32_t idx, uint16_t *dst,
                          int cap);

#endif /* WET_NETMETA_H */
