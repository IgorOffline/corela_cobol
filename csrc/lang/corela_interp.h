#ifndef CORELA_INTERP_H
#define CORELA_INTERP_H

#include <float.h>
#include <math.h>
#include <string.h>

#include "corela_lang.h"

enum {
  CORELA_STACK_SLOTS = 4096,
  CORELA_CALL_DEPTH = 200,
  CORELA_NAME_MAX = 64,
  CORELA_SHIFT_BITS = 32,
  CORELA_ARA_MAX = 65536,
  CORELA_PARAMS_MAX = 64,
  // The most values a gfx statement takes, as 'NAME: VALUE'
  CORELA_GFX_VALUES_MAX = 7,
  CORELA_FILE_MAX = 1024 * 1024,
  CORELA_SCRATCH_LEAVES = 65536,
  CORELA_REC_FIELDS_MAX = 32,
  CORELA_REC_LEAVES_MAX = 1024,
};

typedef enum {
  CORELA_TYPE_I32,
  CORELA_TYPE_I64,
  CORELA_TYPE_U32,
  CORELA_TYPE_U64,
  CORELA_TYPE_F32,
  CORELA_TYPE_F64,
  CORELA_TYPE_SHIFT,
  CORELA_TYPE_BOOL,
  CORELA_TYPE_STR,
  CORELA_TYPE_HEX,
  CORELA_TYPE_HEX8,
  CORELA_TYPE_OPTIONAL_BOOL,
  CORELA_TYPE_OPTIONAL_I32,
  CORELA_TYPE_OPTIONAL_I64,
  CORELA_TYPE_OPTIONAL_U32,
  CORELA_TYPE_OPTIONAL_U64,
  CORELA_TYPE_OPTIONAL_F32,
  CORELA_TYPE_OPTIONAL_F64,
  CORELA_TYPE_OPTIONAL_STR,
  CORELA_TYPE_OPTIONAL_HEX,
  CORELA_TYPE_OPTIONAL_HEX8,
  // The types of the recs a program declares come after these, each rec
  // then its optional, in the order of the recs
  CORELA_TYPE_BUILTIN_COUNT,
} CorelaType;

typedef enum {
  KIND_SIGNED,
  KIND_UNSIGNED,
  KIND_REAL,
  KIND_SHIFT,
  KIND_BOOL,
  KIND_STR,
  KIND_OPTIONAL,
  KIND_REC,
} TypeKind;

typedef struct {
  const gchar *suffix;
  const gchar *name;
  TypeKind kind;
} TypeInfo;

static const TypeInfo builtin_types[] = {
    [CORELA_TYPE_I32] = {"i32", "an i32", KIND_SIGNED},
    [CORELA_TYPE_I64] = {"i64", "an i64", KIND_SIGNED},
    [CORELA_TYPE_U32] = {"u32", "a u32", KIND_UNSIGNED},
    [CORELA_TYPE_U64] = {"u64", "a u64", KIND_UNSIGNED},
    [CORELA_TYPE_F32] = {"f32", "an f32", KIND_REAL},
    [CORELA_TYPE_F64] = {"f64", "an f64", KIND_REAL},
    [CORELA_TYPE_SHIFT] = {"shift", "a shift", KIND_SHIFT},
    [CORELA_TYPE_BOOL] = {"bool", "a bool", KIND_BOOL},
    [CORELA_TYPE_STR] = {"str", "a str", KIND_STR},
    [CORELA_TYPE_HEX] = {"hex_str", "a hex_str", KIND_STR},
    [CORELA_TYPE_HEX8] = {"hex8_str", "a hex8_str", KIND_STR},
    [CORELA_TYPE_OPTIONAL_BOOL] = {"optional_bool", "an optional_bool",
                                   KIND_OPTIONAL},
    [CORELA_TYPE_OPTIONAL_I32] = {"optional_i32", "an optional_i32",
                                  KIND_OPTIONAL},
    [CORELA_TYPE_OPTIONAL_I64] = {"optional_i64", "an optional_i64",
                                  KIND_OPTIONAL},
    [CORELA_TYPE_OPTIONAL_U32] = {"optional_u32", "an optional_u32",
                                  KIND_OPTIONAL},
    [CORELA_TYPE_OPTIONAL_U64] = {"optional_u64", "an optional_u64",
                                  KIND_OPTIONAL},
    [CORELA_TYPE_OPTIONAL_F32] = {"optional_f32", "an optional_f32",
                                  KIND_OPTIONAL},
    [CORELA_TYPE_OPTIONAL_F64] = {"optional_f64", "an optional_f64",
                                  KIND_OPTIONAL},
    [CORELA_TYPE_OPTIONAL_STR] = {"optional_str", "an optional_str",
                                  KIND_OPTIONAL},
    [CORELA_TYPE_OPTIONAL_HEX] = {"optional_hex_str", "an optional_hex_str",
                                  KIND_OPTIONAL},
    [CORELA_TYPE_OPTIONAL_HEX8] = {"optional_hex8_str", "an optional_hex8_str",
                                   KIND_OPTIONAL},
};

