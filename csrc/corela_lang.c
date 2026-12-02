#include "corela_lang.h"

#include <float.h>
#include <math.h>
#include <string.h>

#include "corela_lega.h"

enum {
  CORELA_STACK_SLOTS = 4096,
  CORELA_CALL_DEPTH = 200,
  CORELA_NAME_MAX = 64,
  CORELA_SHIFT_BITS = 32,
};

static const gfloat CORELA_F32_EQ_EPSILON = 1e-5f;
static const gdouble CORELA_F64_EQ_EPSILON = 1e-12;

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
  CORELA_TYPE_OPTIONAL_BOOL,
  CORELA_TYPE_OPTIONAL_I32,
  CORELA_TYPE_OPTIONAL_I64,
  CORELA_TYPE_OPTIONAL_U32,
  CORELA_TYPE_OPTIONAL_U64,
  CORELA_TYPE_OPTIONAL_F32,
  CORELA_TYPE_OPTIONAL_F64,
} CorelaType;

typedef enum {
  KIND_SIGNED,
  KIND_UNSIGNED,
  KIND_REAL,
  KIND_SHIFT,
  KIND_BOOL,
  KIND_STR,
  KIND_OPTIONAL,
} TypeKind;

static const struct {
  const gchar *suffix;
  const gchar *name;
  TypeKind kind;
} types[] = {
    [CORELA_TYPE_I32] = {"i32", "an i32", KIND_SIGNED},
    [CORELA_TYPE_I64] = {"i64", "an i64", KIND_SIGNED},
    [CORELA_TYPE_U32] = {"u32", "a u32", KIND_UNSIGNED},
    [CORELA_TYPE_U64] = {"u64", "a u64", KIND_UNSIGNED},
    [CORELA_TYPE_F32] = {"f32", "an f32", KIND_REAL},
    [CORELA_TYPE_F64] = {"f64", "an f64", KIND_REAL},
    [CORELA_TYPE_SHIFT] = {"shift", "a shift", KIND_SHIFT},
    [CORELA_TYPE_BOOL] = {"bool", "a bool", KIND_BOOL},
    [CORELA_TYPE_STR] = {"str", "a str", KIND_STR},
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
};

static const gchar OPTIONAL_TYPES[] = "bool, i32, i64, u32, u64, f32 or f64";

static gboolean optional_of(CorelaType inner, CorelaType *out) {
  for (gsize i = 0; i < G_N_ELEMENTS(optionals); i++) {
    if (optionals[i].inner == inner) {
      if (out != NULL) {
        *out = optionals[i].optional;
      }
      return TRUE;
    }
  }
  return FALSE;
}

static CorelaType inner_of(CorelaType optional) {
  for (gsize i = 0; i < G_N_ELEMENTS(optionals); i++) {
    if (optionals[i].optional == optional) {
      return optionals[i].inner;
    }
  }
  g_assert_not_reached();
}

typedef struct {
  CorelaType type;
  union {
    gint64 i;
    guint64 u;
    gdouble f;
    guint32 shift;
    gboolean b;
    const gchar *s;
  };
  gboolean some;
} CorelaValue;

__extension__ typedef __int128 Wide;

typedef struct {
  gchar name[CORELA_NAME_MAX];
  gsize line;
  gboolean ranged;
  gint32 from;
  gint32 to;
  GArray *except;
  gboolean used;
} Aka;

typedef struct CorelaVar CorelaVar;

struct CorelaVar {
  gchar name[CORELA_NAME_MAX];
  gsize line;
  CorelaValue value;
  gboolean mutable;
  const gchar *declared_by;
  CorelaVar *target;
  const Aka *aka;
  GArray *ara;
  guint32 max_len;
  CorelaValue *element;
};

typedef enum {
  FRAME_MAIN,
  FRAME_FN,
  FRAME_IF,
  FRAME_ELSE,
  FRAME_WHILE,
  FRAME_FOR,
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
} Frame;

typedef enum {
  HEAD_IF,
  HEAD_ELSE_IF,
  HEAD_ELSE,
  HEAD_WHILE,
  HEAD_FOR,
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
  CorelaValue start;
  CorelaValue end;
  gchar binding[CORELA_NAME_MAX];
  CorelaValue bound;
} Head;

typedef struct {
  gchar name[CORELA_NAME_MAX];
  CorelaType type;
  const gchar *by;
  const Aka *aka;
  gboolean ara;
} Slot;

typedef struct {
  gchar name[CORELA_NAME_MAX];
  gsize line;
  gsize di_index;
  GArray *params;
  GArray *rets;
} Fn;

typedef struct {
  const gchar *name;
  const Fn *fn;
  CorelaValue *results;
  guint stack_base;
  guint heap_mark;
  GHashTable *out_of_scope_at;

  CorelaVar *chain;
  gboolean chain_assign;
  CorelaType chain_type;
  gsize chain_line;

  GArray *frames;
  gboolean returned;

  gboolean pending;
  Head head;

  gboolean after_if;
  gboolean after_if_live;
  gboolean after_if_taken;
  gsize after_else_line;
} Body;

typedef struct {
  const gchar *path;
  gsize line;
  gboolean trace;
  gchar **lines;
  CorelaResult *result;

  CorelaVar *stack;
  guint stack_len;

  GPtrArray *heap;
  GStringChunk *strings;
  GPtrArray *fns;
  GPtrArray *akas;
  guint depth;
  gboolean assert_stopped;

  Body body;
} Interp;

static const gchar *const keywords[] = {
    "main",
    "gfx_main",
    "di",
    "do",
    "val",
    "set_val",
    "var",
    "to",
    "assert",
    "expect",
    "set_var",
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
    "fn",
    "call",
    "of",
    "with",
    "ret",
    "f32_eq",
    "f64_eq",
    "aka_i32",
    "except",
    "bool_ara",
    "max_len",
    "ara_len",
    "some",
    "none_bool",
    "true_optional_bool",
    "false_optional_bool",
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
};

static const gchar AKA_SUFFIX[] = "_aka_i32";
static const gchar LEGA_FILE[] = "lega.corela";
static const gchar LEGA_LANGUAGE_PATH[] = "corela_lega/lega.corela";

static const gchar SHIFT_PREFIX[] = "shift_";
static const gchar ARA_PREFIX[] = "ara_";
static const gchar ARA_SUFFIX[] = "_ara";
static const gchar OPTIONAL_MARK[] = "_optional_";
static const gchar NONE_PREFIX[] = "none_";
static const gchar ARA_EXAMPLE[] = "set_var flags to bool_ara max_len 8_u32";

static gboolean is_block_joule(const gchar *s) {
  return g_str_equal(s, "main") || g_str_equal(s, "gfx_main") ||
         g_str_equal(s, "di") || g_str_equal(s, "do");
}

G_GNUC_PRINTF(2, 3)
static gboolean fail(Interp *in, const gchar *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  g_autofree gchar *msg = g_strdup_vprintf(fmt, args);
  va_end(args);
  g_printerr("corela: %s:%" G_GSIZE_FORMAT ": %s\n", in->path, in->line, msg);
  return FALSE;
}

static const gchar *type_name(CorelaType type) { return types[type].name; }

static CorelaValue *value_of(CorelaVar *var) {
  if (var->element != NULL) {
    return var->element;
  }
  return var->target != NULL ? &var->target->value : &var->value;
}

static gboolean is_number(CorelaType type) {
  TypeKind kind = types[type].kind;
  return kind != KIND_SHIFT && kind != KIND_BOOL && kind != KIND_STR &&
         kind != KIND_OPTIONAL;
}

static gboolean is_real(CorelaType type) {
  return types[type].kind == KIND_REAL;
}

static gboolean number_type(const gchar *suffix, CorelaType *out) {
  for (guint t = 0; t < G_N_ELEMENTS(types); t++) {
    if (is_number((CorelaType)t) && g_str_equal(suffix, types[t].suffix)) {
      *out = (CorelaType)t;
      return TRUE;
    }
  }
  return FALSE;
}

static void int_range(CorelaType type, Wide *min, Wide *max) {
  switch (type) {
    case CORELA_TYPE_I32:
      *min = G_MININT32, *max = G_MAXINT32;
      return;
    case CORELA_TYPE_I64:
      *min = G_MININT64, *max = G_MAXINT64;
      return;
    case CORELA_TYPE_U32:
      *min = 0, *max = G_MAXUINT32;
      return;
    case CORELA_TYPE_U64:
      *min = 0, *max = G_MAXUINT64;
      return;
    case CORELA_TYPE_F32:
    case CORELA_TYPE_F64:
    case CORELA_TYPE_SHIFT:
    case CORELA_TYPE_BOOL:
    case CORELA_TYPE_STR:
    case CORELA_TYPE_OPTIONAL_BOOL:
    case CORELA_TYPE_OPTIONAL_I32:
    case CORELA_TYPE_OPTIONAL_I64:
    case CORELA_TYPE_OPTIONAL_U32:
    case CORELA_TYPE_OPTIONAL_U64:
    case CORELA_TYPE_OPTIONAL_F32:
    case CORELA_TYPE_OPTIONAL_F64:
      break;
  }
  g_assert_not_reached();
}

static Wide int_get(const CorelaValue *v) {
  return types[v->type].kind == KIND_SIGNED ? (Wide)v->i : (Wide)v->u;
}

static gboolean int_fits(CorelaType type, Wide w) {
  Wide min, max;
  int_range(type, &min, &max);
  return w >= min && w <= max;
}

static gboolean int_set(CorelaType type, Wide w, CorelaValue *out) {
  if (!int_fits(type, w)) {
    return FALSE;
  }
  out->type = type;
  if (types[type].kind == KIND_SIGNED) {
    out->i = (gint64)w;
  } else {
    out->u = (guint64)w;
  }
  return TRUE;
}

static gboolean real_set(CorelaType type, gdouble f, CorelaValue *out) {
  if (!isfinite(f) || (type == CORELA_TYPE_F32 && fabs(f) > FLT_MAX)) {
    return FALSE;
  }
  out->type = type;
  out->f = type == CORELA_TYPE_F32 ? (gdouble)(gfloat)f : f;
  return TRUE;
}

static gchar *real_to_string(const CorelaValue *v) {
  gchar buf[G_ASCII_DTOSTR_BUF_SIZE];
  for (gint precision = 1; precision <= 17; precision++) {
    gchar format[8];
    g_snprintf(format, sizeof format, "%%.%dg", precision);
    g_ascii_formatd(buf, sizeof buf, format, v->f);
    gdouble back = g_ascii_strtod(buf, NULL);
    if (v->type == CORELA_TYPE_F32 ? (gfloat)back == (gfloat)v->f
                                   : back == v->f) {
      break;
    }
  }
  gchar *dot = strchr(buf, '.');
  if (dot != NULL) {
    *dot = 'd';
  }
  return g_strdup_printf("%s%s_%s", buf,
                         dot == NULL && strchr(buf, 'e') == NULL ? "d0" : "",
                         types[v->type].suffix);
}

static gchar *value_to_string(const CorelaValue *v) {
  switch (types[v->type].kind) {
    case KIND_SIGNED:
      return g_strdup_printf("%" G_GINT64_FORMAT "_%s", v->i,
                             types[v->type].suffix);
    case KIND_UNSIGNED:
      return g_strdup_printf("%" G_GUINT64_FORMAT "_%s", v->u,
                             types[v->type].suffix);
    case KIND_REAL:
      return real_to_string(v);
    case KIND_SHIFT: {
      if (v->shift == 0) {
        return g_strdup("no shift");
      }
      g_autoptr(GString) s = g_string_new(NULL);
      for (guint bit = 0; bit < CORELA_SHIFT_BITS; bit++) {
        if (v->shift & (1u << bit)) {
          if (s->len > 0) {
            g_string_append(s, " shift_or ");
          }
          g_string_append_printf(s, "%s%u", SHIFT_PREFIX, bit);
        }
      }
      return g_string_free(g_steal_pointer(&s), FALSE);
    }
    case KIND_BOOL:
      return g_strdup(v->b ? "true_bool" : "false_bool");
    case KIND_STR:
      return g_strdup_printf("\"%s\"_str", v->s);
    case KIND_OPTIONAL: {
      CorelaType inner = inner_of(v->type);
      if (!v->some) {
        return g_strdup_printf("%s%s", NONE_PREFIX, types[inner].suffix);
      }
      CorelaValue plain = *v;
      plain.type = inner;
      g_autofree gchar *shown = value_to_string(&plain);
      int keep = (int)(strlen(shown) - strlen(types[inner].suffix) - 1);
      return g_strdup_printf("%.*s%s%s", keep, shown, OPTIONAL_MARK,
                             types[inner].suffix);
    }
  }
  g_assert_not_reached();
}

static gboolean value_equal(const CorelaValue *a, const CorelaValue *b) {
  if (a->type != b->type) {
    return FALSE;
  }
  switch (types[a->type].kind) {
    case KIND_SIGNED:
      return a->i == b->i;
    case KIND_UNSIGNED:
      return a->u == b->u;
    case KIND_REAL:
      return a->f == b->f;
    case KIND_SHIFT:
      return a->shift == b->shift;
    case KIND_BOOL:
      return a->b == b->b;
    case KIND_STR:
      return g_str_equal(a->s, b->s);
    case KIND_OPTIONAL: {
      if (a->some != b->some || !a->some) {
        return a->some == b->some;
      }
      CorelaValue x = *a, y = *b;
      x.type = y.type = inner_of(a->type);
      return value_equal(&x, &y);
    }
  }
  g_assert_not_reached();
}

