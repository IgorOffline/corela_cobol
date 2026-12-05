#include "corela_interp.h"

// The recs of the program, which type_info finds a type of a rec in
static GPtrArray *registry;

void rec_registry_use(GPtrArray *recs) { registry = recs; }

void rec_free(gpointer p) {
  RecType *rt = p;
  g_array_unref(rt->fields);
  g_free(rt->blank);
  g_free(rt);
}

guint type_count(void) {
  return CORELA_TYPE_BUILTIN_COUNT + (registry != NULL ? 2 * registry->len : 0);
}

// The rec of a type of a rec or of its optional, and NULL for any other
RecType *rec_type(CorelaType type) {
  if ((guint)type < CORELA_TYPE_BUILTIN_COUNT || registry == NULL) {
    return NULL;
  }
  guint k = ((guint)type - CORELA_TYPE_BUILTIN_COUNT) / 2;
  return k < registry->len ? g_ptr_array_index(registry, k) : NULL;
}

const TypeInfo *type_info(CorelaType type) {
  if ((guint)type < CORELA_TYPE_BUILTIN_COUNT) {
    return &builtin_types[type];
  }
  RecType *rt = rec_type(type);
  g_assert(rt != NULL);
  return type == rt->type ? &rt->info : &rt->optional_info;
}

gboolean is_rec(CorelaType type) { return type_info(type)->kind == KIND_REC; }

// The type a word names: bolt_rec, or optional_bolt_rec for its optional
gboolean rec_word(const gchar *word, CorelaType *out) {
  for (guint k = 0; registry != NULL && k < registry->len; k++) {
    RecType *rt = g_ptr_array_index(registry, k);
    if (g_str_equal(word, rt->word) || g_str_equal(word, rt->optional_word)) {
      *out = g_str_equal(word, rt->word) ? rt->type : rt->type + 1;
      return TRUE;
    }
  }
  return FALSE;
}

static const gchar *article(const gchar *word) {
  return strchr("aeiou", word[0]) != NULL ? "an" : "a";
}

RecType *rec_new(Interp *in, const gchar *name, gboolean pub) {
  RecType *rt = g_new0(RecType, 1);
  g_strlcpy(rt->name, name, sizeof rt->name);
  g_snprintf(rt->word, sizeof rt->word, "%s%s", name, REC_SUFFIX);
  g_snprintf(rt->optional_word, sizeof rt->optional_word, "optional_%s",
             rt->word);
  g_snprintf(rt->a_word, sizeof rt->a_word, "%s %s", article(rt->word),
             rt->word);
  g_snprintf(rt->an_optional_word, sizeof rt->an_optional_word, "an %s",
             rt->optional_word);
  rt->info = (TypeInfo){rt->word, rt->a_word, KIND_REC};
  rt->optional_info =
      (TypeInfo){rt->optional_word, rt->an_optional_word, KIND_OPTIONAL};
  rt->type = (CorelaType)(CORELA_TYPE_BUILTIN_COUNT + 2 * in->recs->len);
  rt->fields = g_array_new(FALSE, FALSE, sizeof(RecField));
  rt->line = in->line;
  rt->scope = scope_at(in, in->line);
  rt->pub = pub;
  g_ptr_array_add(in->recs, rt);
  return rt;
}

// The leaves a field of type takes in a rec
static guint field_leaves(CorelaType type) {
  RecType *sub = rec_type(type);
  if (sub == NULL) {
    return 1;
  }
  return is_rec(type) ? sub->leaves : sub->leaves + 1;
}

// The value of field f of rec, whose leaves it points into
CorelaValue rec_field_get(const CorelaValue *rec, const RecField *f) {
  CorelaValue *at = rec->r + f->offset;
  if (rec_type(f->type) == NULL) {
    return *at;
  }
  if (is_rec(f->type)) {
    return (CorelaValue){.type = f->type, .r = at};
  }
  return (CorelaValue){.type = f->type, .some = at->some, .r = at + 1};
}

static void rec_field_set(CorelaValue *leaves, const RecField *f,
                          const CorelaValue *v) {
  CorelaValue *at = leaves + f->offset;
  RecType *sub = rec_type(f->type);
  if (sub == NULL) {
    *at = *v;
    return;
  }
  gboolean there = TRUE;
  if (!is_rec(f->type)) {
    *at = (CorelaValue){.type = f->type, .some = v->some};
    at++;
    there = v->some;
  }
  const CorelaValue *from = there && v->r != NULL ? v->r : sub->blank;
  memmove(at, from, sub->leaves * sizeof *at);
}