static const struct {
  CorelaType optional;
  CorelaType inner;
} optionals[] = {
    {CORELA_TYPE_OPTIONAL_BOOL, CORELA_TYPE_BOOL},
    {CORELA_TYPE_OPTIONAL_I32, CORELA_TYPE_I32},
    {CORELA_TYPE_OPTIONAL_I64, CORELA_TYPE_I64},
    {CORELA_TYPE_OPTIONAL_U32, CORELA_TYPE_U32},
    {CORELA_TYPE_OPTIONAL_U64, CORELA_TYPE_U64},
    {CORELA_TYPE_OPTIONAL_F32, CORELA_TYPE_F32},
    {CORELA_TYPE_OPTIONAL_F64, CORELA_TYPE_F64},
    {CORELA_TYPE_OPTIONAL_STR, CORELA_TYPE_STR},
    {CORELA_TYPE_OPTIONAL_HEX, CORELA_TYPE_HEX},
    {CORELA_TYPE_OPTIONAL_HEX8, CORELA_TYPE_HEX8},
};

static const gchar OPTIONAL_TYPES[] =
    "bool, i32, i64, u32, u64, f32, f64, str, hex_str or hex8_str";

// As g_strlcpy, but whole and not a byte at a time
static inline void name_copy(gchar *to, const gchar *name, gsize size) {
  gsize len = MIN(strlen(name), size - 1);
  memcpy(to, name, len);
  to[len] = '\0';
}

typedef struct CorelaValue CorelaValue;

// A value; a rec's is its leaves, at r, which belong to whatever holds it:
// a var, a val of the top level, an element, a result or a line's scratch
struct CorelaValue {
  CorelaType type;
  union {
    gint64 i;
    guint64 u;
    gdouble f;
    guint32 shift;
    gboolean b;
    const gchar *s;
    CorelaValue *r;
  };
  gboolean some;
};

__extension__ typedef __int128 Wide;

// A field of a rec: a NAME_TYPE, as a parameter is, and where its value
// starts among the leaves of the rec
typedef struct {
  gchar name[CORELA_NAME_MAX];
  CorelaType type;
  guint offset;
  gsize line;
} RecField;

// rec NAME: a type of named fields, which never change. Its value is its
// leaves side by side: one for a field of a plain or optional type, and the
// leaves of a rec for a field of one, after a leaf that says whether it is
// there for an optional rec
typedef struct {
  gchar name[CORELA_NAME_MAX];
  gchar word[CORELA_NAME_MAX + 8];
  gchar optional_word[CORELA_NAME_MAX + 24];
  gchar a_word[CORELA_NAME_MAX + 16];
  gchar an_optional_word[CORELA_NAME_MAX + 32];
  TypeInfo info;
  TypeInfo optional_info;
  CorelaType type;
  GArray *fields;
  guint leaves;
  // The leaves of a rec whose value isn't known, as the check pass has it
  CorelaValue *blank;
  gsize line;
  guint scope;
  gboolean pub;
  gboolean used;
  // 0 before its leaves are laid out, 1 while they are, 2 after
  guint layout;
} RecType;

// A val of the top level: worked out once, before main, and in a module
// before the files that read it; then read in its file, and in every file
// that reads it with mod when it is pub; it never changes,
// so nothing of it is global
typedef struct {
  gchar name[CORELA_NAME_MAX];
  CorelaValue value;
  gsize line;
  guint scope;
  gboolean pub;
  gboolean read;
  // A val ara of the top level, whose value is only its element type
  struct CorelaVar *ara;
  // The leaves of a rec value
  CorelaValue *store;
  guint store_cap;
} TopVal;

// The expected_output block at the end of the program: its body, lines
// first to end, which join as print joins its values, is the text that the
// program prints; a line of 0 is a program without one
typedef struct {
  gsize line;
  gsize first;
  gsize end;
  gchar *text;
} ExpectedOutput;

typedef struct CorelaVar CorelaVar;

