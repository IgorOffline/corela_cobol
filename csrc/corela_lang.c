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
} CorelaType;

typedef enum {
  KIND_SIGNED,
  KIND_UNSIGNED,
  KIND_REAL,
  KIND_SHIFT,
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
};

typedef struct {
  CorelaType type;
  union {
    gint64 i;
    guint64 u;
    gdouble f;
    guint32 shift;
  };
} CorelaValue;

__extension__ typedef __int128 Wide;

typedef struct {
  gchar name[CORELA_NAME_MAX];
  gsize line;
  CorelaValue value;
} CorelaVar;

typedef enum {
  FRAME_MAIN,
  FRAME_IF,
} FrameKind;

typedef struct {
  FrameKind kind;
  gsize line;
  gboolean live;
  guint stack_mark;
} Frame;

typedef struct {
  const gchar *path;
  gsize line;
  gboolean trace;

  CorelaVar *stack;
  guint stack_len;

  GPtrArray *heap;
  GHashTable *unset_at;
  GHashTable *out_of_scope_at;

  CorelaVar *chain;

  GArray *frames;
  gboolean returned;

  gboolean pending_if;
  gsize pending_if_line;
  gboolean pending_if_live;
  gboolean pending_if_cond;
} Interp;

static const gchar *const keywords[] = {
    "main",    "gfx_main", "di",     "do",           "val",
    "set_val", "var",      "to",     "assert",       "expect",
    "unset",   "then",     "pass",   "shift_or",     "shift_has",
    "eq",      "not_eq",   "gt",     "lt",           "ge",
    "le",      "eq_3",     "eq_6",   "not_eq_3",     "not_eq_6",
    "if",      "and",      "return", "exit_success", "exit_failure",
    "as",
};

static const gchar SHIFT_PREFIX[] = "shift_";

typedef enum {
  BLOCK_BEFORE,
  BLOCK_EXPECT_DI,
  BLOCK_BODY,
  BLOCK_DONE,
} BlockState;

static gboolean is_block_acid(const gchar *s) {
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
  return types[type].kind != KIND_SHIFT;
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
};