// Lays out the leaves of rt and of the recs in its fields,
// and makes its blank; a rec that holds itself,
// through its fields, would never end
gboolean rec_lay_out(Interp *in, RecType *rt) {
  if (rt->layout == 2) {
    return TRUE;
  }
  if (rt->layout == 1) {
    in->line = rt->line;
    return fail(in,
                "%s holds itself, through its fields, so it would never end; "
                "a rec holds other recs, as in 'spot_place_rec'",
                rt->word);
  }
  rt->layout = 1;
  guint offset = 0;
  for (guint i = 0; i < rt->fields->len; i++) {
    RecField *f = &g_array_index(rt->fields, RecField, i);
    RecType *sub = rec_type(f->type);
    if (sub != NULL && !rec_lay_out(in, sub)) {
      return FALSE;
    }
    f->offset = offset;
    offset += field_leaves(f->type);
  }
  if (offset > CORELA_REC_LEAVES_MAX) {
    in->line = rt->line;
    return fail(in,
                "%s holds %u values, with those of the recs in it, and a rec "
                "holds at most %d",
                rt->word, offset, CORELA_REC_LEAVES_MAX);
  }
  rt->leaves = offset;
  rt->blank = g_new0(CorelaValue, offset);
  for (guint i = 0; i < rt->fields->len; i++) {
    const RecField *f = &g_array_index(rt->fields, RecField, i);
    CorelaValue blank = blank_value(f->type);
    rec_field_set(rt->blank, f, &blank);
  }
  rt->layout = 2;
  return TRUE;
}

// Puts src in *dst, and the leaves of a rec in *store, which grows to fit
void value_put(CorelaValue *dst, CorelaValue **store, guint *cap,
               const CorelaValue *src) {
  RecType *rt = rec_type(src->type);
  if (rt == NULL) {
    *dst = *src;
    return;
  }
  const CorelaValue *from = src->r != NULL ? src->r : rt->blank;
  CorelaValue copy = *src;
  if (*cap < rt->leaves) {
    CorelaValue *bigger = g_new(CorelaValue, rt->leaves);
    memcpy(bigger, from, rt->leaves * sizeof *bigger);
    g_free(*store);
    *store = bigger;
    *cap = rt->leaves;
  } else {
    memmove(*store, from, rt->leaves * sizeof **store);
  }
  *dst = copy;
  dst->r = *store;
}

// An element of an ara of recs keeps its leaves in its row of the ara
void element_put(CorelaValue *element, const CorelaValue *v) {
  RecType *rt = rec_type(v->type);
  if (rt == NULL) {
    *element = *v;
    return;
  }
  CorelaValue *row = element->r;
  memmove(row, v->r != NULL ? v->r : rt->blank, rt->leaves * sizeof *row);
  *element = *v;
  element->r = row;
}

void var_put(CorelaVar *var, const CorelaValue *v) {
  if (var->element != NULL) {
    element_put(var->element, v);
    return;
  }
  CorelaVar *owner = var->target != NULL ? var->target : var;
  value_put(&owner->value, &owner->store, &owner->store_cap, v);
}

// A copy of the leaves of v in the scratch of this line,
// which changes without changing the rec it came from
gboolean to_scratch(Interp *in, CorelaValue *v) {
  RecType *rt = rec_type(v->type);
  if (rt == NULL) {
    return TRUE;
  }
  if (in->scratch == NULL) {
    in->scratch = g_new(CorelaValue, CORELA_SCRATCH_LEAVES);
  }
  if (in->scratch_len + rt->leaves > CORELA_SCRATCH_LEAVES) {
    return fail(in,
                "the recs that lines being run make hold more than %d values "
                "at once; does a fn call itself without end?",
                CORELA_SCRATCH_LEAVES);
  }
  CorelaValue *at = in->scratch + in->scratch_len;
  in->scratch_len += rt->leaves;
  memcpy(at, v->r != NULL ? v->r : rt->blank, rt->leaves * sizeof *at);
  v->r = at;
  return TRUE;
}