struct CorelaVar {
  gchar name[CORELA_NAME_MAX];
  gsize line;
  CorelaValue value;
  gboolean mutable;
  const gchar *declared_by;
  CorelaVar *target;
  GArray *ara;
  guint32 max_len;
  CorelaValue *element;
  gboolean read;
  // A var that a line changes: by to, by an element,
  // or by a fn that gets it with mut
  gboolean changed;
  // The ara the element of a for ... in is of, which a change of it changes
  struct CorelaVar *holder;
  // The leaves of a rec value, or of every element of an ara of recs; a
  // slot of the stack keeps them for the next var in it
  CorelaValue *store;
  guint store_cap;
};

typedef enum {
  FRAME_MAIN,
  FRAME_FN,
  FRAME_IF,
  FRAME_ELSE,
  FRAME_WHILE,
  FRAME_FOR,
  FRAME_CAMERA,
} FrameKind;

typedef enum {
  LEAVE_NONE,
  LEAVE_BREAK,
  LEAVE_CONTINUE,
} Leave;

typedef struct {
  FrameKind kind;
  Leave leave;
  gsize line;
  gboolean live;
  guint stack_mark;
  guint heap_mark;
  gsize header_index;
  gsize body_index;
  gboolean chain_live;
  gboolean chain_taken;
  gboolean counter_declared;
  CorelaValue end;
  CorelaVar *each;
  gboolean each_some;
  gboolean ends;
  gboolean returns;
  gboolean chain_ends;
  gboolean chain_returns;
  // The block of gfx_camera_3d ran, so the camera is open until its do
  gboolean camera;
} Frame;

typedef enum {
  HEAD_IF,
  HEAD_ELSE_IF,
  HEAD_ELSE,
  HEAD_WHILE,
  HEAD_FOR,
  HEAD_CAMERA,
} HeadKind;

typedef struct {
  HeadKind kind;
  gsize line;
  gsize index;
  gboolean live;
  gboolean any;
  gboolean all;
  gboolean chain_live;
  gboolean prior_taken;
  gchar counter[CORELA_NAME_MAX];
  gchar element[CORELA_NAME_MAX];
  CorelaVar *each;
  // The ara is a val, or a parameter without mut,
  // so its elements are read only
  gboolean each_fixed;
  // 'in some' visits only the elements of an optional ara that are there,
  // and names a read only copy of the value inside each
  gboolean each_some;
  CorelaValue start;
  CorelaValue end;
  gchar binding[CORELA_NAME_MAX];
  CorelaValue bound;
  // gfx_camera_3d: its eye, then its target
  gfloat camera[6];
} Head;

typedef struct {
  gchar name[CORELA_NAME_MAX];
  // The name without its type, which a call and a return give it by
  gchar bare[CORELA_NAME_MAX];
  CorelaType type;
  // How a parameter that is an ara comes: "val",
  // read where the caller keeps it, or "mut",
  // the caller's own var that the fn changes; NULL for a copy
  const gchar *by;
  gboolean ara;
} Slot;

typedef struct {
  gchar name[CORELA_NAME_MAX];
  gsize line;
  gsize di_index;
  GArray *params;
  GArray *rets;
  guint scope;
  gboolean pub;
  gboolean called;
} Fn;

typedef struct {
  gchar *path;
  gsize first;
  gsize count;
  guint scope;
} Source;

// A scope is a file read with mod, or the program,
// with the files it reads with io_raw_import
typedef struct {
  guint source;
} Scope;

// A file that reads a module with mod: each module is read once,
// and seen by every file that reads it
typedef struct {
  guint reader;
  guint module;
} Read;

typedef struct LineJoules LineJoules;

typedef struct {
  const gchar *name;
  const Fn *fn;
  // The line running now, whose joules corela_decode.c knows
  LineJoules *now;
  CorelaValue *results;
  // Where a call's rec results keep their leaves until the caller takes them
  CorelaValue *result_leaves;
  // The scratch of this body's lines starts here
  guint scratch_base;
  guint stack_base;
  guint heap_mark;
  GHashTable *out_of_scope_at;

  CorelaVar *chain;
  gboolean chain_assign;
  CorelaType chain_type;
  gsize chain_line;
  // An element goes on in a copy of its value, which
  // the end of the chain stores in the element of chain_ara at chain_index
  CorelaVar chain_element;
  const gchar *chain_element_name;
  CorelaVar *chain_ara;
  guint chain_index;
  // The chain of a val of the top level, which is in no block
  gboolean chain_top;

  Frame *frames;
  guint frames_len;
  guint frames_cap;
  gboolean returned;

  gboolean pending;
  Head head;

  gboolean after_if;
  gboolean after_if_live;
  gboolean after_if_taken;
  gsize after_else_line;
} Body;

