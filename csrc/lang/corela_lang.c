#include <stdio.h>

#include "corela_interp.h"

static Frame *top_frame(Interp *in);

// In the check pass, a return, break or continue ends its block,
// and a line after it in that block is never reached
static void end_block(Interp *in, gboolean returns) {
  Frame *frame = top_frame(in);
  frame->ends = TRUE;
  frame->returns = frame->returns || returns;
}

gboolean check_identifier(Interp *in, const gchar *name, const gchar *what) {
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
  if (g_str_has_prefix(name, MONO_PREFIX)) {
    return fail(in,
                "'%s': names starting with '%s' are the values of mono.ini, "
                "as in mono_player_walk_speed",
                name, MONO_PREFIX);
  }
  if (g_str_has_prefix(name, ACTION_PREFIX)) {
    return fail(in,
                "'%s': names starting with '%s' are the actions of "
                "regina.ini, as in action_walk",
                name, ACTION_PREFIX);
  }
  if (g_str_has_prefix(name, FONT_PREFIX)) {
    return fail(in,
                "'%s': names starting with '%s' are the fonts of regina.ini, "
                "as in font_label",
                name, FONT_PREFIX);
  }
  if (g_str_has_prefix(name, ARA_PREFIX)) {
    return fail(in,
                "'%s': names starting with '%s' are reserved, as in ara_len",
                name, ARA_PREFIX);
  }
  // An ara ends in _ara, as flags_ara, and a parameter of one in its type
  // too, as flags_bool_ara; nothing else does
  if (g_str_has_suffix(name, ARA_SUFFIX) && !g_str_equal(what, "parameter") &&
      !g_str_equal(what, "ara")) {
    return fail(in, "'%s': names ending in '%s' are of aras, as in '%s'", name,
                ARA_SUFFIX, ARA_EXAMPLE);
  }
  gsize len = strlen(name);
  if (has_aka_word(name, len)) {
    return aka_reserved(in, name);
  }
  if (g_str_equal(name, UNE_PREFIX)) {
    return fail(in, "'%s' alone is no name; it starts one, as in une_count",
                name);
  }
  if (has_une_inside(name, len)) {
    return fail(in,
                "'%s': %s goes at the start of a name, as in une_count, and "
                "nowhere else in it",
                name, UNE_PREFIX);
  }
  return TRUE;
}

static gboolean check_new_name(Interp *in, const gchar *name,
                               const gchar *what) {
  // The check pass has checked each name where it is declared,
  // so a running program,
  // which declares one each time a loop comes round, checks none
  if (in->checked && top_frame(in)->live) {
    return TRUE;
  }
  if (!check_identifier(in, name, what)) {
    return FALSE;
  }
  if (g_str_has_suffix(name, "_fn")) {
    return fail(in, "'%s': names ending in '_fn' are reserved for fns", name);
  }
  const TopVal *top = find_top_val(in, name);
  if (top != NULL) {
    return fail(in,
                "'%s' is already a %s of the top level, at line "
                "%" G_GSIZE_FORMAT,
                name, top_kind(top), local_line(in, top->line));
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
                local_line(in, existing->line));
  }
  return TRUE;
}

// A name declared again is in scope, until its block ends
static void in_scope(Interp *in, const gchar *name) {
  if (in->body->out_of_scope_at != NULL) {
    g_hash_table_remove(in->body->out_of_scope_at, name);
  }
}

// A name whose block ends is out of scope after this line
static void out_of_scope(Interp *in, const gchar *name) {
  if (in->body->out_of_scope_at != NULL) {
    g_hash_table_insert(in->body->out_of_scope_at, g_strdup(name),
                        GSIZE_TO_POINTER(in->line));
  }
}

static CorelaVar *push_var(Interp *in, const gchar *name, gsize line,
                           const CorelaValue *value, gboolean mutable,
                           const gchar *declared_by) {
  if (in->stack_len == CORELA_STACK_SLOTS) {
    fail(in, "stack overflow: more than %d variables at once",
         CORELA_STACK_SLOTS);
    return NULL;
  }
  // Its name and its type are the same each time the line runs, so once the
  // check has passed they need no checking
  if (!in->checked && !g_str_has_suffix(name, ARA_SUFFIX) &&
      !check_rec_name(in, name, value->type)) {
    return NULL;
  }
  CorelaVar *var = &in->stack[in->stack_len++];
  name_copy(var->name, name, sizeof var->name);
  var->line = line;
  value_put(&var->value, &var->store, &var->store_cap, value);
  var->mutable = mutable;
  var->declared_by = declared_by;
  var->target = NULL;
  var->ara = NULL;
  var->max_len = 0;
  var->element = NULL;
  var->read = FALSE;
  var->changed = FALSE;
  var->holder = NULL;
  in_scope(in, var->name);
  return var;
}

static void heap_var_free(gpointer p) {
  CorelaVar *var = p;
  if (var->ara != NULL) {
    g_array_unref(var->ara);
  }
  g_free(var->store);
  g_free(var);
}

// An ara of the elements after with, as many as its max_len,
// which is on no heap yet
// Whether value, of the joule what, is an element of the ara name,
// of element type want: a TYPE_ara takes TYPE, and an optional_TYPE_ara TYPE,
// optional_TYPE or none_TYPE
static gboolean element_fits(Interp *in, const gchar *name, CorelaType want,
                             const gchar *what, CorelaValue *value) {
  fit_optional(want, value);
  if (value->type == want) {
    return TRUE;
  }
  if (type_info(want)->kind != KIND_OPTIONAL) {
    return fail(in,
                "'%s' is %s_ara, so each element is %s, always there, but "
                "'%s' is %s; an ara whose elements may be none is an "
                "optional_%s_ara",
                name, type_name(want), type_name(want), what,
                type_name(value->type), type_info(want)->suffix);
  }
  CorelaType inner = inner_of(want);
  return fail(
      in, "'%s' is %s_ara, so each element is %s, %s or %s%s, but '%s' is %s",
      name, type_name(want), type_name(inner), type_name(want), NONE_PREFIX,
      type_info(inner)->suffix, what, type_name(value->type));
}

// Appends value to ara; an ara of recs keeps the leaves of
// each element in its row of the ara's store
static void ara_append(CorelaVar *ara, const CorelaValue *value) {
  CorelaValue element = *value;
  RecType *rt = rec_type(element_type(ara));
  if (rt != NULL) {
    if (ara->store == NULL) {
      ara->store = g_new(CorelaValue, MAX(ara->max_len, 1u) * rt->leaves);
    }
    element.r = ara->store + ara->ara->len * rt->leaves;
    element_put(&element, value);
  }
  g_array_append_val(ara->ara, element);
}

static CorelaVar *make_listed(Interp *in, gchar **joules, gsize n,
                              CorelaType want, gboolean fixed) {
  // A line that starts with with gives more elements
  gsize count = 0;
  for (gsize k = 5; k < n; k++) {
    count += !g_str_equal(joules[k], "with");
  }
  if (count > CORELA_ARA_MAX) {
    fail(in,
         "'%s' would hold %" G_GSIZE_FORMAT
         " values, and an ara holds at most 65_536",
         joules[1], count);
    return NULL;
  }
  CorelaVar *var = g_new0(CorelaVar, 1);
  name_copy(var->name, joules[1], sizeof var->name);
  var->line = in->line;
  var->value = (CorelaValue){.type = want};
  var->mutable = !fixed;
  var->declared_by = fixed ? "val" : "var";
  var->ara = g_array_new(FALSE, TRUE, sizeof(CorelaValue));
  var->max_len = (guint32)count;
  for (gsize k = 5; k < n; k++) {
    CorelaValue value;
    if (g_str_equal(joules[k], "with")) {
      continue;
    }
    if (!eval_atom(in, joules[k], &value) ||
        !element_fits(in, joules[1], want, joules[k], &value)) {
      heap_var_free(var);
      return NULL;
    }
    ara_append(var, &value);
  }
  return var;
}

static gboolean declare_listed(Interp *in, gchar **joules, gsize n,
                               CorelaType base, gboolean fixed) {
  CorelaVar *var = make_listed(in, joules, n, base, fixed);
  if (var == NULL) {
    return FALSE;
  }
  g_ptr_array_add(in->heap, var);
  in_scope(in, var->name);
  if (in->trace) {
    g_printerr("trace: %s %s = %s with %u elements -> heap @ %p\n",
               var->declared_by, var->name, joules[3], var->max_len,
               (void *)var);
  }
  return TRUE;
}

// An ara of a rec, or of its optional, names the rec, which this file sees
static gboolean rec_seen(Interp *in, CorelaType type) {
  RecType *rt = rec_type(type);
  if (rt == NULL) {
    return TRUE;
  }
  rt->used = TRUE;
  return check_visible(in, rt->word, rt->scope, rt->pub);
}

static gboolean ara_name_ok(Interp *in, const gchar *name) {
  if (g_str_equal(name, ARA_SUFFIX)) {
    return fail(in, "an ara has a name before %s, as in '%s'", ARA_SUFFIX,
                ARA_EXAMPLE);
  }
  if (!g_str_has_suffix(name, ARA_SUFFIX)) {
    return fail(in,
                "the name of an ara ends in %s, as in '%s', so '%s' is "
                "written %s%s",
                ARA_SUFFIX, ARA_EXAMPLE, name, name, ARA_SUFFIX);
  }
  if (is_ara_type(name)) {
    return fail(in,
                "'%s' is a type, so an ara is named otherwise, as in "
                "'%s'",
                name, ARA_EXAMPLE);
  }
  return TRUE;
}

// A val ara of the top level, 'val NAME_ara to TYPE_ara with ...',
// which never changes, so it is no global; it is on no heap,
// and the program frees it at its end
CorelaVar *make_top_ara(Interp *in, gchar **joules, gsize n) {
  CorelaType base;
  if (!ara_element(joules[3], &base)) {
    fail(in, "'%s': an ara is of %s, or of an optional of one, for now",
         joules[3], OPTIONAL_TYPES);
    return NULL;
  }
  if (!rec_seen(in, base)) {
    return NULL;
  }
  if (n < 6 || !g_str_equal(joules[4], "with")) {
    fail(in,
         "a val ara never changes, so it gets its elements after with, as "
         "in '%s'",
         ARA_WITH_EXAMPLE);
    return NULL;
  }
  if (!ara_name_ok(in, joules[1])) {
    return NULL;
  }
  return make_listed(in, joules, n, base, TRUE);
}