typedef enum {
  MATH_ADD,
  MATH_SUBTRACT,
  MATH_MULTIPLY,
  MATH_DIVIDE,
  MATH_MOD,
  MATH_MIN,
  MATH_MAX,
  MATH_HYPOT,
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

typedef enum {
  ARITY_FOLD,
  ARITY_BINARY,
  ARITY_UNARY,
} Arity;

typedef struct {
  const gchar *name;
  MathOp op;
  Arity arity;
  gboolean reals_only;
  const gchar *roles[2];
} MathEntry;

static const MathEntry math_ops[] = {
    {"math_add", MATH_ADD, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_subtract", MATH_SUBTRACT, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_multiply", MATH_MULTIPLY, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_divide", MATH_DIVIDE, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_mod", MATH_MOD, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_min", MATH_MIN, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_max", MATH_MAX, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_hypot", MATH_HYPOT, ARITY_FOLD, TRUE, {NULL, NULL}},
    {"math_pow", MATH_POW, ARITY_BINARY, FALSE, {"base", "exponent"}},
    {"math_atan2", MATH_ATAN2, ARITY_BINARY, TRUE, {"y", "x"}},
    {"math_abs", MATH_ABS, ARITY_UNARY, FALSE, {NULL, NULL}},
    {"math_sqrt", MATH_SQRT, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_floor", MATH_FLOOR, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_ceil", MATH_CEIL, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_round", MATH_ROUND, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_sin", MATH_SIN, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_cos", MATH_COS, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_tan", MATH_TAN, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_asin", MATH_ASIN, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_acos", MATH_ACOS, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_log", MATH_LOG, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_log10", MATH_LOG10, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_log1p", MATH_LOG1P, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_exp", MATH_EXP, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"math_expm1", MATH_EXPM1, ARITY_UNARY, TRUE, {NULL, NULL}},
    {"str_add", MATH_STR_ADD, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"str_trim", MATH_STR_TRIM, ARITY_UNARY, FALSE, {NULL, NULL}},
    {"str_trim_left", MATH_STR_TRIM_LEFT, ARITY_UNARY, FALSE, {NULL, NULL}},
    {"str_trim_right", MATH_STR_TRIM_RIGHT, ARITY_UNARY, FALSE, {NULL, NULL}},
};

static const MathEntry *find_math(const gchar *joule) {
  for (gsize i = 0; i < G_N_ELEMENTS(math_ops); i++) {
    if (g_str_equal(joule, math_ops[i].name)) {
      return &math_ops[i];
    }
  }
  return NULL;
}

static gboolean is_keyword(const gchar *s) {
  for (gsize i = 0; i < G_N_ELEMENTS(keywords); i++) {
    if (g_str_equal(s, keywords[i])) {
      return TRUE;
    }
  }
  CorelaType type;
  return find_math(s) != NULL || number_type(s, &type);
}

static CorelaVar *find_stack(Interp *in, const gchar *name) {
  for (guint i = in->body.stack_base; i < in->stack_len; i++) {
    if (g_str_equal(in->stack[i].name, name)) {
      return &in->stack[i];
    }
  }
  return NULL;
}

static CorelaVar *find_heap(Interp *in, const gchar *name, guint *index) {
  for (guint i = in->body.heap_mark; i < in->heap->len; i++) {
    CorelaVar *var = g_ptr_array_index(in->heap, i);
    if (g_str_equal(var->name, name)) {
      if (index != NULL) {
        *index = i;
      }
      return var;
    }
  }
  return NULL;
}

static const Fn *find_fn(Interp *in, const gchar *name) {
  for (guint i = 0; i < in->fns->len; i++) {
    const Fn *fn = g_ptr_array_index(in->fns, i);
    if (g_str_equal(fn->name, name)) {
      return fn;
    }
  }
  return NULL;
}

static CorelaVar *find_var(Interp *in, const gchar *name) {
  CorelaVar *var = find_stack(in, name);
  return var != NULL ? var : find_heap(in, name, NULL);
}

static Aka *find_aka(Interp *in, const gchar *name) {
  for (guint i = 0; i < in->akas->len; i++) {
    Aka *aka = g_ptr_array_index(in->akas, i);
    if (g_str_equal(aka->name, name)) {
      return aka;
    }
  }
  return NULL;
}

static gboolean aka_has(const Aka *aka, gint64 value) {
  if (aka->ranged && (value < aka->from || value >= aka->to)) {
    return FALSE;
  }
  for (guint i = 0; i < aka->except->len; i++) {
    if (g_array_index(aka->except, gint32, i) == value) {
      return FALSE;
    }
  }
  return TRUE;
}

static gchar *aka_describe(const Aka *aka) {
  GString *s = g_string_new(NULL);
  if (aka->ranged) {
    g_string_append_printf(s, " from %d_i32 to %d_i32", aka->from, aka->to);
  }
  if (aka->except->len > 0) {
    g_string_append(s, " except");
  }
  for (guint i = 0; i < aka->except->len; i++) {
    g_string_append_printf(s, " %d_i32", g_array_index(aka->except, gint32, i));
  }
  return g_string_free(s, FALSE);
}

static gboolean aka_refusal(Interp *in, const gchar *fn_name, const Aka *aka,
                            gint64 value) {
  g_autofree gchar *values = aka_describe(aka);
  return fail(in,
              "'%s' needs %s, an i32%s, but is given %" G_GINT64_FORMAT "_i32",
              fn_name, aka->name, values, value);
}

static gboolean has_aka_word(const gchar *name, gsize len) {
  g_autofree gchar *part = g_strndup(name, len);
  return g_str_equal(part, "aka") || g_str_has_prefix(part, "aka_") ||
         g_str_has_suffix(part, "_aka") || strstr(part, "_aka_") != NULL;
}

static const gchar *aka_tail(const gchar *name) {
  if (!g_str_has_suffix(name, AKA_SUFFIX)) {
    return NULL;
  }
  for (gsize i = strlen(name) - strlen(AKA_SUFFIX); i-- > 1;) {
    if (name[i] == '_') {
      return name + i;
    }
  }
  return NULL;
}

static gchar *aka_tail_name(const gchar *tail) {
  return g_strndup(tail + 1, strlen(tail + 1) - strlen(AKA_SUFFIX));
}

static gboolean aka_reserved(Interp *in, const gchar *name) {
  return fail(in,
              "'%s': the word 'aka' is reserved for parameters of an aka_i32, "
              "as in view_fov_aka_i32",
              name);
}

static int aka_base_len(const CorelaVar *var) {
  return (int)(strlen(var->name) - strlen(var->aka->name) - 1 -
               strlen(AKA_SUFFIX));
}

static gboolean aka_unconverted(Interp *in, const CorelaVar *var) {
  return fail(in,
              "'%s' is %s, an aka_i32, which is converted before its other "
              "uses, as in 'val %.*s to %s as i32'",
              var->name, var->aka->name, aka_base_len(var), var->name,
              var->name);
}

static CorelaVar *owner_of(CorelaVar *var) {
  return var->target != NULL ? var->target : var;
}

static gboolean is_ara_type(const gchar *joule) {
  if (!g_str_has_suffix(joule, ARA_SUFFIX)) {
    return FALSE;
  }
  gsize len = strlen(joule) - strlen(ARA_SUFFIX);
  for (gsize t = 0; t < G_N_ELEMENTS(types); t++) {
    if (strlen(types[t].suffix) == len &&
        g_str_has_prefix(joule, types[t].suffix)) {
      return TRUE;
    }
  }
  return FALSE;
}

static gboolean ara_base(const gchar *joule, CorelaType *out) {
  if (!is_ara_type(joule)) {
    return FALSE;
  }
  gsize len = strlen(joule) - strlen(ARA_SUFFIX);
  for (gsize i = 0; i < G_N_ELEMENTS(optionals); i++) {
    const gchar *suffix = types[optionals[i].inner].suffix;
    if (strlen(suffix) == len && g_str_has_prefix(joule, suffix)) {
      *out = optionals[i].inner;
      return TRUE;
    }
  }
  return FALSE;
}

static gboolean is_ara(CorelaVar *var) { return owner_of(var)->ara != NULL; }

static gboolean ara_as_value(Interp *in, CorelaVar *var) {
  const gchar *name = var->name;
  return fail(in,
              "'%s' is %s_ara; take an element with INDEX_%s, as in "
              "0_%s, or its length with 'ara_len %s'",
              name, type_name(owner_of(var)->value.type), name, name, name);
}

static gboolean looks_like_type(const gchar *s) {
  gsize letters = strspn(s, "abcdefghijklmnopqrstuvwxyz");
  gsize digits = strspn(s + letters, "0123456789");
  return letters > 0 && digits > 0 && s[letters + digits] == '\0';
}

static gboolean all_digits(const gchar *s) {
  return s[0] != '\0' && s[strspn(s, "0123456789")] == '\0';
}

static gboolean is_optional(CorelaType type) {
  return types[type].kind == KIND_OPTIONAL;
}

static void fit_optional(CorelaType want, CorelaValue *v) {
  CorelaType optional;
  if (is_optional(want) && optional_of(v->type, &optional) &&
      optional == want) {
    v->type = want;
    v->some = TRUE;
  }
}

static CorelaType element_type(CorelaVar *ara) {
  CorelaType optional;
  if (!optional_of(ara->value.type, &optional)) {
    g_assert_not_reached();
  }
  return optional;
}

static CorelaVar *longer_ara_ending(CorelaVar *var, const gchar *joule,
                                    CorelaVar *best) {
  gsize len = strlen(joule), name_len = strlen(var->name);
  if (is_ara(var) && len > name_len + 1 && joule[len - name_len - 1] == '_' &&
      g_str_has_suffix(joule, var->name) &&
      (best == NULL || name_len > strlen(best->name))) {
    return var;
  }
  return best;
}

static CorelaVar *ara_ending(Interp *in, const gchar *joule) {
  CorelaVar *best = NULL;
  for (guint i = in->body.stack_base; i < in->stack_len; i++) {
    best = longer_ara_ending(&in->stack[i], joule, best);
  }
  for (guint i = in->body.heap_mark; i < in->heap->len; i++) {
    best = longer_ara_ending(g_ptr_array_index(in->heap, i), joule, best);
  }
  return best;
}

static gboolean eval_atom(Interp *in, const gchar *joule, CorelaValue *out);

static gint element_of(Interp *in, const gchar *joule, CorelaVar **out,
                       guint *index) {
  if (find_var(in, joule) != NULL) {
    return 0;
  }
  CorelaVar *named = ara_ending(in, joule);
  if (named == NULL) {
    return 0;
  }
  CorelaVar *ara = owner_of(named);
  g_autofree gchar *prefix =
      g_strndup(joule, strlen(joule) - strlen(named->name) - 1);
  guint64 at;
  if (all_digits(prefix)) {
    if (!g_ascii_string_to_unsigned(prefix, 10, 0, G_MAXUINT32, &at, NULL)) {
      fail(in, "index %s of '%s' is outside the u32 range", prefix,
           named->name);
      return -1;
    }
  } else {
    if (find_var(in, prefix) == NULL) {
      fail(in,
           "'%s' reads as an element of %s, but '%s' is not declared; the "
           "index is a u32 or a number, as in 0_%s",
           joule, named->name, prefix, named->name);
      return -1;
    }
    CorelaValue index_value;
    if (!eval_atom(in, prefix, &index_value)) {
      return -1;
    }
    if (index_value.type != CORELA_TYPE_U32) {
      fail(in, "an index is a u32, but '%s' is %s", prefix,
           type_name(index_value.type));
      return -1;
    }
    at = index_value.u;
  }
  if (at >= ara->max_len) {
    fail(in,
         "index %" G_GUINT64_FORMAT
         "_u32 is out of bounds for '%s', whose "
         "max_len is %u_u32",
         at, named->name, ara->max_len);
    return -1;
  }
  *out = ara;
  *index = (guint)at;
  return 1;
}

static CorelaValue element_value(CorelaVar *ara, guint index) {
  if (index < ara->ara->len) {
    return g_array_index(ara->ara, CorelaValue, index);
  }
  return (CorelaValue){.type = element_type(ara)};
}

static gboolean is_literal(const gchar *joule) {
  return g_ascii_isdigit(joule[0]) || joule[0] == '-' || joule[0] == '"';
}

static gboolean no_such_optional(Interp *in, const gchar *joule) {
  return fail(in, "'%s': an optional is of %s for now", joule, OPTIONAL_TYPES);
}

static gboolean optional_atom(Interp *in, const gchar *joule,
                              CorelaValue *out) {
  gboolean none = g_str_has_prefix(joule, NONE_PREFIX);
  const gchar *mark = strstr(joule, OPTIONAL_MARK);
  const gchar *suffix = none           ? joule + strlen(NONE_PREFIX)
                        : mark != NULL ? mark + strlen(OPTIONAL_MARK)
                                       : "";
  for (gsize i = 0; i < G_N_ELEMENTS(optionals); i++) {
    if (!g_str_equal(suffix, types[optionals[i].inner].suffix)) {
      continue;
    }
    if (none) {
      *out = (CorelaValue){.type = optionals[i].optional};
      return TRUE;
    }
    g_autofree gchar *plain =
        g_strdup_printf("%.*s_%s", (int)(mark - joule), joule, suffix);
    if (!is_literal(plain) && !g_str_equal(plain, "true_bool") &&
        !g_str_equal(plain, "false_bool")) {
      return fail(in,
                  "'%s' is not a value; a present optional is written as a "
                  "value, as in 7_optional_i32 or true_optional_bool",
                  joule);
    }
    if (!eval_atom(in, plain, out)) {
      return FALSE;
    }
    fit_optional(optionals[i].optional, out);
    return TRUE;
  }
  return no_such_optional(in, joule);
}

static gboolean is_optional_joule(const gchar *joule) {
  return g_str_has_prefix(joule, NONE_PREFIX) ||
         strstr(joule, "_optional_") != NULL;
}

static gboolean parse_str(Interp *in, const gchar *joule, CorelaValue *out) {
  const gchar *close = strchr(joule + 1, '"');
  if (close == NULL) {
    return fail(in, "unterminated string %s", joule);
  }
  if (!g_str_equal(close + 1, "_str")) {
    return fail(in, "a string needs the suffix _str, as in \"text\"_str");
  }
  g_autofree gchar *text = g_strndup(joule + 1, (gsize)(close - joule - 1));
  if (strchr(text, '\\') != NULL) {
    return fail(in, "escape sequences are not supported in strings");
  }
  if (!g_utf8_validate(text, -1, NULL)) {
    return fail(in, "a string must be valid UTF-8");
  }
  *out = (CorelaValue){.type = CORELA_TYPE_STR,
                       .s = g_string_chunk_insert_const(in->strings, text)};
  return TRUE;
}

static gboolean parse_literal(Interp *in, const gchar *joule,
                              CorelaValue *out) {
  const gchar *underscore = strrchr(joule, '_');
  if (underscore == NULL) {
    return fail(in,
                "literal '%s' needs a type suffix, as in %s_i32 (i32, i64, "
                "u32, u64, f32, f64)",
                joule, joule);
  }

  const gchar *suffix = underscore + 1;
  CorelaType type;
  if (!number_type(suffix, &type)) {
    return fail(in,
                "literal '%s': unknown type '%s' (i32, i64, u32, u64, f32, "
                "f64)",
                joule, suffix);
  }

  g_autofree gchar *digits = g_strndup(joule, (gsize)(underscore - joule));
  if (strchr(digits, '.') != NULL) {
    return fail(in,
                "literal '%s': the decimal separator is the letter d, as in "
                "1d5_f32",
                joule);
  }
  const gchar *p = digits + (digits[0] == '-');
  gsize whole = strspn(p, "0123456789");
  gboolean fraction = p[whole] == 'd';
  gsize decimals = fraction ? strspn(p + whole + 1, "0123456789") : 0;
  if (whole == 0 || (fraction && decimals == 0) ||
      p[whole + fraction + decimals] != '\0') {
    return fail(in, "literal '%s' is not a number", joule);
  }
  if (fraction && !is_real(type)) {
    return fail(in, "literal '%s': %s can't have a fraction", joule,
                type_name(type));
  }
  if (digits[0] == '-' && types[type].kind == KIND_UNSIGNED) {
    return fail(in, "literal '%s': %s can't be negative", joule,
                type_name(type));
  }

  gboolean ok;
  Wide min, max;
  switch (types[type].kind) {
    case KIND_SIGNED: {
      gint64 n;
      int_range(type, &min, &max);
      ok = g_ascii_string_to_signed(digits, 10, (gint64)min, (gint64)max, &n,
                                    NULL) &&
           int_set(type, n, out);
      break;
    }
    case KIND_UNSIGNED: {
      guint64 n;
      int_range(type, &min, &max);
      ok = g_ascii_string_to_unsigned(digits, 10, 0, (guint64)max, &n, NULL) &&
           int_set(type, n, out);
      break;
    }
    case KIND_REAL: {
      g_autofree gchar *c = g_strdup(digits);
      g_strdelimit(c, "d", '.');
      ok = real_set(type, g_ascii_strtod(c, NULL), out);
      break;
    }
    case KIND_SHIFT:
    case KIND_BOOL:
    case KIND_STR:
    case KIND_OPTIONAL:
    default:
      g_assert_not_reached();
  }
  if (!ok) {
    return fail(in, "literal '%s' is outside the %s range", joule, suffix);
  }
  return TRUE;
}

static gboolean parse_shift(Interp *in, const gchar *joule, CorelaValue *out) {
  const gchar *digits = joule + strlen(SHIFT_PREFIX);
  guint64 bit;
  gboolean canonical = digits[0] != '\0' &&
                       (digits[0] != '0' || digits[1] == '\0') &&
                       g_ascii_isdigit(digits[0]);
  if (!canonical || !g_ascii_string_to_unsigned(
                        digits, 10, 0, CORELA_SHIFT_BITS - 1, &bit, NULL)) {
    return fail(in, "'%s' is not a shift; shifts are %s0 .. %s%d", joule,
                SHIFT_PREFIX, SHIFT_PREFIX, CORELA_SHIFT_BITS - 1);
  }
  *out = (CorelaValue){.type = CORELA_TYPE_SHIFT, .shift = 1u << bit};
  return TRUE;
}

static gboolean eval_atom(Interp *in, const gchar *joule, CorelaValue *out) {
  if (g_str_equal(joule, "true_bool") || g_str_equal(joule, "false_bool")) {
    *out = (CorelaValue){.type = CORELA_TYPE_BOOL,
                         .b = g_str_equal(joule, "true_bool")};
    return TRUE;
  }
  if (joule[0] == '"') {
    return parse_str(in, joule, out);
  }
  CorelaVar *ara;
  guint index;
  gint element = element_of(in, joule, &ara, &index);
  if (element != 0) {
    if (element > 0) {
      *out = element_value(ara, index);
    }
    return element > 0;
  }
  if (is_optional_joule(joule) && find_var(in, joule) == NULL) {
    return optional_atom(in, joule, out);
  }
  if (is_literal(joule)) {
    return parse_literal(in, joule, out);
  }
  if (g_str_has_prefix(joule, SHIFT_PREFIX) && !is_keyword(joule)) {
    return parse_shift(in, joule, out);
  }

  CorelaVar *var = find_stack(in, joule);
  if (var == NULL) {
    var = find_heap(in, joule, NULL);
  }
  if (var != NULL) {
    if (var->aka != NULL) {
      return aka_unconverted(in, var);
    }
    if (is_ara(var)) {
      return ara_as_value(in, var);
    }
    *out = *value_of(var);
    return TRUE;
  }

  gpointer line;
  if (g_hash_table_lookup_extended(in->body.out_of_scope_at, joule, NULL,
                                   &line)) {
    return fail(in,
                "'%s' went out of scope at the 'do' on line %" G_GSIZE_FORMAT,
                joule, GPOINTER_TO_SIZE(line));
  }
  if (find_aka(in, joule) != NULL) {
    return fail(in,
                "'%s' is an aka_i32, which is only the type of a parameter, "
                "as in value_%s_aka_i32",
                joule, joule);
  }
  if (is_keyword(joule)) {
    return fail(in, "expected a value, got the keyword '%s'", joule);
  }
  if (find_fn(in, joule) != NULL) {
    return fail(in,
                "'%s' is a fn; take its value on a line of its own, as in "
                "'val NAME to %s ...'",
                joule, joule);
  }
  if (has_aka_word(joule, strlen(joule))) {
    return aka_reserved(in, joule);
  }
  return fail(in, "'%s' is not declared", joule);
}

static gboolean eval_typed_atom(Interp *in, const gchar *joule, CorelaType type,
                                const gchar *op, CorelaValue *out) {
  if (!eval_atom(in, joule, out)) {
    return FALSE;
  }
  if (out->type != type) {
    return fail(in, "%s needs %s, but '%s' is %s", op, type_name(type), joule,
                type_name(out->type));
  }
  return TRUE;
}

static gboolean check_arity(Interp *in, const MathEntry *m, gboolean then,
                            gsize total) {
  switch (m->arity) {
    case ARITY_FOLD:
      if (total >= 2) {
        return TRUE;
      }
      return then ? fail(in, "'then %s' needs at least one value", m->name)
                  : fail(in, "%s needs at least two values", m->name);
    case ARITY_BINARY:
      if (total == 2) {
        return TRUE;
      }
      return then ? fail(in,
                         "'then %s' needs exactly one value, the %s; the "
                         "value so far is the %s",
                         m->name, m->roles[1], m->roles[0])
                  : fail(in, "%s needs exactly two values, the %s and the %s",
                         m->name, m->roles[0], m->roles[1]);
    case ARITY_UNARY:
      if (total == 1) {
        return TRUE;
      }
      return then ? fail(in,
                         "'then %s' takes no values; it works on the value so "
                         "far",
                         m->name)
                  : fail(in, "%s needs exactly one value", m->name);
  }
  g_assert_not_reached();
}

static gboolean zero_divisor(Interp *in, const MathEntry *m, const gchar *joule,
                             const CorelaValue *r) {
  if (is_literal(joule)) {
    return fail(in, "%s by zero", m->name);
  }
  g_autofree gchar *s = value_to_string(r);
  return fail(in, "%s by zero ('%s' is %s)", m->name, joule, s);
}

static gboolean out_of_range(Interp *in, const MathEntry *m, CorelaType type,
                             const gchar *joule) {
  if (joule == NULL) {
    return fail(in, "%s: the result is outside the %s range", m->name,
                types[type].suffix);
  }
  return fail(in, "%s: the result is outside the %s range (at '%s')", m->name,
              types[type].suffix, joule);
}

static gboolean int_pow(CorelaType type, Wide base, Wide exp, Wide *out) {
  Wide result = 1;
  while (exp > 0) {
    if ((exp & 1) && (__builtin_mul_overflow(result, base, &result) ||
                      !int_fits(type, result))) {
      return FALSE;
    }
    exp >>= 1;
    if (exp > 0 && __builtin_mul_overflow(base, base, &base)) {
      return FALSE;
    }
  }
  *out = result;
  return TRUE;
}

static gboolean int_step(Interp *in, const MathEntry *m, CorelaValue *acc,
                         const CorelaValue *r, const gchar *joule) {
  Wide a = int_get(acc), b = r != NULL ? int_get(r) : 0, out = 0;
  gboolean overflow = FALSE;
  switch (m->op) {
    case MATH_ADD:
      overflow = __builtin_add_overflow(a, b, &out);
      break;
    case MATH_SUBTRACT:
      overflow = __builtin_sub_overflow(a, b, &out);
      break;
    case MATH_MULTIPLY:
      overflow = __builtin_mul_overflow(a, b, &out);
      break;
    case MATH_DIVIDE:
    case MATH_MOD:
      if (b == 0) {
        return zero_divisor(in, m, joule, r);
      }
      out = m->op == MATH_DIVIDE ? a / b : a % b;
      break;
    case MATH_MIN:
      out = a < b ? a : b;
      break;
    case MATH_MAX:
      out = a > b ? a : b;
      break;
    case MATH_POW:
      if (b < 0) {
        return fail(in,
                    "math_pow of %s needs an exponent of 0 or more, but '%s' "
                    "is negative",
                    type_name(acc->type), joule);
      }
      overflow = !int_pow(acc->type, a, b, &out);
      break;
    case MATH_ABS:
      out = a < 0 ? -a : a;
      break;
    default:
      g_assert_not_reached();
  }
  if (overflow || !int_set(acc->type, out, acc)) {
    return out_of_range(in, m, acc->type, joule);
  }
  return TRUE;
}

G_GNUC_PRINTF(3, 4)
static gboolean domain_error(Interp *in, const CorelaValue *v, const gchar *fmt,
                             ...) {
  va_list args;
  va_start(args, fmt);
  g_autofree gchar *what = g_strdup_vprintf(fmt, args);
  va_end(args);
  g_autofree gchar *s = value_to_string(v);
  return fail(in, "%s, got %s", what, s);
}

static gboolean real_step(Interp *in, const MathEntry *m, CorelaValue *acc,
                          const CorelaValue *r, const gchar *joule) {
  gdouble a = acc->f, b = r != NULL ? r->f : 0, out;
  switch (m->op) {
    case MATH_ADD:
      out = a + b;
      break;
    case MATH_SUBTRACT:
      out = a - b;
      break;
    case MATH_MULTIPLY:
      out = a * b;
      break;
    case MATH_DIVIDE:
    case MATH_MOD:
      if (b == 0) {
        return zero_divisor(in, m, joule, r);
      }
      out = m->op == MATH_DIVIDE ? a / b : fmod(a, b);
      break;
    case MATH_MIN:
      out = fmin(a, b);
      break;
    case MATH_MAX:
      out = fmax(a, b);
      break;
    case MATH_HYPOT:
      out = hypot(a, b);
      break;
    case MATH_POW:
      if (a < 0 && b != trunc(b)) {
        return fail(in,
                    "math_pow of a negative number needs a whole exponent, "
                    "but '%s' has a fraction",
                    joule);
      }
      if (a == 0 && b < 0) {
        return fail(in,
                    "math_pow of zero to a negative power is division by "
                    "zero");
      }
      out = pow(a, b);
      break;
    case MATH_ATAN2:
      out = atan2(a, b);
      break;
    case MATH_ABS:
      out = fabs(a);
      break;
    case MATH_SQRT:
      if (a < 0) {
        return domain_error(in, acc, "math_sqrt needs a value of 0 or more");
      }
      out = sqrt(a);
      break;
    case MATH_FLOOR:
      out = floor(a);
      break;
    case MATH_CEIL:
      out = ceil(a);
      break;
    case MATH_ROUND:
      out = round(a);
      break;
    case MATH_SIN:
      out = sin(a);
      break;
    case MATH_COS:
      out = cos(a);
      break;
    case MATH_TAN:
      out = tan(a);
      break;
    case MATH_ASIN:
    case MATH_ACOS:
      if (a < -1 || a > 1) {
        return domain_error(in, acc, "%s needs a value from -1 to 1", m->name);
      }
      out = m->op == MATH_ASIN ? asin(a) : acos(a);
      break;
    case MATH_LOG:
    case MATH_LOG10:
      if (a <= 0) {
        return domain_error(in, acc, "%s needs a value greater than 0",
                            m->name);
      }
      out = m->op == MATH_LOG ? log(a) : log10(a);
      break;
    case MATH_LOG1P:
      if (a <= -1) {
        return domain_error(in, acc,
                            "math_log1p needs a value greater than -1");
      }
      out = log1p(a);
      break;
    case MATH_EXP:
      out = exp(a);
      break;
    case MATH_EXPM1:
      out = expm1(a);
      break;
    default:
      g_assert_not_reached();
  }
  if (!real_set(acc->type, out, acc)) {
    return out_of_range(in, m, acc->type, joule);
  }
  return TRUE;
}

static gboolean is_str_op(const MathEntry *m) { return m->op >= MATH_STR_ADD; }

static gboolean is_trim_space(const gchar *p) {
  return g_unichar_isspace(g_utf8_get_char(p));
}

static void str_step(Interp *in, const MathEntry *m, CorelaValue *acc,
                     const CorelaValue *r) {
  g_autofree gchar *made = NULL;
  if (m->op == MATH_STR_ADD) {
    made = g_strconcat(acc->s, r->s, NULL);
  } else {
    const gchar *start = acc->s;
    const gchar *end = start + strlen(start);
    while (m->op != MATH_STR_TRIM_RIGHT && start < end &&
           is_trim_space(start)) {
      start = g_utf8_next_char(start);
    }
    while (m->op != MATH_STR_TRIM_LEFT && end > start &&
           is_trim_space(g_utf8_prev_char(end))) {
      end = g_utf8_prev_char(end);
    }
    made = g_strndup(start, (gsize)(end - start));
  }
  acc->s = g_string_chunk_insert_const(in->strings, made);
}

static gboolean math_step(Interp *in, const MathEntry *m, CorelaValue *acc,
                          const CorelaValue *r, const gchar *joule) {
  if (is_str_op(m)) {
    str_step(in, m, acc, r);
    return TRUE;
  }
  return is_real(acc->type) ? real_step(in, m, acc, r, joule)
                            : int_step(in, m, acc, r, joule);
}

static gboolean math_apply(Interp *in, const MathEntry *m, const gchar *first,
                           CorelaValue *acc, gchar **joules, gsize n) {
  gboolean on_str = is_str_op(m);
  if (on_str ? acc->type != CORELA_TYPE_STR : !is_number(acc->type)) {
    return fail(in, "%s needs %s, but '%s' is %s", m->name,
                on_str ? "a str" : "a number", first, type_name(acc->type));
  }
  if (m->reals_only && !is_real(acc->type)) {
    return fail(in, "%s needs an f32 or an f64, but '%s' is %s", m->name, first,
                type_name(acc->type));
  }
  if (m->arity == ARITY_UNARY) {
    return math_step(in, m, acc, NULL, NULL);
  }
  for (gsize i = 0; i < n; i++) {
    CorelaValue r;
    if (!eval_atom(in, joules[i], &r)) {
      return FALSE;
    }
    if (r.type != acc->type) {
      return fail(in,
                  "%s works on one type at a time: '%s' is %s, but '%s' is "
                  "%s",
                  m->name, first, type_name(acc->type), joules[i],
                  type_name(r.type));
    }
    if (!math_step(in, m, acc, &r, joules[i])) {
      return FALSE;
    }
  }
  return TRUE;
}

static gboolean shift_or_tail(Interp *in, gchar **joules, gsize n,
                              CorelaValue *acc) {
  if (n == 0 || n % 2 != 0) {
    return fail(in, "expected 'shift_or SHIFT', repeated as needed");
  }
  for (gsize i = 0; i < n; i += 2) {
    if (!g_str_equal(joules[i], "shift_or")) {
      return fail(in, "expected 'shift_or', got '%s'", joules[i]);
    }
    CorelaValue v;
    if (!eval_typed_atom(in, joules[i + 1], CORELA_TYPE_SHIFT, "shift_or",
                         &v)) {
      return FALSE;
    }
    acc->shift |= v.shift;
  }
  return TRUE;
}

static gboolean as_step(Interp *in, const gchar *type_joule, CorelaValue *acc) {
  for (gsize i = 0; i < G_N_ELEMENTS(optionals); i++) {
    if (g_str_equal(type_joule, types[optionals[i].optional].suffix)) {
      if (acc->type != optionals[i].inner) {
        return fail(in, "'as %s' takes %s, but the value is %s", type_joule,
                    type_name(optionals[i].inner), type_name(acc->type));
      }
      fit_optional(optionals[i].optional, acc);
      return TRUE;
    }
  }
  if (is_optional(acc->type)) {
    return fail(in,
                "'as %s': %s is opened with 'if some VALUE to NAME', not "
                "converted",
                type_joule, type_name(acc->type));
  }
  CorelaType to;
  if (!number_type(type_joule, &to)) {
    return fail(in,
                "'as %s': '%s' is not a number type; 'as' takes i32, i64, "
                "u32, u64, f32 or f64",
                type_joule, type_joule);
  }
  if (!is_number(acc->type)) {
    return fail(in, "'as %s' converts numbers, but the value is %s", type_joule,
                type_name(acc->type));
  }
  CorelaValue out;
  gboolean ok;
  if (is_real(to)) {
    ok =
        real_set(to, is_real(acc->type) ? acc->f : (gdouble)int_get(acc), &out);
  } else if (is_real(acc->type)) {
    gdouble whole = trunc(acc->f);
    ok = fabs(whole) < ldexp(1, 127) && int_set(to, (Wide)whole, &out);
  } else {
    ok = int_set(to, int_get(acc), &out);
  }
  if (!ok) {
    g_autofree gchar *v = value_to_string(acc);
    return fail(in, "'as %s': %s is outside the %s range", type_joule, v,
                type_joule);
  }
  *acc = out;
  return TRUE;
}

static gboolean as_tail(Interp *in, gchar **joules, gsize n, CorelaValue *acc) {
  for (gsize i = 0; i < n; i += 2) {
    if (!g_str_equal(joules[i], "as")) {
      return fail(in, "expected 'as TYPE', got '%s'", joules[i]);
    }
    if (i + 1 == n) {
      return fail(in, "'as' needs a type: i32, i64, u32, u64, f32 or f64");
    }
    if (!as_step(in, joules[i + 1], acc)) {
      return FALSE;
    }
  }
  return TRUE;
}

static gboolean no_as_in_math(Interp *in, const MathEntry *m, gchar **joules,
                              gsize n) {
  for (gsize i = 0; i < n; i++) {
    if (g_str_equal(joules[i], "as")) {
      return fail(in,
                  "'as' converts a single value, not the values of %s; "
                  "convert the result on a 'then as TYPE' line",
                  m->name);
    }
  }
  return TRUE;
}

static gboolean eval_call(Interp *in, gchar **joules, gsize n,
                          CorelaValue *out);

static CorelaVar *find_ara(Interp *in, const gchar *name) {
  CorelaVar *var = find_var(in, name);
  if (var == NULL) {
    CorelaValue value;
    if (eval_atom(in, name, &value)) {
      fail(in, "'%s' is a value, not an ara", name);
    }
    return NULL;
  }
  if (!is_ara(var)) {
    fail(in, "'%s' is %s, not an ara", name, type_name(value_of(var)->type));
    return NULL;
  }
  return owner_of(var);
}

static gboolean eval_ara(Interp *in, gchar **joules, gsize n,
                         CorelaValue *out) {
  if (is_ara_type(joules[0])) {
    return fail(in, "a %s is declared on a line of its own, as in '%s'",
                joules[0], ARA_EXAMPLE);
  }
  if (n != 2) {
    return fail(in, "expected 'ara_len NAME', as in 'ara_len flags'");
  }
  CorelaVar *ara = find_ara(in, joules[1]);
  if (ara == NULL) {
    return FALSE;
  }
  *out = (CorelaValue){.type = CORELA_TYPE_U32, .u = ara->max_len};
  return TRUE;
}

static gboolean eval_expr(Interp *in, gchar **joules, gsize n,
                          CorelaValue *out) {
  if (n == 0) {
    return fail(in, "missing value");
  }
  if (is_ara_type(joules[0]) || g_str_equal(joules[0], "ara_len")) {
    return eval_ara(in, joules, n, out);
  }
  if (g_str_has_suffix(joules[0], "_fn")) {
    return eval_call(in, joules, n, out);
  }
  const MathEntry *m = find_math(joules[0]);
  if (m != NULL) {
    if (!no_as_in_math(in, m, joules + 1, n - 1) ||
        !check_arity(in, m, FALSE, n - 1) || !eval_atom(in, joules[1], out)) {
      return FALSE;
    }
    return math_apply(in, m, joules[1], out, joules + 2, n - 2);
  }
  if (n == 1) {
    return eval_atom(in, joules[0], out);
  }

  if (g_str_equal(joules[1], "as")) {
    CorelaVar *var = find_var(in, joules[0]);
    if (var != NULL && var->aka != NULL && n >= 3 &&
        g_str_equal(joules[2], "i32")) {
      *out = *value_of(var);
      return as_tail(in, joules + 3, n - 3, out);
    }
    return eval_atom(in, joules[0], out) && as_tail(in, joules + 1, n - 1, out);
  }

  if (g_str_equal(joules[1], "shift_or")) {
    return eval_typed_atom(in, joules[0], CORELA_TYPE_SHIFT, "shift_or", out) &&
           shift_or_tail(in, joules + 1, n - 1, out);
  }

  return fail(in,
              "expected a value, a variable, 'VALUE as TYPE', "
              "'math_OP VALUE ...', 'str_OP VALUE ...' or 'SHIFT shift_or "
              "SHIFT ...', got '%s ...'",
              joules[0]);
}

typedef enum {
  COND_SHIFT_HAS,
  COND_EQ,
  COND_NOT_EQ,
  COND_GT,
  COND_LT,
  COND_GE,
  COND_LE,
  COND_EQ_3,
  COND_EQ_6,
  COND_NOT_EQ_3,
  COND_NOT_EQ_6,
  COND_F32_EQ,
  COND_F64_EQ,
} CondOp;

static const struct {
  const gchar *name;
  CondOp op;
} cond_ops[] = {
    {"shift_has", COND_SHIFT_HAS},
    {"eq", COND_EQ},
    {"not_eq", COND_NOT_EQ},
    {"gt", COND_GT},
    {"lt", COND_LT},
    {"ge", COND_GE},
    {"le", COND_LE},
    {"eq_3", COND_EQ_3},
    {"eq_6", COND_EQ_6},
    {"not_eq_3", COND_NOT_EQ_3},
    {"not_eq_6", COND_NOT_EQ_6},
    {"f32_eq", COND_F32_EQ},
    {"f64_eq", COND_F64_EQ},
};

static gboolean f32_nearly_equal(gfloat a, gfloat b) {
  gfloat abs_a = fabsf(a);
  gfloat abs_b = fabsf(b);
  gfloat diff = fabsf(a - b);
  if (a == b) {
    return TRUE;
  }
  if (a == 0.0f || b == 0.0f || abs_a + abs_b < FLT_MIN) {
    return diff < CORELA_F32_EQ_EPSILON * FLT_MIN;
  }
  return diff / fminf(abs_a + abs_b, FLT_MAX) < CORELA_F32_EQ_EPSILON;
}

static gboolean f64_nearly_equal(gdouble a, gdouble b) {
  gdouble abs_a = fabs(a);
  gdouble abs_b = fabs(b);
  gdouble diff = fabs(a - b);
  if (a == b) {
    return TRUE;
  }
  if (a == 0.0 || b == 0.0 || abs_a + abs_b < DBL_MIN) {
    return diff < CORELA_F64_EQ_EPSILON * DBL_MIN;
  }
  return diff / fmin(abs_a + abs_b, DBL_MAX) < CORELA_F64_EQ_EPSILON;
}

static gint compare_numbers(const CorelaValue *a, const CorelaValue *b) {
  if (is_real(a->type)) {
    return (a->f > b->f) - (a->f < b->f);
  }
  Wide x = int_get(a), y = int_get(b);
  return (x > y) - (x < y);
}

static gboolean eval_some(Interp *in, gchar **joules, gsize n,
                          CorelaValue *inner, gboolean *out) {
  if (n == 0) {
    return fail(in, "'some' needs a value, as in 'some 0_flags'");
  }
  for (gsize i = 0; i < n; i++) {
    if (g_str_equal(joules[i], "to")) {
      return fail(in,
                  "'some VALUE to NAME' stands alone on an 'if' or 'else if' "
                  "line");
    }
  }
  CorelaValue value;
  if (!eval_expr(in, joules, n, &value)) {
    return FALSE;
  }
  if (!is_optional(value.type)) {
    return fail(in, "'some' asks an optional, but '%s' is %s", joules[0],
                type_name(value.type));
  }
  *out = value.some;
  if (inner != NULL) {
    *inner = value;
    inner->type = inner_of(value.type);
    inner->some = FALSE;
  }
  return TRUE;
}

static gboolean eval_comparison(Interp *in, gchar **joules, gsize n,
                                gboolean *out) {
  if (n > 0 && g_str_equal(joules[0], "some")) {
    return eval_some(in, joules + 1, n - 1, NULL, out);
  }
  gsize k = 0;
  const gchar *name = NULL;
  CondOp op = COND_EQ;
  for (; k < n && name == NULL; k++) {
    for (gsize c = 0; c < G_N_ELEMENTS(cond_ops); c++) {
      if (g_str_equal(joules[k], cond_ops[c].name)) {
        name = cond_ops[c].name;
        op = cond_ops[c].op;
      }
    }
  }
  if (name == NULL && n > 0) {
    CorelaValue value;
    if (!eval_expr(in, joules, n, &value)) {
      return FALSE;
    }
    if (value.type != CORELA_TYPE_BOOL) {
      g_autofree gchar *shown = value_to_string(&value);
      if (is_optional(value.type)) {
        return fail(in,
                    "a condition is a bool, but '%s' is %s; ask 'some %s to "
                    "NAME'",
                    joules[0], type_name(value.type), joules[0]);
      }
      if (!is_number(value.type)) {
        return fail(in, "a condition is a bool or 'A OP B', but %s is %s",
                    shown, type_name(value.type));
      }
      return fail(in,
                  "a condition is a bool or 'A OP B', but %s is %s; compare "
                  "it, as in '%s gt 0_%s'",
                  shown, type_name(value.type), joules[0],
                  types[value.type].suffix);
    }
    *out = value.b;
    return TRUE;
  }
  k--;
  if (name == NULL || k == 0 || k == n - 1) {
    return fail(in,
                "expected a condition: a bool, or '[not] A OP B' (OP: eq, "
                "not_eq, gt, lt, ge, le, eq_3, eq_6, not_eq_3, not_eq_6, "
                "f32_eq, f64_eq, shift_has)");
  }

  CorelaValue left, right;
  if (!eval_expr(in, joules, k, &left) ||
      !eval_expr(in, joules + k + 1, n - k - 1, &right)) {
    return FALSE;
  }

  switch (op) {
    case COND_SHIFT_HAS:
      if (left.type != CORELA_TYPE_SHIFT || right.type != CORELA_TYPE_SHIFT) {
        return fail(in, "shift_has needs a shift on both sides, got %s and %s",
                    type_name(left.type), type_name(right.type));
      }
      *out = (left.shift & right.shift) == right.shift;
      return TRUE;

    case COND_EQ:
    case COND_NOT_EQ:
      fit_optional(left.type, &right);
      fit_optional(right.type, &left);
      if (left.type != right.type) {
        return fail(in, "%s compares two values of one type, got %s and %s",
                    name, type_name(left.type), type_name(right.type));
      }
      *out = value_equal(&left, &right) == (op == COND_EQ);
      return TRUE;

    case COND_GT:
    case COND_LT:
    case COND_GE:
    case COND_LE: {
      if (!is_number(left.type) || left.type != right.type) {
        return fail(in, "%s compares two numbers of one type, got %s and %s",
                    name, type_name(left.type), type_name(right.type));
      }
      gint c = compare_numbers(&left, &right);
      *out = op == COND_GT   ? c > 0
             : op == COND_LT ? c < 0
             : op == COND_GE ? c >= 0
                             : c <= 0;
      return TRUE;
    }

    case COND_EQ_3:
    case COND_EQ_6:
    case COND_NOT_EQ_3:
    case COND_NOT_EQ_6: {
      if (!is_real(left.type) || left.type != right.type) {
        return fail(in, "%s compares two f32 or two f64 values, got %s and %s",
                    name, type_name(left.type), type_name(right.type));
      }
      gdouble tolerance = op == COND_EQ_3 || op == COND_NOT_EQ_3 ? 1e-3 : 1e-6;
      gboolean close = fabs(left.f - right.f) <= tolerance;
      *out = close == (op == COND_EQ_3 || op == COND_EQ_6);
      return TRUE;
    }

    case COND_F32_EQ:
    case COND_F64_EQ: {
      CorelaType want = op == COND_F32_EQ ? CORELA_TYPE_F32 : CORELA_TYPE_F64;
      if (left.type != want || right.type != want) {
        if (is_real(left.type) && left.type == right.type) {
          return fail(in, "%s compares two %s values, got two %s; use %s_eq",
                      name, types[want].suffix, types[left.type].suffix,
                      types[left.type].suffix);
        }
        return fail(in, "%s compares two %s values, got %s and %s", name,
                    types[want].suffix, type_name(left.type),
                    type_name(right.type));
      }
      *out = op == COND_F32_EQ
                 ? f32_nearly_equal((gfloat)left.f, (gfloat)right.f)
                 : f64_nearly_equal(left.f, right.f);
      return TRUE;
    }
  }
  g_assert_not_reached();
}

static gboolean eval_cond(Interp *in, gchar **joules, gsize n, gboolean *out) {
  gboolean negate = n > 0 && g_str_equal(joules[0], "not");
  if (negate) {
    joules++;
    n--;
  }
  if (!eval_comparison(in, joules, n, out)) {
    return FALSE;
  }
  *out ^= negate;
  return TRUE;
}

static gboolean check_identifier(Interp *in, const gchar *name,
                                 const gchar *what) {
  gboolean valid = g_ascii_isalpha(name[0]) || name[0] == '_';
  for (const gchar *p = name; *p; p++) {
    valid = valid && (g_ascii_isalnum(*p) || *p == '_');
  }
  if (!valid) {
    return fail(in, "'%s' is not a valid %s name", name, what);
  }
  if (strlen(name) >= CORELA_NAME_MAX) {
    return fail(in, "%s name '%s' is longer than %d characters", what, name,
                CORELA_NAME_MAX - 1);
  }
  if (is_keyword(name)) {
    return fail(in, "'%s' is a keyword and can't be a %s name", name, what);
  }
  if (g_str_has_prefix(name, SHIFT_PREFIX)) {
    return fail(in, "'%s': names starting with '%s' are reserved for shifts",
                name, SHIFT_PREFIX);
  }
  if (g_str_has_prefix(name, NONE_PREFIX)) {
    return fail(in,
                "'%s': names starting with '%s' are reserved, as in "
                "none_bool",
                name, NONE_PREFIX);
  }
  if (g_str_has_prefix(name, ARA_PREFIX)) {
    return fail(in,
                "'%s': names starting with '%s' are reserved, as in ara_len",
                name, ARA_PREFIX);
  }
  if (g_str_has_suffix(name, ARA_SUFFIX) && !g_str_equal(what, "parameter")) {
    return fail(in,
                "'%s': names ending in '%s' are reserved for ara parameters, "
                "as in 'set_var flags_bool_ara'",
                name, ARA_SUFFIX);
  }
  gsize len = strlen(name);
  const gchar *tail = aka_tail(name);
  if (g_str_equal(what, "parameter") && tail != NULL) {
    g_autofree gchar *aka_name = aka_tail_name(tail);
    if (find_aka(in, aka_name) != NULL) {
      len = (gsize)(tail - name);
    }
  }
  if (has_aka_word(name, len)) {
    return aka_reserved(in, name);
  }
  return TRUE;
}

static gboolean check_new_name(Interp *in, const gchar *name) {
  if (!check_identifier(in, name, "variable")) {
    return FALSE;
  }
  if (g_str_has_suffix(name, "_fn")) {
    return fail(in, "'%s': names ending in '_fn' are reserved for fns", name);
  }
  if (find_aka(in, name) != NULL) {
    return fail(in, "'%s' is already an aka_i32", name);
  }
  CorelaVar *ara = ara_ending(in, name);
  if (ara != NULL) {
    return fail(in, "'%s' would read as an element of %s", name, ara->name);
  }

  CorelaVar *existing = find_stack(in, name);
  if (existing == NULL) {
    existing = find_heap(in, name, NULL);
  }
  if (existing != NULL) {
    return fail(in, "'%s' is already declared at line %" G_GSIZE_FORMAT, name,
                existing->line);
  }
  return TRUE;
}

static CorelaVar *push_var(Interp *in, const gchar *name, gsize line,
                           const CorelaValue *value, gboolean mutable,
                           const gchar *declared_by) {
  if (in->stack_len == CORELA_STACK_SLOTS) {
    fail(in, "stack overflow: more than %d variables at once",
         CORELA_STACK_SLOTS);
    return NULL;
  }
  CorelaVar *var = &in->stack[in->stack_len++];
  g_strlcpy(var->name, name, sizeof var->name);
  var->line = line;
  var->value = *value;
  var->mutable = mutable;
  var->declared_by = declared_by;
  var->target = NULL;
  var->aka = NULL;
  var->ara = NULL;
  var->max_len = 0;
  var->element = NULL;
  g_hash_table_remove(in->body.out_of_scope_at, var->name);
  return var;
}

static gboolean declare_ara(Interp *in, gchar **joules, gsize n) {
  if (!g_str_equal(joules[0], "set_var")) {
    return fail(in, "an ara is declared with set_var, as in '%s'", ARA_EXAMPLE);
  }
  const gchar *type = joules[3];
  CorelaType base;
  if (!ara_base(type, &base)) {
    return fail(in, "'%s': an ara is of %s for now", type, OPTIONAL_TYPES);
  }
  if (n != 6 || !g_str_equal(joules[4], "max_len")) {
    return fail(in,
                "expected 'set_var NAME to TYPE_ara max_len LENGTH', as "
                "in '%s'; its elements are set on the lines after it",
                ARA_EXAMPLE);
  }
  if (looks_like_type(joules[1])) {
    return fail(in,
                "'%s' can't be the name of an ara, as 0_%s would read as "
                "a number",
                joules[1], joules[1]);
  }
  for (guint i = in->body.stack_base; i < in->stack_len; i++) {
    const gchar *other = in->stack[i].name;
    gsize len = strlen(other), name_len = strlen(joules[1]);
    if (len > name_len + 1 && other[len - name_len - 1] == '_' &&
        g_str_has_suffix(other, joules[1])) {
      return fail(in,
                  "'%s' (line %" G_GSIZE_FORMAT
                  ") would read as an element "
                  "of %s, so the ara needs another name",
                  other, in->stack[i].line, joules[1]);
    }
  }
  CorelaValue max_len;
  if (!eval_atom(in, joules[5], &max_len)) {
    return FALSE;
  }
  if (max_len.type != CORELA_TYPE_U32) {
    return fail(in, "max_len is a u32, as a length is, but '%s' is %s",
                joules[5], type_name(max_len.type));
  }
  if (max_len.u < 1) {
    return fail(in, "max_len is at least 1_u32, but is 0_u32");
  }
  CorelaVar *var = g_new0(CorelaVar, 1);
  g_ptr_array_add(in->heap, var);
  g_strlcpy(var->name, joules[1], sizeof var->name);
  var->line = in->line;
  var->value = (CorelaValue){.type = base};
  var->mutable = TRUE;
  var->declared_by = "set_var";
  var->ara = g_array_new(FALSE, TRUE, sizeof(CorelaValue));
  var->max_len = (guint32)max_len.u;
  g_hash_table_remove(in->body.out_of_scope_at, var->name);
  if (in->trace) {
    g_printerr("trace: set_var %s = %s max_len %u -> heap @ %p\n", var->name,
               type, var->max_len, (void *)var);
  }
  return TRUE;
}

static gboolean exec_declare(Interp *in, gchar **joules, gsize n,
                             gboolean on_heap) {
  if (n < 4 || !g_str_equal(joules[2], "to")) {
    return fail(in, "expected '%s NAME to VALUE'", joules[0]);
  }
  if (!check_new_name(in, joules[1])) {
    return FALSE;
  }
  if (is_ara_type(joules[3])) {
    return declare_ara(in, joules, n);
  }

  CorelaValue value;
  if (!eval_expr(in, joules + 3, n - 3, &value)) {
    return FALSE;
  }

  CorelaVar *var;
  gboolean mutable =
      g_str_equal(joules[0], "var") || g_str_equal(joules[0], "set_var");
  if (on_heap) {
    var = g_new0(CorelaVar, 1);
    g_ptr_array_add(in->heap, var);
    g_strlcpy(var->name, joules[1], sizeof var->name);
    var->line = in->line;
    var->value = value;
    var->mutable = mutable;
    var->declared_by = mutable ? "set_var" : "set_val";
    g_hash_table_remove(in->body.out_of_scope_at, var->name);
  } else {
    var = push_var(in, joules[1], in->line, &value, mutable,
                   mutable ? "var" : "val");
    if (var == NULL) {
      return FALSE;
    }
  }

  if (in->trace) {
    g_autofree gchar *s = value_to_string(&value);
    g_printerr("trace: %s %s = %s -> %s @ %p\n", joules[0], var->name, s,
               on_heap ? "heap" : "stack", (void *)var);
  }
  in->body.chain = var;
  return TRUE;
}

static CorelaVar *chain_var(Interp *in, const gchar *what, gchar **joules,
                            gsize n) {
  CorelaVar *var = in->body.chain;
  if (var == NULL) {
    fail(in,
         "'%s' must follow a val, var, set_val or 'NAME to' line (or "
         "another continuation line)",
         what);
    return NULL;
  }
  for (gsize i = 1; i < n; i++) {
    if (g_str_equal(joules[i], var->name)) {
      fail(in, "'%s' can't be used in its own continuation lines", var->name);
      return NULL;
    }
  }
  return var;
}

static void trace_chain(Interp *in, const gchar *what, CorelaVar *var) {
  if (in->trace) {
    g_autofree gchar *s = value_to_string(value_of(var));
    g_printerr("trace: %s %s = %s @ %p\n", what, var->name, s, (void *)var);
  }
}

static gboolean exec_then(Interp *in, gchar **joules, gsize n) {
  CorelaVar *var = chain_var(in, "then", joules, n);
  if (var == NULL) {
    return FALSE;
  }
  if (n >= 2 && g_str_equal(joules[1], "as")) {
    CorelaValue acc = *value_of(var);
    if (!as_tail(in, joules + 1, n - 1, &acc)) {
      return FALSE;
    }
    *value_of(var) = acc;
    trace_chain(in, "then", var);
    return TRUE;
  }
  const MathEntry *m = n >= 2 ? find_math(joules[1]) : NULL;
  if (m == NULL) {
    return fail(in,
                "expected 'then math_OP ...', 'then str_OP ...' or 'then as "
                "TYPE', as in 'then math_add 1_i32', 'then str_trim' or 'then "
                "as f64'");
  }
  if (!no_as_in_math(in, m, joules + 2, n - 2) ||
      !check_arity(in, m, TRUE, n - 1)) {
    return FALSE;
  }
  CorelaValue acc = *value_of(var);
  if (!math_apply(in, m, var->name, &acc, joules + 2, n - 2)) {
    return FALSE;
  }
  *value_of(var) = acc;
  trace_chain(in, "then", var);
  return TRUE;
}

static gboolean exec_shift_or(Interp *in, gchar **joules, gsize n) {
  CorelaVar *var = chain_var(in, "shift_or", joules, n);
  if (var == NULL) {
    return FALSE;
  }
  if (value_of(var)->type != CORELA_TYPE_SHIFT) {
    return fail(in,
                "'shift_or' needs a shift, but '%s' (line %" G_GSIZE_FORMAT
                ") is %s",
                var->name, var->line, type_name(value_of(var)->type));
  }
  CorelaValue acc = *value_of(var);
  if (!shift_or_tail(in, joules, n, &acc)) {
    return FALSE;
  }
  *value_of(var) = acc;
  trace_chain(in, "shift_or", var);
  return TRUE;
}

static gboolean exec_assert(Interp *in, gchar **joules, gsize n,
                            CorelaResult *result) {
  gsize k = 1;
  while (k < n && !g_str_equal(joules[k], "expect")) {
    k++;
  }
  if (k == n || k == 1 || k == n - 1) {
    return fail(in, "expected 'assert VALUE expect VALUE'");
  }

  CorelaValue actual, expected;
  if (!eval_expr(in, joules + 1, k - 1, &actual) ||
      !eval_expr(in, joules + k + 1, n - k - 1, &expected)) {
    return FALSE;
  }

  fit_optional(actual.type, &expected);
  fit_optional(expected.type, &actual);
  result->asserts_total++;
  if (value_equal(&actual, &expected)) {
    result->asserts_passed++;
  } else {
    g_autofree gchar *a = value_to_string(&actual);
    g_autofree gchar *e = value_to_string(&expected);
    g_printerr("corela: %s:%" G_GSIZE_FORMAT
               ": assert failed: got %s, expected %s\n",
               in->path, in->line, a, e);
    if (in->body.fn != NULL) {
      in->assert_stopped = TRUE;
      return FALSE;
    }
  }
  return TRUE;
}

static gboolean exec_return(Interp *in, gchar **joules, gsize n,
                            CorelaResult *result) {
  if (n != 2 || !(g_str_equal(joules[1], "exit_success") ||
                  g_str_equal(joules[1], "exit_failure"))) {
    return fail(in, "expected 'return exit_success' or 'return exit_failure'");
  }
  result->exit_failure = g_str_equal(joules[1], "exit_failure");
  in->body.returned = TRUE;
  if (in->trace) {
    g_printerr("trace: return %s\n", joules[1]);
  }
  return TRUE;
}

static gchar *slot_names(const GArray *slots) {
  g_autoptr(GString) s = g_string_new(NULL);
  for (guint i = 0; i < slots->len; i++) {
    if (i > 0) {
      g_string_append(s, i + 1 == slots->len ? " and " : ", ");
    }
    g_string_append(s, g_array_index(slots, Slot, i).name);
  }
  return g_string_free(g_steal_pointer(&s), FALSE);
}

static gboolean find_slot(const GArray *slots, const gchar *name,
                          guint *index) {
  for (guint i = 0; i < slots->len; i++) {
    if (g_str_equal(g_array_index(slots, Slot, i).name, name)) {
      *index = i;
      return TRUE;
    }
  }
  return FALSE;
}

static gboolean no_such_ret(Interp *in, const Fn *fn, const gchar *name) {
  if (fn->rets->len == 0) {
    return fail(in, "'%s' returns nothing, so it has no '%s'", fn->name, name);
  }
  g_autofree gchar *names = slot_names(fn->rets);
  return fail(in, "'%s' returns %s; it has no '%s'", fn->name, names, name);
}

static void body_open(Interp *in, const gchar *name, const Fn *fn,
                      FrameKind kind, gsize line, gboolean live) {
  in->body = (Body){
      .name = name,
      .fn = fn,
      .stack_base = in->stack_len,
      .heap_mark = in->heap->len,
      .out_of_scope_at =
          g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL),
      .frames = g_array_new(FALSE, FALSE, sizeof(Frame)),
  };
  Frame base = {
      .kind = kind,
      .line = line,
      .live = live,
      .stack_mark = in->stack_len,
      .heap_mark = in->heap->len,
  };
  g_array_append_val(in->body.frames, base);
}

static void body_close(Interp *in) {
  g_hash_table_unref(in->body.out_of_scope_at);
  g_array_unref(in->body.frames);
}

static gboolean walk_body(Interp *in, gsize di_index, gsize *end);

static void heap_var_free(gpointer p) {
  CorelaVar *var = p;
  if (var->ara != NULL) {
    g_array_unref(var->ara);
  }
  g_free(var);
}

static void free_heap(Interp *in, guint mark) {
  while (in->heap->len > mark) {
    guint last = in->heap->len - 1;
    CorelaVar *var = g_ptr_array_index(in->heap, last);
    if (in->trace) {
      g_printerr("trace: free %s %s -> heap @ %p\n", var->declared_by,
                 var->name, (void *)var);
    }
    g_hash_table_insert(in->body.out_of_scope_at, g_strdup(var->name),
                        GSIZE_TO_POINTER(in->line));
    g_ptr_array_remove_index(in->heap, last);
  }
}

static gboolean take_ref(Interp *in, const Fn *fn, const Slot *slot,
                         const gchar *joule, CorelaVar **out) {
  CorelaVar *var = find_stack(in, joule);
  gboolean on_heap = var != NULL && var->target != NULL;
  if (var == NULL) {
    var = find_heap(in, joule, NULL);
    on_heap = var != NULL;
  }
  if (var == NULL) {
    CorelaValue value;
    if (!eval_atom(in, joule, &value)) {
      return FALSE;
    }
    return fail(in,
                "'%s' needs a %s for %s, but '%s' is a value; declare it "
                "first, as in '%s NAME to %s'",
                fn->name, slot->by, slot->name, joule, slot->by, joule);
  }
  if (!on_heap) {
    return fail(in,
                "'%s' needs a %s for %s, but '%s' is a %s on the stack; "
                "declare it with '%s %s to ...'",
                fn->name, slot->by, slot->name, joule, var->declared_by,
                slot->by, joule);
  }
  if (g_str_equal(slot->by, "set_var") && !var->mutable) {
    return fail(in,
                "'%s' needs a set_var for %s, but '%s' is a %s and can't be "
                "changed",
                fn->name, slot->name, joule, var->declared_by);
  }
  if (slot->ara && !is_ara(var)) {
    return fail(in, "'%s' needs %s_ara for %s, but '%s' is %s", fn->name,
                type_name(slot->type), slot->name, joule,
                type_name(value_of(var)->type));
  }
  if (!slot->ara && is_ara(var)) {
    return fail(in, "'%s' needs %s for %s, but '%s' is %s_ara", fn->name,
                type_name(slot->type), slot->name, joule,
                type_name(value_of(var)->type));
  }
  if (slot->ara && value_of(var)->type != slot->type) {
    return fail(in, "'%s' needs %s_ara for %s, but '%s' is %s_ara", fn->name,
                type_name(slot->type), slot->name, joule,
                type_name(value_of(var)->type));
  }
  if (value_of(var)->type != slot->type) {
    return fail(in, "'%s' needs %s for %s, but '%s' is %s", fn->name,
                type_name(slot->type), slot->name, joule,
                type_name(value_of(var)->type));
  }
  *out = owner_of(var);
  return TRUE;
}

typedef struct {
  const Fn *fn;
  gchar **args;
  gsize n_args;
  gchar **takes;
  gsize n_takes;
} Call;

static gboolean parse_call(Interp *in, gchar **joules, gsize n, Call *out) {
  const gchar *name = joules[0];
  const Fn *fn = find_fn(in, name);
  if (fn == NULL) {
    return fail(in,
                "'%s' is not a fn; a fn is defined at the top level, as in "
                "'fn %s a_i32 ret b_i32'",
                name, name);
  }
  gsize k = 1;
  while (k < n && !g_str_equal(joules[k], "with")) {
    k++;
  }
  *out = (Call){.fn = fn};
  if (k > 1) {
    if (!g_str_equal(joules[1], "of")) {
      return fail(in,
                  "expected 'of VALUE ...' or 'with ret NAME ...' after "
                  "'%s', got '%s'",
                  name, joules[1]);
    }
    if (k == 2) {
      return fail(in, "'of' needs at least one value");
    }
    out->args = joules + 2;
    out->n_args = k - 2;
  }
  if (k < n) {
    if (k + 2 >= n || !g_str_equal(joules[k + 1], "ret")) {
      return fail(in, "expected 'with ret NAME ...', as in 'with ret sum_i32'");
    }
    out->takes = joules + k + 2;
    out->n_takes = n - k - 2;
  }
  return TRUE;
}

static gboolean call_fn(Interp *in, const Call *c, CorelaValue *results) {
  const Fn *fn = c->fn;
  guint want = fn->params->len;
  if (c->n_args != want) {
    if (want == 0) {
      return fail(in, "'%s' takes no values; leave out 'of'", fn->name);
    }
    g_autofree gchar *names = slot_names(fn->params);
    return fail(in, "'%s' takes %u value%s (%s), got %" G_GSIZE_FORMAT,
                fn->name, want, want == 1 ? "" : "s", names, c->n_args);
  }
  if (in->depth == CORELA_CALL_DEPTH) {
    return fail(in,
                "more than %d calls deep; does '%s' call itself without end?",
                CORELA_CALL_DEPTH, fn->name);
  }
  g_autofree CorelaValue *values = g_new0(CorelaValue, MAX(want, 1));
  g_autofree CorelaVar **targets = g_new0(CorelaVar *, MAX(want, 1));
  for (guint p = 0; p < want; p++) {
    const Slot *slot = &g_array_index(fn->params, Slot, p);
    if (slot->by != NULL) {
      if (!take_ref(in, fn, slot, c->args[p], &targets[p])) {
        return FALSE;
      }
      values[p] = targets[p]->value;
      continue;
    }
    CorelaVar *given = slot->aka != NULL ? find_var(in, c->args[p]) : NULL;
    if (given != NULL && given->aka == slot->aka) {
      values[p] = *value_of(given);
      continue;
    }
    if (!eval_atom(in, c->args[p], &values[p])) {
      return FALSE;
    }
    fit_optional(slot->type, &values[p]);
    if (values[p].type != slot->type) {
      return fail(in, "'%s' needs %s for %s, but '%s' is %s", fn->name,
                  type_name(slot->type), slot->name, c->args[p],
                  type_name(values[p].type));
    }
    if (slot->aka != NULL && !aka_has(slot->aka, values[p].i)) {
      return aka_refusal(in, fn->name, slot->aka, values[p].i);
    }
  }
  if (in->trace) {
    g_printerr("trace: call %s\n", fn->name);
  }

  gsize call_line = in->line;
  guint stack_mark = in->stack_len;
  Body caller = in->body;
  body_open(in, fn->name, fn, FRAME_FN, fn->line, TRUE);
  in->body.results = results;
  in->depth++;
  gboolean ok = TRUE;
  for (guint p = 0; ok && p < want; p++) {
    const Slot *slot = &g_array_index(fn->params, Slot, p);
    gboolean by_set_var = slot->by != NULL && g_str_equal(slot->by, "set_var");
    const gchar *declared_by = slot->by == NULL ? "parameter"
                               : by_set_var     ? "set_var parameter"
                                                : "set_val parameter";
    CorelaVar *param =
        push_var(in, slot->name, fn->line, &values[p], by_set_var, declared_by);
    ok = param != NULL;
    if (ok) {
      param->target = targets[p];
      param->aka = slot->aka;
    }
  }
  gsize end = 0;
  ok = ok && walk_body(in, fn->di_index, &end);
  if (ok && !in->body.returned && fn->rets->len > 0) {
    in->line = end + 1;
    g_autofree gchar *names = slot_names(fn->rets);
    ok =
        fail(in, "'%s' reached its 'do' without returning %s", fn->name, names);
  }
  in->depth--;
  free_heap(in, in->body.heap_mark);
  body_close(in);
  in->body = caller;
  in->stack_len = stack_mark;
  in->line = call_line;
  if (!ok) {
    if (in->depth == 0) {
      fail(in, "(in the call to '%s')", fn->name);
    }
    return FALSE;
  }
  if (in->trace) {
    g_printerr("trace: %s returns\n", fn->name);
  }
  return TRUE;
}

static gboolean eval_call(Interp *in, gchar **joules, gsize n,
                          CorelaValue *out) {
  Call c;
  if (!parse_call(in, joules, n, &c)) {
    return FALSE;
  }
  const Fn *fn = c.fn;
  guint index = 0;
  if (c.n_takes > 1) {
    return fail(in,
                "here '%s' gives one value; take several on a line of their "
                "own, as in 'call %s ... with ret A B'",
                fn->name, fn->name);
  }
  if (c.n_takes == 1 && !find_slot(fn->rets, c.takes[0], &index)) {
    return no_such_ret(in, fn, c.takes[0]);
  }
  if (c.n_takes == 0 && fn->rets->len != 1) {
    if (fn->rets->len == 0) {
      return fail(in,
                  "'%s' returns nothing, so it has no value to take; run it "
                  "with 'call %s'",
                  fn->name, fn->name);
    }
    g_autofree gchar *names = slot_names(fn->rets);
    return fail(in, "'%s' returns %s; pick one with 'with ret NAME'", fn->name,
                names);
  }
  g_autofree CorelaValue *results = g_new0(CorelaValue, MAX(fn->rets->len, 1));
  if (!call_fn(in, &c, results)) {
    return FALSE;
  }
  *out = results[index];
  return TRUE;
}

static gboolean exec_call(Interp *in, gchar **joules, gsize n) {
  if (n < 2) {
    return fail(in,
                "expected 'call NAME_fn [of VALUE ...] [with ret NAME [to "
                "NAME] ...]'");
  }
  Call c;
  if (!parse_call(in, joules + 1, n - 1, &c)) {
    return FALSE;
  }
  const Fn *fn = c.fn;
  guint rets = fn->rets->len;
  if (c.n_takes == 0 && rets > 0) {
    g_autofree gchar *names = slot_names(fn->rets);
    return fail(in,
                "'%s' returns %s; take what you need with 'with ret NAME', "
                "as in 'call %s ... with ret %s'",
                fn->name, names, fn->name,
                g_array_index(fn->rets, Slot, 0).name);
  }
  g_autofree guint *taken = g_new0(guint, MAX(rets, 1));
  g_autofree const gchar **names = g_new0(const gchar *, MAX(rets, 1));
  guint count = 0;
  for (gsize t = 0; t < c.n_takes;) {
    const gchar *ret = c.takes[t++];
    guint index;
    if (!find_slot(fn->rets, ret, &index)) {
      return no_such_ret(in, fn, ret);
    }
    const gchar *name = ret;
    if (t < c.n_takes && g_str_equal(c.takes[t], "to")) {
      if (t + 1 == c.n_takes) {
        return fail(in, "'to' needs a name, as in 'with ret %s to NAME'", ret);
      }
      name = c.takes[t + 1];
      t += 2;
    }
    for (guint k = 0; k < count; k++) {
      if (taken[k] == index) {
        return fail(in, "'%s' is taken twice", ret);
      }
      if (g_str_equal(names[k], name)) {
        return fail(in, "two values can't both be named '%s'", name);
      }
    }
    if (!check_new_name(in, name)) {
      return FALSE;
    }
    taken[count] = index;
    names[count++] = name;
  }
  g_autofree CorelaValue *results = g_new0(CorelaValue, MAX(rets, 1));
  if (!call_fn(in, &c, results)) {
    return FALSE;
  }
  for (guint k = 0; k < count; k++) {
    if (push_var(in, names[k], in->line, &results[taken[k]], FALSE, "val") ==
        NULL) {
      return FALSE;
    }
  }
  return TRUE;
}

static gboolean exec_fn_return(Interp *in, gchar **joules, gsize n) {
  const Fn *fn = in->body.fn;
  guint want = fn->rets->len;
  if (n - 1 != want) {
    if (want == 0) {
      return fail(in, "'%s' returns nothing, so 'return' takes no values",
                  fn->name);
    }
    g_autofree gchar *names = slot_names(fn->rets);
    return fail(in,
                "'%s' returns %s, so 'return' needs %u value%s, got "
                "%" G_GSIZE_FORMAT,
                fn->name, names, want, want == 1 ? "" : "s", n - 1);
  }
  for (guint r = 0; r < want; r++) {
    const Slot *slot = &g_array_index(fn->rets, Slot, r);
    CorelaValue v;
    if (!eval_atom(in, joules[r + 1], &v)) {
      return FALSE;
    }
    fit_optional(slot->type, &v);
    if (v.type != slot->type) {
      return fail(in, "'%s' is %s, but %s is %s", joules[r + 1],
                  type_name(v.type), slot->name, type_name(slot->type));
    }
    in->body.results[r] = v;
  }
  in->body.returned = TRUE;
  return TRUE;
}

static gboolean exec_assign(Interp *in, gchar **joules, gsize n) {
  const gchar *name = joules[0];
  CorelaVar *var = find_stack(in, name);
  if (var == NULL) {
    var = find_heap(in, name, NULL);
  }
  if (var == NULL) {
    if (g_hash_table_contains(in->body.out_of_scope_at, name)) {
      CorelaValue gone;
      return eval_atom(in, name, &gone);
    }
    if (has_aka_word(name, strlen(name))) {
      return aka_reserved(in, name);
    }
    return fail(in, "'%s' is not declared; declare it with 'var %s to VALUE'",
                name, name);
  }
  if (is_ara(var)) {
    return fail(in,
                "'%s' is %s_ara and can't be replaced; change an element, "
                "as in '0_%s to VALUE'",
                name, type_name(value_of(var)->type), name);
  }
  if (n < 3 || !g_str_equal(joules[1], "to")) {
    return fail(in, "expected '%s to VALUE'", name);
  }
  if (var->aka != NULL) {
    return fail(in,
                "'%s' is a parameter and can't be changed, but a copy can, as "
                "in 'var %.*s to %s as i32'",
                name, aka_base_len(var), name, name);
  }
  if (!var->mutable) {
    if (g_str_equal(var->declared_by, "for")) {
      return fail(in,
                  "'%s' counts the 'for' on line %" G_GSIZE_FORMAT
                  " and can't be changed",
                  name, var->line);
    }
    if (g_str_equal(var->declared_by, "some")) {
      return fail(in,
                  "'%s' names the value of the 'some' on line %" G_GSIZE_FORMAT
                  " and can't be changed",
                  name, var->line);
    }
    return fail(in,
                "'%s' is a %s (line %" G_GSIZE_FORMAT
                ") and can't be changed; only a var or set_var can",
                name, var->declared_by, var->line);
  }

  CorelaValue value;
  if (!eval_expr(in, joules + 2, n - 2, &value)) {
    return FALSE;
  }
  in->body.chain_type = value_of(var)->type;
  fit_optional(value_of(var)->type, &value);
  *value_of(var) = value;
  in->body.chain = var;
  in->body.chain_assign = TRUE;
  in->body.chain_line = in->line;
  trace_chain(in, "to", var);
  return TRUE;
}

static gboolean close_chain(Interp *in) {
  CorelaVar *var = in->body.chain;
  gboolean assign = in->body.chain_assign;
  in->body.chain = NULL;
  in->body.chain_assign = FALSE;
  if (var == NULL || !assign || value_of(var)->type == in->body.chain_type) {
    return TRUE;
  }
  in->line = in->body.chain_line;
  if (is_number(value_of(var)->type) && is_number(in->body.chain_type)) {
    return fail(in, "'%s' is %s and can't become %s; add 'then as %s'",
                var->name, type_name(in->body.chain_type),
                type_name(value_of(var)->type),
                types[in->body.chain_type].suffix);
  }
  return fail(in, "'%s' is %s and can't become %s", var->name,
              type_name(in->body.chain_type), type_name(value_of(var)->type));
}

static void ara_grow(CorelaVar *ara, guint len) {
  for (guint i = ara->ara->len; i < len; i++) {
    CorelaValue none = {.type = element_type(ara)};
    g_array_append_val(ara->ara, none);
  }
}

static gboolean exec_element_assign(Interp *in, gchar **joules, gsize n,
                                    CorelaVar *ara, guint index) {
  if (n < 3) {
    return fail(in, "expected '%s to VALUE'", joules[0]);
  }
  CorelaValue value;
  if (!eval_expr(in, joules + 2, n - 2, &value)) {
    return FALSE;
  }
  CorelaType want = element_type(ara);
  CorelaType inner = inner_of(want);
  fit_optional(want, &value);
  if (value.type != want) {
    return fail(in, "'%s' is %s, so it takes %s, %s or %s%s, not %s", joules[0],
                type_name(want), type_name(inner), type_name(want), NONE_PREFIX,
                types[inner].suffix, type_name(value.type));
  }
  ara_grow(ara, index + 1);
  g_array_index(ara->ara, CorelaValue, index) = value;
  if (in->trace) {
    g_autofree gchar *shown = value_to_string(&value);
    g_printerr("trace: %s = %s @ %p\n", joules[0], shown, (void *)ara);
  }
  return TRUE;
}

static gboolean exec_statement(Interp *in, gchar **joules, gsize n,
                               CorelaResult *result) {
  const gchar *head = joules[0];
  if (n >= 2 && g_str_equal(joules[1], "to")) {
    CorelaVar *ara;
    guint index;
    gint element = element_of(in, head, &ara, &index);
    if (element != 0) {
      return element > 0 && exec_element_assign(in, joules, n, ara, index);
    }
  }
  if (g_str_equal(head, "val") || g_str_equal(head, "var")) {
    return exec_declare(in, joules, n, FALSE);
  }
  if (g_str_equal(head, "set_val") || g_str_equal(head, "set_var")) {
    return exec_declare(in, joules, n, TRUE);
  }
  if (g_str_equal(head, "assert")) {
    return exec_assert(in, joules, n, result);
  }
  if (g_str_equal(head, "return")) {
    return in->body.fn != NULL ? exec_fn_return(in, joules, n)
                               : exec_return(in, joules, n, result);
  }
  if (g_str_equal(head, "call")) {
    return exec_call(in, joules, n);
  }
  if (g_str_has_suffix(head, "_fn")) {
    return fail(in,
                "to run a fn, write 'call %s ...'; to take its value, write "
                "'val NAME to %s ...'",
                head, head);
  }
  if (g_str_equal(head, "pass")) {
    return n == 1 || fail(in, "'pass' must be on a line of its own");
  }
  if (!is_keyword(head) && !is_literal(head) &&
      ((n >= 2 && g_str_equal(joules[1], "to")) || find_stack(in, head) ||
       find_heap(in, head, NULL))) {
    return exec_assign(in, joules, n);
  }
  return fail(in, "unknown statement '%s'", head);
}

static gboolean is_joule_space(gchar c) {
  return c == ' ' || c == '\t' || c == '\r';
}

static gboolean split_joules(Interp *in, gchar *p, GPtrArray *out) {
  while (*p != '\0') {
    if (is_joule_space(*p)) {
      p++;
      continue;
    }
    gchar *start = p;
    gboolean quoted = FALSE;
    while (*p != '\0' && (quoted || !is_joule_space(*p))) {
      quoted ^= *p == '"';
      p++;
    }
    if (quoted) {
      return fail(in, "unterminated string %s", start);
    }
    if (*p != '\0') {
      *p++ = '\0';
    }
    g_ptr_array_add(out, start);
  }
  return TRUE;
}

static Frame *top_frame(Interp *in) {
  return &g_array_index(in->body.frames, Frame, in->body.frames->len - 1);
}

static gboolean is_live(Interp *in) {
  return top_frame(in)->live && !in->body.returned;
}

static const gchar *head_word(HeadKind kind) {
  switch (kind) {
    case HEAD_IF:
      return "if";
    case HEAD_ELSE_IF:
      return "else if";
    case HEAD_ELSE:
      return "else";
    case HEAD_WHILE:
      return "while";
    case HEAD_FOR:
      return "for";
  }
  g_assert_not_reached();
}

static const gchar *frame_word(FrameKind kind) {
  switch (kind) {
    case FRAME_MAIN:
      return "main";
    case FRAME_FN:
      return "fn";
    case FRAME_IF:
      return "if";
    case FRAME_ELSE:
      return "else";
    case FRAME_WHILE:
      return "while";
    case FRAME_FOR:
      return "for";
  }
  g_assert_not_reached();
}

static gboolean head_takes_conditions(HeadKind kind) {
  return kind == HEAD_IF || kind == HEAD_ELSE_IF || kind == HEAD_WHILE;
}

static void begin_head(Interp *in, HeadKind kind, gsize index, gboolean live) {
  in->body.pending = TRUE;
  in->body.head = (Head){
      .kind = kind,
      .line = in->line,
      .index = index,
      .live = live,
      .all = TRUE,
      .chain_live = live,
  };
}

static gboolean exec_cond_line(Interp *in, const gchar *word, gchar **joules,
                               gsize n) {
  if (n == 0) {
    return fail(in, "'%s' needs a condition, as in '%s count gt 0_i32'", word,
                word);
  }
  Head *h = &in->body.head;
  if (h->binding[0] != '\0') {
    return fail(in,
                "'some VALUE to NAME' stands alone on its '%s' line, so no "
                "'%s' follows it",
                head_word(h->kind), word);
  }
  gboolean binds = n >= 4 && g_str_equal(joules[0], "some") &&
                   g_str_equal(joules[n - 2], "to");
  if (binds) {
    if (g_str_equal(word, "and") || g_str_equal(word, "or") ||
        h->kind == HEAD_WHILE) {
      return fail(in,
                  "'some VALUE to NAME' stands alone on an 'if' or 'else if' "
                  "line");
    }
    g_strlcpy(h->binding, joules[n - 1], sizeof h->binding);
    if (!h->live) {
      return TRUE;
    }
    gboolean present;
    if (!eval_some(in, joules + 1, n - 3, &h->bound, &present)) {
      return FALSE;
    }
    h->all = present;
    return TRUE;
  }
  if (g_str_equal(word, "or")) {
    h->any = h->any || h->all;
    h->all = TRUE;
  }
  if (!h->live || h->any || !h->all) {
    return TRUE;
  }
  gboolean cond;
  if (!eval_cond(in, joules, n, &cond)) {
    return FALSE;
  }
  h->all = cond;
  return TRUE;
}

static gboolean begin_else(Interp *in, gchar **joules, gsize n, gsize index,
                           gboolean follows_if, gsize follows_else) {
  if (follows_else != 0) {
    return fail(in,
                "'else' can't follow the final 'else' block (line "
                "%" G_GSIZE_FORMAT ")",
                follows_else);
  }
  if (!follows_if) {
    return fail(in,
                "'else' must come right after the 'do' of an 'if' or 'else "
                "if' block");
  }
  gboolean is_else_if = n >= 2 && g_str_equal(joules[1], "if");
  if (n != 1 && !is_else_if) {
    return fail(in, "expected 'else' or 'else if CONDITION'");
  }
  gboolean live =
      in->body.after_if_live && !in->body.after_if_taken && !in->body.returned;
  begin_head(in, is_else_if ? HEAD_ELSE_IF : HEAD_ELSE, index, live);
  in->body.head.chain_live = in->body.after_if_live;
  in->body.head.prior_taken = in->body.after_if_taken;
  return !is_else_if || exec_cond_line(in, "else if", joules + 2, n - 2);
}

static gboolean begin_each(Interp *in, gchar **joules, gsize n, gsize index,
                           gboolean live) {
  gboolean with =
      n == 6 && g_str_equal(joules[2], "with") && g_str_equal(joules[4], "in");
  if (!with && (n != 4 || !g_str_equal(joules[2], "in"))) {
    return fail(in,
                "expected 'for NAME in ARA' or 'for NAME with INDEX in ARA', "
                "as in 'for flag with i in flags'");
  }
  begin_head(in, HEAD_FOR, index, live);
  if (!live) {
    return TRUE;
  }
  Head *h = &in->body.head;
  h->each = find_ara(in, joules[n - 1]);
  if (h->each == NULL || !check_new_name(in, joules[1]) ||
      (with && !check_new_name(in, joules[3]))) {
    return FALSE;
  }
  if (with && g_str_equal(joules[1], joules[3])) {
    return fail(in, "'%s' can't name both the element and its index",
                joules[1]);
  }
  g_strlcpy(h->element, joules[1], sizeof h->element);
  g_strlcpy(h->counter, with ? joules[3] : "", sizeof h->counter);
  h->start = (CorelaValue){.type = CORELA_TYPE_U32};
  h->end = (CorelaValue){.type = CORELA_TYPE_U32, .u = h->each->max_len};
  return TRUE;
}

static gboolean begin_for(Interp *in, gchar **joules, gsize n, gsize index,
                          gboolean live) {
  if (n >= 3 &&
      (g_str_equal(joules[2], "in") || g_str_equal(joules[2], "with"))) {
    return begin_each(in, joules, n, index, live);
  }
  gsize k = 3;
  while (k < n && !g_str_equal(joules[k], "to")) {
    k++;
  }
  if (n < 6 || !g_str_equal(joules[2], "from") || k == 3 || k >= n - 1) {
    return fail(in,
                "expected 'for NAME from START to END', as in 'for index "
                "from 0_i32 to 4_i32', or 'for NAME in ARA'");
  }
  begin_head(in, HEAD_FOR, index, live);
  if (!live) {
    return TRUE;
  }
  if (!check_new_name(in, joules[1])) {
    return FALSE;
  }
  g_strlcpy(in->body.head.counter, joules[1], sizeof in->body.head.counter);
  Head *h = &in->body.head;
  if (!eval_expr(in, joules + 3, k - 3, &h->start) ||
      !eval_expr(in, joules + k + 1, n - k - 1, &h->end)) {
    return FALSE;
  }
  if (h->start.type != h->end.type) {
    return fail(in, "for counts from and to one type, got %s and %s",
                type_name(h->start.type), type_name(h->end.type));
  }
  if (!is_number(h->start.type) || is_real(h->start.type)) {
    return fail(in, "for counts with i32, i64, u32 or u64, got %s",
                type_name(h->start.type));
  }
  return TRUE;
}

static gboolean open_block(Interp *in, gsize di_index) {
  Head *h = &in->body.head;
  gboolean cond = h->any || h->all;
  Frame frame = {
      .line = h->line,
      .stack_mark = in->stack_len,
      .heap_mark = in->heap->len,
      .header_index = h->index,
      .body_index = di_index,
      .chain_live = h->chain_live,
  };
  switch (h->kind) {
    case HEAD_IF:
    case HEAD_ELSE_IF:
      frame.kind = FRAME_IF;
      frame.live = h->live && cond;
      frame.chain_taken = h->prior_taken || frame.live;
      if (frame.live && h->binding[0] != '\0' &&
          (!check_new_name(in, h->binding) ||
           push_var(in, h->binding, h->line, &h->bound, FALSE, "some") ==
               NULL)) {
        return FALSE;
      }
      break;
    case HEAD_ELSE:
      frame.kind = FRAME_ELSE;
      frame.live = h->live;
      break;
    case HEAD_WHILE:
      frame.kind = FRAME_WHILE;
      frame.live = h->live && cond;
      break;
    case HEAD_FOR:
      frame.kind = FRAME_FOR;
      frame.live = h->live && compare_numbers(&h->start, &h->end) < 0;
      frame.end = h->end;
      if (frame.live) {
        if (push_var(in, h->counter, h->line, &h->start, FALSE, "for") ==
            NULL) {
          return FALSE;
        }
        if (h->each != NULL) {
          ara_grow(h->each, h->each->max_len);
          CorelaVar *element =
              push_var(in, h->element, h->line, &h->start, TRUE, "for");
          if (element == NULL) {
            return FALSE;
          }
          element->element = &g_array_index(h->each->ara, CorelaValue, 0);
          frame.each = h->each;
        }
        frame.stack_mark = in->stack_len;
        frame.counter_declared = TRUE;
      }
      break;
  }
  if (in->trace && h->live) {
    g_printerr("trace: %s (line %" G_GSIZE_FORMAT ") -> %s\n",
               head_word(h->kind), frame.line, frame.live ? "true" : "false");
  }
  g_array_append_val(in->body.frames, frame);
  in->body.pending = FALSE;
  return TRUE;
}

static void close_scope(Interp *in, guint mark, guint heap_mark) {
  free_heap(in, heap_mark);
  for (guint i = mark; i < in->stack_len; i++) {
    g_hash_table_insert(in->body.out_of_scope_at, g_strdup(in->stack[i].name),
                        GSIZE_TO_POINTER(in->line));
  }
  in->stack_len = mark;
}

static void pop_frame(Interp *in) {
  g_array_set_size(in->body.frames, in->body.frames->len - 1);
}

static gboolean exec_leave(Interp *in, const gchar *word, gsize n,
                           gboolean live) {
  if (n != 1) {
    return fail(in, "'%s' must be on a line of its own", word);
  }
  guint loop = in->body.frames->len - 1;
  for (;; loop--) {
    FrameKind kind = g_array_index(in->body.frames, Frame, loop).kind;
    if (kind == FRAME_WHILE || kind == FRAME_FOR) {
      break;
    }
    if (loop == 0) {
      return fail(in, "'%s' must be inside a 'while' or 'for' block", word);
    }
  }
  if (!live) {
    return TRUE;
  }
  for (guint f = loop; f < in->body.frames->len; f++) {
    g_array_index(in->body.frames, Frame, f).live = FALSE;
  }
  Frame *target = &g_array_index(in->body.frames, Frame, loop);
  target->leave = g_str_equal(word, "break") ? LEAVE_BREAK : LEAVE_CONTINUE;
  if (in->trace) {
    g_printerr("trace: %s (%s on line %" G_GSIZE_FORMAT ")\n", word,
               frame_word(target->kind), target->line);
  }
  return TRUE;
}

static gsize close_block(Interp *in, gsize index) {
  Frame frame = *top_frame(in);
  gboolean again =
      (frame.live || frame.leave == LEAVE_CONTINUE) && !in->body.returned;
  switch (frame.kind) {
    case FRAME_MAIN:
    case FRAME_FN:
      g_assert_not_reached();
    case FRAME_IF:
      close_scope(in, frame.stack_mark, frame.heap_mark);
      pop_frame(in);
      in->body.after_if = TRUE;
      in->body.after_if_live = frame.chain_live;
      in->body.after_if_taken = frame.chain_taken;
      return index;
    case FRAME_ELSE:
      close_scope(in, frame.stack_mark, frame.heap_mark);
      pop_frame(in);
      in->body.after_else_line = frame.line;
      return index;
    case FRAME_WHILE:
      close_scope(in, frame.stack_mark, frame.heap_mark);
      pop_frame(in);
      return again ? frame.header_index - 1 : index;
    case FRAME_FOR:
      close_scope(in, frame.stack_mark, frame.heap_mark);
      guint loop_vars = frame.each != NULL ? 2 : 1;
      if (again) {
        CorelaVar *counter = &in->stack[frame.stack_mark - loop_vars];
        CorelaValue next;
        if (!int_set(counter->value.type, int_get(&counter->value) + 1,
                     &next)) {
          g_assert_not_reached();
        }
        counter->value = next;
        if (compare_numbers(&next, &frame.end) < 0) {
          if (frame.each != NULL) {
            in->stack[frame.stack_mark - 1].element =
                &g_array_index(frame.each->ara, CorelaValue, next.u);
          }
          top_frame(in)->live = TRUE;
          top_frame(in)->leave = LEAVE_NONE;
          if (in->trace) {
            g_autofree gchar *s = value_to_string(&next);
            g_printerr("trace: for %s = %s\n", counter->name, s);
          }
          return frame.body_index;
        }
      }
      if (frame.counter_declared) {
        close_scope(in, frame.stack_mark - loop_vars, frame.heap_mark);
      }
      pop_frame(in);
      return index;
  }
  g_assert_not_reached();
}

static gboolean is_code(const gchar *line) {
  return *line != '\0' && !g_str_has_prefix(line, "//");
}

static gboolean fn_only_check(Interp *in, const gchar *head, gchar **joules,
                              gsize n) {
  if (g_str_equal(head, "aka_i32")) {
    return fail(in,
                "'aka_i32' can't appear inside the '%s' block; an aka_i32 is "
                "declared at the top level",
                in->body.name);
  }
  if (g_str_equal(head, "fn")) {
    return fail(in,
                "'fn' can't appear inside the '%s' block; a fn is defined at "
                "the top level",
                in->body.name);
  }
  if (in->body.fn == NULL) {
    return TRUE;
  }
  for (gsize i = 1; g_str_equal(head, "return") && i < n; i++) {
    if (g_str_equal(joules[i], "exit_success") ||
        g_str_equal(joules[i], "exit_failure")) {
      return fail(in,
                  "'return %s' ends the program and belongs in main; a fn "
                  "returns its values, as in 'return VALUE'",
                  joules[i]);
    }
  }
  return TRUE;
}

static gboolean walk_body(Interp *in, gsize di_index, gsize *end) {
  for (gsize i = di_index + 1; in->lines[i] != NULL; i++) {
    in->line = i + 1;
    if (!is_code(in->lines[i])) {
      continue;
    }

    g_autofree gchar *copy = g_strdup(in->lines[i]);
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    if (!split_joules(in, copy, joule_list)) {
      return FALSE;
    }
    gchar **joules = (gchar **)joule_list->pdata;
    gsize n = joule_list->len;
    const gchar *head = joules[0];

    if (is_block_joule(head) && n != 1) {
      return fail(in, "'%s' must be on a line of its own", head);
    }

    gboolean continuation =
        g_str_equal(head, "then") || g_str_equal(head, "shift_or");
    if (!continuation && !close_chain(in)) {
      return FALSE;
    }

    gboolean follows_if = in->body.after_if;
    gsize follows_else = in->body.after_else_line;
    in->body.after_if = FALSE;
    in->body.after_else_line = 0;

    gboolean cond_word = g_str_equal(head, "and") || g_str_equal(head, "or");

    if (in->body.pending) {
      if (cond_word && head_takes_conditions(in->body.head.kind)) {
        if (!exec_cond_line(in, head, joules + 1, n - 1)) {
          return FALSE;
        }
        continue;
      }
      if (!g_str_equal(head, "di")) {
        if (head_takes_conditions(in->body.head.kind)) {
          return fail(in,
                      "expected 'and', 'or' or 'di' after '%s' (line "
                      "%" G_GSIZE_FORMAT "), got '%s'",
                      head_word(in->body.head.kind), in->body.head.line, head);
        }
        return fail(
            in, "expected 'di' after '%s' (line %" G_GSIZE_FORMAT "), got '%s'",
            head_word(in->body.head.kind), in->body.head.line, head);
      }
      if (!open_block(in, i)) {
        return FALSE;
      }
      continue;
    }

    if (g_str_equal(head, "do")) {
      if (in->body.frames->len > 1) {
        i = close_block(in, i);
        continue;
      }
      *end = i;
      return TRUE;
    }
    if (g_str_equal(head, "di")) {
      return fail(in,
                  "'di' must follow 'main', 'gfx_main', 'fn', 'if', 'else', "
                  "'while' or 'for'");
    }
    if (is_block_joule(head)) {
      return fail(in,
                  "'%s' can't appear inside the '%s' block (only if, else, "
                  "while and for blocks nest)",
                  head, in->body.name);
    }
    if (!fn_only_check(in, head, joules, n)) {
      return FALSE;
    }
    if (cond_word) {
      return fail(in,
                  "'%s' must follow an 'if', 'else if' or 'while' line (or "
                  "another 'and' or 'or')",
                  head);
    }
    if (g_str_equal(head, "if") || g_str_equal(head, "while")) {
      begin_head(in, g_str_equal(head, "if") ? HEAD_IF : HEAD_WHILE, i,
                 is_live(in));
      if (!exec_cond_line(in, head, joules + 1, n - 1)) {
        return FALSE;
      }
      continue;
    }
    if (g_str_equal(head, "else")) {
      if (!begin_else(in, joules, n, i, follows_if, follows_else)) {
        return FALSE;
      }
      continue;
    }
    if (g_str_equal(head, "for")) {
      if (!begin_for(in, joules, n, i, is_live(in))) {
        return FALSE;
      }
      continue;
    }

    if (g_str_equal(head, "break") || g_str_equal(head, "continue")) {
      if (!exec_leave(in, head, n, is_live(in))) {
        return FALSE;
      }
      continue;
    }

    if (!is_live(in)) {
      continue;
    }

    gboolean ok;
    if (g_str_equal(head, "then")) {
      ok = exec_then(in, joules, n);
    } else if (g_str_equal(head, "shift_or")) {
      ok = exec_shift_or(in, joules, n);
    } else {
      ok = exec_statement(in, joules, n, in->result);
    }
    if (!ok) {
      return FALSE;
    }
  }

  if (in->body.pending) {
    in->line = in->body.head.line;
    return fail(in, "'%s' has no 'di'", head_word(in->body.head.kind));
  }
  Frame *top = top_frame(in);
  in->line = top->line;
  return fail(
      in, "'%s' block has no closing 'do'",
      in->body.frames->len == 1 ? in->body.name : frame_word(top->kind));
}

static gboolean parse_slots(Interp *in, gchar **joules, gsize n,
                            const gchar *what, GArray *slots) {
  gboolean params = g_str_equal(what, "parameter");
  for (gsize i = 0; i < n; i++) {
    const gchar *by = NULL;
    if (g_str_equal(joules[i], "set_val") ||
        g_str_equal(joules[i], "set_var")) {
      by = g_str_equal(joules[i], "set_val") ? "set_val" : "set_var";
      if (!params) {
        return fail(in,
                    "a ret value can't be %s; to keep heap memory after the "
                    "fn ends, the caller passes a %s parameter",
                    by, by);
      }
      if (++i == n) {
        return fail(in, "'%s' needs a parameter name, as in '%s total_i32'", by,
                    by);
      }
    }
    const gchar *name = joules[i];
    const gchar *underscore = strrchr(name, '_');
    guint t = 0;
    while (underscore != NULL && underscore != name &&
           t < G_N_ELEMENTS(types) &&
           !g_str_equal(underscore + 1, types[t].suffix)) {
      t++;
    }
    const gchar *mark = g_strrstr(name, OPTIONAL_MARK);
    if (mark != NULL) {
      t = G_N_ELEMENTS(types);
      for (gsize o = 0; o < G_N_ELEMENTS(optionals); o++) {
        if (g_str_equal(mark + strlen(OPTIONAL_MARK),
                        types[optionals[o].inner].suffix)) {
          t = optionals[o].optional;
        }
      }
      if (t == G_N_ELEMENTS(types)) {
        return fail(in, "%s '%s': an optional is of %s for now", what, name,
                    OPTIONAL_TYPES);
      }
    }
    gboolean ara = FALSE;
    if (g_str_has_suffix(name, ARA_SUFFIX)) {
      gsize stem = strlen(name) - strlen(ARA_SUFFIX);
      const gchar *elem = g_strrstr_len(name, (gssize)stem, "_");
      for (guint e = 0; elem != NULL && e < G_N_ELEMENTS(types); e++) {
        if (strlen(types[e].suffix) == (gsize)(name + stem - elem - 1) &&
            g_str_has_prefix(elem + 1, types[e].suffix)) {
          if (!optional_of((CorelaType)e, NULL)) {
            return fail(in, "%s '%s': an ara is of %s for now", what, name,
                        OPTIONAL_TYPES);
          }
          ara = TRUE;
          t = e;
        }
      }
    }
    if (ara && !params) {
      return fail(in,
                  "ret value '%s' is an ara, and a fn can't return an "
                  "array; the caller passes it in, as in 'set_var %s'",
                  name, name);
    }
    if (ara && (by == NULL || !g_str_equal(by, "set_var"))) {
      return fail(in,
                  "parameter '%s' is an ara, which is passed as 'set_var "
                  "%s'",
                  name, name);
    }
    Aka *aka = NULL;
    const gchar *tail = aka_tail(name);
    const gchar *base_end = underscore;
    if (ara) {
      tail = NULL;
    } else if (tail != NULL) {
      g_autofree gchar *aka_name = aka_tail_name(tail);
      aka = find_aka(in, aka_name);
      if (aka == NULL) {
        return fail(in, "%s '%s' ends in _%s%s, but there is no aka_i32 %s",
                    what, name, aka_name, AKA_SUFFIX, aka_name);
      }
      base_end = tail;
    } else if (underscore != NULL && underscore != name &&
               t == G_N_ELEMENTS(types)) {
      aka = find_aka(in, underscore + 1);
      if (aka != NULL && params) {
        g_autofree gchar *base = g_strndup(name, (gsize)(underscore - name));
        if (g_str_has_suffix(base, "_aka")) {
          base[strlen(base) - strlen("_aka")] = '\0';
        }
        return fail(in,
                    "%s '%s' ends in %s, an aka_i32, so it is written as "
                    "'%s_%s%s'",
                    what, name, aka->name, base, aka->name, AKA_SUFFIX);
      }
    }
    if ((underscore == NULL || underscore == name ||
         t == G_N_ELEMENTS(types)) &&
        aka == NULL) {
      return fail(in,
                  "%s '%s' needs its type at the end, as in count_i32 (i32, "
                  "i64, u32, u64, f32, f64, bool, str or shift)",
                  what, name);
    }
    if (aka != NULL && !params) {
      return fail(in,
                  "ret value '%s' ends in %s, an aka_i32, which is only the "
                  "type of a parameter; return an i32, as in '%.*s_i32'",
                  name, aka->name, (int)(base_end - name), name);
    }
    if (aka != NULL && by != NULL) {
      return fail(in,
                  "parameter '%s' is %s, an aka_i32, which is passed as a "
                  "copy, so it can't be %s",
                  name, aka->name, by);
    }
    if (aka != NULL) {
      aka->used = TRUE;
      t = CORELA_TYPE_I32;
    }
    if (!check_identifier(in, name, what)) {
      return FALSE;
    }
    guint index;
    if (find_slot(slots, name, &index)) {
      return fail(in, "%s '%s' is listed twice", what, name);
    }
    Slot slot = {.type = (CorelaType)t, .by = by, .aka = aka, .ara = ara};
    g_strlcpy(slot.name, name, sizeof slot.name);
    g_array_append_val(slots, slot);
  }
  return TRUE;
}

static void fn_free(gpointer p) {
  Fn *fn = p;
  g_array_unref(fn->params);
  g_array_unref(fn->rets);
  g_free(fn);
}

static void aka_free(gpointer p) {
  Aka *aka = p;
  g_array_unref(aka->except);
  g_free(aka);
}

static gboolean aka_value(Interp *in, const gchar *joule, gint32 *out) {
  CorelaValue value;
  if (!is_literal(joule) || joule[0] == '"') {
    return fail(in,
                "the values of an aka_i32 are i32 literals, so '%s' can't be "
                "one",
                joule);
  }
  if (!parse_literal(in, joule, &value)) {
    return FALSE;
  }
  if (value.type != CORELA_TYPE_I32) {
    return fail(in,
                "the values of an aka_i32 are i32 literals, so '%s' can't be "
                "one",
                joule);
  }
  *out = (gint32)value.i;
  return TRUE;
}

static gboolean aka_name_check(Interp *in, const gchar *name) {
  for (gsize t = 0; t < G_N_ELEMENTS(types); t++) {
    if (g_str_equal(name, types[t].suffix)) {
      return fail(in, "'%s' is already a type", name);
    }
  }
  if (strchr(name, '_') != NULL || g_str_equal(name, "fn")) {
    return fail(in,
                "the name of an aka_i32 is one word, as parameters end with "
                "it, like view_fov_aka_i32 of fov, so it can't be '%s'",
                name);
  }
  if (is_keyword(name)) {
    return fail(in, "'%s' is a keyword and can't be the name of an aka_i32",
                name);
  }
  if (!check_identifier(in, name, "aka_i32")) {
    return FALSE;
  }
  const Aka *other = find_aka(in, name);
  if (other != NULL) {
    return fail(in, "aka_i32 '%s' already exists at line %" G_GSIZE_FORMAT,
                name, other->line);
  }
  return TRUE;
}

static gboolean aka_check_edges(Interp *in, const Aka *aka) {
  if (!aka->ranged || aka->except->len == 0) {
    return TRUE;
  }
  gint64 first = aka->from;
  while (first < aka->to && !aka_has(aka, first)) {
    first++;
  }
  gint64 end = aka->to;
  while (end > first && !aka_has(aka, end - 1)) {
    end--;
  }
  if (first == aka->to) {
    return fail(in, "%s has no values, as except has them all", aka->name);
  }
  if (first != aka->from || end != aka->to) {
    return fail(in,
                "except is for values inside the range, and this one is at "
                "its edge, so write from %" G_GINT64_FORMAT
                "_i32 to %" G_GINT64_FORMAT "_i32",
                first, end);
  }
  return TRUE;
}

static gboolean parse_aka(Interp *in, gchar **joules, gsize n) {
  static const gchar usage[] =
      "expected 'aka_i32 NAME from FIRST to END [except VALUE ...]' or "
      "'aka_i32 NAME except VALUE ...', as in 'aka_i32 fov from 1_i32 to "
      "180_i32'";
  if (n < 3) {
    return fail(in, "%s", usage);
  }
  if (!aka_name_check(in, joules[1])) {
    return FALSE;
  }
  Aka *aka = g_new0(Aka, 1);
  g_strlcpy(aka->name, joules[1], sizeof aka->name);
  aka->line = in->line;
  aka->except = g_array_new(FALSE, FALSE, sizeof(gint32));
  g_ptr_array_add(in->akas, aka);
  gsize k = 2;
  if (g_str_equal(joules[k], "from")) {
    if (n < 6 || !g_str_equal(joules[4], "to")) {
      return fail(in, "%s", usage);
    }
    if (!aka_value(in, joules[3], &aka->from) ||
        !aka_value(in, joules[5], &aka->to)) {
      return FALSE;
    }
    if (aka->from >= aka->to) {
      return fail(in,
                  "from %d_i32 to %d_i32 has no values, as from is inclusive "
                  "and to is exclusive",
                  aka->from, aka->to);
    }
    aka->ranged = TRUE;
    k = 6;
  }
  if (k == n) {
    return aka->ranged || fail(in, "%s", usage);
  }
  if (!g_str_equal(joules[k], "except") || k + 1 == n) {
    return fail(in, "%s", usage);
  }
  for (gsize j = k + 1; j < n; j++) {
    gint32 value;
    if (!aka_value(in, joules[j], &value)) {
      return FALSE;
    }
    if (aka->ranged && (value < aka->from || value >= aka->to)) {
      return fail(in,
                  "%d_i32 is not in from %d_i32 to %d_i32, so it needs no "
                  "except",
                  value, aka->from, aka->to);
    }
    if (aka->except->len > 0) {
      gint32 before = g_array_index(aka->except, gint32, aka->except->len - 1);
      if (value <= before) {
        return fail(in,
                    "the values of except are once each and increase, so "
                    "%d_i32 can't follow %d_i32",
                    value, before);
      }
    }
    g_array_append_val(aka->except, value);
  }
  return aka_check_edges(in, aka);
}

static gboolean scan_akas(Interp *in) {
  for (gsize i = 0; in->lines[i] != NULL; i++) {
    in->line = i + 1;
    if (!g_str_has_prefix(in->lines[i], "aka_i32")) {
      continue;
    }
    g_autofree gchar *copy = g_strdup(in->lines[i]);
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    if (!split_joules(in, copy, joule_list)) {
      return FALSE;
    }
    gchar **joules = (gchar **)joule_list->pdata;
    if (g_str_equal(joules[0], "aka_i32") &&
        !parse_aka(in, joules, joule_list->len)) {
      return FALSE;
    }
  }
  return TRUE;
}

static gboolean check_aka_literals(Interp *in) {
  for (gsize i = 0; in->lines[i] != NULL; i++) {
    in->line = i + 1;
    if (!is_code(in->lines[i])) {
      continue;
    }
    g_autofree gchar *copy = g_strdup(in->lines[i]);
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    if (!split_joules(in, copy, joule_list)) {
      return FALSE;
    }
    gchar **joules = (gchar **)joule_list->pdata;
    gsize n = joule_list->len;
    if (g_str_equal(joules[0], "fn")) {
      continue;
    }
    for (gsize k = 0; k + 1 < n; k++) {
      const Fn *fn = find_fn(in, joules[k]);
      if (fn == NULL || !g_str_equal(joules[k + 1], "of")) {
        continue;
      }
      for (gsize j = k + 2, p = 0;
           j < n && p < fn->params->len && !g_str_equal(joules[j], "with");
           j++, p++) {
        const Slot *slot = &g_array_index(fn->params, Slot, p);
        CorelaValue value;
        if (slot->aka == NULL || !is_literal(joules[j]) ||
            joules[j][0] == '"') {
          continue;
        }
        if (!parse_literal(in, joules[j], &value)) {
          return FALSE;
        }
        if (value.type == CORELA_TYPE_I32 && !aka_has(slot->aka, value.i)) {
          return aka_refusal(in, fn->name, slot->aka, value.i);
        }
      }
    }
  }
  return TRUE;
}

static gboolean check_akas_used(Interp *in) {
  for (guint i = 0; i < in->akas->len; i++) {
    const Aka *aka = g_ptr_array_index(in->akas, i);
    if (!aka->used) {
      in->line = aka->line;
      return fail(in, "'%s' is never the type of a parameter", aka->name);
    }
  }
  return TRUE;
}

static gboolean lega_unknown(Interp *in, const gchar *joule,
                             const gchar *word) {
  return fail(in, "'%s' cannot be lega, as corela has no %s", joule, word);
}

static gboolean lega_read(Interp *in, const gchar *shown, const gchar *text,
                          GHashTable *language, GHashTable *words) {
  const gchar *saved_path = in->path;
  in->path = shown;
  g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
  gboolean ok = TRUE;
  for (gsize i = 0; ok && lines[i] != NULL; i++) {
    in->line = i + 1;
    g_strstrip(lines[i]);
    if (!is_code(lines[i])) {
      continue;
    }
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    if (!split_joules(in, lines[i], joule_list)) {
      ok = FALSE;
      break;
    }
    gchar **joules = (gchar **)joule_list->pdata;
    if (!g_str_equal(joules[0], "lega")) {
      ok = fail(in, "expected lega, as in 'lega di', got '%s'", joules[0]);
    } else if (joule_list->len == 1) {
      ok = fail(in, "expected a word after lega");
    } else if (joule_list->len > 2) {
      ok = fail(in, "lega takes one word per line, as in 'lega di'; got '%s'",
                joules[2]);
    } else if (language != NULL &&
               !g_hash_table_contains(language, joules[1])) {
      ok = lega_unknown(in, joules[1], joules[1]);
    } else if (g_hash_table_contains(words, joules[1])) {
      ok = fail(in, "'%s' is already lega", joules[1]);
    } else {
      g_hash_table_add(words, g_strdup(joules[1]));
    }
  }
  in->path = saved_path;
  return ok;
}

static gsize lega_needed(GHashTable *language, const gchar *joule, gchar *buf,
                         gsize buf_size, const gchar **needed) {
  if (joule[0] == '"') {
    needed[0] = strrchr(joule, '"') + 1;
    return needed[0][0] != '\0';
  }
  if (joule[0] == '-' || g_ascii_isdigit(joule[0])) {
    const gchar *rest = strchr(joule, '_');
    g_autofree gchar *index =
        rest == NULL ? NULL : g_strndup(joule, rest - joule);
    if (rest == NULL || g_hash_table_contains(language, rest) ||
        !all_digits(index) || !g_ascii_isalpha(rest[1]) ||
        looks_like_type(rest + 1)) {
      needed[0] = rest;
      return rest != NULL;
    }
    joule = rest + 1;
  }
  if (g_hash_table_contains(language, joule)) {
    needed[0] = joule;
    return 1;
  }
  for (gsize t = 0; t < G_N_ELEMENTS(types); t++) {
    if (g_str_equal(joule, types[t].suffix)) {
      g_snprintf(buf, buf_size, "_%s", joule);
      needed[0] = buf;
      return 1;
    }
  }
  const gchar *prefix = NULL;
  const gchar *suffix = NULL;
  gsize len = strlen(joule);
  GHashTableIter iter;
  gpointer key;
  g_hash_table_iter_init(&iter, language);
  while (g_hash_table_iter_next(&iter, &key, NULL)) {
    const gchar *word = key;
    gsize word_len = strlen(word);
    if (word_len >= len) {
      continue;
    }
    if (word[word_len - 1] == '_' && g_str_has_prefix(joule, word)) {
      prefix = word;
    }
    if (word[0] == '_' && g_str_has_suffix(joule, word) &&
        (suffix == NULL || word_len > strlen(suffix))) {
      suffix = word;
    }
  }
  gsize count = 0;
  if (prefix != NULL) {
    needed[count++] = prefix;
  }
  if (suffix != NULL) {
    needed[count++] = suffix;
  }
  return count;
}

static gboolean lega_check(Interp *in, GHashTable *language,
                           GHashTable *words) {
  for (gsize i = 0; in->lines[i] != NULL; i++) {
    in->line = i + 1;
    if (!is_code(in->lines[i])) {
      continue;
    }
    g_autofree gchar *copy = g_strdup(in->lines[i]);
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    if (!split_joules(in, copy, joule_list)) {
      return FALSE;
    }
    for (guint j = 0; j < joule_list->len; j++) {
      const gchar *joule = g_ptr_array_index(joule_list, j);
      gchar buf[CORELA_NAME_MAX];
      const gchar *needed[2];
      gsize count = lega_needed(language, joule, buf, sizeof buf, needed);
      for (gsize k = 0; k < count; k++) {
        if (g_hash_table_contains(words, needed[k])) {
          continue;
        }
        if (!g_hash_table_contains(language, needed[k])) {
          return lega_unknown(in, joule, needed[k]);
        }
        return fail(in, "'%s' is not lega, as %s has no 'lega %s'", joule,
                    LEGA_FILE, needed[k]);
      }
    }
  }
  return TRUE;
}

static gboolean lega_step(Interp *in) {
  g_autoptr(GHashTable) language =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr(GHashTable) words =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  if (!lega_read(in, LEGA_LANGUAGE_PATH, CORELA_LEGA_LANGUAGE, NULL,
                 language)) {
    return FALSE;
  }
  g_autofree gchar *dir = g_path_get_dirname(in->path);
  g_autofree gchar *path = g_build_filename(dir, LEGA_FILE, NULL);
  g_autofree gchar *text = NULL;
  g_autoptr(GError) error = NULL;
  if (!g_file_get_contents(path, &text, NULL, &error)) {
    g_printerr(
        "corela: %s: %s, and every corela application has a %s in its "
        "directory\n",
        path,
        error->code == G_FILE_ERROR_NOENT ? "No such file or directory"
                                          : error->message,
        LEGA_FILE);
    return FALSE;
  }
  return lega_read(in, path, text, language, words) &&
         lega_check(in, language, words);
}

static Fn *parse_fn_header(Interp *in, gchar **joules, gsize n) {
  if (n < 2) {
    fail(in,
         "expected 'fn NAME_fn [PARAM ...] [ret NAME ...]', as in 'fn "
         "add_fn a_i32 b_i32 ret sum_i32'");
    return NULL;
  }
  const gchar *name = joules[1];
  if (!g_str_has_suffix(name, "_fn") || strlen(name) == 3) {
    fail(in, "a fn name ends in '_fn', as in 'add_fn'; got '%s'", name);
    return NULL;
  }
  if (!check_identifier(in, name, "fn")) {
    return NULL;
  }
  const Fn *other = find_fn(in, name);
  if (other != NULL) {
    fail(in, "'%s' is already defined at line %" G_GSIZE_FORMAT, name,
         other->line);
    return NULL;
  }
  gsize k = 2;
  while (k < n && !g_str_equal(joules[k], "ret")) {
    k++;
  }
  if (k + 1 == n) {
    fail(in,
         "'ret' needs at least one name, as in 'ret sum_i32'; leave 'ret' out "
         "when the fn returns nothing");
    return NULL;
  }
  Fn *fn = g_new0(Fn, 1);
  g_strlcpy(fn->name, name, sizeof fn->name);
  fn->line = in->line;
  fn->params = g_array_new(FALSE, FALSE, sizeof(Slot));
  fn->rets = g_array_new(FALSE, FALSE, sizeof(Slot));
  if (!parse_slots(in, joules + 2, k - 2, "parameter", fn->params) ||
      (k < n &&
       !parse_slots(in, joules + k + 1, n - k - 1, "ret value", fn->rets))) {
    fn_free(fn);
    return NULL;
  }
  return fn;
}

static gboolean scan_program(Interp *in, gsize *main_di, gsize *main_line) {
  *main_line = 0;
  for (gsize i = 0; in->lines[i] != NULL; i++) {
    in->line = i + 1;
    if (!is_code(in->lines[i])) {
      continue;
    }
    g_autofree gchar *copy = g_strdup(in->lines[i]);
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    if (!split_joules(in, copy, joule_list)) {
      return FALSE;
    }
    gchar **joules = (gchar **)joule_list->pdata;
    gsize n = joule_list->len;
    const gchar *head = joules[0];
    gboolean is_main =
        g_str_equal(head, "main") || g_str_equal(head, "gfx_main");
    if (g_str_equal(head, "aka_i32")) {
      continue;
    }
    if (!is_main && !g_str_equal(head, "fn")) {
      return fail(in,
                  "expected 'aka_i32', 'fn', 'main' or 'gfx_main' at the top "
                  "level, got '%s'",
                  head);
    }
    if (is_main && n != 1) {
      return fail(in, "'%s' must be on a line of its own", head);
    }
    if (is_main && *main_line != 0) {
      return fail(in,
                  "only one 'main' or 'gfx_main' block is allowed; the first "
                  "is at line %" G_GSIZE_FORMAT,
                  *main_line);
    }

    Fn *fn = NULL;
    if (!is_main) {
      fn = parse_fn_header(in, joules, n);
      if (fn == NULL) {
        return FALSE;
      }
      g_ptr_array_add(in->fns, fn);
    } else {
      in->result->gfx_main = g_str_equal(head, "gfx_main");
      *main_line = in->line;
    }
    const gchar *name = fn != NULL             ? fn->name
                        : in->result->gfx_main ? "gfx_main"
                                               : "main";
    gsize header_line = in->line;

    gsize d = i + 1;
    while (in->lines[d] != NULL && !is_code(in->lines[d])) {
      d++;
    }
    if (in->lines[d] == NULL) {
      return fail(in, "'%s' has no 'di'", name);
    }
    if (!g_str_equal(in->lines[d], "di")) {
      in->line = d + 1;
      g_autofree gchar *got =
          g_strndup(in->lines[d], strcspn(in->lines[d], " \t\r"));
      return fail(
          in, "expected 'di' after '%s' (line %" G_GSIZE_FORMAT "), got '%s'",
          name, header_line, got);
    }
    if (fn != NULL) {
      fn->di_index = d;
    } else {
      *main_di = d;
    }

    body_open(in, name, fn, fn != NULL ? FRAME_FN : FRAME_MAIN, header_line,
              FALSE);
    gboolean ok = walk_body(in, d, &i);
    body_close(in);
    if (!ok) {
      return FALSE;
    }
  }
  if (*main_line == 0) {
    in->line = 1;
    return fail(in, "no 'main' or 'gfx_main' block");
  }
  return TRUE;
}

gboolean corela_run(const gchar *path, const gchar *source,
                    CorelaResult *result) {
  g_autofree CorelaVar *stack = g_new0(CorelaVar, CORELA_STACK_SLOTS);
  g_autoptr(GPtrArray) heap = g_ptr_array_new_with_free_func(heap_var_free);
  g_autoptr(GPtrArray) fns = g_ptr_array_new_with_free_func(fn_free);
  g_autoptr(GPtrArray) akas = g_ptr_array_new_with_free_func(aka_free);
  g_autoptr(GStringChunk) strings = g_string_chunk_new(256);
  g_auto(GStrv) lines = g_strsplit(source, "\n", -1);
  for (gsize i = 0; lines[i] != NULL; i++) {
    g_strstrip(lines[i]);
  }

  *result = (CorelaResult){0};
  Interp in = {
      .path = path,
      .trace = g_getenv("CORELA_TRACE") != NULL,
      .lines = lines,
      .result = result,
      .stack = stack,
      .heap = heap,
      .strings = strings,
      .fns = fns,
      .akas = akas,
  };

  gsize main_di = 0, main_line = 0, end = 0;
  if (!lega_step(&in) || !scan_akas(&in) ||
      !scan_program(&in, &main_di, &main_line) || !check_akas_used(&in) ||
      !check_aka_literals(&in)) {
    return FALSE;
  }
  body_open(&in, result->gfx_main ? "gfx_main" : "main", NULL, FRAME_MAIN,
            main_line, TRUE);
  gboolean ok = walk_body(&in, main_di, &end);
  free_heap(&in, 0);
  body_close(&in);
  return ok || in.assert_stopped;
}