typedef struct {
  CorelaValue value;
  gsize line;
} MonoValue;

typedef struct {
  const gchar *path;
  const gchar *raw_path;
  gsize line;
  gboolean trace;
  gchar **lines;
  CorelaResult *result;
  const CorelaHost *host;
  // The window of gfx_main was closed, which ends the program as it is
  gboolean window_closed;
  // The group gfx of regina.ini, and its actions,
  // action_NAME to the code of the key or button of the mouse each is bound to
  gboolean has_gfx;
  CorelaWindow window;
  GHashTable *actions;
  // The frame gfx_main draws, and the input of the frame it is in
  CorelaScene scene;
  CorelaInput input;
  // A block of gfx_camera_3d runs, in this fn or one that called it
  gboolean camera;
  // The fonts of regina.ini, font_NAME to its number plus 1
  GHashTable *fonts;
  // The group mouse of regina.ini: the moves are the pixels the mouse
  // moved times the sensitivity, and either way can
  // be turned around
  gdouble mouse_sensitivity;
  gboolean mouse_invert_x;
  gboolean mouse_invert_y;

  CorelaVar *stack;
  guint stack_len;

  GPtrArray *heap;
  // The pool of the texts of the strs, each kept once,
  // as corela_memory.c says
  GHashTable *strings;
  // Each line split into its joules, by line index,
  // the first time it
  // runs: its text never changes, so a loop splits it once
  GPtrArray *line_joules;
  GPtrArray *fns;
  GPtrArray *recs;
  // Where a line keeps the leaves of the recs it makes, until the line ends
  CorelaValue *scratch;
  guint scratch_len;
  // The vals of the top level, and the lines of those not yet worked out
  GArray *top_vals;
  GArray *top_val_lines;
  // The expected_output block, and what print wrote while there is one
  ExpectedOutput expected_output;
  GString *printed;
  GArray *sources;
  GArray *scopes;
  GArray *reads;
  GArray *line_source;
  guint depth;
  gboolean assert_stopped;
  gboolean checking;
  gboolean checked;
  GHashTable *mono;
  gboolean has_mono;

  // A case: the line of its expect_fail, and the text its failure has
  gsize expect_at;
  gchar *expect_text;
  // The file has cases, so it can have no program of its own
  gboolean cases;
  gchar *failure_path;
  gsize failure_line;
  gchar *failure_msg;

  Body *body;
  GPtrArray *bodies;
  guint bodies_open;
  CorelaValue call_values[CORELA_PARAMS_MAX];
  CorelaVar *call_targets[CORELA_PARAMS_MAX];
} Interp;

static const gchar *const keywords[] = {
    "main",
    "gfx_main",
    "gfx_camera_3d",
    "gfx_clear",
    "gfx_draw_cube",
    "gfx_draw_rectangle",
    "gfx_draw_text",
    "gfx_draw_triangle",
    "gfx_align_left",
    "gfx_align_center",
    "gfx_align_right",
    "gfx_mouse_lock",
    "gfx_mouse_unlock",
    "gfx_mouse_locked",
    "gfx_mouse_move_x",
    "gfx_mouse_move_y",
    "gfx_next_frame",
    "gfx_next_frame_with_free",
    "gfx_action_held",
    "gfx_action_pressed",
    "gfx_action_released",
    "gfx_text_width",
    "gfx_width",
    "gfx_height",
    "sleep_ms",
    "memory_str_free",
    "os_heap_bytes",
    "print",
    "str_new_line",
    "str_tab",
    "str_single_quote",
    "str_double_quote",
    "str_backslash",
    "str_empty",
    "di",
    "do",
    "val",
    "var",
    "to",
    "assert",
    "expect",
    "then",
    "pass",
    "shift_or",
    "shift_has",
    "eq",
    "not_eq",
    "gt",
    "lt",
    "ge",
    "le",
    "eq_3",
    "eq_6",
    "not_eq_3",
    "not_eq_6",
    "if",
    "and",
    "return",
    "exit_success",
    "exit_failure",
    "as",
    "else",
    "or",
    "not",
    "while",
    "for",
    "from",
    "true_bool",
    "false_bool",
    "break",
    "continue",
    "def",
    "call",
    "with",
    "mut",
    "ret",
    "except",
    "expect_fail",
    "expected_output",
    "bool_ara",
    "max_len",
    "filled",
    "some_or",
    "some_else",
    "rec",
    "ara_len",
    "some",
    "none_bool",
    "in",
    "none_i32",
    "none_i64",
    "none_u32",
    "none_u64",
    "none_f32",
    "none_f64",
    "i32_ara",
    "i64_ara",
    "u32_ara",
    "u64_ara",
    "f32_ara",
    "f64_ara",
    "mod",
    "pub",
    "io_raw_import",
};

