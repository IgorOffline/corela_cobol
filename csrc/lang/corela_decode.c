#include "corela_interp.h"

// Each line is decoded once (constant pool one-time entry):
// the first time a line runs, it is split into its joules and
// its first joule says what kind of line it is; the first time the running
// program works out a joule, it keeps what it found.
// The next time, a
// literal is its value, a variable is its slot, an element is its ara and
// index, a fn is its definition, and an expr or a comparison is its shape.
// The text of a line never changes, so nothing it decides changes either;
// a slot is checked against the name each time it is used, as a call from
// elsewhere puts the body at another base. The check pass decodes nothing,
// so every message it gives stays as it was

static const struct {
  const gchar *word;
  LineKind kind;
} line_words[] = {
    {"di", LINE_DI},
    {"do", LINE_DO},
    {"main", LINE_BLOCK},
    {"gfx_main", LINE_BLOCK},
    {"and", LINE_AND},
    {"or", LINE_OR},
    {"if", LINE_IF},
    {"while", LINE_WHILE},
    {"else", LINE_ELSE},
    {"for", LINE_FOR},
    {"gfx_camera_3d", LINE_CAMERA},
    {"break", LINE_BREAK},
    {"continue", LINE_CONTINUE},
    {"then", LINE_THEN},
    {"shift_or", LINE_SHIFT_OR},
    {"str_add", LINE_STR_ADD},
    {"def", LINE_DEF},
    {"pub", LINE_PUB},
    {"mod", LINE_READER},
    {"io_raw_import", LINE_READER},
    {"val", LINE_DECLARE},
    {"var", LINE_DECLARE},
    {"assert", LINE_ASSERT},
    {"return", LINE_RETURN},
    {"call", LINE_CALL},
    {"pass", LINE_PASS},
    {"sleep_ms", LINE_SLEEP},
    {"memory_str_free", LINE_FREE},
    {"print", LINE_PRINT},
};

static LineKind line_kind(gchar **joules, guint n) {
  const gchar *head = joules[0];
  for (gsize i = 0; i < G_N_ELEMENTS(line_words); i++) {
    if (g_str_equal(head, line_words[i].word)) {
      return line_words[i].kind;
    }
  }
  if (n < 3 || !g_str_equal(joules[1], "to") ||
      g_str_has_prefix(head, "gfx_") || g_str_has_suffix(head, "_fn")) {
    return LINE_OTHER;
  }
  return g_str_has_suffix(head, ARA_SUFFIX) ? LINE_ELEMENT_TO : LINE_TO;
}

static void line_joules_free(gpointer p) {
  LineJoules *line = p;
  if (line == NULL) {
    return;
  }
  for (guint k = 0; k < line->joules->len; k++) {
    g_free(line->decoded[k].call);
  }
  g_ptr_array_unref(line->joules);
  g_free(line->decoded);
  g_free(line->slot);
  g_free(line->text);
  g_free(line);
}

GPtrArray *line_joules_new(void) {
  return g_ptr_array_new_with_free_func(line_joules_free);
}

// A line split into its joules, the first time it runs
LineJoules *line_joules(Interp *in, gsize index) {
  if (index >= in->line_joules->len) {
    g_ptr_array_set_size(in->line_joules, (gint)index + 1);
  }
  LineJoules *line = g_ptr_array_index(in->line_joules, index);
  if (line != NULL) {
    return line;
  }
  line = g_new0(LineJoules, 1);
  line->text = g_strdup(in->lines[index]);
  line->len = strlen(line->text);
  line->joules = g_ptr_array_new();
  if (!split_joules(in, line->text, line->joules)) {
    line_joules_free(line);
    return NULL;
  }
  guint n = line->joules->len;
  line->kind = n > 0 ? line_kind((gchar **)line->joules->pdata, n) : LINE_OTHER;
  line->decoded = g_new0(Joule, MAX(n, 1));
  // A slot is a byte, so the joules after the 255th are worked out each time
  line->slot = g_new0(guint8, line->len + 1);
  for (guint k = 0; k < n && k < G_MAXUINT8; k++) {
    const gchar *joule = g_ptr_array_index(line->joules, k);
    guintptr at = (guintptr)joule - (guintptr)line->text;
    if (at < line->len) {
      line->slot[at] = (guint8)(k + 1);
    }
  }
  g_ptr_array_index(in->line_joules, index) = line;
  return line;
}