gboolean rec_equal(const CorelaValue *a, const CorelaValue *b) {
  RecType *rt = rec_type(a->type);
  for (guint i = 0; i < rt->fields->len; i++) {
    const RecField *f = &g_array_index(rt->fields, RecField, i);
    CorelaValue x = rec_field_get(a, f);
    CorelaValue y = rec_field_get(b, f);
    if (!value_equal(&x, &y)) {
      return FALSE;
    }
  }
  return TRUE;
}

// A rec as it is made, with a rec in it in parentheses
gchar *rec_to_string(const CorelaValue *v) {
  RecType *rt = rec_type(v->type);
  g_autoptr(GString) s = g_string_new(rt->word);
  g_string_append(s, " with");
  for (guint i = 0; i < rt->fields->len; i++) {
    const RecField *f = &g_array_index(rt->fields, RecField, i);
    CorelaValue x = rec_field_get(v, f);
    g_autofree gchar *shown = value_to_string(&x);
    gboolean nested = is_rec(x.type) || (rec_type(x.type) != NULL && x.some);
    g_string_append_printf(s, nested ? " %s (%s)" : " %s %s", f->name, shown);
  }
  return g_string_free(g_steal_pointer(&s), FALSE);
}

// A value of a type, for the example of a message
gchar *example_of(CorelaType type) {
  RecType *rt = rec_type(type);
  if (rt != NULL) {
    return is_rec(type) ? g_strdup_printf("NAME%s", REC_SUFFIX)
                        : g_strdup_printf("%s%s", NONE_PREFIX, rt->word);
  }
  switch (type_info(type)->kind) {
    case KIND_SIGNED:
    case KIND_UNSIGNED:
      return g_strdup_printf("0_%s", type_info(type)->suffix);
    case KIND_REAL:
      return g_strdup_printf("0d0_%s", type_info(type)->suffix);
    case KIND_SHIFT:
      return g_strdup_printf("%s0", SHIFT_PREFIX);
    case KIND_BOOL:
      return g_strdup("false_bool");
    case KIND_STR:
      return g_strdup_printf("\"\"_%s", type_info(type)->suffix);
    case KIND_OPTIONAL:
      return g_strdup_printf("%s%s", NONE_PREFIX,
                             type_info(inner_of(type))->suffix);
    case KIND_REC:
      break;
  }
  g_assert_not_reached();
}

static gchar *field_names(const RecType *rt) {
  g_autoptr(GString) s = g_string_new(NULL);
  for (guint i = 0; i < rt->fields->len; i++) {
    const RecField *f = &g_array_index(rt->fields, RecField, i);
    if (i > 0) {
      g_string_append(s, i + 1 == rt->fields->len ? " and " : ", ");
    }
    g_string_append(s, f->name);
  }
  return g_string_free(g_steal_pointer(&s), FALSE);
}

static gboolean no_field(Interp *in, const RecType *rt, const gchar *name,
                         gsize len) {
  g_autofree gchar *names = field_names(rt);
  return fail(in, "%s has no field '%.*s'; its fields are %s", rt->word,
              (int)len, name, names);
}

static const RecField *find_field(const RecType *rt, const gchar *name,
                                  gsize len, guint *index) {
  for (guint i = 0; i < rt->fields->len; i++) {
    const RecField *f = &g_array_index(rt->fields, RecField, i);
    if (strlen(f->name) == len && strncmp(f->name, name, len) == 0) {
      *index = i;
      return f;
    }
  }
  return NULL;
}

// A math_OP, str_OP or fn, whose value is worked out on a line of its own
static gboolean computed(const gchar *joule) {
  return find_math(joule) != NULL || g_str_has_suffix(joule, "_fn");
}