static const gchar LEGA_FILE[] = "lega.corela";
static const gchar CORELA_SUFFIX[] = ".corela";
static const gchar LEGA_LANGUAGE_PATH[] = "corela_lega/lega.corela";

static const gchar SHIFT_PREFIX[] = "shift_";
// The shift with no flag set, as 0 is the number with no digit set
static const gchar SHIFT_NONE[] = "shift_none";
static const gchar ARA_PREFIX[] = "ara_";
static const gchar ARA_SUFFIX[] = "_ara";
static const gchar OPTIONAL_MARK[] = "_optional_";
static const gchar NONE_PREFIX[] = "none_";
static const gchar UNE_PREFIX[] = "une_";
static const gchar MONO_PREFIX[] = "mono_";
static const gchar ACTION_PREFIX[] = "action_";
static const gchar FONT_PREFIX[] = "font_";
static const gchar ALIGN_PREFIX[] = "gfx_align_";
static const gchar TEXT_EXAMPLE[] =
    "gfx_draw_text x: x, baseline: baseline, align: gfx_align_left, font: "
    "font_label, size: size, color: ink, text: greeting";
static const gchar ARA_EXAMPLE[] =
    "var flags_ara to bool_ara max_len 8_u32 filled false_bool";
static const gchar OPTIONAL_ARA_EXAMPLE[] =
    "var picks_ara to optional_u32_ara max_len 8_u32";
static const gchar SOME_OR_EXAMPLE[] = "val count to picked some_or 0_u32";
static const gchar REC_SUFFIX[] = "_rec";
// The marks of 'FIELD: VALUE, FIELD: VALUE', each a joule of its own
static const gchar REC_COLON[] = ":";
static const gchar REC_COMMA[] = ",";
static const gchar REC_MARKS[] =
    "':' and ',' go in 'NAME: VALUE' pairs, after with, return or a gfx "
    "statement, and in the lists of a def line, as in 'val start_rec to "
    "place_rec with x: 0d0_f32, y: "
    "1d6_f32, z: 0d0_f32'";
static const gchar REC_EXAMPLE[] =
    "val start_rec to place_rec with x: 0d0_f32, y: 1d6_f32, z: 0d0_f32";
static const gchar REC_DECLARE_EXAMPLE[] =
    "rec place, then di, a field on each line, as x_f32, and do";
static const gchar SOME_ELSE_EXAMPLE[] =
    "val tree to nearest some_else return false_bool";
static const gchar TOP_ARA_EXAMPLE[] =
    "val letters_ara to str_ara with \"A\"_str \"B\"_str \"C\"_str";
static const gchar ARA_WITH_EXAMPLE[] =
    "val primes_ara to u32_ara with 2_u32 3_u32 5_u32";

typedef enum {
  MATH_ADD,
  MATH_SUBTRACT,
  MATH_MULTIPLY,
  MATH_DIVIDE,
  MATH_MOD,
  MATH_MIN,
  MATH_MAX,
  MATH_HYPOT,
  MATH_CLAMP,
  MATH_WRAP,
  MATH_POW,
  MATH_ATAN2,
  MATH_ABS,
  MATH_SQRT,
  MATH_FLOOR,
  MATH_CEIL,
  MATH_ROUND,
  MATH_SIN,
  MATH_COS,
  MATH_TAN,
  MATH_ASIN,
  MATH_ACOS,
  MATH_LOG,
  MATH_LOG10,
  MATH_LOG1P,
  MATH_EXP,
  MATH_EXPM1,
  MATH_STR_ADD,
  MATH_STR_TRIM,
  MATH_STR_TRIM_LEFT,
  MATH_STR_TRIM_RIGHT,
} MathOp;

// A math_OP takes two values or more, which it folds, as math_add; two, as
// math_pow; one, as math_abs; or a value and the low and high of a range,
// as math_clamp
typedef enum {
  ARITY_FOLD,
  ARITY_BINARY,
  ARITY_UNARY,
  ARITY_RANGE,
} Arity;

typedef struct {
  const gchar *name;
  MathOp op;
  Arity arity;
  gboolean reals_only;
  const gchar *roles[2];
} MathEntry;

