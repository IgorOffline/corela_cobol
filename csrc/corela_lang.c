#include "corela_lang.h"

#include <float.h>
#include <math.h>
#include <string.h>

enum {
  CORELA_STACK_SLOTS = 256,
  CORELA_NAME_MAX = 64,
  CORELA_SHIFT_BITS = 32,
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
} CorelaType;

typedef enum {
  KIND_SIGNED,
  KIND_UNSIGNED,
  KIND_REAL,
  KIND_SHIFT,
  KIND_BOOL,
  KIND_STR,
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
};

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
} CorelaValue;

__extension__ typedef __int128 Wide;

typedef struct {
  gchar name[CORELA_NAME_MAX];
  gsize line;
  CorelaValue value;
  gboolean mutable;
  const gchar *declared_by;
} CorelaVar;

typedef enum {
  FRAME_MAIN,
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
  gsize header_index;
  gsize body_index;
  gboolean chain_live;
  gboolean chain_taken;
  gboolean counter_declared;
  CorelaValue end;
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
  CorelaValue start;
  CorelaValue end;
} Head;

typedef struct {
  const gchar *path;
  gsize line;
  gboolean trace;

  CorelaVar *stack;
  guint stack_len;

  GPtrArray *heap;
  GHashTable *unset_at;
  GHashTable *out_of_scope_at;
  GStringChunk *strings;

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
} Interp;

static const gchar *const keywords[] = {
    "main",     "gfx_main", "di",        "do",           "val",
    "set_val",  "var",      "to",        "assert",       "expect",
    "unset",    "then",     "pass",      "shift_or",     "shift_has",
    "eq",       "not_eq",   "gt",        "lt",           "ge",
    "le",       "eq_3",     "eq_6",      "not_eq_3",     "not_eq_6",
    "if",       "and",      "return",    "exit_success", "exit_failure",
    "as",       "else",     "or",        "not",          "while",
    "for",      "from",     "true_bool", "false_bool",   "break",
    "continue",
};

static const gchar SHIFT_PREFIX[] = "shift_";

typedef enum {
  BLOCK_BEFORE,
  BLOCK_EXPECT_DI,
  BLOCK_BODY,
  BLOCK_DONE,
} BlockState;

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

static gboolean is_number(CorelaType type) {
  TypeKind kind = types[type].kind;
  return kind != KIND_SHIFT && kind != KIND_BOOL && kind != KIND_STR;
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
  for (guint i = 0; i < in->stack_len; i++) {
    if (g_str_equal(in->stack[i].name, name)) {
      return &in->stack[i];
    }
  }
  return NULL;
}