// The 'FIELD VALUE' pairs of a with, on the leaves of acc,
// which are in scratch: to make a rec, each next field in order, from *next;
// to change one, fields after those already changed
static gboolean with_pairs(Interp *in, const RecType *rt, RecChain chain,
                           guint *next, gchar **joules, gsize n,
                           CorelaValue *acc) {
  if (n == 0) {
    return fail(in, "with takes 'FIELD VALUE', as in '%s'", REC_EXAMPLE);
  }
  // FIELD: VALUE, with a ',' before each pair after the first
  for (gsize p = 0; p < n; p += 4) {
    if (g_str_equal(joules[p], "with")) {
      return fail(in,
                  "with comes once, before its 'FIELD: VALUE' pairs, as in "
                  "'%s'",
                  REC_EXAMPLE);
    }
    if (is_mark(joules[p])) {
      return fail(in, "'%s' needs a field before it, as in '%s'", joules[p],
                  REC_EXAMPLE);
    }
    if (p + 1 == n || !g_str_equal(joules[p + 1], REC_COLON)) {
      return fail(
          in, "a field names itself with ':', as in 'with %s: %s'", joules[p],
          p + 1 == n || is_mark(joules[p + 1]) ? "VALUE" : joules[p + 1]);
    }
    if (p + 2 == n || is_mark(joules[p + 2])) {
      return fail(in, "'%s:' needs its value, as in 'with %s: VALUE'",
                  joules[p], joules[p]);
    }
    if (computed(joules[p + 2])) {
      return fail(in,
                  "a field takes one name or literal; work it out on a line "
                  "before, as in 'val start_x to math_add eye_x 1d0_f32', "
                  "then 'with %s: start_x'",
                  joules[p]);
    }
    if (p + 3 < n && g_str_equal(joules[p + 3], REC_COLON)) {
      return fail(in,
                  "'%s: %s' has one ':', after its field, and a ',' before "
                  "the next pair, as in '%s'",
                  joules[p], joules[p + 2], REC_EXAMPLE);
    }
    if (p + 3 < n && !g_str_equal(joules[p + 3], REC_COMMA)) {
      return fail(in, "'%s: %s' and '%s' need a ',' between them, as in '%s'",
                  joules[p], joules[p + 2], joules[p + 3], REC_EXAMPLE);
    }
    guint index;
    const RecField *f = find_field(rt, joules[p], strlen(joules[p]), &index);
    if (f == NULL) {
      return no_field(in, rt, joules[p], strlen(joules[p]));
    }
    if (chain == REC_CHAIN_BUILD && index != *next) {
      const RecField *want = &g_array_index(rt->fields, RecField, *next);
      return index < *next
                 ? fail(in, "%s takes each field once, and '%s' is given twice",
                        rt->word, f->name)
                 : fail(in,
                        "%s takes its fields in the order it declares them, "
                        "so '%s' comes before '%s'",
                        rt->word, want->name, f->name);
    }
    if (index < *next) {
      return fail(in,
                  "with changes the fields of %s in the order it declares "
                  "them, each once, so '%s' can't come after '%s'",
                  rt->word, f->name,
                  g_array_index(rt->fields, RecField, *next - 1).name);
    }
    CorelaValue v;
    if (!eval_atom(in, joules[p + 2], &v)) {
      return FALSE;
    }
    fit_optional(f->type, &v);
    if (v.type != f->type) {
      g_autofree gchar *example = example_of(f->type);
      return fail(in, "'%s' of %s is %s, but '%s' is %s, as in 'with %s: %s'",
                  f->name, rt->word, type_name(f->type), joules[p + 2],
                  type_name(v.type), f->name, example);
    }
    rec_field_set(acc->r, f, &v);
    *next = index + 1;
    if (p + 4 == n) {
      const gchar *after = *next < rt->fields->len
                               ? g_array_index(rt->fields, RecField, *next).name
                               : "FIELD";
      return fail(in,
                  "',' goes between two pairs, so a line doesn't end in it; "
                  "the next pair goes on a with line of its own, as in "
                  "'with %s: VALUE'",
                  after);
    }
  }
  return TRUE;
}

static gboolean missing_field(Interp *in, const RecType *rt, guint next) {
  const RecField *f = &g_array_index(rt->fields, RecField, next);
  g_autofree gchar *example = example_of(f->type);
  if (next == 0) {
    return fail(in,
                "%s needs every field, but '%s' has none; give it, as in "
                "'with %s: %s'",
                rt->word, f->name, f->name, example);
  }
  return fail(in,
              "%s needs every field, but '%s' has none; add it after '%s', "
              "as in 'with %s: %s'",
              rt->word, f->name,
              g_array_index(rt->fields, RecField, next - 1).name, f->name,
              example);
}

// 'TYPE_rec with FIELD VALUE ...' makes a rec,
// and 'NAME with FIELD VALUE ...' a copy of the rec NAME
// with those fields changed; on a val or var line,
// with lines after it can give more
gboolean is_rec_expr(gchar **joules, gsize n) {
  CorelaType type;
  return rec_word(joules[0], &type) ||
         (n >= 2 && g_str_equal(joules[1], "with"));
}