// An ara is declared with its max_len, or with its elements after with.
// A TYPE_ara has each element there from the start, so with its max_len it
// is filled with one value; an optional_TYPE_ara has its elements none
// until set, and none is an element not set. A val ara never changes, so
// it has its elements from the start
//
//   var flags_ara to bool_ara max_len 8_u32 filled false_bool
//   var picks_ara to optional_u32_ara max_len 8_u32
//   val primes_ara to u32_ara with 2_u32 3_u32 5_u32
static gboolean declare_ara(Interp *in, gchar **joules, gsize n) {
  gboolean fixed = g_str_equal(joules[0], "val");
  const gchar *type = joules[3];
  CorelaType base;
  if (!ara_element(type, &base)) {
    return fail(in, "'%s': an ara is of %s, or of an optional of one, for now",
                type, OPTIONAL_TYPES);
  }
  if (!rec_seen(in, base)) {
    return FALSE;
  }
  gboolean optional = type_info(base)->kind == KIND_OPTIONAL;
  gboolean listed = n >= 5 && g_str_equal(joules[4], "with");
  if (listed && n == 5) {
    return fail(in, "with needs the elements of the ara after it, as in '%s'",
                ARA_WITH_EXAMPLE);
  }
  if (fixed && !listed) {
    return fail(in,
                "a val ara never changes, so it gets its elements after "
                "with, as in '%s'",
                ARA_WITH_EXAMPLE);
  }
  gboolean filled = !listed && n == 8 && g_str_equal(joules[6], "filled");
  if (!listed &&
      (n < 6 || !g_str_equal(joules[4], "max_len") || (n != 6 && !filled))) {
    return fail(in,
                "expected 'var NAME_ara to TYPE_ara max_len LENGTH filled "
                "VALUE', as in '%s', 'var NAME_ara to optional_TYPE_ara "
                "max_len LENGTH', as in '%s', or '... with ELEMENT ...', as "
                "in '%s'",
                ARA_EXAMPLE, OPTIONAL_ARA_EXAMPLE, ARA_WITH_EXAMPLE);
  }
  if (!listed && optional && filled) {
    return fail(in,
                "%s_ara starts with each element none, and is not filled, "
                "as in '%s'",
                type_name(base), OPTIONAL_ARA_EXAMPLE);
  }
  if (!listed && !optional && !filled) {
    return fail(in,
                "%s_ara has each element there from the start, so it is "
                "filled with one, as in 'var %s to %s max_len %s filled "
                "...'; an ara whose elements may be none is an "
                "optional_%s_ara",
                type_name(base), joules[1], type, joules[5],
                type_info(base)->suffix);
  }
  if (!ara_name_ok(in, joules[1])) {
    return FALSE;
  }
  for (guint i = in->body->stack_base; i < in->stack_len; i++) {
    const gchar *other = in->stack[i].name;
    gsize len = strlen(other), name_len = strlen(joules[1]);
    if (len > name_len + 1 && other[len - name_len - 1] == '_' &&
        g_str_has_suffix(other, joules[1])) {
      return fail(in,
                  "'%s' (line %" G_GSIZE_FORMAT
                  ") would read as an element "
                  "of %s, so the ara needs another name",
                  other, local_line(in, in->stack[i].line), joules[1]);
    }
  }
  if (listed) {
    return declare_listed(in, joules, n, base, fixed);
  }
  CorelaValue max_len;
  if (!eval_atom(in, joules[5], &max_len)) {
    return FALSE;
  }
  if (max_len.type != CORELA_TYPE_U32) {
    return fail(in, "max_len is a u32, as a length is, but '%s' is %s",
                joules[5], type_name(max_len.type));
  }
  // The check pass knows a literal max_len, and keeps 0 for one it doesn't
  gboolean known = !in->checking || is_literal(joules[5]);
  if (!known) {
    max_len.u = 0;
  } else if (max_len.u < 1) {
    return fail(in, "max_len is at least 1_u32, but is 0_u32");
  } else if (max_len.u > CORELA_ARA_MAX) {
    return fail(in,
                "'%s' would hold %" G_GUINT64_FORMAT
                " values, and an ara holds at most 65_536",
                joules[1], max_len.u);
  }
  CorelaValue fill = blank_value(base);
  if (filled && (!eval_atom(in, joules[7], &fill) ||
                 !element_fits(in, joules[1], base, joules[7], &fill))) {
    return FALSE;
  }
  CorelaVar *var = g_new0(CorelaVar, 1);
  g_ptr_array_add(in->heap, var);
  name_copy(var->name, joules[1], sizeof var->name);
  var->line = in->line;
  var->value = (CorelaValue){.type = base};
  var->mutable = TRUE;
  var->declared_by = "var";
  var->ara = g_array_new(FALSE, TRUE, sizeof(CorelaValue));
  var->max_len = (guint32)max_len.u;
  // The check pass fills no ara, as it knows no value
  if (filled && !in->checking) {
    for (guint i = 0; i < var->max_len; i++) {
      ara_append(var, &fill);
    }
  }
  in_scope(in, var->name);
  if (in->trace) {
    g_printerr("trace: var %s = %s max_len %u -> heap @ %p\n", var->name, type,
               var->max_len, (void *)var);
  }
  return TRUE;
}

static Frame *top_frame(Interp *in);
static gboolean exec_return(Interp *in, gchar **joules, gsize n,
                            CorelaResult *result);
static gboolean exec_fn_return(Interp *in, gchar **joules, gsize n);
static gboolean exec_leave(Interp *in, const gchar *word, gsize n,
                           gboolean live);

// The return, break or continue after some_else, leave, which runs
// when the optional acc is none, and left says it did;
// otherwise acc becomes the value inside.
// The check pass checks it as a line of its own,
// and goes on past it, as the lines after it run when the optional is there
static gboolean some_else_step(Interp *in, gchar **leave, gsize n,
                               CorelaValue *acc, gboolean *left) {
  *left = FALSE;
  if (n == 0 ||
      !(g_str_equal(leave[0], "return") || g_str_equal(leave[0], "break") ||
        g_str_equal(leave[0], "continue"))) {
    return fail(in,
                "some_else leaves with return, break or continue, as in '%s'",
                SOME_ELSE_EXAMPLE);
  }
  if (type_info(acc->type)->kind != KIND_OPTIONAL) {
    return fail(in,
                "some_else takes an optional, but the value is %s, which is "
                "always there; it needs no some_else",
                type_name(acc->type));
  }
  if (in->checking || !acc->some) {
    gboolean ends = top_frame(in)->ends;
    gboolean returns = top_frame(in)->returns;
    gboolean ok =
        !g_str_equal(leave[0], "return") ? exec_leave(in, leave[0], n, TRUE)
        : in->body->fn != NULL           ? exec_fn_return(in, leave, n)
                               : exec_return(in, leave, n, in->result);
    if (in->checking) {
      top_frame(in)->ends = ends;
      top_frame(in)->returns = returns;
    }
    if (!ok || !in->checking) {
      *left = ok;
      return ok;
    }
  }
  *acc = in->checking ? blank_value(inner_of(acc->type)) : some_inner(acc);
  return TRUE;
}

// 'val NAME to VALUE some_else LEAVE' names the value inside the optional
// VALUE, one name or literal, or leaves with LEAVE when it is none
static gboolean exec_declare(Interp *in, gchar **joules, gsize n) {
  if (n < 4 || !g_str_equal(joules[2], "to")) {
    return fail(in, "expected '%s NAME to VALUE'", joules[0]);
  }
  gboolean ara = n >= 4 && is_ara_type(joules[3]);
  if (!check_new_name(in, joules[1], ara ? "ara" : "variable")) {
    return FALSE;
  }
  if (ara) {
    return declare_ara(in, joules, n);
  }

  gsize end = 3;
  while (end < n && !g_str_equal(joules[end], "some_else")) {
    end++;
  }
  if (end < n && end != 4) {
    return fail(in,
                "some_else follows one value on a val or var line, as in "
                "'%s'; any other value goes on to it on a then line, as in "
                "'then some_else return false_bool'",
                SOME_ELSE_EXAMPLE);
  }
  CorelaValue value;
  if (!eval_expr(in, joules + 3, end - 3, &value)) {
    return FALSE;
  }
  gboolean left = FALSE;
  if (end < n &&
      (!some_else_step(in, joules + end + 1, n - end - 1, &value, &left) ||
       left)) {
    return left;
  }

  gboolean mutable = g_str_equal(joules[0], "var");
  CorelaVar *var = push_var(in, joules[1], in->line, &value, mutable,
                            mutable ? "var" : "val");
  if (var == NULL) {
    return FALSE;
  }

  if (in->trace) {
    g_autofree gchar *s = value_to_string(&value);
    g_printerr("trace: %s %s = %s -> stack @ %p\n", joules[0], var->name, s,
               (void *)var);
  }
  in->body->chain = var;
  in->body->chain_line = in->line;
  return TRUE;
}

