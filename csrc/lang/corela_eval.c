#include "corela_interp.h"

gboolean optional_of(CorelaType inner, CorelaType *out) {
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

CorelaType inner_of(CorelaType optional) {
  for (gsize i = 0; i < G_N_ELEMENTS(optionals); i++) {
    if (optionals[i].optional == optional) {
      return optionals[i].inner;
    }
  }
  g_assert_not_reached();
}

gboolean is_block_joule(const gchar *s) {
  return g_str_equal(s, "main") || g_str_equal(s, "gfx_main") ||
         g_str_equal(s, "di") || g_str_equal(s, "do");
}

G_GNUC_PRINTF(2, 3)
gboolean fail(Interp *in, const gchar *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  g_autofree gchar *msg = g_strdup_vprintf(fmt, args);
  va_end(args);
  report_failure(in, msg);
  return FALSE;
}

// Prints a failure at the current line, or, when the program has an
// expect_fail, keeps the first one for expect_end to compare
void report_failure(Interp *in, const gchar *msg) {
  const gchar *path;
  gsize line;
  place_now(in, &path, &line);
  if (in->expect_text == NULL && line == 0) {
    g_printerr("corela: %s: %s\n", path, msg);
  } else if (in->expect_text == NULL) {
    g_printerr("corela: %s:%" G_GSIZE_FORMAT ": %s\n", path, line, msg);
  } else if (in->failure_msg == NULL) {
    in->failure_path = g_strdup(path);
    in->failure_line = line;
    in->failure_msg = g_strdup(msg);
  }
}

const gchar *type_name(CorelaType type) { return types[type].name; }

CorelaValue *value_of(CorelaVar *var) {
  if (var->element != NULL) {
    return var->element;
  }
  return var->target != NULL ? &var->target->value : &var->value;
}

gboolean is_number(CorelaType type) {
  TypeKind kind = types[type].kind;
  return kind != KIND_SHIFT && kind != KIND_BOOL && kind != KIND_STR &&
         kind != KIND_OPTIONAL;
}

gboolean is_real(CorelaType type) { return types[type].kind == KIND_REAL; }

// A value of a type whose value isn't known, as the check pass has it: what a
// call gives back, or a parameter, which no call has given yet
CorelaValue blank_value(CorelaType type) {
  CorelaValue v = {.type = type};
  CorelaType inner = type;
  if (types[type].kind == KIND_OPTIONAL) {
    inner = inner_of(type);
  }
  if (types[inner].kind == KIND_STR) {
    v.s = "";
  }
  return v;
}

// The type a name ends in, the longest that fits, as hex_str of tint_hex_str
// and not str; FALSE when it ends in none
gboolean type_suffix(const gchar *name, CorelaType *out) {
  gsize len = strlen(name);
  gsize best = 0;
  for (guint t = 0; t < G_N_ELEMENTS(types); t++) {
    gsize s = strlen(types[t].suffix);
    if (s > best && len > s + 1 && name[len - s - 1] == '_' &&
        g_str_has_suffix(name, types[t].suffix)) {
      best = s;
      *out = (CorelaType)t;
    }
  }
  return best > 0;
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
    case CORELA_TYPE_HEX:
    case CORELA_TYPE_HEX8:
    case CORELA_TYPE_OPTIONAL_BOOL:
    case CORELA_TYPE_OPTIONAL_I32:
    case CORELA_TYPE_OPTIONAL_I64:
    case CORELA_TYPE_OPTIONAL_U32:
    case CORELA_TYPE_OPTIONAL_U64:
    case CORELA_TYPE_OPTIONAL_F32:
    case CORELA_TYPE_OPTIONAL_F64:
    case CORELA_TYPE_OPTIONAL_STR:
    case CORELA_TYPE_OPTIONAL_HEX:
    case CORELA_TYPE_OPTIONAL_HEX8:
      break;
  }
  g_assert_not_reached();
}

Wide int_get(const CorelaValue *v) {
  return types[v->type].kind == KIND_SIGNED ? (Wide)v->i : (Wide)v->u;
}

static gboolean int_fits(CorelaType type, Wide w) {
  Wide min, max;
  int_range(type, &min, &max);
  return w >= min && w <= max;
}