gboolean optional_of(CorelaType inner, CorelaType *out);
CorelaType inner_of(CorelaType optional);
gboolean is_block_joule(const gchar *s);
G_GNUC_PRINTF(2, 3)
gboolean fail(Interp *in, const gchar *fmt, ...);
void report_failure(Interp *in, const gchar *msg);
const gchar *type_name(CorelaType type);
CorelaValue *value_of(CorelaVar *var);
gboolean is_number(CorelaType type);
TopVal *find_top_val(Interp *in, const gchar *name);
CorelaVar *top_ara(Interp *in, const gchar *name);
const gchar *top_kind(const TopVal *top);
CorelaVar *make_top_ara(Interp *in, gchar **joules, gsize n);
gboolean eval_top_vals(Interp *in);
gboolean eval_expected_output(Interp *in);
void check_expected_output(Interp *in);
gboolean join_rest(Interp *in, gchar **joules, gsize n, const gchar *what,
                   const gchar *example, CorelaValue *acc);
gboolean join_text(Interp *in, gchar **joules, gsize n, const gchar *what,
                   const gchar *example, CorelaValue *out);
gboolean check_top_vals_read(Interp *in);
gboolean exec_sleep(Interp *in, gchar **joules, gsize n);
gboolean exec_gfx_clear(Interp *in, gchar **joules, gsize n);
gboolean exec_gfx_cube(Interp *in, gchar **joules, gsize n);
gboolean exec_gfx_rectangle(Interp *in, gchar **joules, gsize n);
gboolean exec_gfx_text(Interp *in, gchar **joules, gsize n);
gboolean exec_gfx_mouse(Interp *in, gchar **joules, gsize n);
gboolean begin_camera(Interp *in, gchar **joules, gsize n);
gboolean in_camera_block(Interp *in);
gboolean exec_gfx_triangle(Interp *in, gchar **joules, gsize n);
gboolean exec_gfx_next_frame(Interp *in, gchar **joules, gsize n);
gboolean is_gfx_value(const gchar *joule);
gboolean eval_gfx(Interp *in, gchar **joules, gsize n, CorelaValue *out);
gboolean binding_code(const gchar *name, guint *code);
const gchar *binding_names(void);
gboolean action_text(Interp *in, const gchar *joule, CorelaValue *out);
gboolean type_suffix(const gchar *name, CorelaType *out);
CorelaValue blank_value(CorelaType type);
gboolean is_real(CorelaType type);
Wide int_get(const CorelaValue *v);
gboolean int_set(CorelaType type, Wide w, CorelaValue *out);
gchar *value_to_string(const CorelaValue *v);
gboolean value_equal(const CorelaValue *a, const CorelaValue *b);
const MathEntry *find_math(const gchar *joule);
gboolean is_keyword(const gchar *s);
CorelaVar *find_stack(Interp *in, const gchar *name);
CorelaVar *find_heap(Interp *in, const gchar *name, guint *index);
Fn *find_fn(Interp *in, const gchar *name);
CorelaVar *find_var(Interp *in, const gchar *name);
gboolean has_aka_word(const gchar *name, gsize len);
gboolean has_une_inside(const gchar *name, gsize len);
gboolean aka_reserved(Interp *in, const gchar *name);
CorelaVar *owner_of(CorelaVar *var);
gboolean is_ara_type(const gchar *joule);
gboolean ara_element(const gchar *joule, CorelaType *out);
gboolean is_optional_ara(CorelaVar *ara);
gboolean is_optional(CorelaType type);
void rec_registry_use(GPtrArray *recs);
void rec_free(gpointer p);
guint type_count(void);
RecType *rec_type(CorelaType type);

const gchar *str_intern(Interp *in, const gchar *text);
gboolean str_free_here(Interp *in, const gchar *head);
gboolean exec_memory_str_free(Interp *in, gchar **joules, gsize n);
const TypeInfo *type_info(CorelaType type);
gboolean is_rec(CorelaType type);
gboolean rec_word(const gchar *word, CorelaType *out);
RecType *rec_new(Interp *in, const gchar *name, gboolean pub);
gboolean rec_lay_out(Interp *in, RecType *rt);
CorelaValue rec_field_get(const CorelaValue *rec, const RecField *f);
void value_put(CorelaValue *dst, CorelaValue **store, guint *cap,
               const CorelaValue *src);