static CorelaVar *chain_var(Interp *in, const gchar *what, gchar **joules,
                            gsize n) {
  CorelaVar *var = in->body->chain;
  if (var == NULL) {
    fail(in,
         "'%s' must follow a val, var or 'NAME to' line (or "
         "another continuation line)",
         what);
    return NULL;
  }
  const gchar *name =
      in->body->chain_ara != NULL ? in->body->chain_element_name : var->name;
  for (gsize i = 1; i < n; i++) {
    if (g_str_equal(joules[i], name)) {
      fail(in, "'%s' can't be used in its own continuation lines", name);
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

static const gchar STR_ADD_LINE_EXAMPLE[] = "str_add name str_add \"!\"_str";

// A line of str_add goes on with the str of the line before it
static gboolean exec_str_add(Interp *in, gchar **joules, gsize n) {
  CorelaVar *var = chain_var(in, "str_add", joules, n);
  if (var == NULL) {
    return FALSE;
  }
  CorelaValue acc = *value_of(var);
  if (acc.type != CORELA_TYPE_STR) {
    return fail(in, "'str_add' joins to a str, but '%s' is %s", var->name,
                type_name(acc.type));
  }
  if (!join_rest(in, joules, n, "str_add", STR_ADD_LINE_EXAMPLE, &acc)) {
    return FALSE;
  }
  var_put(var, &acc);
  trace_chain(in, "str_add", var);
  return TRUE;
}

static gboolean then_step(Interp *in, ThenKind kind, const MathEntry *m,
                          CorelaVar *var, gchar **joules, gsize n) {
  if (kind == THEN_SOME_ELSE &&
      (in->body->chain_top || in->body->chain_assign ||
       in->body->chain_ara != NULL)) {
    if (in->body->chain_top) {
      return fail(in,
                  "some_else leaves a block, and a val of the top level is in "
                  "none");
    }
    return fail(
        in,
        "some_else names the value inside an optional, so it goes "
        "on the then lines of a val or var, as in 'val tree to "
        "nearest_tree_fn with x: x, z: z' and 'then some_else return "
        "false_bool', not of '%s to'",
        in->body->chain_ara != NULL ? in->body->chain_element_name : var->name);
  }
  CorelaValue acc = *value_of(var);
  gboolean left = FALSE;
  gboolean ok = kind == THEN_AS ? as_tail(in, joules + 1, n - 1, &acc)
                : kind == THEN_SOME_ELSE
                    ? some_else_step(in, joules + 2, n - 2, &acc, &left)
                : kind == THEN_SOME_OR
                    ? some_or_step(in, joules[2], &acc)
                    : math_apply(in, m, var->name, &acc, joules + 2, n - 2);
  if (!ok) {
    return FALSE;
  }
  if (left) {
    in->body->chain = NULL;
    return TRUE;
  }
  var_put(var, &acc);
  trace_chain(in, "then", var);
  return TRUE;
}

static gboolean exec_then(Interp *in, gchar **joules, gsize n) {
  Joule *d = decoded(in, joules[0]);
  if (d != NULL && d->then != THEN_NEW && in->body->chain != NULL) {
    return then_step(in, d->then, d->then_math, in->body->chain, joules, n);
  }
  CorelaVar *var = chain_var(in, "then", joules, n);
  if (var == NULL) {
    return FALSE;
  }
  const gchar *word = n >= 2 ? joules[1] : "";
  ThenKind kind = g_str_equal(word, "as")          ? THEN_AS
                  : g_str_equal(word, "some_else") ? THEN_SOME_ELSE
                  : g_str_equal(word, "some_or")   ? THEN_SOME_OR
                                                   : THEN_MATH;
  if (kind == THEN_SOME_OR && n != 3) {
    return fail(in,
                "expected 'then some_or VALUE', as in 'then some_or "
                "0_u32'");
  }
  // A str goes on in one way only: on a line of str_add
  if (g_str_equal(word, "str_add")) {
    return fail(in,
                "a str goes on with a line of str_add, not 'then str_add', "
                "as in '%s'",
                STR_ADD_LINE_EXAMPLE);
  }
  const MathEntry *m = kind == THEN_MATH ? find_math(word) : NULL;
  if (kind == THEN_MATH && m == NULL) {
    return fail(in,
                "expected 'then math_OP ...', 'then str_OP ...', 'then as "
                "TYPE', 'then some_or VALUE' or 'then some_else LEAVE', as in "
                "'then math_add 1_i32', 'then str_trim', 'then as f64', 'then "
                "some_or 0_u32' or 'then some_else return false_bool'");
  }
  if (kind == THEN_MATH && (!no_as_in_math(in, m, joules + 2, n - 2) ||
                            !check_arity(in, m, TRUE, n - 1))) {
    return FALSE;
  }
  if (d != NULL) {
    d->then = kind;
    d->then_math = m;
  }
  return then_step(in, kind, m, var, joules, n);
}

// A line that goes on with the value of the line before it
gboolean is_continuation(const gchar *head) {
  return g_str_equal(head, "then") || g_str_equal(head, "shift_or") ||
         g_str_equal(head, "str_add");
}

static gboolean exec_shift_or(Interp *in, gchar **joules, gsize n);

// A val of the top level goes on as a val in a body does, on the lines of
// then, str_add and shift_or right after it, in its own file; value is the
// value of the line of the val, and then of the last line
gboolean exec_top_chain(Interp *in, const gchar *name, gsize at,
                        CorelaValue *value) {
  gsize line = in->line;
  guint mark = in->stack_len;
  CorelaVar *var = push_var(in, name, line, value, FALSE, "val");
  if (var == NULL) {
    return FALSE;
  }
  in->body->chain = var;
  in->body->chain_top = TRUE;
  gboolean ok = TRUE;
  for (gsize i = at + 1; ok && same_source(in, i, at); i++) {
    if (!is_code(in->lines[i])) {
      continue;
    }
    in->line = i + 1;
    LineJoules *line = line_joules(in, i);
    if (line == NULL) {
      ok = FALSE;
      break;
    }
    gchar **joules = (gchar **)line->joules->pdata;
    gsize n = line->joules->len;
    if (!is_continuation(joules[0])) {
      break;
    }
    ok = g_str_equal(joules[0], "then")      ? exec_then(in, joules, n)
         : g_str_equal(joules[0], "str_add") ? exec_str_add(in, joules, n)
                                             : exec_shift_or(in, joules, n);
  }
  *value = *value_of(var);
  in->body->chain = NULL;
  in->body->chain_top = FALSE;
  in->stack_len = mark;
  if (ok) {
    in->line = line;
  }
  return ok;
}

static gboolean exec_shift_or(Interp *in, gchar **joules, gsize n) {
  CorelaVar *var = chain_var(in, "shift_or", joules, n);
  if (var == NULL) {
    return FALSE;
  }
  if (value_of(var)->type != CORELA_TYPE_SHIFT) {
    return fail(
        in,
        "'shift_or' needs a shift, but '%s' (line %" G_GSIZE_FORMAT ") is %s",
        var->name, local_line(in, var->line), type_name(value_of(var)->type));
  }
  CorelaValue acc = *value_of(var);
  if (!shift_or_tail(in, joules, n, &acc)) {
    return FALSE;
  }
  var_put(var, &acc);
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
  if (in->checking) {
    if (actual.type != expected.type) {
      return fail(in, "assert compares two values of one type, got %s and %s",
                  type_name(actual.type), type_name(expected.type));
    }
    return TRUE;
  }
  result->asserts_total++;
  if (value_equal(&actual, &expected)) {
    result->asserts_passed++;
  } else {
    g_autofree gchar *a = value_to_string(&actual);
    g_autofree gchar *e = value_to_string(&expected);
    g_autofree gchar *msg =
        g_strdup_printf("assert failed: got %s, expected %s", a, e);
    report_failure(in, msg);
    // In a case, the first failure ends the program,
    // and expect_end counts it as passed when it is the one expected
    if (in->expect_text != NULL) {
      result->asserts_total--;
      return FALSE;
    }
    if (in->body->fn != NULL) {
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
  if (in->checking) {
    end_block(in, TRUE);
    return TRUE;
  }
  result->exit_failure = g_str_equal(joules[1], "exit_failure");
  in->body->returned = TRUE;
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

// The names a call, a with ret or a return gives slots by
static gchar *bare_names(const GArray *slots) {
  g_autoptr(GString) s = g_string_new(NULL);
  for (guint i = 0; i < slots->len; i++) {
    if (i > 0) {
      g_string_append(s, i + 1 == slots->len ? " and " : ", ");
    }
    g_string_append(s, g_array_index(slots, Slot, i).bare);
  }
  return g_string_free(g_steal_pointer(&s), FALSE);
}

gboolean find_bare(const GArray *slots, const gchar *name, guint *index) {
  for (guint i = 0; i < slots->len; i++) {
    if (g_str_equal(g_array_index(slots, Slot, i).bare, name)) {
      *index = i;
      return TRUE;
    }
  }
  return FALSE;
}

gboolean is_mark(const gchar *joule) {
  return g_str_equal(joule, REC_COLON) || g_str_equal(joule, REC_COMMA);
}

static gchar *names_list(const gchar *const *names, guint count) {
  g_autoptr(GString) s = g_string_new(NULL);
  for (guint i = 0; i < count; i++) {
    if (i > 0) {
      g_string_append(s, i + 1 == count ? " and " : ", ");
    }
    g_string_append(s, names[i]);
  }
  return g_string_free(g_steal_pointer(&s), FALSE);
}

// head and each name with its VALUE, as the line that takes them reads
static gchar *named_example(const gchar *head, const gchar *const *names,
                            guint count) {
  g_autoptr(GString) s = g_string_new(head);
  for (guint i = 0; i < count; i++) {
    g_string_append_printf(s, "%s %s: VALUE", i > 0 ? "," : "", names[i]);
  }
  return g_string_free(g_steal_pointer(&s), FALSE);
}

// 'NAME: VALUE, NAME: VALUE ...', with each of names once, in their order;
// a ',' goes between two pairs of a line,
// and a line that starts with with gives more.
// Values gets the value of each name, in their order
gboolean named_values(Interp *in, const gchar *who, const gchar *head,
                      const gchar *const *names, guint count, gchar **joules,
                      gsize n, gchar **values) {
  guint next = 0;
  for (gsize p = 0; p < n;) {
    const gchar *name = joules[p];
    if (is_mark(name) || g_str_equal(name, "with")) {
      g_autofree gchar *example = named_example(head, names, count);
      return fail(in, "'%s' needs a name before it, as in '%s'", name, example);
    }
    if (p + 1 == n || !g_str_equal(joules[p + 1], REC_COLON)) {
      g_autofree gchar *example = named_example(head, names, count);
      return fail(in, "'%s' takes each value by name, as in '%s'", who,
                  example);
    }
    if (p + 2 == n || is_mark(joules[p + 2]) ||
        g_str_equal(joules[p + 2], "with")) {
      return fail(in, "'%s:' needs its value, as in '%s: VALUE'", name, name);
    }
    guint index = 0;
    while (index < count && !g_str_equal(names[index], name)) {
      index++;
    }
    if (index == count) {
      g_autofree gchar *all = names_list(names, count);
      return fail(in, "'%s' has no value named '%s'; its values are %s", who,
                  name, all);
    }
    // The names come in their order, none left out,
    // so one before next is given already
    if (index < next) {
      return fail(in, "'%s' takes '%s' once", who, name);
    }
    if (index > next) {
      return fail(in,
                  "'%s' needs a value for '%s'; give it before '%s', as in "
                  "'%s: VALUE'",
                  who, names[next], name, names[next]);
    }
    values[index] = joules[p + 2];
    next = index + 1;
    p += 3;
    if (p == n) {
      break;
    }
    if (g_str_equal(joules[p], REC_COMMA)) {
      if (p + 1 == n || g_str_equal(joules[p + 1], "with")) {
        return fail(in,
                    "',' goes between two pairs, so a line doesn't end in "
                    "it; the next pair goes on a with line of its own, as in "
                    "'with %s: VALUE'",
                    next < count ? names[next] : "NAME");
      }
      p++;
    } else if (g_str_equal(joules[p], "with")) {
      p++;
    } else if (g_str_equal(joules[p], REC_COLON)) {
      g_autofree gchar *example = named_example(head, names, count);
      return fail(in,
                  "'%s: %s' has one ':', after its name, and a ',' before the "
                  "next pair, as in '%s'",
                  name, joules[p - 1], example);
    } else {
      g_autofree gchar *example = named_example(head, names, count);
      return fail(in, "'%s: %s' and '%s' need a ',' between them, as in '%s'",
                  name, joules[p - 1], joules[p], example);
    }
  }
  if (next < count) {
    if (next == 0) {
      g_autofree gchar *example = named_example(head, names, count);
      return fail(in, "'%s' takes each value by name, as in '%s'", who,
                  example);
    }
    return fail(in,
                "'%s' needs a value for '%s'; add it after '%s', as in '%s: "
                "VALUE'",
                who, names[next], names[next - 1], names[next]);
  }
  return TRUE;
}

gboolean find_slot(const GArray *slots, const gchar *name, guint *index) {
  for (guint i = 0; i < slots->len; i++) {
    if (g_str_equal(g_array_index(slots, Slot, i).name, name)) {
      *index = i;
      return TRUE;
    }
  }
  return FALSE;
}

static gboolean no_such_ret(Interp *in, const Fn *fn, const gchar *name) {
  if (g_str_has_suffix(name, ":")) {
    return fail(in, "'%s' needs a space before ':'", name);
  }
  if (fn->rets->len == 0) {
    return fail(in, "'%s' returns nothing, so it has no '%s'", fn->name, name);
  }
  g_autofree gchar *names = bare_names(fn->rets);
  return fail(in, "'%s' returns %s; it has no '%s'", fn->name, names, name);
}

static void body_free(gpointer p) {
  Body *body = p;
  if (body->out_of_scope_at != NULL) {
    g_hash_table_unref(body->out_of_scope_at);
  }
  g_free(body->frames);
  g_free(body->chain_element.store);
  g_free(body);
}

GPtrArray *bodies_new(void) {
  GPtrArray *bodies = g_ptr_array_new_with_free_func(body_free);
  g_ptr_array_add(bodies, g_new0(Body, 1));
  return bodies;
}

static void frame_push(Body *body, const Frame *frame) {
  if (body->frames_len == body->frames_cap) {
    body->frames_cap = MAX(8, body->frames_cap * 2);
    body->frames = g_renew(Frame, body->frames, body->frames_cap);
  }
  body->frames[body->frames_len++] = *frame;
}

void body_open(Interp *in, const gchar *name, const Fn *fn, FrameKind kind,
               gsize line, gboolean live) {
  if (in->bodies_open == in->bodies->len) {
    g_ptr_array_add(in->bodies, g_new0(Body, 1));
  }
  Body *body = g_ptr_array_index(in->bodies, in->bodies_open);
  in->bodies_open++;
  Frame *frames = body->frames;
  guint frames_cap = body->frames_cap;
  CorelaVar element = {.store = body->chain_element.store,
                       .store_cap = body->chain_element.store_cap};
  *body = (Body){
      .name = name,
      .fn = fn,
      .stack_base = in->stack_len,
      .heap_mark = in->heap->len,
      .scratch_base = in->scratch_len,
      .out_of_scope_at =
          !in->checked || !live
              ? g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL)
              : NULL,
      .chain_element = element,
      .frames = frames,
      .frames_cap = frames_cap,
  };
  in->body = body;
  Frame base = {
      .kind = kind,
      .line = line,
      .live = live,
      .stack_mark = in->stack_len,
      .heap_mark = in->heap->len,
  };
  frame_push(body, &base);
}

void body_close(Interp *in) {
  g_clear_pointer(&in->body->out_of_scope_at, g_hash_table_unref);
  in->scratch_len = in->body->scratch_base;
  in->bodies_open--;
  in->body = g_ptr_array_index(in->bodies,
                               in->bodies_open > 0 ? in->bodies_open - 1 : 0);
}

static void top_val_clear(gpointer p) {
  TopVal *top = p;
  if (top->ara != NULL) {
    heap_var_free(top->ara);
  }
  g_free(top->store);
}

static void free_heap(Interp *in, guint mark) {
  while (in->heap->len > mark) {
    guint last = in->heap->len - 1;
    CorelaVar *var = g_ptr_array_index(in->heap, last);
    if (in->trace) {
      g_printerr("trace: free %s %s -> heap @ %p\n", var->declared_by,
                 var->name, (void *)var);
    }
    out_of_scope(in, var->name);
    g_ptr_array_remove_index(in->heap, last);
  }
}

// A value on the stack is never an ara,
// which a val or var declares with an ara type
static gboolean not_an_ara(Interp *in, const Fn *fn, const Slot *slot,
                           const gchar *joule, CorelaType type) {
  return fail(in,
              "'%s' needs %s_ara for %s, but '%s' is %s; an ara is declared "
              "as in 'var NAME_ara to %s_ara max_len 8_u32'",
              fn->name, type_name(slot->type), slot->name, joule,
              type_name(type), type_info(slot->type)->suffix);
}

// What a parameter that is an ara needs from the caller
static gboolean take_ref(Interp *in, const Fn *fn, const Slot *slot,
                         const gchar *joule, CorelaVar **out) {
  CorelaVar *var = find_stack(in, joule);
  gboolean on_heap = var != NULL && var->target != NULL;
  if (var == NULL) {
    var = find_heap(in, joule, NULL);
    on_heap = var != NULL;
  }
  if (var == NULL) {
    var = top_ara(in, joule);
    on_heap = var != NULL;
  }
  if (var == NULL) {
    CorelaValue value;
    if (!eval_atom(in, joule, &value)) {
      return FALSE;
    }
    return not_an_ara(in, fn, slot, joule, value.type);
  }
  var->read = TRUE;
  // A slot that is an ara gets one, which is on the heap
  if (!on_heap) {
    return not_an_ara(in, fn, slot, joule, value_of(var)->type);
  }
  if (g_str_equal(slot->by, "mut") && !var->mutable) {
    return fail(in,
                "'%s' changes %s, which has mut before it, so it needs a var, "
                "but '%s' is %s and can't be changed; a fn that only reads "
                "it takes it without mut",
                fn->name, slot->name, joule,
                g_str_equal(var->declared_by, "ara parameter")
                    ? "a parameter without mut"
                    : "a val");
  }
  if (g_str_equal(slot->by, "mut")) {
    var->changed = TRUE;
  }
  if (!is_ara(var)) {
    return fail(in, "'%s' needs %s_ara for %s, but '%s' is %s", fn->name,
                type_name(slot->type), slot->name, joule,
                type_name(value_of(var)->type));
  }
  if (value_of(var)->type != slot->type) {
    return fail(in, "'%s' needs %s_ara for %s, but '%s' is %s_ara", fn->name,
                type_name(slot->type), slot->name, joule,
                type_name(value_of(var)->type));
  }
  *out = owner_of(var);
  return TRUE;
}

struct Call {
  const Fn *fn;
  gchar **args;
  gsize n_args;
  gchar **takes;
  gsize n_takes;
  // The values of a fn of two or more parameters, in their order
  gchar *named[CORELA_PARAMS_MAX];
};

// A fn of two or more parameters takes each value by name,
// as 'NAME: VALUE',
// and one of one parameter takes its value without it
static gboolean call_values(Interp *in, Call *c) {
  const Fn *fn = c->fn;
  guint want = fn->params->len;
  if (want == 1) {
    for (gsize a = 0; a < c->n_args; a++) {
      if (is_mark(c->args[a])) {
        return fail(in,
                    "'%s' takes one value, so it goes without its name, as "
                    "in '%s with VALUE'",
                    fn->name, fn->name);
      }
    }
  }
  if (want < 2 || c->n_args == 0) {
    return TRUE;
  }
  const gchar *names[CORELA_PARAMS_MAX];
  for (guint p = 0; p < want; p++) {
    names[p] = g_array_index(fn->params, Slot, p).bare;
  }
  g_autofree gchar *head = g_strdup_printf("%s with", fn->name);
  if (!named_values(in, fn->name, head, names, want, c->args, c->n_args,
                    c->named)) {
    return FALSE;
  }
  c->args = c->named;
  c->n_args = want;
  return TRUE;
}

static gboolean parse_call_own(Interp *in, gchar **joules, gsize n, Call *out) {
  const gchar *name = joules[0];
  Fn *fn = find_fn_at(in, name);
  if (fn == NULL) {
    return fail(in,
                "'%s' is not a fn; a fn is defined at the top level, as in "
                "'def %s: a_i32 ret b_i32'",
                name, name);
  }
  if (!check_visible(in, fn->name, fn->scope, fn->pub)) {
    return FALSE;
  }
  // A fn that only calls itself is still never called
  if (in->checking && fn != in->body->fn) {
    fn->called = TRUE;
  }
  // The values come after with, and 'with ret' picks the values to take
  gsize k = 1;
  while (k < n && (!g_str_equal(joules[k], "with") || k + 1 == n ||
                   !g_str_equal(joules[k + 1], "ret"))) {
    k++;
  }
  *out = (Call){.fn = fn};
  if (k > 1) {
    if (!g_str_equal(joules[1], "with")) {
      return fail(in,
                  "expected 'with VALUE ...' or 'with ret NAME ...' after "
                  "'%s', got '%s'",
                  name, joules[1]);
    }
    if (k == 2) {
      return fail(in, "'with' needs at least one value");
    }
    out->args = joules + 2;
    out->n_args = k - 2;
    if (!call_values(in, out)) {
      return FALSE;
    }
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

static const Call *parse_call(Interp *in, gchar **joules, gsize n, Call *own) {
  Joule *d = decoded(in, joules[0]);
  if (d != NULL && d->call != NULL && d->call_n == n) {
    return d->call;
  }
  if (!parse_call_own(in, joules, n, own)) {
    return NULL;
  }
  if (d == NULL) {
    return own;
  }
  Call *kept = g_new(Call, 1);
  *kept = *own;
  if (own->args == own->named) {
    kept->args = kept->named;
  }
  g_free(d->call);
  d->call = kept;
  d->call_n = n;
  return kept;
}

static gboolean push_params(Interp *in, const Fn *fn, const CorelaValue *values,
                            CorelaVar **targets) {
  for (guint p = 0; p < fn->params->len; p++) {
    const Slot *slot = &g_array_index(fn->params, Slot, p);
    // A parameter on the stack is a copy, which the fn can change for
    // itself; an ara with mut is the caller's own var,
    // and one without the fn only reads
    const gchar *declared_by = slot->by == NULL               ? "parameter"
                               : g_str_equal(slot->by, "mut") ? "mut parameter"
                                                              : "ara parameter";
    gboolean mutable = slot->by == NULL || g_str_equal(slot->by, "mut");
    CorelaVar *param =
        push_var(in, slot->name, fn->line, &values[p], mutable, declared_by);
    if (param == NULL) {
      return FALSE;
    }
    param->target = targets[p];
  }
  return TRUE;
}

// Room for the leaves of the rec results of fn, which the caller takes
static CorelaValue *result_leaves_new(const Fn *fn) {
  guint leaves = 0;
  for (guint r = 0; r < fn->rets->len; r++) {
    RecType *rt = rec_type(g_array_index(fn->rets, Slot, r).type);
    leaves += rt != NULL ? rt->leaves : 0;
  }
  return leaves > 0 ? g_new(CorelaValue, leaves) : NULL;
}

static gboolean call_fn(Interp *in, const Call *c, CorelaValue *results,
                        CorelaValue *result_leaves) {
  const Fn *fn = c->fn;
  guint want = fn->params->len;
  if (c->n_args != want) {
    if (want == 0) {
      return fail(in, "'%s' takes no values; leave out 'of'", fn->name);
    }
    g_autofree gchar *names = bare_names(fn->params);
    return fail(in, "'%s' takes %u value%s (%s), got %" G_GSIZE_FORMAT,
                fn->name, want, want == 1 ? "" : "s", names, c->n_args);
  }
  if (!in->checking && in->depth == CORELA_CALL_DEPTH) {
    return fail(in,
                "more than %d calls deep; does '%s' call itself without end?",
                CORELA_CALL_DEPTH, fn->name);
  }
  CorelaValue *values = in->call_values;
  CorelaVar **targets = in->call_targets;
  for (guint p = 0; p < want; p++) {
    const Slot *slot = &g_array_index(fn->params, Slot, p);
    targets[p] = NULL;
    if (slot->by != NULL) {
      if (!take_ref(in, fn, slot, c->args[p], &targets[p])) {
        return FALSE;
      }
      values[p] = targets[p]->value;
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
  }
  // The check pass checks each fn once, on its own,
  // so a call gives back values of the types of its rets
  if (in->checking) {
    for (guint r = 0; r < fn->rets->len; r++) {
      results[r] = blank_value(g_array_index(fn->rets, Slot, r).type);
    }
    return TRUE;
  }
  if (in->trace) {
    g_printerr("trace: call %s\n", fn->name);
  }

  gsize call_line = in->line;
  guint stack_mark = in->stack_len;
  body_open(in, fn->name, fn, FRAME_FN, fn->line, TRUE);
  in->body->results = results;
  in->body->result_leaves = result_leaves;
  in->depth++;
  gboolean ok = push_params(in, fn, values, targets);
  gsize end = 0;
  ok = ok && walk_body(in, fn->di_index, &end);
  if (ok && !in->body->returned && fn->rets->len > 0) {
    in->line = end + 1;
    g_autofree gchar *names = slot_names(fn->rets);
    ok =
        fail(in, "'%s' reached its 'do' without returning %s", fn->name, names);
  }
  in->depth--;
  free_heap(in, in->body->heap_mark);
  body_close(in);
  in->stack_len = stack_mark;
  in->line = call_line;
  if (!ok) {
    if (in->depth == 0 && !in->window_closed) {
      fail(in, "(in the call to '%s')", fn->name);
    }
    return FALSE;
  }
  if (in->trace) {
    g_printerr("trace: %s returns\n", fn->name);
  }
  return TRUE;
}

gboolean eval_call(Interp *in, gchar **joules, gsize n, CorelaValue *out) {
  Call own;
  const Call *c = parse_call(in, joules, n, &own);
  if (c == NULL) {
    return FALSE;
  }
  const Fn *fn = c->fn;
  guint index = 0;
  if (c->n_takes > 1) {
    return fail(in,
                "here 'with ret' picks one value of '%s' by its name, as in "
                "'with ret %s'; take several on a line of their own, as in "
                "'call %s ... with ret %s: NAME, ...'",
                fn->name, g_array_index(fn->rets, Slot, 0).bare, fn->name,
                g_array_index(fn->rets, Slot, 0).bare);
  }
  if (c->n_takes == 1 && !find_bare(fn->rets, c->takes[0], &index)) {
    return no_such_ret(in, fn, c->takes[0]);
  }
  if (c->n_takes == 0 && fn->rets->len != 1) {
    if (fn->rets->len == 0) {
      return fail(in,
                  "'%s' returns nothing, so it has no value to take; run it "
                  "with 'call %s'",
                  fn->name, fn->name);
    }
    g_autofree gchar *names = bare_names(fn->rets);
    return fail(in, "'%s' returns %s; pick one with 'with ret NAME'", fn->name,
                names);
  }
  g_autofree CorelaValue *results = g_new0(CorelaValue, MAX(fn->rets->len, 1));
  g_autofree CorelaValue *leaves = result_leaves_new(fn);
  if (!call_fn(in, c, results, leaves)) {
    return FALSE;
  }
  *out = results[index];
  return to_scratch(in, out);
}

static gboolean exec_call(Interp *in, gchar **joules, gsize n) {
  if (n < 2) {
    return fail(in,
                "expected 'call NAME_fn [with NAME: VALUE, ...] [with ret "
                "NAME: NAME, ...]'");
  }
  Call own;
  const Call *c = parse_call(in, joules + 1, n - 1, &own);
  if (c == NULL) {
    return FALSE;
  }
  const Fn *fn = c->fn;
  guint rets = fn->rets->len;
  // A val takes one value, and a call with 'with ret' two or more
  if (rets == 1) {
    const gchar *only = g_array_index(fn->rets, Slot, 0).bare;
    return fail(in,
                "'%s' returns one value, %s, so a val takes it, as in 'val "
                "%s to %s ...'",
                fn->name, only, only, fn->name);
  }
  if (c->n_takes == 0 && rets > 0) {
    g_autofree gchar *names = bare_names(fn->rets);
    const gchar *first = g_array_index(fn->rets, Slot, 0).bare;
    const gchar *second = g_array_index(fn->rets, Slot, 1).bare;
    return fail(in,
                "'%s' returns %s; take two or more with 'with ret', as in "
                "'call %s ... with ret %s: %s, %s: %s', or one with a val, as "
                "in 'val %s to %s ... with ret %s'",
                fn->name, names, fn->name, first, first, second, second, first,
                fn->name, first);
  }
  g_autofree guint *taken = g_new0(guint, MAX(rets, 1));
  g_autofree const gchar **names = g_new0(const gchar *, MAX(rets, 1));
  guint count = 0;
  // 'with ret RET: NAME, RET: NAME ...', in the order the fn returns them
  for (gsize t = 0; t < c->n_takes;) {
    const gchar *ret = c->takes[t];
    if (is_mark(ret)) {
      return fail(in,
                  "'%s' needs the name of a value before it, as in "
                  "'with ret %s: NAME'",
                  ret, g_array_index(fn->rets, Slot, 0).bare);
    }
    guint index;
    if (!find_bare(fn->rets, ret, &index)) {
      return no_such_ret(in, fn, ret);
    }
    if (t + 1 == c->n_takes || !g_str_equal(c->takes[t + 1], REC_COLON)) {
      return fail(in,
                  "'with ret' gives each value it takes a name, as in 'with "
                  "ret %s: NAME'",
                  ret);
    }
    if (t + 2 == c->n_takes || is_mark(c->takes[t + 2])) {
      return fail(in, "'%s:' needs a name, as in 'with ret %s: NAME'", ret,
                  ret);
    }
    const gchar *name = c->takes[t + 2];
    t += 3;
    if (t < c->n_takes && !g_str_equal(c->takes[t], REC_COMMA)) {
      return fail(in,
                  "'%s: %s' and '%s' need a ',' between them, as in 'with ret "
                  "%s: NAME, ...'",
                  ret, name, c->takes[t], ret);
    }
    if (t < c->n_takes && ++t == c->n_takes) {
      return fail(in,
                  "',' goes between two pairs, so 'with ret' doesn't end "
                  "in it");
    }
    if (count > 0 && taken[count - 1] == index) {
      return fail(in, "'%s' is taken twice", ret);
    }
    if (count > 0 && taken[count - 1] > index) {
      return fail(in,
                  "'with ret' takes the values in the order '%s' returns "
                  "them, so '%s' comes before '%s'",
                  fn->name, ret,
                  g_array_index(fn->rets, Slot, taken[count - 1]).bare);
    }
    for (guint k = 0; k < count; k++) {
      if (g_str_equal(names[k], name)) {
        return fail(in, "two values can't both be named '%s'", name);
      }
    }
    if (!check_new_name(in, name, "variable")) {
      return FALSE;
    }
    taken[count] = index;
    names[count++] = name;
  }
  if (count == 1) {
    const gchar *ret = g_array_index(fn->rets, Slot, taken[0]).bare;
    return fail(in,
                "a call with 'with ret' takes two or more values, and a val "
                "takes one, as in 'val %s to %s ... with ret %s'",
                names[0], fn->name, ret);
  }
  g_autofree CorelaValue *results = g_new0(CorelaValue, MAX(rets, 1));
  g_autofree CorelaValue *leaves = result_leaves_new(fn);
  if (!call_fn(in, c, results, leaves)) {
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
  const Fn *fn = in->body->fn;
  guint want = fn->rets->len;
  // A fn of two or more rets returns each by name, as 'NAME: VALUE'
  gchar *named[CORELA_PARAMS_MAX + 1];
  if (want >= 2 && n > 1) {
    if (want > CORELA_PARAMS_MAX) {
      return fail(in, "'%s' returns more than %d values", fn->name,
                  CORELA_PARAMS_MAX);
    }
    const gchar *names[CORELA_PARAMS_MAX];
    for (guint r = 0; r < want; r++) {
      names[r] = g_array_index(fn->rets, Slot, r).bare;
    }
    if (!named_values(in, "return", "return", names, want, joules + 1, n - 1,
                      named + 1)) {
      return FALSE;
    }
    named[0] = joules[0];
    joules = named;
    n = want + 1;
  }
  if (want == 1 && n > 2 && is_mark(joules[2])) {
    return fail(in,
                "'%s' returns one value, so 'return' gives it without its "
                "name, as in 'return VALUE'",
                fn->name);
  }
  if (n - 1 != want) {
    if (want == 0) {
      return fail(in, "'%s' returns nothing, so 'return' takes no values",
                  fn->name);
    }
    g_autofree gchar *names = bare_names(fn->rets);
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
    // The leaves of a rec go where the caller takes them,
    // as those of the fn's vars are gone once it returns
    RecType *rt = rec_type(v.type);
    if (rt != NULL && !in->checking) {
      CorelaValue *at = in->body->result_leaves;
      for (guint k = 0; k < r; k++) {
        RecType *before = rec_type(g_array_index(fn->rets, Slot, k).type);
        at += before != NULL ? before->leaves : 0;
      }
      memcpy(at, v.r != NULL ? v.r : rt->blank, rt->leaves * sizeof *at);
      v.r = at;
    }
    in->body->results[r] = v;
  }
  if (in->checking) {
    end_block(in, TRUE);
    return TRUE;
  }
  in->body->returned = TRUE;
  return TRUE;
}

static gboolean exec_assign(Interp *in, gchar **joules, gsize n) {
  const gchar *name = joules[0];
  CorelaVar *var = find_local(in, name);
  if (var == NULL && g_str_has_prefix(name, MONO_PREFIX)) {
    return fail(in,
                "'%s' is a value of mono.ini, which programs read and don't "
                "change",
                name);
  }
  const TopVal *top = var == NULL ? find_top_val(in, name) : NULL;
  if (top != NULL) {
    return fail(in,
                "'%s' is a %s of the top level (line %" G_GSIZE_FORMAT
                "), which never changes",
                name, top_kind(top), local_line(in, top->line));
  }
  if (var == NULL) {
    if (in->body->out_of_scope_at != NULL &&
        g_hash_table_contains(in->body->out_of_scope_at, name)) {
      CorelaValue gone;
      return eval_atom(in, name, &gone);
    }
    if (has_aka_word(name, strlen(name))) {
      return aka_reserved(in, name);
    }
    return fail(in, "'%s' is not declared; declare it with 'var %s to VALUE'",
                name, name);
  }
  // A parameter with mut or the element of a for ... in changes what lives
  // on after it, so a change is a use of it, as a read is
  if (var->target != NULL || var->element != NULL) {
    var->read = TRUE;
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
  if (!var->mutable && var->element != NULL) {
    return fail(in,
                "'%s' is an element of an ara that is a val, or that the fn "
                "gets without mut, so it can't be changed",
                name);
  }
  if (!var->mutable) {
    if (g_str_equal(var->declared_by, "for some")) {
      return fail(in,
                  "'%s' is a copy of the value inside an element, from the "
                  "'for' on line %" G_GSIZE_FORMAT
                  ", so it can't be changed; the element changes by its "
                  "index, as in 'for %s with index in some ARA' and "
                  "'index_ARA to VALUE'",
                  name, local_line(in, var->line), name);
    }
    if (g_str_equal(var->declared_by, "for")) {
      return fail(in,
                  "'%s' counts the 'for' on line %" G_GSIZE_FORMAT
                  " and can't be changed",
                  name, local_line(in, var->line));
    }
    if (g_str_equal(var->declared_by, "some")) {
      return fail(in,
                  "'%s' names the value of the 'some' on line %" G_GSIZE_FORMAT
                  " and can't be changed",
                  name, local_line(in, var->line));
    }
    return fail(in,
                "'%s' is a %s (line %" G_GSIZE_FORMAT
                ") and can't be changed; only a var can",
                name, var->declared_by, local_line(in, var->line));
  }
  var->changed = TRUE;
  if (var->holder != NULL) {
    var->holder->changed = TRUE;
  }

  CorelaValue value;
  if (!eval_expr(in, joules + 2, n - 2, &value)) {
    return FALSE;
  }
  in->body->chain_type = value_of(var)->type;
  fit_optional(value_of(var)->type, &value);
  var_put(var, &value);
  in->body->chain = var;
  in->body->chain_assign = TRUE;
  in->body->chain_line = in->line;
  trace_chain(in, "to", var);
  return TRUE;
}

static gboolean store_element(Interp *in, const gchar *name, CorelaVar *ara,
                              guint index, CorelaValue value);

static gboolean close_chain(Interp *in) {
  CorelaVar *var = in->body->chain;
  gboolean assign = in->body->chain_assign;
  CorelaVar *ara = in->body->chain_ara;
  in->body->chain = NULL;
  in->body->chain_assign = FALSE;
  in->body->chain_ara = NULL;
  // An optional var takes the value inside it, as a line of 'to' does
  if (var != NULL && assign) {
    fit_optional(in->body->chain_type, value_of(var));
  }
  if (ara != NULL) {
    in->line = in->body->chain_line;
    return store_element(in, in->body->chain_element_name, ara,
                         in->body->chain_index, *value_of(var));
  }
  if (var == NULL || !assign || value_of(var)->type == in->body->chain_type) {
    return TRUE;
  }
  in->line = in->body->chain_line;
  if (is_number(value_of(var)->type) && is_number(in->body->chain_type)) {
    return fail(in, "'%s' is %s and can't become %s; add 'then as %s'",
                var->name, type_name(in->body->chain_type),
                type_name(value_of(var)->type),
                type_info(in->body->chain_type)->suffix);
  }
  return fail(in, "'%s' is %s and can't become %s", var->name,
              type_name(in->body->chain_type), type_name(value_of(var)->type));
}

static void ara_grow(CorelaVar *ara, guint len) {
  for (guint i = ara->ara->len; i < len; i++) {
    CorelaValue none = blank_value(element_type(ara));
    ara_append(ara, &none);
  }
}

// An ara that this block can't change: a val, or a parameter without mut
static gboolean fixed_ara(Interp *in, const CorelaVar *named) {
  if (g_str_equal(named->declared_by, "ara parameter")) {
    return fail(in,
                "'%s' has no mut before it, so the fn only reads its "
                "elements; a fn that changes them has mut before it, as in "
                "'def fill_fn: value_i32, mut %s'",
                named->name, named->name);
  }
  return fail(in,
              "'%s' is a val, so its elements never change; an ara whose "
              "elements change is a var",
              named->name);
}

// Stores value in the element index of ara, named name, of the element type
// or the type inside it
static gboolean store_element(Interp *in, const gchar *name, CorelaVar *ara,
                              guint index, CorelaValue value) {
  CorelaType want = element_type(ara);
  fit_optional(want, &value);
  if (value.type != want && type_info(want)->kind != KIND_OPTIONAL) {
    return fail(in,
                "'%s' is %s, always there, so it takes %s, not %s; an ara "
                "whose elements may be none is an optional_%s_ara",
                name, type_name(want), type_name(want), type_name(value.type),
                type_info(want)->suffix);
  }
  if (value.type != want) {
    CorelaType inner = inner_of(want);
    return fail(in, "'%s' is %s, so it takes %s, %s or %s%s, not %s", name,
                type_name(want), type_name(inner), type_name(want), NONE_PREFIX,
                type_info(inner)->suffix, type_name(value.type));
  }
  if (in->checking) {
    return TRUE;
  }
  ara_grow(ara, index + 1);
  element_put(&g_array_index(ara->ara, CorelaValue, index), &value);
  if (in->trace) {
    g_autofree gchar *shown = value_to_string(&value);
    g_printerr("trace: %s = %s @ %p\n", name, shown, (void *)ara);
  }
  return TRUE;
}

// An element goes on, as a var does, on lines of then, str_add and
// shift_or: they work on a copy of its value, which the element gets when
// the chain ends
static gboolean exec_element_assign(Interp *in, gchar **joules, gsize n,
                                    CorelaVar *ara, guint index) {
  if (n < 3) {
    return fail(in, "expected '%s to VALUE'", joules[0]);
  }
  ara->changed = TRUE;
  CorelaValue value;
  if (!eval_expr(in, joules + 2, n - 2, &value)) {
    return FALSE;
  }
  // The copy keeps the leaves of a rec in the store of the body's chain_element
  CorelaVar *copy = &in->body->chain_element;
  *copy = (CorelaVar){.line = in->line,
                      .mutable = TRUE,
                      .declared_by = "element",
                      .store = copy->store,
                      .store_cap = copy->store_cap};
  value_put(&copy->value, &copy->store, &copy->store_cap, &value);
  name_copy(copy->name, joules[0], sizeof copy->name);
  in->body->chain_element_name = joules[0];
  in->body->chain = copy;
  in->body->chain_assign = FALSE;
  in->body->chain_ara = ara;
  in->body->chain_index = index;
  in->body->chain_line = in->line;
  return TRUE;
}

// Writes one value of any type to stdout, as in 'print count',
// or values as join_text joins them.
// It ends no line of its own, so a line ends with str_new_line,
// as in 'print "loaded "_str str_add name str_add str_new_line'
static gboolean exec_print(Interp *in, gchar **joules, gsize n) {
  if (n == 4 && g_str_equal(joules[1], "str_empty") &&
      g_str_equal(joules[2], "str_add")) {
    return fail(in,
                "print shows one value by itself, so 'print str_empty "
                "str_add %s' is written 'print %s'",
                joules[3], joules[3]);
  }
  CorelaValue text;
  g_autofree gchar *shown = NULL;
  if (n == 2) {
    if (!eval_expr(in, joules + 1, 1, &text)) {
      return FALSE;
    }
    if (type_info(text.type)->kind != KIND_STR) {
      shown = value_to_string(&text);
      text.s = shown;
    }
  } else if (!join_text(in, joules + 1, n - 1, "print",
                        "print \"slot \"_str str_add 3_u32 str_add "
                        "str_new_line",
                        &text)) {
    return FALSE;
  }
  // What a case prints is no output of the file
  if (!in->checking && in->expect_text == NULL && *text.s != '\0') {
    g_print("%s", text.s);
    fflush(stdout);
    in->result->line_open = !g_str_has_suffix(text.s, "\n");
    if (in->printed != NULL) {
      g_string_append(in->printed, text.s);
    }
  }
  return TRUE;
}

static gboolean exec_statement(Interp *in, gchar **joules, gsize n,
                               LineKind kind, CorelaResult *result) {
  const gchar *head = joules[0];
  // Once the check has passed, a line of to changes what its kind says,
  // a variable or an element
  if (in->checked && kind == LINE_TO) {
    return exec_assign(in, joules, n);
  }
  if (in->checked && kind == LINE_ELEMENT_TO) {
    CorelaVar *ara;
    guint index;
    gint element = element_of(in, head, &ara, &index);
    if (element == 0) {
      return exec_assign(in, joules, n);
    }
    return element > 0 && exec_element_assign(in, joules, n, ara, index);
  }
  if (n >= 2 && g_str_equal(joules[1], "to") &&
      g_str_has_suffix(head, REC_SUFFIX) && find_var(in, head) == NULL) {
    CorelaValue field;
    const gchar *holder = NULL;
    gint read = rec_field_read(in, head, &field, &holder);
    if (read < 0) {
      return FALSE;
    }
    if (read > 0) {
      return fail(in,
                  "'%s' is a field of a rec, which never changes; make a new "
                  "one with what changes, as in '%s to %s with %.*s: VALUE'",
                  head, holder, holder,
                  (int)(strlen(head) - strlen(holder) - 1), head);
    }
  }
  if (n >= 2 && g_str_equal(joules[1], "to")) {
    CorelaVar *ara;
    guint index;
    gint element = element_of(in, head, &ara, &index);
    if (element > 0 && !ara_ending(in, head)->mutable) {
      return fixed_ara(in, ara_ending(in, head));
    }
    if (element != 0) {
      return element > 0 && exec_element_assign(in, joules, n, ara, index);
    }
  }
  switch (kind) {
    case LINE_DECLARE:
      return exec_declare(in, joules, n);
    case LINE_ASSERT:
      return exec_assert(in, joules, n, result);
    case LINE_RETURN:
      return in->body->fn != NULL ? exec_fn_return(in, joules, n)
                                  : exec_return(in, joules, n, result);
    case LINE_CALL:
      return exec_call(in, joules, n);
    case LINE_PASS:
      return n == 1 || fail(in, "'pass' must be on a line of its own");
    case LINE_SLEEP:
      return exec_sleep(in, joules, n);
    case LINE_FREE:
      return exec_memory_str_free(in, joules, n);
    case LINE_PRINT:
      return exec_print(in, joules, n);
    default:
      break;
  }
  if (g_str_has_suffix(head, "_fn")) {
    return fail(in,
                "to run a fn, write 'call %s ...'; to take its value, write "
                "'val NAME to %s ...'",
                head, head);
  }
  gchar *gfx[CORELA_GFX_VALUES_MAX + 1];
  if (!gfx_named(in, &joules, &n, gfx)) {
    return FALSE;
  }
  if (g_str_equal(head, "gfx_clear")) {
    return exec_gfx_clear(in, joules, n);
  }
  if (g_str_equal(head, "gfx_draw_cube")) {
    return exec_gfx_cube(in, joules, n);
  }
  if (g_str_equal(head, "gfx_draw_rectangle")) {
    return exec_gfx_rectangle(in, joules, n);
  }
  if (g_str_equal(head, "gfx_draw_text")) {
    return exec_gfx_text(in, joules, n);
  }
  if (g_str_equal(head, "gfx_mouse_lock") ||
      g_str_equal(head, "gfx_mouse_unlock")) {
    return exec_gfx_mouse(in, joules, n);
  }
  if (g_str_equal(head, "gfx_draw_triangle")) {
    return exec_gfx_triangle(in, joules, n);
  }
  if (g_str_has_prefix(head, "gfx_next_frame")) {
    return exec_gfx_next_frame(in, joules, n);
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

// A ':' or ',' outside a str ends the word it is written against,
// and is a joule of its own, with a space after it,
// after a with, return, def or gfx_ word on its line
static gboolean split_mark(Interp *in, gchar *start, gchar *p,
                           const GPtrArray *before) {
  const gchar *example = REC_EXAMPLE;
  gboolean after_with = FALSE;
  for (guint i = 0; i < before->len; i++) {
    const gchar *word = g_ptr_array_index(before, i);
    after_with |= g_str_equal(word, "with") || g_str_equal(word, "def") ||
                  g_str_equal(word, "return") || g_str_has_prefix(word, "gfx_");
  }
  if (!after_with) {
    return fail(in, "%s", REC_MARKS);
  }
  if (p == start) {
    return fail(in, "'%c' goes right after the word before it, as in '%s'", *p,
                example);
  }
  if (p[1] != '\0' && !is_joule_space(p[1])) {
    return fail(in, "'%c' has a space after it, as in '%s'", *p, example);
  }
  return TRUE;
}

gboolean split_joules(Interp *in, gchar *p, GPtrArray *out) {
  while (*p != '\0') {
    if (is_joule_space(*p)) {
      p++;
      continue;
    }
    gchar *start = p;
    gboolean quoted = FALSE;
    while (*p != '\0' && (quoted || !is_joule_space(*p))) {
      if (!quoted && (*p == ':' || *p == ',')) {
        break;
      }
      quoted ^= *p == '"';
      p++;
    }
    if (quoted) {
      return fail(in, "unterminated string %s", start);
    }
    if (*p == ':' || *p == ',') {
      if (!split_mark(in, start, p, out)) {
        return FALSE;
      }
      const gchar *mark = *p == ':' ? REC_COLON : REC_COMMA;
      *p++ = '\0';
      g_ptr_array_add(out, start);
      g_ptr_array_add(out, (gpointer)mark);
      continue;
    }
    if (*p != '\0') {
      *p++ = '\0';
    }
    g_ptr_array_add(out, start);
  }
  return TRUE;
}

static Frame *top_frame(Interp *in) {
  return &in->body->frames[in->body->frames_len - 1];
}

static gboolean is_live(Interp *in) {
  return top_frame(in)->live && !in->body->returned;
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
    case HEAD_CAMERA:
      return "gfx_camera_3d";
  }
  g_assert_not_reached();
}

static const gchar *frame_word(FrameKind kind) {
  switch (kind) {
    case FRAME_MAIN:
      return "main";
    case FRAME_FN:
      return "def";
    case FRAME_IF:
      return "if";
    case FRAME_ELSE:
      return "else";
    case FRAME_WHILE:
      return "while";
    case FRAME_FOR:
      return "for";
    case FRAME_CAMERA:
      return "gfx_camera_3d";
  }
  g_assert_not_reached();
}

static gboolean head_takes_conditions(HeadKind kind) {
  return kind == HEAD_IF || kind == HEAD_ELSE_IF || kind == HEAD_WHILE;
}

static void begin_head(Interp *in, HeadKind kind, gsize index, gboolean live) {
  if (kind == HEAD_IF) {
    top_frame(in)->chain_ends = TRUE;
    top_frame(in)->chain_returns = TRUE;
  }
  in->body->pending = TRUE;
  in->body->head = (Head){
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
  // A bool literal is known before the program runs, so it asks nothing;
  // while true_bool runs until a break, and is the one that stays
  gboolean negated = n == 2 && g_str_equal(joules[0], "not");
  const gchar *last = joules[n - 1];
  gboolean literal = (n == 1 || negated) && (g_str_equal(last, "true_bool") ||
                                             g_str_equal(last, "false_bool"));
  if (literal && !(g_str_equal(word, "while") && n == 1 &&
                   g_str_equal(last, "true_bool"))) {
    return fail(in,
                "'%s %s%s' is known before the program runs, so it asks "
                "nothing; a condition asks what can change, as in '%s "
                "done', and 'while true_bool' runs until a break",
                word, negated ? "not " : "", last, word);
  }
  Head *h = &in->body->head;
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
    name_copy(h->binding, joules[n - 1], sizeof h->binding);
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
  if (in->checking) {
    gboolean cond;
    return !h->live || eval_cond(in, joules, n, &cond);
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
                local_line(in, follows_else));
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
      in->body->after_if_live &&
      (in->checking || (!in->body->after_if_taken && !in->body->returned));
  begin_head(in, is_else_if ? HEAD_ELSE_IF : HEAD_ELSE, index, live);
  in->body->head.chain_live = in->body->after_if_live;
  in->body->head.prior_taken = in->body->after_if_taken;
  return !is_else_if || exec_cond_line(in, "else if", joules + 2, n - 2);
}

// 'for NAME in ARA' names each element, and 'with INDEX' its index too;
// 'in some ARA' visits only the elements of an optional ara that are there
// The index of the first element from from on that is there, or the
// max_len of the ara when none is
static guint next_some(CorelaVar *ara, guint from) {
  while (from < ara->max_len &&
         !g_array_index(ara->ara, CorelaValue, from).some) {
    from++;
  }
  return from;
}

static gboolean begin_each(Interp *in, gchar **joules, gsize n, gsize index,
                           gboolean live) {
  gboolean with = n >= 6 && g_str_equal(joules[2], "with");
  gsize at = with ? 4 : 2;
  gboolean some = n == at + 3 && g_str_equal(joules[at + 1], "some");
  if (!g_str_equal(joules[at], "in") || n != at + (some ? 3 : 2)) {
    return fail(in,
                "expected 'for NAME in ARA', 'for NAME with INDEX in ARA' or "
                "'for NAME with INDEX in some ARA', as in 'for flag with "
                "index in flags_ara'");
  }
  begin_head(in, HEAD_FOR, index, live);
  if (!live) {
    return TRUE;
  }
  Head *h = &in->body->head;
  h->each = find_ara(in, joules[n - 1]);
  const CorelaVar *named = find_var(in, joules[n - 1]);
  h->each_fixed = named != NULL && !named->mutable;
  if (h->each == NULL || !check_new_name(in, joules[1], "variable") ||
      (with && !check_new_name(in, joules[3], "variable"))) {
    return FALSE;
  }
  if (with && g_str_equal(joules[1], joules[3])) {
    return fail(in, "'%s' can't name both the element and its index",
                joules[1]);
  }
  if (some && !is_optional_ara(h->each)) {
    return fail(in,
                "'in some' visits the elements of an optional ara that are "
                "there, but '%s' holds %s elements, which are always there; "
                "it needs no some, as in 'for %s in %s'",
                joules[n - 1], type_info(element_type(h->each))->suffix,
                joules[1], joules[n - 1]);
  }
  h->each_some = some;
  name_copy(h->element, joules[1], sizeof h->element);
  name_copy(h->counter, with ? joules[3] : "", sizeof h->counter);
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
  if (!check_new_name(in, joules[1], "variable")) {
    return FALSE;
  }
  name_copy(in->body->head.counter, joules[1], sizeof in->body->head.counter);
  Head *h = &in->body->head;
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
  Head *h = &in->body->head;
  // The check pass goes into every block once, whatever its condition
  gboolean cond = in->checking || h->any || h->all;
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
          (!check_new_name(in, h->binding, "variable") ||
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
      if (h->live && h->each != NULL) {
        ara_grow(h->each, in->checking ? 1 : h->each->max_len);
        if (h->each_some && !in->checking) {
          h->start.u = next_some(h->each, h->start.u);
        }
      }
      frame.live =
          h->live && (in->checking || compare_numbers(&h->start, &h->end) < 0);
      frame.end = h->end;
      if (frame.live) {
        if (push_var(in, h->counter, h->line, &h->start, FALSE, "for") ==
            NULL) {
          return FALSE;
        }
        if (h->each != NULL) {
          CorelaValue *first =
              &g_array_index(h->each->ara, CorelaValue, h->start.u);
          CorelaValue inner = *first;
          if (h->each_some) {
            inner = in->checking ? blank_value(inner_of(first->type))
                                 : some_inner(first);
          }
          CorelaVar *element = push_var(in, h->element, h->line, &inner,
                                        !h->each_fixed && !h->each_some,
                                        h->each_some ? "for some" : "for");
          if (element == NULL) {
            return FALSE;
          }
          if (!h->each_some) {
            element->element = first;
            element->holder = h->each;
          }
          frame.each = h->each;
          frame.each_some = h->each_some;
        }
        frame.stack_mark = in->stack_len;
        frame.counter_declared = TRUE;
      }
      break;
    case HEAD_CAMERA:
      // The block runs once, and the camera is open until its do
      frame.kind = FRAME_CAMERA;
      frame.live = h->live;
      frame.camera = h->live && !in->checking;
      in->camera = in->camera || frame.camera;
      break;
  }
  if (in->trace && h->live) {
    g_printerr("trace: %s (line %" G_GSIZE_FORMAT ") -> %s\n",
               head_word(h->kind), local_line(in, frame.line),
               frame.live ? "true" : "false");
  }
  frame_push(in->body, &frame);
  in->body->pending = FALSE;
  return TRUE;
}

static void close_scope(Interp *in, guint mark, guint heap_mark) {
  free_heap(in, heap_mark);
  for (guint i = mark; i < in->stack_len; i++) {
    out_of_scope(in, in->stack[i].name);
  }
  in->stack_len = mark;
}

static void pop_frame(Interp *in) { in->body->frames_len--; }

static gboolean exec_leave(Interp *in, const gchar *word, gsize n,
                           gboolean live) {
  if (n != 1) {
    return fail(in, "'%s' must be on a line of its own", word);
  }
  guint loop = in->body->frames_len - 1;
  for (;; loop--) {
    FrameKind kind = in->body->frames[loop].kind;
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
  if (in->checking) {
    end_block(in, FALSE);
    return TRUE;
  }
  for (guint f = loop; f < in->body->frames_len; f++) {
    in->body->frames[f].live = FALSE;
  }
  Frame *target = &in->body->frames[loop];
  target->leave = g_str_equal(word, "break") ? LEAVE_BREAK : LEAVE_CONTINUE;
  if (in->trace) {
    g_printerr("trace: %s (%s on line %" G_GSIZE_FORMAT ")\n", word,
               frame_word(target->kind), local_line(in, target->line));
  }
  return TRUE;
}

static gsize close_block(Interp *in, gsize index) {
  Frame frame = *top_frame(in);
  gboolean again = !in->checking &&
                   (frame.live || frame.leave == LEAVE_CONTINUE) &&
                   !in->body->returned;
  switch (frame.kind) {
    case FRAME_MAIN:
    case FRAME_FN:
      g_assert_not_reached();
    case FRAME_IF:
      close_scope(in, frame.stack_mark, frame.heap_mark);
      pop_frame(in);
      top_frame(in)->chain_ends &= frame.ends;
      top_frame(in)->chain_returns &= frame.returns;
      in->body->after_if = TRUE;
      in->body->after_if_live = frame.chain_live;
      in->body->after_if_taken = frame.chain_taken;
      return index;
    case FRAME_ELSE: {
      close_scope(in, frame.stack_mark, frame.heap_mark);
      pop_frame(in);
      // When every block of an if, else if and else ends, so does the block
      // that holds them
      Frame *parent = top_frame(in);
      parent->ends = parent->ends || (parent->chain_ends && frame.ends);
      parent->returns =
          parent->returns || (parent->chain_returns && frame.returns);
      in->body->after_else_line = frame.line;
      return index;
    }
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
        if (frame.each_some) {
          next.u = next_some(frame.each, next.u);
        }
        counter->value = next;
        if (compare_numbers(&next, &frame.end) < 0) {
          if (frame.each != NULL) {
            CorelaValue *at =
                &g_array_index(frame.each->ara, CorelaValue, next.u);
            CorelaVar *element = &in->stack[frame.stack_mark - 1];
            if (frame.each_some) {
              element->value = some_inner(at);
            } else {
              element->element = at;
            }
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
    case FRAME_CAMERA: {
      close_scope(in, frame.stack_mark, frame.heap_mark);
      pop_frame(in);
      if (frame.camera) {
        in->camera = FALSE;
      }
      // The block always runs, so when it ends, so does the block around it
      Frame *parent = top_frame(in);
      parent->ends = parent->ends || frame.ends;
      parent->returns = parent->returns || frame.returns;
      return index;
    }
  }
  g_assert_not_reached();
}

// The var declared first among those from the marks on that no line changes,
// which is a val, or a parameter with mut that the fn never changes,
// which goes without it,
// as the block that declared them ends in the check pass
static gboolean check_changed(Interp *in, guint stack_mark, guint heap_mark) {
  const CorelaVar *first = NULL;
  for (guint i = stack_mark; i < in->stack_len + in->heap->len - heap_mark;
       i++) {
    const CorelaVar *var =
        i < in->stack_len
            ? &in->stack[i]
            : g_ptr_array_index(in->heap, heap_mark + i - in->stack_len);
    gboolean declared = g_strcmp0(var->declared_by, "var") == 0 ||
                        g_strcmp0(var->declared_by, "mut parameter") == 0;
    // A change to an element of a parameter reaches the caller's ara,
    // which the parameter points to
    gboolean changed =
        var->changed || (var->target != NULL && var->target->changed);
    if (declared && !changed && var->name[0] != '\0' &&
        !g_str_has_prefix(var->name, UNE_PREFIX) &&
        (first == NULL || var->line < first->line)) {
      first = var;
    }
  }
  if (first == NULL) {
    return TRUE;
  }
  in->line = first->line;
  if (g_str_equal(first->declared_by, "mut parameter")) {
    g_autofree gchar *mut = g_strconcat("mut ", first->name, NULL);
    g_autofree gchar *line = g_strstrip(g_strdup(in->lines[first->line - 1]));
    gchar *at = strstr(line, mut);
    while (at != NULL && at[strlen(mut)] != ',' && at[strlen(mut)] != ' ' &&
           at[strlen(mut)] != '\0') {
      at = strstr(at + 1, mut);
    }
    if (at != NULL) {
      memmove(at, at + strlen("mut "), strlen(at + strlen("mut ")) + 1);
    }
    return fail(in,
                "'%s' never changes, so the fn only reads it, and it goes "
                "without mut, as in '%s'",
                first->name, line);
  }
  if (first->ara != NULL) {
    return fail(in,
                "'%s' never changes, so it is a val, with its elements after "
                "with, as in 'val %s to u32_ara with 2_u32 3_u32'",
                first->name, first->name);
  }
  g_autofree gchar *line = g_strstrip(g_strdup(in->lines[first->line - 1]));
  return fail(in, "'%s' never changes, so it is a val, as in 'val%s'",
              first->name, line + strlen("var"));
}

// The unread variable declared first among those from the marks on, which the
// check pass reports as the block that declared them ends
static gboolean check_read(Interp *in, guint stack_mark, guint heap_mark) {
  const CorelaVar *first = NULL;
  for (guint i = stack_mark; i < in->stack_len + in->heap->len - heap_mark;
       i++) {
    const CorelaVar *var =
        i < in->stack_len
            ? &in->stack[i]
            : g_ptr_array_index(in->heap, heap_mark + i - in->stack_len);
    // A for ... in counts with a variable of no name, which no line reads
    if (!var->read && var->name[0] != '\0' &&
        !g_str_has_prefix(var->name, UNE_PREFIX) &&
        (first == NULL || var->line < first->line)) {
      first = var;
    }
  }
  if (first == NULL) {
    return check_changed(in, stack_mark, heap_mark);
  }
  in->line = first->line;
  if (g_str_has_suffix(first->declared_by, "parameter")) {
    return fail(in,
                "parameter '%s' is never read; a name that starts with %s can "
                "go unread, as in %s%s",
                first->name, UNE_PREFIX, UNE_PREFIX, first->name);
  }
  return fail(in,
              "'%s' is never read; a name that starts with %s can go unread, "
              "as in %s%s",
              first->name, UNE_PREFIX, UNE_PREFIX, first->name);
}

// The variables of the block that its do ends, for check_read
static gboolean check_block_read(Interp *in) {
  const Frame *frame = top_frame(in);
  guint mark = frame->stack_mark;
  if (frame->counter_declared) {
    mark -= frame->each != NULL ? 2 : 1;
  }
  return check_read(in, mark, frame->heap_mark);
}

gboolean is_code(const gchar *line) {
  return line[0] != '\0' && (line[0] != '/' || line[1] != '/');
}

static gboolean fn_only_check(Interp *in, const gchar *head, gchar **joules,
                              gsize n) {
  if (g_str_equal(head, "def")) {
    return fail(in,
                "'def' can't appear inside the '%s' block; a fn is defined at "
                "the top level",
                in->body->name);
  }
  if (g_str_equal(head, "pub")) {
    return fail(in,
                "'pub' can't appear inside the '%s' block; it goes before a "
                "def, rec or val at the top level",
                in->body->name);
  }
  if (is_reader(head)) {
    return fail(in,
                "'%s' can't appear inside the '%s' block; it reads a file at "
                "the top level",
                head, in->body->name);
  }
  if (in->body->fn == NULL) {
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

// A return on the last line of a body leaves nothing early:
// a fn that returns nothing ends there anyway,
// and main or gfx_main with exit_success
static gboolean check_last_return(Interp *in, gsize do_index) {
  gsize j = do_index;
  while (j > 0 && !is_code(in->lines[j - 1])) {
    j--;
  }
  if (j == 0) {
    return TRUE;
  }
  const gchar *last = in->lines[j - 1];
  if (!g_str_has_prefix(last, "return") ||
      (last[6] != '\0' && !g_ascii_isspace(last[6]))) {
    return TRUE;
  }
  g_autofree gchar *rest = g_strstrip(g_strdup(last + 6));
  gboolean fn_end =
      in->body->fn != NULL && in->body->fn->rets->len == 0 && rest[0] == '\0';
  gboolean main_end = in->body->fn == NULL && g_str_equal(rest, "exit_success");
  if (!fn_end && !main_end) {
    return TRUE;
  }
  in->line = j;
  if (fn_end) {
    return fail(in,
                "'%s' ends at its 'do' anyway, so the return before it goes; "
                "a return leaves early, as in 'if done', 'di', 'return', "
                "'do'",
                in->body->name);
  }
  return fail(in,
              "%s ends with exit_success at its 'do' anyway, so 'return "
              "exit_success' before it goes; a return leaves early, as in "
              "'if done', 'di', 'return exit_success', 'do'",
              in->body->name);
}

gboolean walk_body(Interp *in, gsize di_index, gsize *end) {
  gboolean watch = !in->checking && in->host != NULL && in->result->gfx_main;
  // The check pass found the do of each body, which ends the walk
  for (gsize i = di_index + 1; in->checked || same_source(in, i, di_index);
       i++) {
    in->line = i + 1;
    // Closing the window of gfx_main ends the program, at any line
    if (watch && in->host->closed()) {
      in->window_closed = TRUE;
      return FALSE;
    }
    if (!is_code(in->lines[i])) {
      continue;
    }
    // The recs a line makes live until it ends, unless it stores them
    in->scratch_len = in->body->scratch_base;

    LineJoules *line = line_joules(in, i);
    if (line == NULL) {
      return FALSE;
    }
    in->body->now = line;
    gchar **joules = (gchar **)line->joules->pdata;
    gsize n = line->joules->len;
    const gchar *head = joules[0];
    LineKind kind = line->kind;
    gboolean block_joule =
        kind == LINE_DI || kind == LINE_DO || kind == LINE_BLOCK;

    if (block_joule && n != 1) {
      return fail(in, "'%s' must be on a line of its own", head);
    }

    gboolean continuation =
        kind == LINE_THEN || kind == LINE_SHIFT_OR || kind == LINE_STR_ADD;
    if (!continuation && !close_chain(in)) {
      return FALSE;
    }

    gboolean follows_if = in->body->after_if;
    gsize follows_else = in->body->after_else_line;
    in->body->after_if = FALSE;
    in->body->after_else_line = 0;

    gboolean cond_word = kind == LINE_AND || kind == LINE_OR;

    if (in->body->pending) {
      if (cond_word && head_takes_conditions(in->body->head.kind)) {
        if (!exec_cond_line(in, head, joules + 1, n - 1)) {
          return FALSE;
        }
        continue;
      }
      if (kind != LINE_DI) {
        if (head_takes_conditions(in->body->head.kind)) {
          return fail(in,
                      "expected 'and', 'or' or 'di' after '%s' (line "
                      "%" G_GSIZE_FORMAT "), got '%s'",
                      head_word(in->body->head.kind),
                      local_line(in, in->body->head.line), head);
        }
        return fail(
            in, "expected 'di' after '%s' (line %" G_GSIZE_FORMAT "), got '%s'",
            head_word(in->body->head.kind), local_line(in, in->body->head.line),
            head);
      }
      if (!open_block(in, i)) {
        return FALSE;
      }
      continue;
    }

    if (kind == LINE_DO) {
      if (in->body->frames_len > 1) {
        if (in->checking && !check_block_read(in)) {
          return FALSE;
        }
        i = close_block(in, i);
        continue;
      }
      if (in->checking && !check_last_return(in, i)) {
        return FALSE;
      }
      *end = i;
      return TRUE;
    }
    if (in->checking && top_frame(in)->ends && !continuation &&
        kind != LINE_ELSE) {
      if (top_frame(in)->returns) {
        return fail(in,
                    "this line is never reached, as the lines before it "
                    "always return");
      }
      return fail(in,
                  "this line is never reached, as the lines before it always "
                  "break, continue or return");
    }
    if (kind == LINE_DI) {
      return fail(in,
                  "'di' must follow 'main', 'gfx_main', 'def', 'if', 'else', "
                  "'while', 'for' or 'gfx_camera_3d'");
    }
    if (block_joule) {
      return fail(in,
                  "'%s' can't appear inside the '%s' block (only if, else, "
                  "while, for and gfx_camera_3d blocks nest)",
                  head, in->body->name);
    }
    if ((kind == LINE_DEF || kind == LINE_PUB || kind == LINE_READER ||
         kind == LINE_RETURN) &&
        !fn_only_check(in, head, joules, n)) {
      return FALSE;
    }
    if (cond_word) {
      return fail(in,
                  "'%s' must follow an 'if', 'else if' or 'while' line (or "
                  "another 'and' or 'or')",
                  head);
    }
    if (kind == LINE_IF || kind == LINE_WHILE) {
      begin_head(in, kind == LINE_IF ? HEAD_IF : HEAD_WHILE, i, is_live(in));
      if (!exec_cond_line(in, head, joules + 1, n - 1)) {
        return FALSE;
      }
      continue;
    }
    if (kind == LINE_ELSE) {
      if (!begin_else(in, joules, n, i, follows_if, follows_else)) {
        return FALSE;
      }
      continue;
    }
    if (kind == LINE_FOR) {
      if (!begin_for(in, joules, n, i, is_live(in))) {
        return FALSE;
      }
      continue;
    }
    if (kind == LINE_CAMERA) {
      begin_head(in, HEAD_CAMERA, i, is_live(in));
      gchar *gfx[CORELA_GFX_VALUES_MAX + 1];
      gchar **values = joules;
      gsize count = n;
      if (!gfx_named(in, &values, &count, gfx) ||
          !begin_camera(in, values, count)) {
        return FALSE;
      }
      continue;
    }

    if (kind == LINE_BREAK || kind == LINE_CONTINUE) {
      if (!exec_leave(in, head, n, is_live(in))) {
        return FALSE;
      }
      continue;
    }

    if (!is_live(in)) {
      continue;
    }

    gboolean ok;
    if (kind == LINE_THEN) {
      ok = exec_then(in, joules, n);
    } else if (kind == LINE_SHIFT_OR) {
      ok = exec_shift_or(in, joules, n);
    } else if (kind == LINE_STR_ADD) {
      ok = exec_str_add(in, joules, n);
    } else {
      ok = exec_statement(in, joules, n, kind, in->result);
    }
    if (!ok) {
      return FALSE;
    }
  }

  if (in->body->pending) {
    in->line = in->body->head.line;
    return fail(in, "'%s' has no 'di'", head_word(in->body->head.kind));
  }
  Frame *top = top_frame(in);
  in->line = top->line;
  return fail(
      in, "'%s' block has no closing 'do'",
      in->body->frames_len == 1 ? in->body->name : frame_word(top->kind));
}

// Checks one fn, or main, as the check pass does: parameters that no call has
// given yet,
// and on their own heap what a parameter that is an ara points to
static gboolean check_body(Interp *in, const Fn *fn, gsize line,
                           gsize di_index) {
  guint stack_mark = in->stack_len;
  guint heap_mark = in->heap->len;
  guint want = fn != NULL ? fn->params->len : 0;
  guint rets = fn != NULL ? fn->rets->len : 0;
  g_autofree CorelaValue *values = g_new0(CorelaValue, MAX(want, 1));
  g_autofree CorelaVar **targets = g_new0(CorelaVar *, MAX(want, 1));
  g_autofree CorelaValue *results = g_new0(CorelaValue, MAX(rets, 1));
  for (guint p = 0; p < want; p++) {
    const Slot *slot = &g_array_index(fn->params, Slot, p);
    values[p] = blank_value(slot->type);
    if (slot->by == NULL) {
      continue;
    }
    CorelaVar *target = g_new0(CorelaVar, 1);
    g_ptr_array_add(in->heap, target);
    target->line = fn->line;
    target->value = values[p];
    target->mutable = g_str_equal(slot->by, "mut");
    target->declared_by = target->mutable ? "var" : "val";
    // A slot with a by is an ara
    target->ara = g_array_new(FALSE, TRUE, sizeof(CorelaValue));
    targets[p] = target;
  }

  const gchar *name = fn != NULL             ? fn->name
                      : in->result->gfx_main ? "gfx_main"
                                             : "main";
  body_open(in, name, fn, fn != NULL ? FRAME_FN : FRAME_MAIN, line, TRUE);
  in->body->results = results;
  gsize end = 0;
  gboolean ok = (fn == NULL || push_params(in, fn, values, targets)) &&
                walk_body(in, di_index, &end);
  if (ok && rets > 0 && !in->body->frames[0].returns) {
    in->line = end + 1;
    g_autofree gchar *names = slot_names(fn->rets);
    ok = fail(in, "'%s' can reach its 'do' without returning %s", fn->name,
              names);
  }
  ok = ok && check_read(in, in->body->stack_base, in->body->heap_mark);
  free_heap(in, in->body->heap_mark);
  body_close(in);
  g_ptr_array_set_size(in->heap, heap_mark);
  in->stack_len = stack_mark;
  return ok;
}

// The check pass: before main runs, every fn and main are checked once,
// each of their blocks too, whatever its condition,
// and then every fn has to be called
gboolean check_program(Interp *in, gsize main_di, gsize main_line) {
  gboolean trace = in->trace;
  in->trace = FALSE;
  in->checking = TRUE;
  gboolean main_checked = FALSE;
  gboolean ok = TRUE;
  for (guint f = 0; ok && f <= in->fns->len; f++) {
    const Fn *fn = f < in->fns->len ? g_ptr_array_index(in->fns, f) : NULL;
    if (!main_checked && (fn == NULL || fn->line > main_line)) {
      main_checked = TRUE;
      ok = check_body(in, NULL, main_line, main_di);
    }
    if (ok && fn != NULL) {
      ok = check_body(in, fn, fn->line, fn->di_index);
    }
  }
  for (guint f = 0; ok && f < in->fns->len; f++) {
    const Fn *fn = g_ptr_array_index(in->fns, f);
    if (!fn->called && !g_str_has_prefix(fn->name, UNE_PREFIX)) {
      in->line = fn->line;
      ok = fail(in,
                "'%s' is never called; a name that starts with %s can go "
                "uncalled, as in %s%s",
                fn->name, UNE_PREFIX, UNE_PREFIX, fn->name);
    }
  }
  in->checking = FALSE;
  in->checked = ok;
  in->trace = trace;
  return ok;
}

// A window is as big as [gfx] of regina.ini says
static gboolean check_gfx(Interp *in, gsize main_line) {
  if (!in->result->gfx_main || in->has_gfx) {
    return TRUE;
  }
  in->line = main_line;
  return fail(in,
              "gfx_main opens a window as big as [gfx] of regina.ini says, "
              "and it has no [gfx], as in [gfx] with width = 512_u32 and "
              "height = 288_u32");
}

// The window keeps its own reference to each font it shows
static void fonts_free(Interp *in) {
  for (guint f = 0; f < in->window.fonts; f++) {
    g_bytes_unref(in->window.font_data[f]);
  }
  in->window.fonts = 0;
}

// The leaves of recs that the stack, the top level and the lines kept,
// and the recs themselves, go with the program
static gboolean run_end(Interp *in, gboolean ok) {
  for (guint i = 0; i < CORELA_STACK_SLOTS; i++) {
    g_free(in->stack[i].store);
  }
  g_free(in->scratch);
  g_array_set_size(in->top_vals, 0);
  rec_registry_use(NULL);
  return ok;
}

static gboolean run_program(const gchar *path, const gchar *source,
                            gsize length, const CorelaHost *host,
                            const ExpectCase *expect, gboolean cases,
                            CorelaResult *result) {
  g_autofree CorelaVar *stack = g_new0(CorelaVar, CORELA_STACK_SLOTS);
  g_autoptr(GPtrArray) heap = g_ptr_array_new_with_free_func(heap_var_free);
  g_autoptr(GPtrArray) fns = g_ptr_array_new_with_free_func(fn_free);
  g_autoptr(GPtrArray) recs = g_ptr_array_new_with_free_func(rec_free);
  g_autoptr(GHashTable) strings =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr(GPtrArray) lines = g_ptr_array_new_with_free_func(g_free);
  g_autoptr(GPtrArray) line_joules = line_joules_new();
  g_autoptr(GPtrArray) bodies = bodies_new();
  g_autoptr(GHashTable) mono =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  g_autoptr(GArray) top_vals = g_array_new(FALSE, FALSE, sizeof(TopVal));
  g_array_set_clear_func(top_vals, top_val_clear);
  g_autoptr(GArray) top_val_lines = g_array_new(FALSE, FALSE, sizeof(gsize));
  g_autoptr(GHashTable) actions =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr(GArray) draws = g_array_new(FALSE, FALSE, sizeof(CorelaDraw));
  g_autoptr(GString) text = g_string_new(NULL);
  g_autoptr(GHashTable) fonts =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

  *result = (CorelaResult){0};
  Interp in = {
      .path = path,
      .expect_at = expect != NULL ? expect->line : 0,
      .expect_text = expect != NULL ? g_strdup(expect->text) : NULL,
      .cases = cases,
      .trace = g_getenv("CORELA_TRACE") != NULL,
      .result = result,
      .host = host,
      .stack = stack,
      .heap = heap,
      .strings = strings,
      .line_joules = line_joules,
      .bodies = bodies,
      .body = g_ptr_array_index(bodies, 0),
      .fns = fns,
      .recs = recs,
      .mono = mono,
      .actions = actions,
      .top_vals = top_vals,
      .top_val_lines = top_val_lines,
      .fonts = fonts,
      .scene = {.background = CORELA_BACKGROUND, .draws = draws, .text = text},
  };

  gsize main_di = 0, main_line = 0, end = 0;
  rec_registry_use(recs);
  if (!check_text(&in, path, source, length)) {
    return run_end(&in, FALSE);
  }
  gboolean scanned = ini_step(&in) && read_sources(&in, source, lines) &&
                     lega_step(&in) && scan_recs(&in) &&
                     scan_program(&in, &main_di, &main_line);
  // A file of only cases has no program to run
  if (scanned && main_line == 0) {
    sources_free(&in);
    fonts_free(&in);
    return run_end(&in, TRUE);
  }
  if (!scanned || !eval_top_vals(&in) || !eval_expected_output(&in) ||
      !check_fns_visible(&in) || !check_gfx(&in, main_line) ||
      !check_program(&in, main_di, main_line) || !check_top_vals_read(&in) ||
      !check_recs_used(&in)) {
    g_free(in.expected_output.text);
    sources_free(&in);
    fonts_free(&in);
    return run_end(&in, expect_end(&in, FALSE));
  }
  if (result->gfx_main && host != NULL) {
    host->open(&in.window);
  }
  body_open(&in, result->gfx_main ? "gfx_main" : "main", NULL, FRAME_MAIN,
            main_line, TRUE);
  gboolean ok = walk_body(&in, main_di, &end);
  free_heap(&in, 0);
  body_close(&in);
  if (in.printed != NULL && (ok || in.assert_stopped || in.window_closed)) {
    check_expected_output(&in);
  }
  if (in.printed != NULL) {
    g_string_free(in.printed, TRUE);
  }
  g_free(in.expected_output.text);
  sources_free(&in);
  fonts_free(&in);
  return run_end(&in,
                 expect_end(&in, ok || in.assert_stopped || in.window_closed));
}

// A case runs with no window: its first gfx_next_frame ends it,
// as closing the window would, and sleep_ms doesn't wait
static void headless_open(const CorelaWindow *window) { (void)window; }

static void headless_show_frame(const CorelaScene *scene) { (void)scene; }

static gboolean headless_next_frame(CorelaInput *input) {
  (void)input;
  return FALSE;
}

static gboolean headless_sleep(guint32 ms) {
  (void)ms;
  return TRUE;
}

static gboolean headless_closed(void) { return FALSE; }

static gfloat headless_text_width(const CorelaWindow *window, guint font,
                                  gfloat size, const gchar *text) {
  (void)window;
  (void)font;
  (void)size;
  (void)text;
  return 0.0f;
}

static const CorelaHost HEADLESS = {
    .open = headless_open,
    .show_frame = headless_show_frame,
    .next_frame = headless_next_frame,
    .sleep = headless_sleep,
    .closed = headless_closed,
    .text_width = headless_text_width,
};

// The cases of the file run first, each a program of its own,
// and each an assert that passes when its program fails
// as its expect_fail says; then the program of the file runs, if it has one
gboolean corela_run(const gchar *path, const gchar *source, gsize length,
                    const CorelaHost *host, CorelaResult *result) {
  *result = (CorelaResult){0};
  Interp in = {.path = path, .result = result};
  g_autoptr(GPtrArray) cases = g_ptr_array_new_with_free_func(expect_case_free);
  g_autofree gchar *outer = NULL;
  if (!check_text(&in, path, source, length) ||
      !split_cases(&in, source, &outer, cases)) {
    return FALSE;
  }
  guint passed = 0;
  for (guint i = 0; i < cases->len; i++) {
    const ExpectCase *c = g_ptr_array_index(cases, i);
    CorelaResult own;
    passed += run_program(path, c->source, strlen(c->source), &HEADLESS, c,
                          FALSE, &own);
  }
  gboolean ok = run_program(path, outer, strlen(outer), host, NULL,
                            cases->len > 0, result);
  result->asserts_total += cases->len;
  result->asserts_passed += passed;
  return ok;
}