gboolean int_set(CorelaType type, Wide w, CorelaValue *out) {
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

// The fewest digits that read back as the same f32 or f64
static void shortest_real(const CorelaValue *v,
                          gchar buf[G_ASCII_DTOSTR_BUF_SIZE]) {
  for (gint precision = 1; precision <= 17; precision++) {
    gchar format[8];
    g_snprintf(format, sizeof format, "%%.%dg", precision);
    g_ascii_formatd(buf, G_ASCII_DTOSTR_BUF_SIZE, format, v->f);
    gdouble back = g_ascii_strtod(buf, NULL);
    if (v->type == CORELA_TYPE_F32 ? (gfloat)back == (gfloat)v->f
                                   : back == v->f) {
      return;
    }
  }
}

// A real as text: 1.5 and 3.0 from 0.001 up to 10^7, and
// 1.0E8 or 2.5E-4 past those, with the fewest digits that read back as it
static gchar *real_text(const CorelaValue *v) {
  gdouble f = v->f;
  if (isnan(f)) {
    return g_strdup("NaN");
  }
  if (isinf(f)) {
    return g_strdup(f < 0 ? "-Infinity" : "Infinity");
  }
  const gchar *sign = signbit(f) ? "-" : "";
  gdouble size = fabs(f);
  if (size == 0) {
    return g_strdup_printf("%s0.0", sign);
  }
  // The digits and the exponent of d.ddde±x, the fewest that read back
  gchar buf[G_ASCII_DTOSTR_BUF_SIZE];
  for (gint precision = 0; precision <= 16; precision++) {
    gchar format[8];
    g_snprintf(format, sizeof format, "%%.%de", precision);
    g_ascii_formatd(buf, sizeof buf, format, size);
    gdouble back = g_ascii_strtod(buf, NULL);
    if (v->type == CORELA_TYPE_F32 ? (gfloat)back == (gfloat)size
                                   : back == size) {
      break;
    }
  }
  gchar *e = strchr(buf, 'e');
  gint exponent = (gint)g_ascii_strtoll(e + 1, NULL, 10);
  *e = '\0';
  g_autoptr(GString) digits = g_string_new(NULL);
  for (const gchar *p = buf; *p != '\0'; p++) {
    if (g_ascii_isdigit(*p)) {
      g_string_append_c(digits, *p);
    }
  }
  if (size < 1e-3 || size >= 1e7) {
    return g_strdup_printf("%s%c.%sE%d", sign, digits->str[0],
                           digits->len > 1 ? digits->str + 1 : "0", exponent);
  }
  g_autoptr(GString) text = g_string_new(sign);
  if (exponent < 0) {
    g_string_append(text, "0.");
    for (gint z = exponent + 1; z < 0; z++) {
      g_string_append_c(text, '0');
    }
    g_string_append(text, digits->str);
    return g_string_free(g_steal_pointer(&text), FALSE);
  }
  // The whole part has exponent + 1 digits, with zeros where it has more
  // than the digits
  gsize whole = (gsize)exponent + 1;
  for (gsize i = 0; i < whole; i++) {
    g_string_append_c(text, i < digits->len ? digits->str[i] : '0');
  }
  g_string_append_c(text, '.');
  g_string_append(text, digits->len > whole ? digits->str + whole : "0");
  return g_string_free(g_steal_pointer(&text), FALSE);
}

// A number as text, as Java writes it: 15, -3, 1.5 and 3.0
static gchar *number_text(const CorelaValue *v) {
  switch (types[v->type].kind) {
    case KIND_SIGNED:
      return g_strdup_printf("%" G_GINT64_FORMAT, v->i);
    case KIND_UNSIGNED:
      return g_strdup_printf("%" G_GUINT64_FORMAT, v->u);
    default:
      return real_text(v);
  }
}

static gchar *real_to_string(const CorelaValue *v) {
  gchar buf[G_ASCII_DTOSTR_BUF_SIZE];
  shortest_real(v, buf);
  gchar *dot = strchr(buf, '.');
  if (dot != NULL) {
    *dot = 'd';
  }
  return g_strdup_printf("%s%s_%s", buf,
                         dot == NULL && strchr(buf, 'e') == NULL ? "d0" : "",
                         types[v->type].suffix);
}

gchar *value_to_string(const CorelaValue *v) {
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
      return g_strdup_printf("\"%s\"_%s", v->s != NULL ? v->s : "",
                             types[v->type].suffix);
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

gboolean value_equal(const CorelaValue *a, const CorelaValue *b) {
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
      // An empty optional or ara element of str holds no text yet, which is
      // the same as ""
      return g_strcmp0(a->s != NULL ? a->s : "", b->s != NULL ? b->s : "") == 0;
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

static const MathEntry math_ops[] = {
    {"math_add", MATH_ADD, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_subtract", MATH_SUBTRACT, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_multiply", MATH_MULTIPLY, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_divide", MATH_DIVIDE, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_mod", MATH_MOD, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_min", MATH_MIN, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_max", MATH_MAX, ARITY_FOLD, FALSE, {NULL, NULL}},
    {"math_hypot", MATH_HYPOT, ARITY_FOLD, TRUE, {NULL, NULL}},
    {"math_clamp", MATH_CLAMP, ARITY_RANGE, FALSE, {"low", "high"}},
    {"math_wrap", MATH_WRAP, ARITY_RANGE, FALSE, {"low", "high"}},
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

const MathEntry *find_math(const gchar *joule) {
  for (gsize i = 0; i < G_N_ELEMENTS(math_ops); i++) {
    if (g_str_equal(joule, math_ops[i].name)) {
      return &math_ops[i];
    }
  }
  return NULL;
}

gboolean is_keyword(const gchar *s) {
  for (gsize i = 0; i < G_N_ELEMENTS(keywords); i++) {
    if (g_str_equal(s, keywords[i])) {
      return TRUE;
    }
  }
  CorelaType type;
  return find_math(s) != NULL || number_type(s, &type);
}

CorelaVar *find_stack(Interp *in, const gchar *name) {
  for (guint i = in->body.stack_base; i < in->stack_len; i++) {
    if (g_str_equal(in->stack[i].name, name)) {
      return &in->stack[i];
    }
  }
  return NULL;
}

CorelaVar *find_heap(Interp *in, const gchar *name, guint *index) {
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

Fn *find_fn(Interp *in, const gchar *name) {
  for (guint i = 0; i < in->fns->len; i++) {
    Fn *fn = g_ptr_array_index(in->fns, i);
    if (g_str_equal(fn->name, name)) {
      return fn;
    }
  }
  return NULL;
}

CorelaVar *find_var(Interp *in, const gchar *name) {
  CorelaVar *var = find_stack(in, name);
  if (var == NULL) {
    var = find_heap(in, name, NULL);
  }
  return var != NULL ? var : top_ara(in, name);
}

TopVal *find_top_val(Interp *in, const gchar *name) {
  for (guint i = 0; i < in->top_vals->len; i++) {
    TopVal *top = &g_array_index(in->top_vals, TopVal, i);
    if (g_str_equal(top->name, name)) {
      return top;
    }
  }
  return NULL;
}

const gchar *top_kind(const TopVal *top) {
  return top->ara != NULL ? "set_val" : "val";
}

// A set_val ara of the top level that the current line sees
CorelaVar *top_ara(Interp *in, const gchar *name) {
  const TopVal *top = find_top_val(in, name);
  return top != NULL && top->ara != NULL && is_visible(in, top->scope, top->pub)
             ? top->ara
             : NULL;
}

Aka *find_aka(Interp *in, const gchar *name) {
  for (guint i = 0; i < in->akas->len; i++) {
    Aka *aka = g_ptr_array_index(in->akas, i);
    if (g_str_equal(aka->name, name)) {
      return aka;
    }
  }
  return NULL;
}

// The types an aka can be of: every type of one value but shift
// and the optionals, as aka_i32, aka_f32, aka_bool and aka_str
static gboolean aka_of(CorelaType type) {
  switch (types[type].kind) {
    case KIND_SIGNED:
    case KIND_UNSIGNED:
    case KIND_REAL:
    case KIND_BOOL:
    case KIND_STR:
      return TRUE;
    default:
      return FALSE;
  }
}

// aka_TYPE, as aka_f32, which declares an aka of that type
gboolean aka_type(const gchar *joule, CorelaType *type) {
  if (!g_str_has_prefix(joule, AKA_PREFIX)) {
    return FALSE;
  }
  for (gsize t = 0; t < G_N_ELEMENTS(types); t++) {
    if (types[t].suffix != NULL && aka_of((CorelaType)t) &&
        g_str_equal(joule + strlen(AKA_PREFIX), types[t].suffix)) {
      *type = (CorelaType)t;
      return TRUE;
    }
  }
  return FALSE;
}

// Two values of one type are the same: numbers by their value, a bool by
// true or false, and a str by its text
gboolean values_same(const CorelaValue *a, const CorelaValue *b) {
  if (is_number(a->type)) {
    return compare_numbers(a, b) == 0;
  }
  if (a->type == CORELA_TYPE_BOOL) {
    return a->b == b->b;
  }
  return g_str_equal(a->s, b->s);
}

gboolean aka_has(const Aka *aka, const CorelaValue *value) {
  if (aka->ranged && (compare_numbers(value, &aka->from) < 0 ||
                      compare_numbers(value, &aka->to) >= 0)) {
    return FALSE;
  }
  for (guint i = 0; i < aka->except->len; i++) {
    if (values_same(&g_array_index(aka->except, CorelaValue, i), value)) {
      return FALSE;
    }
  }
  return TRUE;
}

static gchar *aka_describe(const Aka *aka) {
  GString *s = g_string_new(NULL);
  if (aka->ranged) {
    g_autofree gchar *from = value_to_string(&aka->from);
    g_autofree gchar *to = value_to_string(&aka->to);
    g_string_append_printf(s, " from %s to %s", from, to);
  }
  if (aka->except->len > 0) {
    g_string_append(s, " except");
  }
  for (guint i = 0; i < aka->except->len; i++) {
    g_autofree gchar *text =
        value_to_string(&g_array_index(aka->except, CorelaValue, i));
    g_string_append_printf(s, " %s", text);
  }
  return g_string_free(s, FALSE);
}

gboolean aka_refusal(Interp *in, const gchar *fn_name, const Aka *aka,
                     const CorelaValue *value) {
  g_autofree gchar *values = aka_describe(aka);
  g_autofree gchar *given = value_to_string(value);
  return fail(in, "'%s' needs %s, %s%s, but is given %s", fn_name, aka->name,
              type_name(aka->type), values, given);
}

gboolean has_aka_word(const gchar *name, gsize len) {
  g_autofree gchar *part = g_strndup(name, len);
  return g_str_equal(part, "aka") || g_str_has_prefix(part, "aka_") ||
         g_str_has_suffix(part, "_aka") || strstr(part, "_aka_") != NULL;
}

// une_ starts a name and is nowhere else in it, so une_count but not
// count_une; the aka at the end of a parameter starts a name too, as
// une_dice in roll_une_dice_aka_i32
gboolean has_une_inside(const gchar *name, gsize len) {
  g_autofree gchar *part = g_strndup(name, len);
  return strstr(part, "_une_") != NULL || g_str_has_suffix(part, "_une");
}

// Where the _aka_TYPE at the end of a parameter starts,
// as in view_fov_aka_f32, or NULL
static const gchar *aka_mark(const gchar *name) {
  for (const gchar *p = strstr(name, AKA_MARK); p != NULL;
       p = strstr(p + 1, AKA_MARK)) {
    CorelaType type;
    if (aka_type(p + 1, &type)) {
      return p;
    }
  }
  return NULL;
}

// The _NAME_aka_TYPE at the end of a parameter, as _fov_aka_i32 of
// view_fov_aka_i32. The name of an aka is one word, or one word after une_,
// and une is no word in the middle of a name,
// so view_une_fov_aka_i32 is of une_fov
const gchar *aka_tail(const gchar *name) {
  const gchar *mark = aka_mark(name);
  if (mark == NULL) {
    return NULL;
  }
  gsize une = strlen(UNE_PREFIX);
  for (gsize i = (gsize)(mark - name); i-- > 1;) {
    if (name[i] != '_') {
      continue;
    }
    if (i > une && name[i - une] == '_' &&
        strncmp(name + i - une + 1, UNE_PREFIX, une) == 0) {
      return name + i - une;
    }
    return name + i;
  }
  return NULL;
}

gchar *aka_tail_name(const gchar *tail) {
  return g_strndup(tail + 1, (gsize)(aka_mark(tail + 1) - (tail + 1)));
}

CorelaType aka_tail_type(const gchar *tail) {
  CorelaType type = CORELA_TYPE_I32;
  aka_type(aka_mark(tail + 1) + 1, &type);
  return type;
}

gboolean aka_reserved(Interp *in, const gchar *name) {
  return fail(in,
              "'%s': the word 'aka' is reserved for parameters of an aka, as "
              "in view_fov_aka_i32",
              name);
}

// The name of a parameter before its aka, as view of view_fov_aka_i32
int aka_base_len(const CorelaVar *var) {
  return (int)(strlen(var->name) - strlen(var->aka->name) - 1 -
               strlen(AKA_MARK) - strlen(types[var->aka->type].suffix));
}

static gboolean aka_unconverted(Interp *in, const CorelaVar *var) {
  const gchar *suffix = types[var->aka->type].suffix;
  return fail(in,
              "'%s' is %s, an aka_%s, which is converted before its other "
              "uses, as in 'val %.*s to %s as %s'",
              var->name, var->aka->name, suffix, aka_base_len(var), var->name,
              var->name, suffix);
}

CorelaVar *owner_of(CorelaVar *var) {
  return var->target != NULL ? var->target : var;
}

gboolean is_ara_type(const gchar *joule) {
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

// The element type of an ara type: f32 of f32_ara, whose elements are
// always there, or optional_f32 of optional_f32_ara,
// whose elements may be none;
// an ara is of a type that has an optional, or of that optional
gboolean ara_element(const gchar *joule, CorelaType *out) {
  if (!is_ara_type(joule)) {
    return FALSE;
  }
  gsize len = strlen(joule) - strlen(ARA_SUFFIX);
  for (gsize i = 0; i < G_N_ELEMENTS(optionals); i++) {
    const CorelaType both[] = {optionals[i].inner, optionals[i].optional};
    for (gsize k = 0; k < G_N_ELEMENTS(both); k++) {
      const gchar *suffix = types[both[k]].suffix;
      if (strlen(suffix) == len && g_str_has_prefix(joule, suffix)) {
        *out = both[k];
        return TRUE;
      }
    }
  }
  return FALSE;
}

gboolean is_ara(CorelaVar *var) { return owner_of(var)->ara != NULL; }

static gboolean ara_as_value(Interp *in, CorelaVar *var) {
  const gchar *name = var->name;
  return fail(in,
              "'%s' is %s_ara; take an element with INDEX_%s, as in "
              "0_%s, or its length with 'ara_len %s'",
              name, type_name(owner_of(var)->value.type), name, name, name);
}

gboolean looks_like_type(const gchar *s) {
  gsize letters = strspn(s, "abcdefghijklmnopqrstuvwxyz");
  gsize digits = strspn(s + letters, "0123456789");
  return letters > 0 && digits > 0 && s[letters + digits] == '\0';
}

gboolean all_digits(const gchar *s) {
  return s[0] != '\0' && s[strspn(s, "0123456789")] == '\0';
}

static gboolean is_optional(CorelaType type) {
  return types[type].kind == KIND_OPTIONAL;
}

void fit_optional(CorelaType want, CorelaValue *v) {
  CorelaType optional;
  if (is_optional(want) && optional_of(v->type, &optional) &&
      optional == want) {
    v->type = want;
    v->some = TRUE;
  }
}

CorelaType element_type(CorelaVar *ara) { return ara->value.type; }

gboolean is_optional_ara(CorelaVar *ara) {
  return is_optional(element_type(ara));
}

// The value inside an optional, of the type inside it; a none str is ""
CorelaValue some_inner(const CorelaValue *optional) {
  CorelaValue inner = *optional;
  inner.type = inner_of(optional->type);
  inner.some = FALSE;
  if (types[inner.type].kind == KIND_STR && inner.s == NULL) {
    inner.s = "";
  }
  return inner;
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

CorelaVar *ara_ending(Interp *in, const gchar *joule) {
  CorelaVar *best = NULL;
  for (guint i = in->body.stack_base; i < in->stack_len; i++) {
    best = longer_ara_ending(&in->stack[i], joule, best);
  }
  for (guint i = in->body.heap_mark; i < in->heap->len; i++) {
    best = longer_ara_ending(g_ptr_array_index(in->heap, i), joule, best);
  }
  for (guint i = 0; i < in->top_vals->len; i++) {
    const TopVal *top = &g_array_index(in->top_vals, TopVal, i);
    if (top->ara != NULL && is_visible(in, top->scope, top->pub)) {
      best = longer_ara_ending(top->ara, joule, best);
    }
  }
  return best;
}

gint element_of(Interp *in, const gchar *joule, CorelaVar **out, guint *index) {
  if (find_var(in, joule) != NULL) {
    return 0;
  }
  CorelaVar *named = ara_ending(in, joule);
  if (named == NULL) {
    // An element of a set_val ara of the top level that
    // this file doesn't see
    gsize len = strlen(joule);
    for (guint i = 0; i < in->top_vals->len; i++) {
      const TopVal *top = &g_array_index(in->top_vals, TopVal, i);
      gsize name_len = strlen(top->name);
      if (top->ara != NULL && len > name_len + 1 &&
          joule[len - name_len - 1] == '_' &&
          g_str_has_suffix(joule, top->name) &&
          !check_visible(in, top->name, top->scope, top->pub)) {
        return -1;
      }
    }
    return 0;
  }
  CorelaVar *ara = owner_of(named);
  named->read = TRUE;
  g_autofree gchar *prefix =
      g_strndup(joule, strlen(joule) - strlen(named->name) - 1);
  guint64 at;
  gboolean literal = is_index(prefix);
  if (literal) {
    g_autofree gchar *number = ungrouped(prefix);
    if (!g_ascii_string_to_unsigned(number, 10, 0, G_MAXUINT32, &at, NULL)) {
      fail(in, "index %s of '%s' is outside the u32 range", prefix,
           named->name);
      return -1;
    }
  } else if (g_ascii_isdigit(prefix[0])) {
    fail(in,
         "index %s of '%s': an _ in a number goes alone between two digits, "
         "as in 1_000_%s",
         prefix, named->name, named->name);
    return -1;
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
    // The check pass doesn't know the value of a variable index
    at = in->checking ? 0 : index_value.u;
  }
  // The check pass knows the max_len of an ara declared with a literal one,
  // and 0 is its max_len when it doesn't, as no ara has 0
  gboolean known = !in->checking || (literal && ara->max_len > 0);
  if (known && at >= ara->max_len) {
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

// An element the ara doesn't hold yet: none of an optional_TYPE_ara,
// and in the check pass, which fills no ara, a blank one of a TYPE_ara
static CorelaValue element_value(CorelaVar *ara, guint index) {
  if (index < ara->ara->len) {
    return g_array_index(ara->ara, CorelaValue, index);
  }
  return blank_value(element_type(ara));
}

gboolean is_literal(const gchar *joule) {
  return g_ascii_isdigit(joule[0]) || joule[0] == '-' || joule[0] == '"';
}

// Where a number ends, at the _ of its type or of the ara it indexes, as in
// 1_000_i32 and 1_000_flags_ara: an _ inside a number has a digit after it
const gchar *number_end(const gchar *joule) {
  const gchar *p = joule + (joule[0] == '-');
  while (*p != '\0') {
    const gchar *q = p;
    while (*q == '_') {
      q++;
    }
    if (!g_ascii_isdigit(*p) && *p != 'd' && !(q > p && g_ascii_isdigit(*q))) {
      break;
    }
    p = q > p ? q : p + 1;
  }
  return p;
}

// The number without the _ that groups its digits, as 1000000 of 1_000_000,
// or NULL when an _ isn't alone between two digits
gchar *ungrouped(const gchar *number) {
  GString *out = g_string_new(NULL);
  for (const gchar *p = number; *p != '\0'; p++) {
    if (*p != '_') {
      g_string_append_c(out, *p);
      continue;
    }
    if (p == number || !g_ascii_isdigit(p[-1]) || !g_ascii_isdigit(p[1])) {
      g_string_free(out, TRUE);
      return NULL;
    }
  }
  return g_string_free(out, FALSE);
}

// A literal index, as 3 of 3_flags_ara or 1_000 of 1_000_flags_ara
gboolean is_index(const gchar *s) {
  g_autofree gchar *number = ungrouped(s);
  return number != NULL && all_digits(number);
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

// A hex_str is 6 hex digits and a hex8_str 8, in upper case, with no #;
// written is the suffix of the literal, as _hex_str or _optional_hex_str
static gboolean check_hex(Interp *in, const gchar *text, CorelaType type,
                          const gchar *written) {
  const gchar *suffix = types[type].suffix;
  gsize want = type == CORELA_TYPE_HEX ? 6 : 8;
  const gchar *example = type == CORELA_TYPE_HEX ? "FF8800" : "FF8800CC";
  g_autoptr(GString) fixed = g_string_new(NULL);
  for (const gchar *p = text; *p != '\0'; p = g_utf8_next_char(p)) {
    if (*p == '#') {
      continue;
    }
    if (!g_ascii_isxdigit(*p)) {
      return fail(in,
                  "\"%s\"%s has '%.*s', and a %s has only 0 to 9 and A to "
                  "F, as in \"%s\"%s",
                  text, written, (int)(g_utf8_next_char(p) - p), p, suffix,
                  example, written);
    }
    g_string_append_c(fixed, g_ascii_toupper(*p));
  }
  if (fixed->len != want) {
    return fail(in,
                "\"%s\"%s has %" G_GSIZE_FORMAT
                " hex digits, and a %s has "
                "%" G_GSIZE_FORMAT ", as in \"%s\"%s",
                text, written, fixed->len, suffix, want, example, written);
  }
  if (!g_str_equal(fixed->str, text)) {
    return fail(in,
                "\"%s\"%s is written \"%s\"%s, as a %s is upper case, with "
                "no #",
                text, written, fixed->str, written, suffix);
  }
  return TRUE;
}

// A str of mono.ini is one literal, so what a str of a program joins
// with str_add, as str_tab, is not in it
static const gchar INI_STR[] =
    "a str of mono.ini is one literal, with no str_add";

// A str shows all it holds: a tab is str_tab, and no
// other control character, C0, DEL or C1, is in it, as none of them can be seen
static gboolean check_visible_text(Interp *in, const gchar *text,
                                   gboolean ini) {
  for (const gchar *p = text; *p != '\0'; p = g_utf8_next_char(p)) {
    gunichar c = g_utf8_get_char(p);
    if (c == '\t' && ini) {
      return fail(in, "%s, so it holds no tab, which can't be seen", INI_STR);
    }
    if (c == '\t') {
      return fail(in,
                  "a tab in a str is written str_tab, as in '\"a\"_str "
                  "str_add str_tab', so the str shows all it holds");
    }
    if (c < 0x20 || (c >= 0x7F && c <= 0x9F)) {
      return fail(in,
                  "a str holds no control characters, and this one has "
                  "U+%04" G_GINT32_MODIFIER "X, which can't be seen",
                  c);
    }
  }
  return TRUE;
}

static gboolean parse_str(Interp *in, const gchar *joule, gboolean ini,
                          CorelaValue *out) {
  const gchar *close = strchr(joule + 1, '"');
  if (close == NULL) {
    return fail(in, "unterminated string %s", joule);
  }
  static const CorelaType text_types[] = {CORELA_TYPE_STR, CORELA_TYPE_HEX,
                                          CORELA_TYPE_HEX8};
  const gchar *suffix = close + 1;
  gboolean optional = g_str_has_prefix(suffix, OPTIONAL_MARK);
  suffix += optional ? strlen(OPTIONAL_MARK) : (*suffix == '_');
  gsize k = 0;
  while (k < G_N_ELEMENTS(text_types) &&
         !g_str_equal(suffix, types[text_types[k]].suffix)) {
    k++;
  }
  if (strchr(close + 1, '"') != NULL && ini) {
    return fail(in,
                "%s, so it ends at its second double quote, with none in "
                "it",
                INI_STR);
  }
  if (strchr(close + 1, '"') != NULL) {
    return fail(in,
                "a str ends at its second double quote, so one in it is "
                "written str_double_quote, as in '\"say \"_str str_add "
                "str_double_quote'");
  }
  if (k == G_N_ELEMENTS(text_types) || (!optional && close[1] != '_')) {
    return fail(in,
                "a string needs the suffix _str, as in \"text\"_str, or "
                "_hex_str or _hex8_str for a color, as in \"FF8800\"_hex_str; "
                "as an optional, \"text\"_optional_str");
  }
  CorelaType type = text_types[k];
  g_autofree gchar *text = g_strndup(joule + 1, (gsize)(close - joule - 1));
  if (strchr(text, '\\') != NULL && ini) {
    return fail(in, "%s, and has no escapes, so it holds no backslash",
                INI_STR);
  }
  if (strchr(text, '\\') != NULL) {
    return fail(in,
                "a str has no escapes, so a backslash is written "
                "str_backslash, a new line str_new_line and a tab str_tab, "
                "as in '\"C:\"_str str_add str_backslash'");
  }
  if (!g_utf8_validate(text, -1, NULL)) {
    return fail(in, "a string must be valid UTF-8");
  }
  if (!check_visible_text(in, text, ini)) {
    return FALSE;
  }
  if (type != CORELA_TYPE_STR && !check_hex(in, text, type, close + 1)) {
    return FALSE;
  }
  *out = (CorelaValue){.type = type,
                       .s = g_string_chunk_insert_const(in->strings, text)};
  if (optional) {
    CorelaType want;
    optional_of(type, &want);
    fit_optional(want, out);
  }
  return TRUE;
}

// A value of regina.ini or mono.ini: one literal with its type, as 2d5_f32,
// "fast"_str or true_bool; example is what a message shows after KEY =
gboolean parse_ini_value(Interp *in, const gchar *key, const gchar *value,
                         const gchar *example, CorelaValue *out) {
  g_autofree gchar *copy = g_strdup(value);
  g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
  if (!split_joules(in, copy, joule_list)) {
    return FALSE;
  }
  const gchar *joule =
      joule_list->len == 1 ? g_ptr_array_index(joule_list, 0) : "";
  if (g_str_equal(joule, "true_bool") || g_str_equal(joule, "false_bool")) {
    *out = (CorelaValue){.type = CORELA_TYPE_BOOL,
                         .b = g_str_equal(joule, "true_bool")};
    return TRUE;
  }
  // A value of an ini file is there, so it is never an optional
  const gchar *close = joule[0] == '"' ? strchr(joule + 1, '"') : NULL;
  if (joule[0] == '"' &&
      (close == NULL || !g_str_has_prefix(close + 1, OPTIONAL_MARK))) {
    return parse_str(in, joule, TRUE, out);
  }
  if (is_literal(joule) && joule[0] != '"' && strchr(joule, '_') != NULL &&
      !is_optional_joule(joule)) {
    return parse_literal(in, joule, out);
  }
  return fail(in, "%s is one corela value with its type, as in %s = %s", key,
              key, example);
}

gboolean parse_literal(Interp *in, const gchar *joule, CorelaValue *out) {
  const gchar *underscore = strrchr(joule, '_');
  if (underscore == NULL) {
    return fail(in,
                "literal '%s' needs a type suffix, as in %s_i32 (i32, i64, "
                "u32, u64, f32, f64)",
                joule, joule);
  }

  const gchar *suffix = underscore + 1;
  CorelaType type;
  if (all_digits(suffix)) {
    return fail(in,
                "literal '%s' needs a type suffix, as in %s_i32 (i32, i64, "
                "u32, u64, f32, f64)",
                joule, joule);
  }
  if (!number_type(suffix, &type)) {
    return fail(in,
                "literal '%s': unknown type '%s' (i32, i64, u32, u64, f32, "
                "f64)",
                joule, suffix);
  }

  g_autofree gchar *grouped = g_strndup(joule, (gsize)(underscore - joule));
  g_autofree gchar *digits = ungrouped(grouped);
  if (digits == NULL) {
    return fail(in,
                "literal '%s': an _ in a number goes alone between two "
                "digits, as in 1_000_000_i32",
                joule);
  }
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

// What a literal can't hold, or
// would hold unseen, each a str of that one character
static const struct {
  const gchar *name;
  const gchar *text;
} str_constants[] = {
    {"str_new_line", "\n"},
    {"str_tab", "\t"},
    {"str_single_quote", "'"},
    {"str_double_quote", "\""},
    {"str_backslash", "\\"},
    // The empty str, which a join of a number starts with
    {"str_empty", ""},
};

gboolean eval_atom(Interp *in, const gchar *joule, CorelaValue *out) {
  if (g_str_equal(joule, "true_bool") || g_str_equal(joule, "false_bool")) {
    *out = (CorelaValue){.type = CORELA_TYPE_BOOL,
                         .b = g_str_equal(joule, "true_bool")};
    return TRUE;
  }
  for (gsize i = 0; i < G_N_ELEMENTS(str_constants); i++) {
    if (g_str_equal(joule, str_constants[i].name)) {
      *out = (CorelaValue){
          .type = CORELA_TYPE_STR,
          .s = g_string_chunk_insert_const(in->strings, str_constants[i].text)};
      return TRUE;
    }
  }
  if (joule[0] == '"') {
    return parse_str(in, joule, FALSE, out);
  }
  if (g_str_has_prefix(joule, MONO_PREFIX)) {
    return mono_value(in, joule, out);
  }
  if (is_gfx_value(joule)) {
    gchar *one[] = {(gchar *)joule};
    return eval_gfx(in, one, 1, out);
  }
  if (g_str_has_prefix(joule, FONT_PREFIX)) {
    return fail(in,
                "'%s' names a font of regina.ini, which gfx_draw_text takes, "
                "as in '%s'",
                joule, TEXT_EXAMPLE);
  }
  if (g_str_has_prefix(joule, ALIGN_PREFIX)) {
    return fail(in,
                "'%s' says where gfx_draw_text puts its x, which it takes, as "
                "in '%s'",
                joule, TEXT_EXAMPLE);
  }
  if (g_str_has_prefix(joule, KEY_PREFIX)) {
    return fail(in,
                "'%s' names a key of regina.ini, which gfx_key_held, "
                "gfx_key_pressed and gfx_key_released take, as in "
                "'gfx_key_held %s'",
                joule, joule);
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
    var->read = TRUE;
    if (var->aka != NULL) {
      return aka_unconverted(in, var);
    }
    if (is_ara(var)) {
      return ara_as_value(in, var);
    }
    *out = *value_of(var);
    return TRUE;
  }
  TopVal *top = find_top_val(in, joule);
  if (top != NULL) {
    if (!check_visible(in, top->name, top->scope, top->pub)) {
      return FALSE;
    }
    top->read = TRUE;
    if (top->ara != NULL) {
      return ara_as_value(in, top->ara);
    }
    *out = top->value;
    return TRUE;
  }

  gpointer line;
  if (g_hash_table_lookup_extended(in->body.out_of_scope_at, joule, NULL,
                                   &line)) {
    return fail(in,
                "'%s' went out of scope at the 'do' on line %" G_GSIZE_FORMAT,
                joule, local_line(in, GPOINTER_TO_SIZE(line)));
  }
  const Aka *aka = find_aka(in, joule);
  if (aka != NULL) {
    return fail(in,
                "'%s' is an aka_%s, which is only the type of a parameter, "
                "as in value_%s_aka_%s",
                joule, types[aka->type].suffix, joule, types[aka->type].suffix);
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

gboolean check_arity(Interp *in, const MathEntry *m, gboolean then,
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
    case ARITY_RANGE:
      if (total == 3) {
        return TRUE;
      }
      return then ? fail(in,
                         "'then %s' needs exactly two values, the low and the "
                         "high; the value so far is the one it works on",
                         m->name)
                  : fail(in,
                         "%s needs exactly three values, the value, the low "
                         "and the high",
                         m->name);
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

// The text of a str, a number or a bool as str_add and 'as str' join it
static const gchar *joined_text(gchar **number, const CorelaValue *v) {
  if (is_number(v->type)) {
    *number = number_text(v);
    return *number;
  }
  if (v->type == CORELA_TYPE_BOOL) {
    return v->b ? "true" : "false";
  }
  return v->s;
}

static void str_step(Interp *in, const MathEntry *m, CorelaValue *acc,
                     const CorelaValue *r) {
  g_autofree gchar *made = NULL;
  g_autofree gchar *number = NULL;
  if (m->op == MATH_STR_ADD) {
    made = g_strconcat(acc->s, joined_text(&number, r), NULL);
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
  // The check pass knows the types, which a math_OP or str_OP keeps, but not
  // the values, so it doesn't compute them
  if (in->checking) {
    return TRUE;
  }
  if (is_str_op(m)) {
    str_step(in, m, acc, r);
    return TRUE;
  }
  return is_real(acc->type) ? real_step(in, m, acc, r, joule)
                            : int_step(in, m, acc, r, joule);
}

// math_clamp keeps acc from low to high,
// and math_wrap wraps it round into low up to high,
// as wrapf and wrapi do, so high is low again;
// bounds are the joules of low and high.
// The check pass knows literal bounds, so it checks their order
static gboolean range_step(Interp *in, const MathEntry *m, CorelaValue *acc,
                           const CorelaValue *low, const CorelaValue *high,
                           gchar **bounds) {
  gboolean known = is_literal(bounds[0]) && is_literal(bounds[1]);
  if (in->checking && !known) {
    return TRUE;
  }
  gboolean clamp = m->op == MATH_CLAMP;
  gint order = compare_numbers(low, high);
  if (clamp ? order > 0 : order >= 0) {
    g_autofree gchar *a = value_to_string(low);
    g_autofree gchar *b = value_to_string(high);
    return fail(in, "%s needs a low %s its high, but '%s' is %s and '%s' is %s",
                m->name, clamp ? "of at most" : "below", bounds[0], a,
                bounds[1], b);
  }
  if (in->checking) {
    return TRUE;
  }
  if (is_real(acc->type)) {
    gdouble v = acc->f, lo = low->f, hi = high->f, out;
    if (clamp) {
      out = fmin(fmax(v, lo), hi);
    } else {
      gdouble range = hi - lo;
      out = fmod(v - lo, range);
      out = out < 0 ? out + range + lo : out + lo;
      // A sum that rounds up to high is low, as high is
      out = out >= hi ? lo : out;
    }
    return real_set(acc->type, out, acc) ||
           out_of_range(in, m, acc->type, NULL);
  }
  Wide v = int_get(acc), lo = int_get(low), hi = int_get(high), out;
  if (clamp) {
    out = v < lo ? lo : v > hi ? hi : v;
  } else {
    Wide range = hi - lo;
    out = ((v - lo) % range + range) % range + lo;
  }
  return int_set(acc->type, out, acc) || out_of_range(in, m, acc->type, NULL);
}

gboolean math_apply(Interp *in, const MathEntry *m, const gchar *first,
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
  CorelaValue bounds[2];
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
    if (m->arity == ARITY_RANGE) {
      bounds[i] = r;
    } else if (!math_step(in, m, acc, &r, joules[i])) {
      return FALSE;
    }
  }
  if (m->arity == ARITY_RANGE) {
    return range_step(in, m, acc, &bounds[0], &bounds[1], joules);
  }
  return TRUE;
}

gboolean shift_or_tail(Interp *in, gchar **joules, gsize n, CorelaValue *acc) {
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

// 'as str' writes a number as str_add joins it and a bool as true or false,
// and keeps the text of a str, hex_str or hex8_str
static gboolean as_str(Interp *in, CorelaValue *acc) {
  gboolean is_bool = acc->type == CORELA_TYPE_BOOL;
  if (!is_bool && !is_number(acc->type) && types[acc->type].kind != KIND_STR) {
    return fail(in,
                "'as str' takes a number, a bool or a str, but the value is "
                "%s",
                type_name(acc->type));
  }
  if (in->checking) {
    *acc = blank_value(CORELA_TYPE_STR);
    return TRUE;
  }
  g_autofree gchar *number = NULL;
  const gchar *text = joined_text(&number, acc);
  *acc = (CorelaValue){.type = CORELA_TYPE_STR,
                       .s = g_string_chunk_insert_const(in->strings, text)};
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
  if (g_str_equal(type_joule, "str")) {
    return as_str(in, acc);
  }
  CorelaType to;
  if (!number_type(type_joule, &to)) {
    return fail(in,
                "'as %s': '%s' is not a type 'as' takes, which are i32, i64, "
                "u32, u64, f32, f64 and str",
                type_joule, type_joule);
  }
  if (!is_number(acc->type)) {
    return fail(in, "'as %s' converts numbers, but the value is %s", type_joule,
                type_name(acc->type));
  }
  if (in->checking) {
    *acc = blank_value(to);
    return TRUE;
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

gboolean as_tail(Interp *in, gchar **joules, gsize n, CorelaValue *acc) {
  for (gsize i = 0; i < n; i += 2) {
    if (!g_str_equal(joules[i], "as")) {
      return fail(in, "expected 'as TYPE', got '%s'", joules[i]);
    }
    if (i + 1 == n) {
      return fail(in, "'as' needs a type: i32, i64, u32, u64, f32, f64 or str");
    }
    if (!as_step(in, joules[i + 1], acc)) {
      return FALSE;
    }
  }
  return TRUE;
}

gboolean no_as_in_math(Interp *in, const MathEntry *m, gchar **joules,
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

CorelaVar *find_ara(Interp *in, const gchar *name) {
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
  var->read = TRUE;
  return owner_of(var);
}

static gboolean eval_ara(Interp *in, gchar **joules, gsize n,
                         CorelaValue *out) {
  if (is_ara_type(joules[0])) {
    return fail(in, "a %s is declared on a line of its own, as in '%s'",
                joules[0], ARA_EXAMPLE);
  }
  if (n != 2) {
    return fail(in, "expected 'ara_len NAME', as in 'ara_len flags_ara'");
  }
  CorelaVar *ara = find_ara(in, joules[1]);
  if (ara == NULL) {
    return FALSE;
  }
  *out = (CorelaValue){.type = CORELA_TYPE_U32, .u = ara->max_len};
  return TRUE;
}

static const gchar JOIN_EXAMPLE[] = "\"Hi, \"_str str_add name str_add 15_i32";

// A value and its 'as TYPE', as in 'count as f64 as str'
// The value inside the optional acc when it is there,
// and the value of fallback, of the type inside it, when it is none
gboolean some_or_step(Interp *in, const gchar *fallback, CorelaValue *acc) {
  if (!is_optional(acc->type)) {
    return fail(in,
                "some_or takes an optional, but the value is %s, which is "
                "always there; it needs no some_or",
                type_name(acc->type));
  }
  CorelaType inner = inner_of(acc->type);
  CorelaValue other;
  if (!eval_atom(in, fallback, &other)) {
    return FALSE;
  }
  if (other.type != inner) {
    return fail(in,
                "some_or gives %s, the type inside %s, when it is none, but "
                "'%s' is %s",
                type_name(inner), type_name(acc->type), fallback,
                type_name(other.type));
  }
  if (in->checking || !acc->some) {
    *acc = in->checking ? blank_value(inner) : other;
    return TRUE;
  }
  *acc = some_inner(acc);
  return TRUE;
}

static gboolean eval_cast(Interp *in, gchar **joules, gsize n,
                          CorelaValue *out) {
  CorelaVar *var = find_var(in, joules[0]);
  if (var != NULL && var->aka != NULL && n >= 3 &&
      g_str_equal(joules[2], types[var->aka->type].suffix)) {
    var->read = TRUE;
    *out = *value_of(var);
    return as_tail(in, joules + 3, n - 3, out);
  }
  return eval_atom(in, joules[0], out) && as_tail(in, joules + 1, n - 1, out);
}

// The value of a join at i, as in 'slot' or 'flag as str': a value and its
// 'as TYPE', up to the next str_add, which end then is at
static gboolean join_part(Interp *in, gchar **joules, gsize n, gsize i,
                          const gchar *example, gsize *end, CorelaValue *out) {
  if (i == n || g_str_equal(joules[i], "str_add")) {
    return fail(in,
                "str_add joins the values on each side of it, so it comes "
                "between two of them, as in '%s'",
                example);
  }
  gsize e = i + 1;
  for (; e < n && !g_str_equal(joules[e], "str_add"); e++) {
    if ((e - i) % 2 == 1 && !g_str_equal(joules[e], "as")) {
      return fail(in, "'%s' and '%s' need a str_add between them, as in '%s'",
                  joules[e - 1], joules[e], example);
    }
  }
  *end = e;
  return e - i == 1 ? eval_atom(in, joules[i], out)
                    : eval_cast(in, joules + i, e - i, out);
}

// Joins to the str in acc each value after a str_add,
// numbers and bools join as text, a bool as true or false
gboolean join_rest(Interp *in, gchar **joules, gsize n, const gchar *what,
                   const gchar *example, CorelaValue *acc) {
  const MathEntry *m = find_math("str_add");
  for (gsize i = 0; i < n;) {
    CorelaValue r;
    gsize end;
    if (!join_part(in, joules, n, i + 1, example, &end, &r)) {
      return FALSE;
    }
    if (!is_number(r.type) && r.type != CORELA_TYPE_BOOL &&
        types[r.type].kind != KIND_STR) {
      return fail(in,
                  "%s joins strs, numbers and bools to a str, as in '%s', "
                  "but '%s' is %s",
                  what, example, joules[i + 1], type_name(r.type));
    }
    if (!math_step(in, m, acc, &r, joules[i + 1])) {
      return FALSE;
    }
    i = end;
  }
  return TRUE;
}

// Values as str_add, print and expected_output join them: a str first, then
// str_add and a str or a number, as many times as it takes
gboolean join_text(Interp *in, gchar **joules, gsize n, const gchar *what,
                   const gchar *example, CorelaValue *out) {
  if (n == 0) {
    return fail(
        in,
        "%s needs a str, then str_add and strs, numbers or bools, as in "
        "'%s'",
        what, example);
  }
  gsize end;
  if (!join_part(in, joules, n, 0, example, &end, out)) {
    return FALSE;
  }
  if (out->type != CORELA_TYPE_STR) {
    return fail(in,
                "%s starts with a str, then joins strs, numbers and bools to "
                "it, as in '%s', but '%s' is %s; to start with it, start "
                "with str_empty, as in 'str_empty str_add %s'",
                what, example, joules[0], type_name(out->type), joules[0]);
  }
  return join_rest(in, joules + end, n - end, what, example, out);
}

gboolean eval_expr(Interp *in, gchar **joules, gsize n, CorelaValue *out) {
  if (n == 0) {
    return fail(in, "missing value");
  }
  if (is_ara_type(joules[0]) || g_str_equal(joules[0], "ara_len")) {
    return eval_ara(in, joules, n, out);
  }
  if (is_gfx_value(joules[0])) {
    return eval_gfx(in, joules, n, out);
  }
  if (g_str_has_suffix(joules[0], "_fn")) {
    return eval_call(in, joules, n, out);
  }
  for (gsize i = 0; i < n; i++) {
    if (g_str_equal(joules[i], "str_add")) {
      return join_text(in, joules, n, "str_add", JOIN_EXAMPLE, out);
    }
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
    return eval_cast(in, joules, n, out);
  }

  if (g_str_equal(joules[1], "some_else")) {
    return fail(in,
                "some_else names the value inside an optional, so it goes on "
                "a val or var line, as in '%s', or on a then line after one",
                SOME_ELSE_EXAMPLE);
  }

  if (g_str_equal(joules[1], "some_or")) {
    if (n != 3) {
      return fail(in, "expected 'OPTIONAL some_or VALUE', as in '%s'",
                  SOME_OR_EXAMPLE);
    }
    return eval_atom(in, joules[0], out) && some_or_step(in, joules[2], out);
  }

  if (g_str_equal(joules[1], "shift_or")) {
    return eval_typed_atom(in, joules[0], CORELA_TYPE_SHIFT, "shift_or", out) &&
           shift_or_tail(in, joules + 1, n - 1, out);
  }

  return fail(in,
              "expected a value, a variable, 'VALUE as TYPE', 'OPTIONAL "
              "some_or VALUE', 'math_OP VALUE ...', 'str_OP VALUE ...' or "
              "'SHIFT shift_or SHIFT ...', got '%s ...'",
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

gint compare_numbers(const CorelaValue *a, const CorelaValue *b) {
  if (is_real(a->type)) {
    return (a->f > b->f) - (a->f < b->f);
  }
  Wide x = int_get(a), y = int_get(b);
  return (x > y) - (x < y);
}

gboolean eval_some(Interp *in, gchar **joules, gsize n, CorelaValue *inner,
                   gboolean *out) {
  if (n == 0) {
    return fail(in, "'some' needs a value, as in 'some 0_flags_ara'");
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
    *inner = some_inner(&value);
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

gboolean eval_cond(Interp *in, gchar **joules, gsize n, gboolean *out) {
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
