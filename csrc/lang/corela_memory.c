#include "corela_interp.h"

// The strs of a program, as the string pool of the JVM keeps them:
// each text is kept once, and every str of that text points to that one copy,
// a flyweight that never changes. A join is built whole before it is kept,
// as javac builds a + b + c with one StringBuilder,
// so its steps keep nothing.
// memory_str_free frees each text that no value holds any more,
// as the garbage collector of the JVM frees what nothing refers to,
// and gfx_next_frame_with_free does it while the window shows the frame

const gchar *str_intern(Interp *in, const gchar *text) {
  gpointer kept;
  if (g_hash_table_lookup_extended(in->strings, text, &kept, NULL)) {
    return kept;
  }
  gchar *copy = g_strdup(text);
  g_hash_table_add(in->strings, copy);
  return copy;
}

static gboolean holds_text(CorelaType type) {
  switch (type) {
    case CORELA_TYPE_STR:
    case CORELA_TYPE_HEX:
    case CORELA_TYPE_HEX8:
    case CORELA_TYPE_OPTIONAL_STR:
    case CORELA_TYPE_OPTIONAL_HEX:
    case CORELA_TYPE_OPTIONAL_HEX8:
      return TRUE;
    default:
      return FALSE;
  }
}

// The text v holds, or those of the leaves of a rec;
// a leaf is never a rec of its own,
// as the leaves of a rec in a field are side by side with the
// others, so only a value that is a rec has leaves to visit
static void hold_value(GHashTable *held, const CorelaValue *v) {
  if (holds_text(v->type)) {
    if (v->s != NULL) {
      g_hash_table_add(held, (gpointer)v->s);
    }
    return;
  }
  const RecType *rt = rec_type(v->type);
  if (rt == NULL || v->r == NULL) {
    return;
  }
  for (guint i = 0; i < rt->leaves; i++) {
    if (holds_text(v->r[i].type) && v->r[i].s != NULL) {
      g_hash_table_add(held, (gpointer)v->r[i].s);
    }
  }
}

static void hold_var(GHashTable *held, const CorelaVar *var) {
  hold_value(held, &var->value);
  if (var->element != NULL) {
    hold_value(held, var->element);
  }
  if (var->ara != NULL) {
    for (guint i = 0; i < var->ara->len; i++) {
      hold_value(held, &g_array_index(var->ara, CorelaValue, i));
    }
  }
}

static gboolean unheld(gpointer key, gpointer value, gpointer held) {
  (void)value;
  return !g_hash_table_contains(held, key);
}

// Frees each text of the pool that no value holds.
// It runs between two lines of main or gfx_main,
// so every value is in a var of the stack or
// the heap, a val of the top level, mono.ini,
// the scratch of the line or a literal of a line
static void free_unheld(Interp *in) {
  g_autoptr(GHashTable) held = g_hash_table_new(g_direct_hash, NULL);
  for (guint i = 0; i < in->stack_len; i++) {
    hold_var(held, &in->stack[i]);
  }
  for (guint i = 0; i < in->heap->len; i++) {
    hold_var(held, g_ptr_array_index(in->heap, i));
  }
  for (guint i = 0; i < in->top_vals->len; i++) {
    const TopVal *top = &g_array_index(in->top_vals, TopVal, i);
    hold_value(held, &top->value);
    if (top->ara != NULL) {
      hold_var(held, top->ara);
    }
  }
  GHashTableIter iter;
  gpointer mono;
  g_hash_table_iter_init(&iter, in->mono);
  while (g_hash_table_iter_next(&iter, NULL, &mono)) {
    hold_value(held, &((const MonoValue *)mono)->value);
  }
  for (guint i = 0; i < in->scratch_len; i++) {
    hold_value(held, &in->scratch[i]);
  }
  if (in->window.title != NULL) {
    g_hash_table_add(held, (gpointer)in->window.title);
  }
  // A literal a line has decoded keeps its str,
  // as the constant pool of
  // the JVM keeps the str literals of a class
  for (guint i = 0; i < in->line_joules->len; i++) {
    const LineJoules *line = g_ptr_array_index(in->line_joules, i);
    for (guint k = 0; line != NULL && k < line->joules->len; k++) {
      if (line->decoded[k].atom == ATOM_CONST) {
        hold_value(held, &line->decoded[k].value);
      }
    }
  }
  guint before = g_hash_table_size(in->strings);
  guint freed = g_hash_table_foreach_remove(in->strings, unheld, held);
  if (in->trace) {
    g_printerr("trace: memory_str_free frees %u strs and keeps %u\n", freed,
               before - freed);
  }
}

// A fn may run in the middle of a line,
// as in 'if name eq name_fn with id',
// whose left side is a str that no var holds yet,
// so the strs are freed only in the body of main or gfx_main
gboolean str_free_here(Interp *in, const gchar *head) {
  if (in->body->fn != NULL) {
    return fail(in,
                "%s frees the strs that no value holds, so it runs in main "
                "or gfx_main, between two of its lines, and not in %s; "
                "write it in main, after 'call %s'",
                head, in->body->fn->name, in->body->fn->name);
  }
  if (!in->checking) {
    free_unheld(in);
  }
  return TRUE;
}

gboolean exec_memory_str_free(Interp *in, gchar **joules, gsize n) {
  if (n != 1) {
    return fail(in, "'memory_str_free' is on a line of its own");
  }
  return str_free_here(in, joules[0]);
}