void element_put(CorelaValue *element, const CorelaValue *v);
void var_put(CorelaVar *var, const CorelaValue *v);
gboolean to_scratch(Interp *in, CorelaValue *v);
gboolean rec_equal(const CorelaValue *a, const CorelaValue *b);
gchar *rec_to_string(const CorelaValue *v);
gchar *example_of(CorelaType type);
gboolean is_rec_expr(gchar **joules, gsize n);
gboolean eval_rec(Interp *in, gchar **joules, gsize n, CorelaValue *out);
gboolean check_rec_name(Interp *in, const gchar *name, CorelaType type);
gint rec_field_read(Interp *in, const gchar *joule, CorelaValue *out,
                    const gchar **holder);
gboolean scan_recs(Interp *in);
gboolean check_recs_used(Interp *in);
CorelaValue some_inner(const CorelaValue *optional);
gboolean some_or_step(Interp *in, const gchar *fallback, CorelaValue *acc);
gboolean is_ara(CorelaVar *var);
gboolean looks_like_type(const gchar *s);
gboolean all_digits(const gchar *s);
void fit_optional(CorelaType want, CorelaValue *v);
CorelaType element_type(CorelaVar *ara);
CorelaVar *ara_ending(Interp *in, const gchar *joule);
gint element_of(Interp *in, const gchar *joule, CorelaVar **out, guint *index);
gboolean is_literal(const gchar *joule);
const gchar *number_end(const gchar *joule);
gchar *ungrouped(const gchar *number);
gchar *written_number(const gchar *plain, gboolean real);
gboolean is_index(const gchar *s);
gboolean parse_literal(Interp *in, const gchar *joule, CorelaValue *out);
gboolean eval_atom(Interp *in, const gchar *joule, CorelaValue *out);
gboolean check_arity(Interp *in, const MathEntry *m, gboolean then,
                     gsize total);
gboolean math_apply(Interp *in, const MathEntry *m, const gchar *first,
                    CorelaValue *acc, gchar **joules, gsize n);
gboolean shift_or_tail(Interp *in, gchar **joules, gsize n, CorelaValue *acc);
gboolean as_tail(Interp *in, gchar **joules, gsize n, CorelaValue *acc);
gboolean no_as_in_math(Interp *in, const MathEntry *m, gchar **joules, gsize n);
CorelaVar *find_ara(Interp *in, const gchar *name);
gboolean eval_expr(Interp *in, gchar **joules, gsize n, CorelaValue *out);
gint compare_numbers(const CorelaValue *a, const CorelaValue *b);
gboolean eval_some(Interp *in, gchar **joules, gsize n, CorelaValue *inner,
                   gboolean *out);
gboolean eval_cond(Interp *in, gchar **joules, gsize n, gboolean *out);
gboolean check_identifier(Interp *in, const gchar *name, const gchar *what);
gboolean find_slot(const GArray *slots, const gchar *name, guint *index);
void body_open(Interp *in, const gchar *name, const Fn *fn, FrameKind kind,
               gsize line, gboolean live);
void body_close(Interp *in);
GPtrArray *bodies_new(void);
gboolean eval_call(Interp *in, gchar **joules, gsize n, CorelaValue *out);
gboolean split_joules(Interp *in, gchar *p, GPtrArray *out);

typedef enum {
  LINE_OTHER,
  LINE_DI,
  LINE_DO,
  LINE_BLOCK,
  LINE_AND,
  LINE_OR,
  LINE_IF,
  LINE_WHILE,
  LINE_ELSE,
  LINE_FOR,
  LINE_CAMERA,
  LINE_BREAK,
  LINE_CONTINUE,
  LINE_THEN,
  LINE_SHIFT_OR,
  LINE_STR_ADD,
  LINE_DEF,
  LINE_PUB,
  LINE_READER,
  LINE_DECLARE,
  LINE_ASSERT,
  LINE_RETURN,
  LINE_CALL,
  LINE_PASS,
  LINE_SLEEP,
  LINE_FREE,
  LINE_PRINT,
  LINE_TO,
  LINE_ELEMENT_TO,
} LineKind;

// Where a running program found a variable: a slot from the base of the
// stack or the heap of its body, or a val ara of the top level
typedef enum {
  PLACE_NONE,
  PLACE_STACK,
  PLACE_HEAP,
  PLACE_TOP,
} PlaceKind;

typedef struct {
  PlaceKind kind;
  guint at;
} Place;

typedef enum {
  ATOM_NEW,
  ATOM_SLOW,
  ATOM_CONST,
} AtomKind;

typedef enum {
  EXPR_NEW,
  EXPR_ARA,
  EXPR_GFX,
  EXPR_CALL,
  EXPR_REC,
  EXPR_JOIN,
  EXPR_MATH,
  EXPR_ATOM,
  EXPR_OTHER,
} ExprKind;