static CorelaVar *find_heap(Interp *in, const gchar *name, guint *index) {
  for (guint i = 0; i < in->heap->len; i++) {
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

static gboolean is_literal(const gchar *joule) {
  return g_ascii_isdigit(joule[0]) || joule[0] == '-' || joule[0] == '"';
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
    *out = var->value;
    return TRUE;
  }

  gpointer line;
  if (g_hash_table_lookup_extended(in->unset_at, joule, NULL, &line)) {
    return fail(in,
                "'%s' was unset at line %" G_GSIZE_FORMAT
                " and can't be used any more",
                joule, GPOINTER_TO_SIZE(line));
  }
  if (g_hash_table_lookup_extended(in->out_of_scope_at, joule, NULL, &line)) {
    return fail(in,
                "'%s' went out of scope at the 'do' on line %" G_GSIZE_FORMAT,
                joule, GPOINTER_TO_SIZE(line));
  }
  if (is_keyword(joule)) {
    return fail(in, "expected a value, got the keyword '%s'", joule);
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

static gboolean eval_expr(Interp *in, gchar **joules, gsize n,
                          CorelaValue *out) {
  if (n == 0) {
    return fail(in, "missing value");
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
};

static gint compare_numbers(const CorelaValue *a, const CorelaValue *b) {
  if (is_real(a->type)) {
    return (a->f > b->f) - (a->f < b->f);
  }
  Wide x = int_get(a), y = int_get(b);
  return (x > y) - (x < y);
}

static gboolean eval_comparison(Interp *in, gchar **joules, gsize n,
                                gboolean *out) {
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
                "shift_has)");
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

static gboolean check_new_name(Interp *in, const gchar *name) {
  if (!(g_ascii_isalpha(name[0]) || name[0] == '_')) {
    return fail(in, "'%s' is not a valid variable name", name);
  }
  for (const gchar *p = name; *p; p++) {
    if (!(g_ascii_isalnum(*p) || *p == '_')) {
      return fail(in, "'%s' is not a valid variable name", name);
    }
  }
  if (strlen(name) >= CORELA_NAME_MAX) {
    return fail(in, "variable name '%s' is longer than %d characters", name,
                CORELA_NAME_MAX - 1);
  }
  if (is_keyword(name)) {
    return fail(in, "'%s' is a keyword and can't be a variable name", name);
  }
  if (g_str_has_prefix(name, SHIFT_PREFIX)) {
    return fail(in, "'%s': names starting with '%s' are reserved for shifts",
                name, SHIFT_PREFIX);
  }

  CorelaVar *existing = find_stack(in, name);
  if (existing == NULL) {
    existing = find_heap(in, name, NULL);
  }
  if (existing != NULL) {
    return fail(in, "'%s' is already declared at line %" G_GSIZE_FORMAT, name,
                existing->line);
  }
  if (g_hash_table_contains(in->unset_at, name)) {
    return fail(in, "'%s' was already used by an earlier set_val", name);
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

  CorelaValue value;
  if (!eval_expr(in, joules + 3, n - 3, &value)) {
    return FALSE;
  }

  CorelaVar *var;
  if (on_heap) {
    var = g_new0(CorelaVar, 1);
    g_ptr_array_add(in->heap, var);
  } else {
    if (in->stack_len == CORELA_STACK_SLOTS) {
      return fail(in, "stack overflow: more than %d val/var variables",
                  CORELA_STACK_SLOTS);
    }
    var = &in->stack[in->stack_len++];
  }
  g_strlcpy(var->name, joules[1], sizeof var->name);
  var->line = in->line;
  var->value = value;
  var->mutable = g_str_equal(joules[0], "var");
  var->declared_by = on_heap ? "set_val" : var->mutable ? "var" : "val";
  g_hash_table_remove(in->out_of_scope_at, var->name);

  if (in->trace) {
    g_autofree gchar *s = value_to_string(&value);
    g_printerr("trace: %s %s = %s -> %s @ %p\n", joules[0], var->name, s,
               on_heap ? "heap" : "stack", (void *)var);
  }
  in->chain = var;
  return TRUE;
}

static CorelaVar *chain_var(Interp *in, const gchar *what, gchar **joules,
                            gsize n) {
  CorelaVar *var = in->chain;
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
    g_autofree gchar *s = value_to_string(&var->value);
    g_printerr("trace: %s %s = %s @ %p\n", what, var->name, s, (void *)var);
  }
}

static gboolean exec_then(Interp *in, gchar **joules, gsize n) {
  CorelaVar *var = chain_var(in, "then", joules, n);
  if (var == NULL) {
    return FALSE;
  }
  if (n >= 2 && g_str_equal(joules[1], "as")) {
    CorelaValue acc = var->value;
    if (!as_tail(in, joules + 1, n - 1, &acc)) {
      return FALSE;
    }
    var->value = acc;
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
  CorelaValue acc = var->value;
  if (!math_apply(in, m, var->name, &acc, joules + 2, n - 2)) {
    return FALSE;
  }
  var->value = acc;
  trace_chain(in, "then", var);
  return TRUE;
}

static gboolean exec_shift_or(Interp *in, gchar **joules, gsize n) {
  CorelaVar *var = chain_var(in, "shift_or", joules, n);
  if (var == NULL) {
    return FALSE;
  }
  if (var->value.type != CORELA_TYPE_SHIFT) {
    return fail(in,
                "'shift_or' needs a shift, but '%s' (line %" G_GSIZE_FORMAT
                ") is %s",
                var->name, var->line, type_name(var->value.type));
  }
  CorelaValue acc = var->value;
  if (!shift_or_tail(in, joules, n, &acc)) {
    return FALSE;
  }
  var->value = acc;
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

  result->asserts_total++;
  if (value_equal(&actual, &expected)) {
    result->asserts_passed++;
  } else {
    g_autofree gchar *a = value_to_string(&actual);
    g_autofree gchar *e = value_to_string(&expected);
    g_printerr("corela: %s:%" G_GSIZE_FORMAT
               ": assert failed: got %s, expected %s\n",
               in->path, in->line, a, e);
  }
  return TRUE;
}

static gboolean exec_unset(Interp *in, gchar **joules, gsize n) {
  if (n != 2) {
    return fail(in, "expected 'unset NAME'");
  }
  const gchar *name = joules[1];

  guint index;
  CorelaVar *var = find_heap(in, name, &index);
  if (var != NULL) {
    if (in->trace) {
      g_printerr("trace: unset %s -> heap @ %p freed\n", name, (void *)var);
    }
    g_ptr_array_remove_index(in->heap, index);
    g_hash_table_insert(in->unset_at, g_strdup(name),
                        GSIZE_TO_POINTER(in->line));
    return TRUE;
  }

  CorelaVar *on_stack = find_stack(in, name);
  if (on_stack != NULL) {
    return fail(in,
                "'%s' is on the stack (line %" G_GSIZE_FORMAT
                "); only set_val variables can be unset",
                name, on_stack->line);
  }

  gpointer unset_line;
  if (g_hash_table_lookup_extended(in->unset_at, name, NULL, &unset_line)) {
    return fail(in, "'%s' was already unset at line %" G_GSIZE_FORMAT, name,
                GPOINTER_TO_SIZE(unset_line));
  }
  return fail(in, "'%s' is not declared", name);
}

static gboolean check_heap_empty(Interp *in, const gchar *why) {
  if (in->heap->len == 0) {
    return TRUE;
  }
  gsize end = in->line;
  for (guint h = 0; h < in->heap->len; h++) {
    CorelaVar *var = g_ptr_array_index(in->heap, h);
    in->line = var->line;
    fail(in, "set_val '%s' is never unset (%s at line %" G_GSIZE_FORMAT ")",
         var->name, why, end);
  }
  return FALSE;
}

static gboolean exec_return(Interp *in, gchar **joules, gsize n,
                            CorelaResult *result) {
  if (n != 2 || !(g_str_equal(joules[1], "exit_success") ||
                  g_str_equal(joules[1], "exit_failure"))) {
    return fail(in, "expected 'return exit_success' or 'return exit_failure'");
  }
  if (!check_heap_empty(in, "the program returns")) {
    return FALSE;
  }
  result->exit_failure = g_str_equal(joules[1], "exit_failure");
  in->returned = TRUE;
  if (in->trace) {
    g_printerr("trace: return %s\n", joules[1]);
  }
  return TRUE;
}

static gboolean exec_assign(Interp *in, gchar **joules, gsize n) {
  const gchar *name = joules[0];
  CorelaVar *var = find_stack(in, name);
  if (var == NULL) {
    var = find_heap(in, name, NULL);
  }
  if (var == NULL) {
    if (g_hash_table_contains(in->unset_at, name) ||
        g_hash_table_contains(in->out_of_scope_at, name)) {
      CorelaValue gone;
      return eval_atom(in, name, &gone);
    }
    return fail(in, "'%s' is not declared; declare it with 'var %s to VALUE'",
                name, name);
  }
  if (n < 3 || !g_str_equal(joules[1], "to")) {
    return fail(in, "expected '%s to VALUE'", name);
  }
  if (!var->mutable) {
    if (g_str_equal(var->declared_by, "for")) {
      return fail(in,
                  "'%s' counts the 'for' on line %" G_GSIZE_FORMAT
                  " and can't be changed",
                  name, var->line);
    }
    return fail(in,
                "'%s' is a %s (line %" G_GSIZE_FORMAT
                ") and can't be changed; only a var can",
                name, var->declared_by, var->line);
  }

  CorelaValue value;
  if (!eval_expr(in, joules + 2, n - 2, &value)) {
    return FALSE;
  }
  in->chain_type = var->value.type;
  var->value = value;
  in->chain = var;
  in->chain_assign = TRUE;
  in->chain_line = in->line;
  trace_chain(in, "to", var);
  return TRUE;
}

static gboolean close_chain(Interp *in) {
  CorelaVar *var = in->chain;
  gboolean assign = in->chain_assign;
  in->chain = NULL;
  in->chain_assign = FALSE;
  if (var == NULL || !assign || var->value.type == in->chain_type) {
    return TRUE;
  }
  in->line = in->chain_line;
  if (is_number(var->value.type) && is_number(in->chain_type)) {
    return fail(in, "'%s' is %s and can't become %s; add 'then as %s'",
                var->name, type_name(in->chain_type),
                type_name(var->value.type), types[in->chain_type].suffix);
  }
  return fail(in, "'%s' is %s and can't become %s", var->name,
              type_name(in->chain_type), type_name(var->value.type));
}

static gboolean exec_statement(Interp *in, gchar **joules, gsize n,
                               CorelaResult *result) {
  const gchar *head = joules[0];
  if (g_str_equal(head, "val") || g_str_equal(head, "var")) {
    return exec_declare(in, joules, n, FALSE);
  }
  if (g_str_equal(head, "set_val")) {
    return exec_declare(in, joules, n, TRUE);
  }
  if (g_str_equal(head, "assert")) {
    return exec_assert(in, joules, n, result);
  }
  if (g_str_equal(head, "unset")) {
    return exec_unset(in, joules, n);
  }
  if (g_str_equal(head, "return")) {
    return exec_return(in, joules, n, result);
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
  return &g_array_index(in->frames, Frame, in->frames->len - 1);
}

static gboolean is_live(Interp *in) {
  return top_frame(in)->live && !in->returned;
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
  in->pending = TRUE;
  in->head = (Head){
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
  Head *h = &in->head;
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
  gboolean live = in->after_if_live && !in->after_if_taken && !in->returned;
  begin_head(in, is_else_if ? HEAD_ELSE_IF : HEAD_ELSE, index, live);
  in->head.chain_live = in->after_if_live;
  in->head.prior_taken = in->after_if_taken;
  return !is_else_if || exec_cond_line(in, "else if", joules + 2, n - 2);
}

static gboolean begin_for(Interp *in, gchar **joules, gsize n, gsize index,
                          gboolean live) {
  gsize k = 3;
  while (k < n && !g_str_equal(joules[k], "to")) {
    k++;
  }
  if (n < 6 || !g_str_equal(joules[2], "from") || k == 3 || k >= n - 1) {
    return fail(in,
                "expected 'for NAME from START to END', as in 'for index "
                "from 0_i32 to 4_i32'");
  }
  begin_head(in, HEAD_FOR, index, live);
  if (!live) {
    return TRUE;
  }
  if (!check_new_name(in, joules[1])) {
    return FALSE;
  }
  g_strlcpy(in->head.counter, joules[1], sizeof in->head.counter);
  Head *h = &in->head;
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
  Head *h = &in->head;
  gboolean cond = h->any || h->all;
  Frame frame = {
      .line = h->line,
      .stack_mark = in->stack_len,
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
        if (in->stack_len == CORELA_STACK_SLOTS) {
          return fail(in, "stack overflow: more than %d val/var variables",
                      CORELA_STACK_SLOTS);
        }
        CorelaVar *counter = &in->stack[in->stack_len++];
        g_strlcpy(counter->name, h->counter, sizeof counter->name);
        counter->line = h->line;
        counter->value = h->start;
        counter->mutable = FALSE;
        counter->declared_by = "for";
        g_hash_table_remove(in->out_of_scope_at, counter->name);
        frame.stack_mark = in->stack_len;
        frame.counter_declared = TRUE;
      }
      break;
  }
  if (in->trace && h->live) {
    g_printerr("trace: %s (line %" G_GSIZE_FORMAT ") -> %s\n",
               head_word(h->kind), frame.line, frame.live ? "true" : "false");
  }
  g_array_append_val(in->frames, frame);
  in->pending = FALSE;
  return TRUE;
}

static void close_scope(Interp *in, guint mark) {
  for (guint i = mark; i < in->stack_len; i++) {
    g_hash_table_insert(in->out_of_scope_at, g_strdup(in->stack[i].name),
                        GSIZE_TO_POINTER(in->line));
  }
  in->stack_len = mark;
}

static void pop_frame(Interp *in) {
  g_array_set_size(in->frames, in->frames->len - 1);
}

static gboolean exec_leave(Interp *in, const gchar *word, gsize n,
                           gboolean live) {
  if (n != 1) {
    return fail(in, "'%s' must be on a line of its own", word);
  }
  guint loop = in->frames->len - 1;
  for (;; loop--) {
    FrameKind kind = g_array_index(in->frames, Frame, loop).kind;
    if (kind == FRAME_WHILE || kind == FRAME_FOR) {
      break;
    }
    if (kind == FRAME_MAIN) {
      return fail(in, "'%s' must be inside a 'while' or 'for' block", word);
    }
  }
  if (!live) {
    return TRUE;
  }
  for (guint f = loop; f < in->frames->len; f++) {
    g_array_index(in->frames, Frame, f).live = FALSE;
  }
  Frame *target = &g_array_index(in->frames, Frame, loop);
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
      (frame.live || frame.leave == LEAVE_CONTINUE) && !in->returned;
  switch (frame.kind) {
    case FRAME_MAIN:
      g_assert_not_reached();
    case FRAME_IF:
      close_scope(in, frame.stack_mark);
      pop_frame(in);
      in->after_if = TRUE;
      in->after_if_live = frame.chain_live;
      in->after_if_taken = frame.chain_taken;
      return index;
    case FRAME_ELSE:
      close_scope(in, frame.stack_mark);
      pop_frame(in);
      in->after_else_line = frame.line;
      return index;
    case FRAME_WHILE:
      close_scope(in, frame.stack_mark);
      pop_frame(in);
      return again ? frame.header_index - 1 : index;
    case FRAME_FOR:
      close_scope(in, frame.stack_mark);
      if (again) {
        CorelaVar *counter = &in->stack[frame.stack_mark - 1];
        CorelaValue next;
        if (!int_set(counter->value.type, int_get(&counter->value) + 1,
                     &next)) {
          g_assert_not_reached();
        }
        counter->value = next;
        if (compare_numbers(&next, &frame.end) < 0) {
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
        close_scope(in, frame.stack_mark - 1);
      }
      pop_frame(in);
      return index;
  }
  g_assert_not_reached();
}

gboolean corela_run(const gchar *path, const gchar *source,
                    CorelaResult *result) {
  CorelaVar stack[CORELA_STACK_SLOTS];
  g_autoptr(GPtrArray) heap = g_ptr_array_new_with_free_func(g_free);
  g_autoptr(GHashTable) unset_at =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr(GHashTable) out_of_scope_at =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr(GArray) frames = g_array_new(FALSE, FALSE, sizeof(Frame));
  g_autoptr(GStringChunk) strings = g_string_chunk_new(256);

  Interp in = {
      .path = path,
      .trace = g_getenv("CORELA_TRACE") != NULL,
      .stack = stack,
      .heap = heap,
      .unset_at = unset_at,
      .out_of_scope_at = out_of_scope_at,
      .frames = frames,
      .strings = strings,
  };
  *result = (CorelaResult){0};

  BlockState state = BLOCK_BEFORE;
  const gchar *block_name = NULL;
  gsize block_line = 0, block_end = 0;

  g_auto(GStrv) lines = g_strsplit(source, "\n", -1);
  for (gsize i = 0; lines[i] != NULL; i++) {
    in.line = i + 1;
    gchar *line = g_strstrip(lines[i]);
    if (*line == '\0' || g_str_has_prefix(line, "//")) {
      continue;
    }

    g_autofree gchar *copy = g_strdup(line);
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    if (!split_joules(&in, copy, joule_list)) {
      return FALSE;
    }
    gchar **joules = (gchar **)joule_list->pdata;
    gsize n = joule_list->len;
    const gchar *head = joules[0];

    if (is_block_joule(head) && n != 1) {
      return fail(&in, "'%s' must be on a line of its own", head);
    }

    switch (state) {
      case BLOCK_BEFORE:
        if (!g_str_equal(head, "main") && !g_str_equal(head, "gfx_main")) {
          return fail(&in, "expected 'main' or 'gfx_main' before '%s'", head);
        }
        result->gfx_main = g_str_equal(head, "gfx_main");
        block_name = result->gfx_main ? "gfx_main" : "main";
        block_line = in.line;
        state = BLOCK_EXPECT_DI;
        continue;

      case BLOCK_EXPECT_DI:
        if (!g_str_equal(head, "di")) {
          return fail(&in,
                      "expected 'di' after '%s' (line %" G_GSIZE_FORMAT
                      "), got '%s'",
                      block_name, block_line, head);
        }
        g_array_append_val(
            frames,
            ((Frame){.kind = FRAME_MAIN, .line = block_line, .live = TRUE}));
        state = BLOCK_BODY;
        continue;

      case BLOCK_DONE:
        return fail(
            &in,
            "only one 'main' or 'gfx_main' block is allowed; "
            "'%s' comes after the block that ended at line %" G_GSIZE_FORMAT,
            head, block_end);

      case BLOCK_BODY:
        break;
    }

    gboolean continuation =
        g_str_equal(head, "then") || g_str_equal(head, "shift_or");
    if (!continuation && !close_chain(&in)) {
      return FALSE;
    }

    gboolean follows_if = in.after_if;
    gsize follows_else = in.after_else_line;
    in.after_if = FALSE;
    in.after_else_line = 0;

    gboolean cond_word = g_str_equal(head, "and") || g_str_equal(head, "or");

    if (in.pending) {
      if (cond_word && head_takes_conditions(in.head.kind)) {
        if (!exec_cond_line(&in, head, joules + 1, n - 1)) {
          return FALSE;
        }
        continue;
      }
      if (!g_str_equal(head, "di")) {
        if (head_takes_conditions(in.head.kind)) {
          return fail(&in,
                      "expected 'and', 'or' or 'di' after '%s' (line "
                      "%" G_GSIZE_FORMAT "), got '%s'",
                      head_word(in.head.kind), in.head.line, head);
        }
        return fail(&in,
                    "expected 'di' after '%s' (line %" G_GSIZE_FORMAT
                    "), got '%s'",
                    head_word(in.head.kind), in.head.line, head);
      }
      if (!open_block(&in, i)) {
        return FALSE;
      }
      continue;
    }

    if (g_str_equal(head, "do")) {
      if (top_frame(&in)->kind != FRAME_MAIN) {
        i = close_block(&in, i);
        continue;
      }
      if (!in.returned && !check_heap_empty(&in, "block ends")) {
        return FALSE;
      }
      g_array_set_size(frames, 0);
      block_end = in.line;
      state = BLOCK_DONE;
      continue;
    }
    if (g_str_equal(head, "di")) {
      return fail(&in,
                  "'di' must follow 'main', 'gfx_main', 'if', 'else', "
                  "'while' or 'for'");
    }
    if (is_block_joule(head)) {
      return fail(&in,
                  "'%s' can't appear inside the '%s' block (only if, else, "
                  "while and for blocks nest)",
                  head, block_name);
    }
    if (cond_word) {
      return fail(&in,
                  "'%s' must follow an 'if', 'else if' or 'while' line (or "
                  "another 'and' or 'or')",
                  head);
    }
    if (g_str_equal(head, "if") || g_str_equal(head, "while")) {
      begin_head(&in, g_str_equal(head, "if") ? HEAD_IF : HEAD_WHILE, i,
                 is_live(&in));
      if (!exec_cond_line(&in, head, joules + 1, n - 1)) {
        return FALSE;
      }
      continue;
    }
    if (g_str_equal(head, "else")) {
      if (!begin_else(&in, joules, n, i, follows_if, follows_else)) {
        return FALSE;
      }
      continue;
    }
    if (g_str_equal(head, "for")) {
      if (!begin_for(&in, joules, n, i, is_live(&in))) {
        return FALSE;
      }
      continue;
    }

    if (g_str_equal(head, "break") || g_str_equal(head, "continue")) {
      if (!exec_leave(&in, head, n, is_live(&in))) {
        return FALSE;
      }
      continue;
    }

    if (!is_live(&in)) {
      continue;
    }

    gboolean ok;
    if (g_str_equal(head, "then")) {
      ok = exec_then(&in, joules, n);
    } else if (g_str_equal(head, "shift_or")) {
      ok = exec_shift_or(&in, joules, n);
    } else {
      ok = exec_statement(&in, joules, n, result);
    }
    if (!ok) {
      return FALSE;
    }
  }

  switch (state) {
    case BLOCK_BEFORE:
      in.line = 1;
      return fail(&in, "no 'main' or 'gfx_main' block");
    case BLOCK_EXPECT_DI:
      in.line = block_line;
      return fail(&in, "'%s' has no 'di'", block_name);
    case BLOCK_BODY:
      if (in.pending) {
        in.line = in.head.line;
        return fail(&in, "'%s' has no 'di'", head_word(in.head.kind));
      }
      in.line = top_frame(&in)->line;
      return fail(&in, "'%s' block has no closing 'do'",
                  top_frame(&in)->kind == FRAME_MAIN
                      ? block_name
                      : frame_word(top_frame(&in)->kind));
    case BLOCK_DONE:
      break;
  }
  return TRUE;
}