// What the running program found the joule of the line running now to be,
// or NULL for the check pass and a text of no line, such as a part of one
Joule *decoded(Interp *in, const gchar *joule) {
  const LineJoules *line = in->body->now;
  if (in->checking || line == NULL) {
    return NULL;
  }
  guintptr at = (guintptr)joule - (guintptr)line->text;
  if (at >= line->len || line->slot[at] == 0) {
    return NULL;
  }
  return &line->decoded[line->slot[at] - 1];
}

// The same, for the joules of the line running now from joules[0] on
Joule *decoded_at(Interp *in, gchar **joules) {
  const LineJoules *line = in->body->now;
  if (in->checking || line == NULL) {
    return NULL;
  }
  guintptr at = (guintptr)joules - (guintptr)line->joules->pdata;
  if (at >= line->joules->len * sizeof(gpointer)) {
    return NULL;
  }
  return &line->decoded[at / sizeof(gpointer)];
}

// name is len bytes long, the index of an element,
// or the whole of a joule when len is 0
static gboolean named(const gchar *have, const gchar *name, gsize len) {
  if (len == 0) {
    return g_str_equal(have, name);
  }
  return strncmp(have, name, len) == 0 && have[len] == '\0';
}

// The variable at place, if it is the one named so
CorelaVar *place_var(Interp *in, Place place, const gchar *name, gsize len) {
  CorelaVar *var = NULL;
  switch (place.kind) {
    case PLACE_NONE:
      return NULL;
    case PLACE_STACK: {
      guint at = in->body->stack_base + place.at;
      var = at < in->stack_len ? &in->stack[at] : NULL;
      break;
    }
    case PLACE_HEAP: {
      guint at = in->body->heap_mark + place.at;
      var = at < in->heap->len ? g_ptr_array_index(in->heap, at) : NULL;
      break;
    }
    case PLACE_TOP: {
      const TopVal *top = place.at < in->top_vals->len
                              ? &g_array_index(in->top_vals, TopVal, place.at)
                              : NULL;
      var = top != NULL ? top->ara : NULL;
      break;
    }
  }
  return var != NULL && named(var->name, name, len) ? var : NULL;
}

// Where var is, as the body running now sees it
Place place_of(Interp *in, CorelaVar *var) {
  CorelaVar *first = &in->stack[in->body->stack_base];
  CorelaVar *end = &in->stack[in->stack_len];
  if (var >= first && var < end) {
    return (Place){PLACE_STACK, (guint)(var - first)};
  }
  for (guint i = in->body->heap_mark; i < in->heap->len; i++) {
    if (g_ptr_array_index(in->heap, i) == var) {
      return (Place){PLACE_HEAP, i - in->body->heap_mark};
    }
  }
  for (guint i = 0; i < in->top_vals->len; i++) {
    if (g_array_index(in->top_vals, TopVal, i).ara == var) {
      return (Place){PLACE_TOP, i};
    }
  }
  return (Place){PLACE_NONE, 0};
}

// A variable of the stack or the heap of the body,
// as find_stack and find_heap find it
CorelaVar *find_local(Interp *in, const gchar *name) {
  Joule *d = decoded(in, name);
  CorelaVar *var = d != NULL ? place_var(in, d->var, name, 0) : NULL;
  if (var != NULL) {
    return var;
  }
  var = find_stack(in, name);
  if (var == NULL) {
    var = find_heap(in, name, NULL);
  }
  if (var != NULL && d != NULL) {
    d->var = place_of(in, var);
  }
  return var;
}

// A fn, as find_fn finds it; the fns are all there before a line runs
Fn *find_fn_at(Interp *in, const gchar *name) {
  Joule *d = decoded(in, name);
  if (d != NULL && d->fn != NULL) {
    return d->fn;
  }
  Fn *fn = find_fn(in, name);
  if (d != NULL && fn != NULL) {
    d->fn = fn;
  }
  return fn;
}