static const MathEntry *find_math(const gchar *acid) {
  for (gsize i = 0; i < G_N_ELEMENTS(math_ops); i++) {
    if (g_str_equal(acid, math_ops[i].name)) {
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

static gboolean is_literal(const gchar *acid) {
  return g_ascii_isdigit(acid[0]) || acid[0] == '-';
}

static gboolean parse_literal(Interp *in, const gchar *acid, CorelaValue *out) {
  const gchar *underscore = strrchr(acid, '_');
  if (underscore == NULL) {
    return fail(in,
                "literal '%s' needs a type suffix, as in %s_i32 (i32, i64, "
                "u32, u64, f32, f64)",
                acid, acid);
  }

  const gchar *suffix = underscore + 1;
  CorelaType type;
  if (!number_type(suffix, &type)) {
    return fail(in,
                "literal '%s': unknown type '%s' (i32, i64, u32, u64, f32, "
                "f64)",
                acid, suffix);
  }

  g_autofree gchar *digits = g_strndup(acid, (gsize)(underscore - acid));
  if (strchr(digits, '.') != NULL) {
    return fail(in,
                "literal '%s': the decimal separator is the letter d, as in "
                "1d5_f32",
                acid);
  }
  const gchar *p = digits + (digits[0] == '-');
  gsize whole = strspn(p, "0123456789");
  gboolean fraction = p[whole] == 'd';
  gsize decimals = fraction ? strspn(p + whole + 1, "0123456789") : 0;
  if (whole == 0 || (fraction && decimals == 0) ||
      p[whole + fraction + decimals] != '\0') {
    return fail(in, "literal '%s' is not a number", acid);
  }
  if (fraction && !is_real(type)) {
    return fail(in, "literal '%s': %s can't have a fraction", acid,
                type_name(type));
  }
  if (digits[0] == '-' && types[type].kind == KIND_UNSIGNED) {
    return fail(in, "literal '%s': %s can't be negative", acid,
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
    default:
      g_assert_not_reached();
  }
  if (!ok) {
    return fail(in, "literal '%s' is outside the %s range", acid, suffix);
  }
  return TRUE;
}

static gboolean parse_shift(Interp *in, const gchar *acid, CorelaValue *out) {
  const gchar *digits = acid + strlen(SHIFT_PREFIX);
  guint64 bit;
  gboolean canonical = digits[0] != '\0' &&
                       (digits[0] != '0' || digits[1] == '\0') &&
                       g_ascii_isdigit(digits[0]);
  if (!canonical || !g_ascii_string_to_unsigned(
                        digits, 10, 0, CORELA_SHIFT_BITS - 1, &bit, NULL)) {
    return fail(in, "'%s' is not a shift; shifts are %s0 .. %s%d", acid,
                SHIFT_PREFIX, SHIFT_PREFIX, CORELA_SHIFT_BITS - 1);
  }
  *out = (CorelaValue){.type = CORELA_TYPE_SHIFT, .shift = 1u << bit};
  return TRUE;
}

static gboolean eval_atom(Interp *in, const gchar *acid, CorelaValue *out) {
  if (is_literal(acid)) {
    return parse_literal(in, acid, out);
  }
  if (g_str_has_prefix(acid, SHIFT_PREFIX) && !is_keyword(acid)) {
    return parse_shift(in, acid, out);
  }

  CorelaVar *var = find_stack(in, acid);
  if (var == NULL) {
    var = find_heap(in, acid, NULL);
  }
  if (var != NULL) {
    *out = var->value;
    return TRUE;
  }

  gpointer line;
  if (g_hash_table_lookup_extended(in->unset_at, acid, NULL, &line)) {
    return fail(in,
                "'%s' was unset at line %" G_GSIZE_FORMAT
                " and can't be used any more",
                acid, GPOINTER_TO_SIZE(line));
  }
  if (g_hash_table_lookup_extended(in->out_of_scope_at, acid, NULL, &line)) {
    return fail(in,
                "'%s' went out of scope at the 'do' on line %" G_GSIZE_FORMAT,
                acid, GPOINTER_TO_SIZE(line));
  }
  if (is_keyword(acid)) {
    return fail(in, "expected a value, got the keyword '%s'", acid);
  }
  return fail(in, "'%s' is not declared", acid);
}

static gboolean eval_typed_atom(Interp *in, const gchar *acid, CorelaType type,
                                const gchar *op, CorelaValue *out) {
  if (!eval_atom(in, acid, out)) {
    return FALSE;
  }
  if (out->type != type) {
    return fail(in, "%s needs %s, but '%s' is %s", op, type_name(type), acid,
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

static gboolean zero_divisor(Interp *in, const MathEntry *m, const gchar *acid,
                             const CorelaValue *r) {
  if (is_literal(acid)) {
    return fail(in, "%s by zero", m->name);
  }
  g_autofree gchar *s = value_to_string(r);
  return fail(in, "%s by zero ('%s' is %s)", m->name, acid, s);
}

static gboolean out_of_range(Interp *in, const MathEntry *m, CorelaType type,
                             const gchar *acid) {
  if (acid == NULL) {
    return fail(in, "%s: the result is outside the %s range", m->name,
                types[type].suffix);
  }
  return fail(in, "%s: the result is outside the %s range (at '%s')", m->name,
              types[type].suffix, acid);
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
                         const CorelaValue *r, const gchar *acid) {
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
        return zero_divisor(in, m, acid, r);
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
                    type_name(acc->type), acid);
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
    return out_of_range(in, m, acc->type, acid);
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
                          const CorelaValue *r, const gchar *acid) {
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
        return zero_divisor(in, m, acid, r);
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
                    acid);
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
    return out_of_range(in, m, acc->type, acid);
  }
  return TRUE;
}

static gboolean math_step(Interp *in, const MathEntry *m, CorelaValue *acc,
                          const CorelaValue *r, const gchar *acid) {
  return is_real(acc->type) ? real_step(in, m, acc, r, acid)
                            : int_step(in, m, acc, r, acid);
}

static gboolean math_apply(Interp *in, const MathEntry *m, const gchar *first,
                           CorelaValue *acc, gchar **acids, gsize n) {
  if (!is_number(acc->type)) {
    return fail(in, "%s needs a number, but '%s' is %s", m->name, first,
                type_name(acc->type));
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
    if (!eval_atom(in, acids[i], &r)) {
      return FALSE;
    }
    if (r.type != acc->type) {
      return fail(in,
                  "%s works on one type at a time: '%s' is %s, but '%s' is "
                  "%s",
                  m->name, first, type_name(acc->type), acids[i],
                  type_name(r.type));
    }
    if (!math_step(in, m, acc, &r, acids[i])) {
      return FALSE;
    }
  }
  return TRUE;
}

static gboolean shift_or_tail(Interp *in, gchar **acids, gsize n,
                              CorelaValue *acc) {
  if (n == 0 || n % 2 != 0) {
    return fail(in, "expected 'shift_or SHIFT', repeated as needed");
  }
  for (gsize i = 0; i < n; i += 2) {
    if (!g_str_equal(acids[i], "shift_or")) {
      return fail(in, "expected 'shift_or', got '%s'", acids[i]);
    }
    CorelaValue v;
    if (!eval_typed_atom(in, acids[i + 1], CORELA_TYPE_SHIFT, "shift_or", &v)) {
      return FALSE;
    }
    acc->shift |= v.shift;
  }
  return TRUE;
}

static gboolean as_step(Interp *in, const gchar *type_acid, CorelaValue *acc) {
  CorelaType to;
  if (!number_type(type_acid, &to)) {
    return fail(in,
                "'as %s': '%s' is not a number type; 'as' takes i32, i64, "
                "u32, u64, f32 or f64",
                type_acid, type_acid);
  }
  if (!is_number(acc->type)) {
    return fail(in, "'as %s' converts numbers, but the value is %s", type_acid,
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
    return fail(in, "'as %s': %s is outside the %s range", type_acid, v,
                type_acid);
  }
  *acc = out;
  return TRUE;
}

static gboolean as_tail(Interp *in, gchar **acids, gsize n, CorelaValue *acc) {
  for (gsize i = 0; i < n; i += 2) {
    if (!g_str_equal(acids[i], "as")) {
      return fail(in, "expected 'as TYPE', got '%s'", acids[i]);
    }
    if (i + 1 == n) {
      return fail(in, "'as' needs a type: i32, i64, u32, u64, f32 or f64");
    }
    if (!as_step(in, acids[i + 1], acc)) {
      return FALSE;
    }
  }
  return TRUE;
}

static gboolean no_as_in_math(Interp *in, const MathEntry *m, gchar **acids,
                              gsize n) {
  for (gsize i = 0; i < n; i++) {
    if (g_str_equal(acids[i], "as")) {
      return fail(in,
                  "'as' converts a single value, not the values of %s; "
                  "convert the result on a 'then as TYPE' line",
                  m->name);
    }
  }
  return TRUE;
}

static gboolean eval_expr(Interp *in, gchar **acids, gsize n,
                          CorelaValue *out) {
  if (n == 0) {
    return fail(in, "missing value");
  }
  const MathEntry *m = find_math(acids[0]);
  if (m != NULL) {
    if (!no_as_in_math(in, m, acids + 1, n - 1) ||
        !check_arity(in, m, FALSE, n - 1) || !eval_atom(in, acids[1], out)) {
      return FALSE;
    }
    return math_apply(in, m, acids[1], out, acids + 2, n - 2);
  }
  if (n == 1) {
    return eval_atom(in, acids[0], out);
  }

  if (g_str_equal(acids[1], "as")) {
    return eval_atom(in, acids[0], out) && as_tail(in, acids + 1, n - 1, out);
  }

  if (g_str_equal(acids[1], "shift_or")) {
    return eval_typed_atom(in, acids[0], CORELA_TYPE_SHIFT, "shift_or", out) &&
           shift_or_tail(in, acids + 1, n - 1, out);
  }

  return fail(in,
              "expected a value, a variable, 'VALUE as TYPE', "
              "'math_OP VALUE ...' or 'SHIFT shift_or SHIFT ...', got '%s ...'",
              acids[0]);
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

static gboolean eval_cond(Interp *in, gchar **acids, gsize n, gboolean *out) {
  gsize k = 0;
  const gchar *name = NULL;
  CondOp op = COND_EQ;
  for (; k < n && name == NULL; k++) {
    for (gsize c = 0; c < G_N_ELEMENTS(cond_ops); c++) {
      if (g_str_equal(acids[k], cond_ops[c].name)) {
        name = cond_ops[c].name;
        op = cond_ops[c].op;
      }
    }
  }
  k--;
  if (name == NULL || k == 0 || k == n - 1) {
    return fail(in,
                "expected a condition 'A OP B' (OP: eq, not_eq, gt, lt, ge, "
                "le, eq_3, eq_6, not_eq_3, not_eq_6, shift_has)");
  }

  CorelaValue left, right;
  if (!eval_expr(in, acids, k, &left) ||
      !eval_expr(in, acids + k + 1, n - k - 1, &right)) {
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

static gboolean exec_declare(Interp *in, gchar **acids, gsize n,
                             gboolean on_heap) {
  if (n < 4 || !g_str_equal(acids[2], "to")) {
    return fail(in, "expected '%s NAME to VALUE'", acids[0]);
  }
  if (!check_new_name(in, acids[1])) {
    return FALSE;
  }

  CorelaValue value;
  if (!eval_expr(in, acids + 3, n - 3, &value)) {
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
  g_strlcpy(var->name, acids[1], sizeof var->name);
  var->line = in->line;
  var->value = value;
  g_hash_table_remove(in->out_of_scope_at, var->name);

  if (in->trace) {
    g_autofree gchar *s = value_to_string(&value);
    g_printerr("trace: %s %s = %s -> %s @ %p\n", acids[0], var->name, s,
               on_heap ? "heap" : "stack", (void *)var);
  }
  in->chain = var;
  return TRUE;
}

static CorelaVar *chain_var(Interp *in, const gchar *what, gchar **acids,
                            gsize n) {
  CorelaVar *var = in->chain;
  if (var == NULL) {
    fail(in,
         "'%s' must follow a val, var or set_val line (or another "
         "continuation line)",
         what);
    return NULL;
  }
  for (gsize i = 1; i < n; i++) {
    if (g_str_equal(acids[i], var->name)) {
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

static gboolean exec_then(Interp *in, gchar **acids, gsize n) {
  CorelaVar *var = chain_var(in, "then", acids, n);
  if (var == NULL) {
    return FALSE;
  }
  if (n >= 2 && g_str_equal(acids[1], "as")) {
    CorelaValue acc = var->value;
    if (!as_tail(in, acids + 1, n - 1, &acc)) {
      return FALSE;
    }
    var->value = acc;
    trace_chain(in, "then", var);
    return TRUE;
  }
  const MathEntry *m = n >= 2 ? find_math(acids[1]) : NULL;
  if (m == NULL) {
    return fail(in,
                "expected 'then math_OP ...' or 'then as TYPE', as in "
                "'then math_add 1_i32', 'then math_abs' or 'then as f64'");
  }
  if (!no_as_in_math(in, m, acids + 2, n - 2) ||
      !check_arity(in, m, TRUE, n - 1)) {
    return FALSE;
  }
  CorelaValue acc = var->value;
  if (!math_apply(in, m, var->name, &acc, acids + 2, n - 2)) {
    return FALSE;
  }
  var->value = acc;
  trace_chain(in, "then", var);
  return TRUE;
}

static gboolean exec_shift_or(Interp *in, gchar **acids, gsize n) {
  CorelaVar *var = chain_var(in, "shift_or", acids, n);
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
  if (!shift_or_tail(in, acids, n, &acc)) {
    return FALSE;
  }
  var->value = acc;
  trace_chain(in, "shift_or", var);
  return TRUE;
}

static gboolean exec_assert(Interp *in, gchar **acids, gsize n,
                            CorelaResult *result) {
  gsize k = 1;
  while (k < n && !g_str_equal(acids[k], "expect")) {
    k++;
  }
  if (k == n || k == 1 || k == n - 1) {
    return fail(in, "expected 'assert VALUE expect VALUE'");
  }

  CorelaValue actual, expected;
  if (!eval_expr(in, acids + 1, k - 1, &actual) ||
      !eval_expr(in, acids + k + 1, n - k - 1, &expected)) {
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

static gboolean exec_unset(Interp *in, gchar **acids, gsize n) {
  if (n != 2) {
    return fail(in, "expected 'unset NAME'");
  }
  const gchar *name = acids[1];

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

static gboolean exec_return(Interp *in, gchar **acids, gsize n,
                            CorelaResult *result) {
  if (n != 2 || !(g_str_equal(acids[1], "exit_success") ||
                  g_str_equal(acids[1], "exit_failure"))) {
    return fail(in, "expected 'return exit_success' or 'return exit_failure'");
  }
  if (!check_heap_empty(in, "the program returns")) {
    return FALSE;
  }
  result->exit_failure = g_str_equal(acids[1], "exit_failure");
  in->returned = TRUE;
  if (in->trace) {
    g_printerr("trace: return %s\n", acids[1]);
  }
  return TRUE;
}

static gboolean exec_statement(Interp *in, gchar **acids, gsize n,
                               CorelaResult *result) {
  const gchar *head = acids[0];
  if (g_str_equal(head, "val") || g_str_equal(head, "var")) {
    return exec_declare(in, acids, n, FALSE);
  }
  if (g_str_equal(head, "set_val")) {
    return exec_declare(in, acids, n, TRUE);
  }
  if (g_str_equal(head, "assert")) {
    return exec_assert(in, acids, n, result);
  }
  if (g_str_equal(head, "unset")) {
    return exec_unset(in, acids, n);
  }
  if (g_str_equal(head, "return")) {
    return exec_return(in, acids, n, result);
  }
  if (g_str_equal(head, "pass")) {
    return n == 1 || fail(in, "'pass' must be on a line of its own");
  }
  return fail(in, "unknown statement '%s'", head);
}

static Frame *top_frame(Interp *in) {
  return &g_array_index(in->frames, Frame, in->frames->len - 1);
}

static gboolean is_live(Interp *in) {
  return top_frame(in)->live && !in->returned;
}

static gboolean exec_cond_line(Interp *in, gchar **acids, gsize n) {
  if (!in->pending_if_live) {
    return TRUE;
  }
  gboolean cond;
  if (!eval_cond(in, acids + 1, n - 1, &cond)) {
    return FALSE;
  }
  in->pending_if_cond &= cond;
  return TRUE;
}

static void open_if(Interp *in) {
  Frame frame = {
      .kind = FRAME_IF,
      .line = in->pending_if_line,
      .live = in->pending_if_live && in->pending_if_cond,
      .stack_mark = in->stack_len,
  };
  if (in->trace && in->pending_if_live) {
    g_printerr("trace: if (line %" G_GSIZE_FORMAT ") -> %s\n", frame.line,
               frame.live ? "true" : "false");
  }
  g_array_append_val(in->frames, frame);
  in->pending_if = FALSE;
}

static void close_if(Interp *in) {
  Frame frame = *top_frame(in);
  g_array_set_size(in->frames, in->frames->len - 1);
  for (guint i = frame.stack_mark; i < in->stack_len; i++) {
    g_hash_table_insert(in->out_of_scope_at, g_strdup(in->stack[i].name),
                        GSIZE_TO_POINTER(in->line));
  }
  in->stack_len = frame.stack_mark;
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

  Interp in = {
      .path = path,
      .trace = g_getenv("CORELA_TRACE") != NULL,
      .stack = stack,
      .heap = heap,
      .unset_at = unset_at,
      .out_of_scope_at = out_of_scope_at,
      .frames = frames,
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

    g_auto(GStrv) raw = g_strsplit_set(line, " \t\r", -1);
    g_autoptr(GPtrArray) acid_list = g_ptr_array_new();
    for (gsize j = 0; raw[j] != NULL; j++) {
      if (*raw[j] != '\0') {
        g_ptr_array_add(acid_list, raw[j]);
      }
    }
    gchar **acids = (gchar **)acid_list->pdata;
    gsize n = acid_list->len;
    const gchar *head = acids[0];

    if (is_block_acid(head) && n != 1) {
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
    if (!continuation) {
      in.chain = NULL;
    }

    if (in.pending_if) {
      if (g_str_equal(head, "and")) {
        if (!exec_cond_line(&in, acids, n)) {
          return FALSE;
        }
        continue;
      }
      if (!g_str_equal(head, "di")) {
        return fail(&in,
                    "expected 'and' or 'di' after 'if' (line %" G_GSIZE_FORMAT
                    "), got '%s'",
                    in.pending_if_line, head);
      }
      open_if(&in);
      continue;
    }

    if (g_str_equal(head, "do")) {
      if (top_frame(&in)->kind == FRAME_IF) {
        close_if(&in);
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
      return fail(&in, "'di' must follow 'main', 'gfx_main' or 'if'");
    }
    if (is_block_acid(head)) {
      return fail(&in,
                  "'%s' can't appear inside the '%s' block (only 'if' blocks "
                  "nest)",
                  head, block_name);
    }
    if (g_str_equal(head, "and")) {
      return fail(&in, "'and' must follow an 'if' line (or another 'and')");
    }
    if (g_str_equal(head, "if")) {
      in.pending_if = TRUE;
      in.pending_if_line = in.line;
      in.pending_if_live = is_live(&in);
      in.pending_if_cond = TRUE;
      if (!exec_cond_line(&in, acids, n)) {
        return FALSE;
      }
      continue;
    }

    if (!is_live(&in)) {
      continue;
    }

    gboolean ok;
    if (g_str_equal(head, "then")) {
      ok = exec_then(&in, acids, n);
    } else if (g_str_equal(head, "shift_or")) {
      ok = exec_shift_or(&in, acids, n);
    } else {
      ok = exec_statement(&in, acids, n, result);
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
      if (in.pending_if) {
        in.line = in.pending_if_line;
        return fail(&in, "'if' has no 'di'");
      }
      in.line = top_frame(&in)->line;
      return fail(&in, "'%s' block has no closing 'do'",
                  top_frame(&in)->kind == FRAME_IF ? "if" : block_name);
    case BLOCK_DONE:
      break;
  }
  return TRUE;
}