typedef enum {
  THEN_NEW,
  THEN_AS,
  THEN_SOME_ELSE,
  THEN_SOME_OR,
  THEN_MATH,
} ThenKind;

typedef struct Call Call;

// What a running program found a joule of a line to be, the first time
// the line ran; a place is checked against its name each time it is used
typedef struct {
  // A literal or a val of the top level, whose value never changes
  AtomKind atom;
  CorelaValue value;
  // The variable it names
  Place var;
  // An element: its ara, whose name starts at name_at, and its index,
  // a variable or index_literal
  Place ara;
  gsize name_at;
  Place index;
  guint index_literal;
  Fn *fn;
  Call *call;
  gsize call_n;
  gchar **gfx;
  gsize gfx_n;
  guint gfx_len;
  // The expr of the expr_n joules from here
  ExprKind expr;
  gsize expr_n;
  const MathEntry *math;
  // The word of the comparison of the cond_n joules from here, at cond_k
  gsize cond_n;
  gsize cond_k;
  gint cond_op;
  ThenKind then;
  const MathEntry *then_math;
} Joule;

struct LineJoules {
  // The copy of the line that the joules point into
  gchar *text;
  gsize len;
  GPtrArray *joules;
  LineKind kind;
  Joule *decoded;
  // At each byte of text, 1 + the index of the joule that starts there,
  // or 0
  guint8 *slot;
};

GPtrArray *line_joules_new(void);
LineJoules *line_split(Interp *in, gsize index);

// A line split into its joules, the first time it runs
static inline LineJoules *line_joules(Interp *in, gsize index) {
  LineJoules *line = index < in->line_joules->len
                         ? g_ptr_array_index(in->line_joules, index)
                         : NULL;
  return line != NULL ? line : line_split(in, index);
}
Joule *decoded(Interp *in, const gchar *joule);
Joule *decoded_at(Interp *in, gchar **joules);
CorelaVar *place_var(Interp *in, Place place, const gchar *name, gsize len);
Place place_of(Interp *in, CorelaVar *var);
CorelaVar *find_local(Interp *in, const gchar *name);
Fn *find_fn_at(Interp *in, const gchar *name);
gboolean is_code(const gchar *line);
gboolean is_mark(const gchar *joule);
gboolean named_values(Interp *in, const gchar *who, const gchar *head,
                      const gchar *const *names, guint count, gchar **joules,
                      gsize n, gchar **values);
gboolean gfx_named(Interp *in, gchar ***joules, gsize *n, gchar **buf);
gboolean find_bare(const GArray *slots, const gchar *name, guint *index);
gboolean walk_body(Interp *in, gsize di_index, gsize *end);
gboolean check_program(Interp *in, gsize main_di, gsize main_line);
void fn_free(gpointer p);
gboolean lega_step(Interp *in);
// A block of expect_fail: a program that fails,
// with the lines of the file outside the block blank,
// and the text its failure has, at line
typedef struct {
  gchar *source;
  gchar *text;
  gsize line;
} ExpectCase;
void expect_case_free(gpointer p);
gboolean split_cases(Interp *in, const gchar *source, gchar **outer,
                     GPtrArray *cases);
gboolean ini_step(Interp *in);
gboolean mono_value(Interp *in, const gchar *joule, CorelaValue *out);
gboolean parse_ini_value(Interp *in, const gchar *key, const gchar *value,
                         const gchar *example, CorelaValue *out);
gboolean check_text(Interp *in, const gchar *path, const gchar *text,
                    gsize len);
gint find_file(Interp *in, const gchar *dir, const gchar *name);
gboolean expect_end(Interp *in, gboolean ok);
gboolean scan_program(Interp *in, gsize *main_di, gsize *main_line);
gboolean read_sources(Interp *in, const gchar *source, GPtrArray *all);
void sources_free(Interp *in);
const Source *source_at(Interp *in, gsize line);
gsize local_line(Interp *in, gsize line);
gchar *line_name(Interp *in, gsize line);
guint scope_at(Interp *in, gsize line);
gboolean same_source(Interp *in, gsize index, gsize home);
gboolean is_visible(Interp *in, guint scope, gboolean pub);
gboolean is_continuation(const gchar *head);
gboolean exec_top_chain(Interp *in, const gchar *name, gsize at,
                        CorelaValue *value);
guint *scope_order(Interp *in);
gboolean check_visible(Interp *in, const gchar *name, guint scope,
                       gboolean pub);
gboolean check_fns_visible(Interp *in);
gboolean is_reader(const gchar *joule);
void place_now(Interp *in, const gchar **path, gsize *line);

#endif