gboolean eval_rec(Interp *in, gchar **joules, gsize n, CorelaValue *out) {
  CorelaType type;
  RecChain chain = REC_CHAIN_UPDATE;
  if (rec_word(joules[0], &type)) {
    RecType *rt = rec_type(type);
    if (!check_visible(in, rt->word, rt->scope, rt->pub)) {
      return FALSE;
    }
    rt->used = TRUE;
    if (!is_rec(type)) {
      return fail(in,
                  "a rec is made as %s, as in '%s with ...', and becomes %s "
                  "where one is wanted",
                  rt->word, rt->word, type_name(type));
    }
    if (n >= 2 && !g_str_equal(joules[1], "with")) {
      return fail(in, "expected '%s with FIELD VALUE ...', as in '%s'",
                  rt->word, REC_EXAMPLE);
    }
    *out = (CorelaValue){.type = type};
    chain = REC_CHAIN_BUILD;
  } else if (!eval_atom(in, joules[0], out)) {
    return FALSE;
  } else if (!is_rec(out->type)) {
    return rec_type(out->type) != NULL
               ? fail(in,
                      "'%s' is %s; take the rec out of it first, as in 'val "
                      "inner_rec to %s some_else return', then 'inner_rec "
                      "with ...'",
                      joules[0], type_name(out->type), joules[0])
               : fail(in,
                      "with changes the fields of a rec, but '%s' is %s, as "
                      "in '%s'",
                      joules[0], type_name(out->type), REC_EXAMPLE);
  }
  RecType *rt = rec_type(out->type);
  if (!to_scratch(in, out)) {
    return FALSE;
  }
  guint next = 0;
  if (n > 1 && !with_pairs(in, rt, chain, &next, joules + 2, n - 2, out)) {
    return FALSE;
  }
  if (chain == REC_CHAIN_BUILD && next < rt->fields->len &&
      !in->body.rec_open_ok) {
    return missing_field(in, rt, next);
  }
  if (in->body.rec_open_ok) {
    in->body.rec_chain = chain;
    in->body.rec_next = next;
  }
  return TRUE;
}

// A val or var line whose value is a rec can go on, on with lines
void rec_chain_start(Interp *in, const CorelaValue *value) {
  if (in->body.rec_chain == REC_CHAIN_NONE && is_rec(value->type)) {
    in->body.rec_chain = REC_CHAIN_UPDATE;
    in->body.rec_next = 0;
  }
}

// A rec made on lines of with has every field by the end of them
gboolean rec_chain_end(Interp *in, const CorelaValue *value) {
  RecChain chain = in->body.rec_chain;
  in->body.rec_chain = REC_CHAIN_NONE;
  if (chain != REC_CHAIN_BUILD) {
    return TRUE;
  }
  RecType *rt = rec_type(value->type);
  return in->body.rec_next == rt->fields->len ||
         missing_field(in, rt, in->body.rec_next);
}

// with FIELD VALUE ...: more fields of the rec of the line above
gboolean exec_with(Interp *in, gchar **joules, gsize n) {
  CorelaVar *var = in->body.chain;
  if (var == NULL || in->body.rec_chain == REC_CHAIN_NONE) {
    return fail(in,
                "a with line goes on from a line that makes or names a rec, "
                "as in 'val start_rec to place_rec' and then 'with x: "
                "0d0_f32'");
  }
  CorelaValue acc = *value_of(var);
  RecType *rt = rec_type(acc.type);
  if (!to_scratch(in, &acc) ||
      !with_pairs(in, rt, in->body.rec_chain, &in->body.rec_next, joules + 1,
                  n - 1, &acc)) {
    return FALSE;
  }
  var_put(var, &acc);
  return TRUE;
}

// A name that holds a rec ends in _rec, and only such a name does
gboolean check_rec_name(Interp *in, const gchar *name, CorelaType type) {
  gboolean holds = rec_type(type) != NULL;
  gboolean ends = g_str_has_suffix(name, REC_SUFFIX);
  if (holds && !ends) {
    return fail(in,
                "'%s' holds %s, so its name ends in %s, as in 'val %s%s to "
                "...'",
                name, type_name(type), REC_SUFFIX, name, REC_SUFFIX);
  }
  if (!holds && ends) {
    return fail(in,
                "'%s' ends in %s, which is for a name that holds a rec, but it "
                "holds %s",
                name, REC_SUFFIX, type_name(type));
  }
  return TRUE;
}

