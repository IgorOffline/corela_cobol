#include "corela_lang.h"

#include <string.h>

enum {
  CORELA_STACK_SLOTS = 256,
  CORELA_NAME_MAX = 64,
  CORELA_SHIFT_BITS = 32,
};

typedef enum {
  CORELA_TYPE_I32,
  CORELA_TYPE_SHIFT,
} CorelaType;

typedef struct {
  CorelaType type;
  union {
    gint32 i32;
    guint32 shift;
  };
} CorelaValue;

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
    "main",   "gfx_main",     "di",           "do",        "val",   "set_val",
    "var",    "to",           "assert",       "expect",    "unset", "math_add",
    "then",   "pass",         "shift_or",     "shift_has", "if",    "and",
    "return", "exit_success", "exit_failure",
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

static const gchar *type_name(CorelaType type) {
  switch (type) {
    case CORELA_TYPE_I32:
      return "an i32";
    case CORELA_TYPE_SHIFT:
      return "a shift";
  }
  g_assert_not_reached();
}

static gchar *value_to_string(const CorelaValue *v) {
  switch (v->type) {
    case CORELA_TYPE_I32:
      return g_strdup_printf("%" G_GINT32_FORMAT "_i32", v->i32);
    case CORELA_TYPE_SHIFT: {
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
  switch (a->type) {
    case CORELA_TYPE_I32:
      return a->i32 == b->i32;
    case CORELA_TYPE_SHIFT:
      return a->shift == b->shift;
  }
  g_assert_not_reached();
}

static gboolean is_keyword(const gchar *s) {
  for (gsize i = 0; i < G_N_ELEMENTS(keywords); i++) {
    if (g_str_equal(s, keywords[i])) {
      return TRUE;
    }
  }
  return FALSE;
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

static gboolean parse_literal(Interp *in, const gchar *acid, CorelaValue *out) {
  const gchar *underscore = strrchr(acid, '_');
  if (underscore == NULL) {
    return fail(in, "literal '%s' needs a type suffix, e.g. %s_i32", acid,
                acid);
  }

  const gchar *type = underscore + 1;
  if (!g_str_equal(type, "i32")) {
    return fail(in, "literal '%s': unsupported type '%s' (supported: i32)",
                acid, type);
  }

  g_autofree gchar *digits = g_strndup(acid, (gsize)(underscore - acid));
  gint64 n;
  g_autoptr(GError) error = NULL;
  if (!g_ascii_string_to_signed(digits, 10, G_MININT32, G_MAXINT32, &n,
                                &error)) {
    return fail(in, "literal '%s': %s", acid, error->message);
  }

  *out = (CorelaValue){.type = CORELA_TYPE_I32, .i32 = (gint32)n};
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
  if (g_ascii_isdigit(acid[0]) || acid[0] == '-') {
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

static gboolean add_atoms(Interp *in, gchar **acids, gsize n, gint64 *sum) {
  for (gsize i = 0; i < n; i++) {
    CorelaValue v;
    if (!eval_typed_atom(in, acids[i], CORELA_TYPE_I32, "math_add", &v)) {
      return FALSE;
    }
    *sum += v.i32;
    if (*sum < G_MININT32 || *sum > G_MAXINT32) {
      return fail(in, "math_add overflows i32");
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

static gboolean eval_expr(Interp *in, gchar **acids, gsize n,
                          CorelaValue *out) {
  if (n == 0) {
    return fail(in, "missing value");
  }
  if (n == 1) {
    return eval_atom(in, acids[0], out);
  }

  if (g_str_equal(acids[0], "math_add")) {
    if (n < 3) {
      return fail(in, "math_add needs at least two values");
    }
    gint64 sum = 0;
    if (!add_atoms(in, acids + 1, n - 1, &sum)) {
      return FALSE;
    }
    *out = (CorelaValue){.type = CORELA_TYPE_I32, .i32 = (gint32)sum};
    return TRUE;
  }

  if (g_str_equal(acids[1], "shift_or")) {
    return eval_typed_atom(in, acids[0], CORELA_TYPE_SHIFT, "shift_or", out) &&
           shift_or_tail(in, acids + 1, n - 1, out);
  }

  return fail(in,
              "expected a value, a variable, 'math_add ...' or "
              "'SHIFT shift_or SHIFT ...', got '%s ...'",
              acids[0]);
}

static gboolean eval_cond(Interp *in, gchar **acids, gsize n, gboolean *out) {
  gsize k = 0;
  while (k < n && !g_str_equal(acids[k], "shift_has")) {
    k++;
  }
  if (k == 0 || k >= n - 1) {
    return fail(in, "expected a condition 'SHIFT shift_has SHIFT'");
  }

  CorelaValue whole, part;
  if (!eval_expr(in, acids, k, &whole) ||
      !eval_expr(in, acids + k + 1, n - k - 1, &part)) {
    return FALSE;
  }
  if (whole.type != CORELA_TYPE_SHIFT || part.type != CORELA_TYPE_SHIFT) {
    return fail(in, "shift_has needs a shift on both sides, got %s and %s",
                type_name(whole.type), type_name(part.type));
  }
  *out = (whole.shift & part.shift) == part.shift;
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

static CorelaVar *chain_var(Interp *in, const gchar *what, CorelaType type,
                            gchar **acids, gsize n) {
  CorelaVar *var = in->chain;
  if (var == NULL) {
    fail(in,
         "'%s' must follow a val, var or set_val line (or another "
         "continuation line)",
         what);
    return NULL;
  }
  if (var->value.type != type) {
    fail(in, "'%s' needs %s, but '%s' (line %" G_GSIZE_FORMAT ") is %s", what,
         type_name(type), var->name, var->line, type_name(var->value.type));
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
  CorelaVar *var = chain_var(in, "then", CORELA_TYPE_I32, acids, n);
  if (var == NULL) {
    return FALSE;
  }
  if (n < 3 || !g_str_equal(acids[1], "math_add")) {
    return fail(in, "expected 'then math_add VALUE ...'");
  }

  gint64 sum = var->value.i32;
  if (!add_atoms(in, acids + 2, n - 2, &sum)) {
    return FALSE;
  }
  var->value.i32 = (gint32)sum;
  trace_chain(in, "then", var);
  return TRUE;
}

static gboolean exec_shift_or(Interp *in, gchar **acids, gsize n) {
  CorelaVar *var = chain_var(in, "shift_or", CORELA_TYPE_SHIFT, acids, n);
  if (var == NULL) {
    return FALSE;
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
