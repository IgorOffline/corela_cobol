#include "corela_lang.h"

#include <string.h>

enum {
  CORELA_STACK_SLOTS = 256,
  CORELA_NAME_MAX = 64,
};

typedef enum {
  CORELA_TYPE_I32,
} CorelaType;

typedef struct {
  CorelaType type;
  gint32 i32;
} CorelaValue;

typedef struct {
  gchar name[CORELA_NAME_MAX];
  gsize line;
  CorelaValue value;
} CorelaVar;

typedef struct {
  const gchar *path;
  gsize line;
  gboolean trace;

  CorelaVar *stack;
  guint stack_len;

  GPtrArray *heap;
  GHashTable *unset_at;
} Interp;

static const gchar *const keywords[] = {
    "main", "gfx_main", "di",     "do",    "val",      "set_val",
    "to",   "assert",   "expect", "unset", "math_add",
};

typedef enum {
  BLOCK_BEFORE,
  BLOCK_EXPECT_DI,
  BLOCK_BODY,
  BLOCK_DONE,
} BlockState;

static gboolean is_block_word(const gchar *s) {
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

static gchar *value_to_string(const CorelaValue *v) {
  switch (v->type) {
    case CORELA_TYPE_I32:
      return g_strdup_printf("%" G_GINT32_FORMAT "_i32", v->i32);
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

static gboolean parse_literal(Interp *in, const gchar *tok, CorelaValue *out) {
  const gchar *underscore = strrchr(tok, '_');
  if (underscore == NULL) {
    return fail(in, "literal '%s' needs a type suffix, e.g. %s_i32", tok, tok);
  }

  const gchar *type = underscore + 1;
  if (!g_str_equal(type, "i32")) {
    return fail(in, "literal '%s': unsupported type '%s' (supported: i32)", tok,
                type);
  }

  g_autofree gchar *digits = g_strndup(tok, (gsize)(underscore - tok));
  gint64 n;
  g_autoptr(GError) error = NULL;
  if (!g_ascii_string_to_signed(digits, 10, G_MININT32, G_MAXINT32, &n,
                                &error)) {
    return fail(in, "literal '%s': %s", tok, error->message);
  }

  *out = (CorelaValue){.type = CORELA_TYPE_I32, .i32 = (gint32)n};
  return TRUE;
}

static gboolean eval_atom(Interp *in, const gchar *tok, CorelaValue *out) {
  if (g_ascii_isdigit(tok[0]) || tok[0] == '-') {
    return parse_literal(in, tok, out);
  }

  CorelaVar *var = find_stack(in, tok);
  if (var == NULL) {
    var = find_heap(in, tok, NULL);
  }
  if (var != NULL) {
    *out = var->value;
    return TRUE;
  }

  gpointer unset_line;
  if (g_hash_table_lookup_extended(in->unset_at, tok, NULL, &unset_line)) {
    return fail(in,
                "'%s' was unset at line %" G_GSIZE_FORMAT
                " and can't be used any more",
                tok, GPOINTER_TO_SIZE(unset_line));
  }
  return fail(in, "'%s' is not declared", tok);
}

static gboolean eval_expr(Interp *in, gchar **toks, gsize n, CorelaValue *out) {
  if (n == 0) {
    return fail(in, "missing value");
  }
  if (n == 1) {
    return eval_atom(in, toks[0], out);
  }

  if (!g_str_equal(toks[0], "math_add")) {
    return fail(in,
                "expected a value, a variable or 'math_add ...', got '%s ...'",
                toks[0]);
  }
  if (n < 3) {
    return fail(in, "math_add needs at least two values");
  }

  gint64 sum = 0;
  for (gsize i = 1; i < n; i++) {
    CorelaValue v;
    if (!eval_atom(in, toks[i], &v)) {
      return FALSE;
    }
    sum += v.i32;
    if (sum < G_MININT32 || sum > G_MAXINT32) {
      return fail(in, "math_add overflows i32");
    }
  }
  *out = (CorelaValue){.type = CORELA_TYPE_I32, .i32 = (gint32)sum};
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

static gboolean exec_declare(Interp *in, gchar **toks, gsize n,
                             gboolean on_heap) {
  if (n < 4 || !g_str_equal(toks[2], "to")) {
    return fail(in, "expected '%s NAME to VALUE'", toks[0]);
  }
  if (!check_new_name(in, toks[1])) {
    return FALSE;
  }

  CorelaValue value;
  if (!eval_expr(in, toks + 3, n - 3, &value)) {
    return FALSE;
  }

  CorelaVar *var;
  if (on_heap) {
    var = g_new0(CorelaVar, 1);
    g_ptr_array_add(in->heap, var);
  } else {
    if (in->stack_len == CORELA_STACK_SLOTS) {
      return fail(in, "stack overflow: more than %d val variables",
                  CORELA_STACK_SLOTS);
    }
    var = &in->stack[in->stack_len++];
  }
  g_strlcpy(var->name, toks[1], sizeof var->name);
  var->line = in->line;
  var->value = value;

  if (in->trace) {
    g_autofree gchar *s = value_to_string(&value);
    g_printerr("trace: %s %s = %s -> %s @ %p\n", toks[0], var->name, s,
               on_heap ? "heap" : "stack", (void *)var);
  }
  return TRUE;
}

static gboolean exec_assert(Interp *in, gchar **toks, gsize n,
                            CorelaResult *result) {
  gsize k = 1;
  while (k < n && !g_str_equal(toks[k], "expect")) {
    k++;
  }
  if (k == n || k == 1 || k == n - 1) {
    return fail(in, "expected 'assert VALUE expect VALUE'");
  }

  CorelaValue actual, expected;
  if (!eval_expr(in, toks + 1, k - 1, &actual) ||
      !eval_expr(in, toks + k + 1, n - k - 1, &expected)) {
    return FALSE;
  }

  result->asserts_total++;
  if (actual.type == expected.type && actual.i32 == expected.i32) {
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

static gboolean exec_unset(Interp *in, gchar **toks, gsize n) {
  if (n != 2) {
    return fail(in, "expected 'unset NAME'");
  }
  const gchar *name = toks[1];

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
                "'%s' is a val (on the stack, line %" G_GSIZE_FORMAT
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

gboolean corela_run(const gchar *path, const gchar *source,
                    CorelaResult *result) {
  CorelaVar stack[CORELA_STACK_SLOTS];
  g_autoptr(GPtrArray) heap = g_ptr_array_new_with_free_func(g_free);
  g_autoptr(GHashTable) unset_at =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

  Interp in = {
      .path = path,
      .trace = g_getenv("CORELA_TRACE") != NULL,
      .stack = stack,
      .heap = heap,
      .unset_at = unset_at,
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
    g_autoptr(GPtrArray) words = g_ptr_array_new();
    for (gsize j = 0; raw[j] != NULL; j++) {
      if (*raw[j] != '\0') {
        g_ptr_array_add(words, raw[j]);
      }
    }
    gchar **toks = (gchar **)words->pdata;
    gsize n = words->len;

    if (is_block_word(toks[0]) && n != 1) {
      return fail(&in, "'%s' must be on a line of its own", toks[0]);
    }

    switch (state) {
      case BLOCK_BEFORE:
        if (!g_str_equal(toks[0], "main") &&
            !g_str_equal(toks[0], "gfx_main")) {
          return fail(&in, "expected 'main' or 'gfx_main' before '%s'",
                      toks[0]);
        }
        result->gfx_main = g_str_equal(toks[0], "gfx_main");
        block_name = result->gfx_main ? "gfx_main" : "main";
        block_line = in.line;
        state = BLOCK_EXPECT_DI;
        continue;

      case BLOCK_EXPECT_DI:
        if (!g_str_equal(toks[0], "di")) {
          return fail(&in,
                      "expected 'di' after '%s' (line %" G_GSIZE_FORMAT
                      "), got '%s'",
                      block_name, block_line, toks[0]);
        }
        state = BLOCK_BODY;
        continue;

      case BLOCK_DONE:
        return fail(
            &in,
            "only one 'main' or 'gfx_main' block is allowed; "
            "'%s' comes after the block that ended at line %" G_GSIZE_FORMAT,
            toks[0], block_end);

      case BLOCK_BODY:
        break;
    }

    if (g_str_equal(toks[0], "do")) {
      if (heap->len > 0) {
        for (guint h = 0; h < heap->len; h++) {
          CorelaVar *var = g_ptr_array_index(heap, h);
          in.line = var->line;
          fail(&in,
               "set_val '%s' is never unset (block '%s' ends at line "
               "%" G_GSIZE_FORMAT ")",
               var->name, block_name, i + 1);
        }
        return FALSE;
      }
      block_end = in.line;
      state = BLOCK_DONE;
      continue;
    }
    if (is_block_word(toks[0])) {
      return fail(&in,
                  "'%s' can't appear inside the '%s' block (blocks don't nest)",
                  toks[0], block_name);
    }

    gboolean ok;
    if (g_str_equal(toks[0], "val")) {
      ok = exec_declare(&in, toks, n, FALSE);
    } else if (g_str_equal(toks[0], "set_val")) {
      ok = exec_declare(&in, toks, n, TRUE);
    } else if (g_str_equal(toks[0], "assert")) {
      ok = exec_assert(&in, toks, n, result);
    } else if (g_str_equal(toks[0], "unset")) {
      ok = exec_unset(&in, toks, n);
    } else {
      ok = fail(&in, "unknown statement '%s'", toks[0]);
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
      in.line = block_line;
      return fail(&in, "'%s' block has no closing 'do'", block_name);
    case BLOCK_DONE:
      break;
  }
  return TRUE;
}