// Of a rec, the field that the start of a name, prefix, names: a field, or
// a field of a rec in it, as x_spot of x of the field spot
static gboolean field_path(Interp *in, const gchar *prefix, gsize len,
                           CorelaValue rec, CorelaValue *out) {
  RecType *rt = rec_type(rec.type);
  guint index;
  const RecField *f = find_field(rt, prefix, len, &index);
  if (f != NULL) {
    *out = rec_field_get(&rec, f);
    return TRUE;
  }
  const RecField *best = NULL;
  for (guint i = 0; i < rt->fields->len; i++) {
    const RecField *g = &g_array_index(rt->fields, RecField, i);
    gsize gl = strlen(g->name);
    if (rec_type(g->type) != NULL && len > gl + 1 &&
        prefix[len - gl - 1] == '_' &&
        strncmp(prefix + len - gl, g->name, gl) == 0 &&
        (best == NULL || gl > strlen(best->name))) {
      best = g;
    }
  }
  if (best == NULL) {
    return no_field(in, rt, prefix, len);
  }
  CorelaValue sub = rec_field_get(&rec, best);
  if (!is_rec(sub.type)) {
    return fail(in,
                "'%s' of %s is %s, so its fields are read once it is there, "
                "as in 'val %s%s to %s_NAME%s some_else return'",
                best->name, rt->word, type_name(sub.type), best->name,
                REC_SUFFIX, best->name, REC_SUFFIX);
  }
  return field_path(in, prefix, len - strlen(best->name) - 1, sub, out);
}

static CorelaVar *longer_rec_ending(CorelaVar *var, const gchar *joule,
                                    CorelaVar *best) {
  gsize len = strlen(joule), name_len = strlen(var->name);
  if (!is_ara(var) && rec_type(value_of(var)->type) != NULL &&
      len > name_len + 1 && joule[len - name_len - 1] == '_' &&
      g_str_has_suffix(joule, var->name) &&
      (best == NULL || name_len > strlen(best->name))) {
    return var;
  }
  return best;
}

// FIELD_NAME reads a field of the rec NAME, as INDEX_ARA reads an element:
// 1 when it does, 0 when joule names no field, and -1 when it fails
gint rec_field_read(Interp *in, const gchar *joule, CorelaValue *out,
                    const gchar **holder) {
  if (!g_str_has_suffix(joule, REC_SUFFIX)) {
    return 0;
  }
  CorelaVar *best = NULL;
  for (guint i = in->body.stack_base; i < in->stack_len; i++) {
    best = longer_rec_ending(&in->stack[i], joule, best);
  }
  for (guint i = in->body.heap_mark; i < in->heap->len; i++) {
    best = longer_rec_ending(g_ptr_array_index(in->heap, i), joule, best);
  }
  const TopVal *top = NULL;
  gsize best_len = best != NULL ? strlen(best->name) : 0;
  gsize len = strlen(joule);
  for (guint i = 0; i < in->top_vals->len; i++) {
    const TopVal *t = &g_array_index(in->top_vals, TopVal, i);
    gsize name_len = strlen(t->name);
    if (t->ara == NULL && rec_type(t->value.type) != NULL &&
        name_len > best_len && len > name_len + 1 &&
        joule[len - name_len - 1] == '_' && g_str_has_suffix(joule, t->name) &&
        is_visible(in, t->scope, t->pub)) {
      top = t;
      best_len = name_len;
    }
  }
  CorelaValue rec;
  const gchar *name;
  if (top != NULL) {
    ((TopVal *)top)->read = TRUE;
    rec = top->value;
    name = top->name;
  } else if (best != NULL) {
    best->read = TRUE;
    rec = *value_of(best);
    name = best->name;
  } else {
    return 0;
  }
  if (holder != NULL) {
    *holder = name;
  }
  if (!is_rec(rec.type)) {
    fail(in,
         "'%s' is %s, so its fields are read once it is there, as in 'val "
         "inner_rec to %s some_else return'",
         name, type_name(rec.type), name);
    return -1;
  }
  return field_path(in, joule, len - strlen(name) - 1, rec, out) ? 1 : -1;
}
