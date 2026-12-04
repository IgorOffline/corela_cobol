#include "corela_interp.h"
#include "corela_lega.h"

static const gchar WITH_EXAMPLE[] =
    "fn fill_fn value_i32 with_val from_i32_ara with into_i32_ara";

// The parameters of a fn come in this order: on the stack first, copies that
// the fn can change for itself, then after with_val those on the heap that
// the fn only reads, then after with those on the heap that it can change,
// the caller's own, as in
// 'fn fill_fn value_i32 with_val from_i32_ara with into_i32_ara'
static gboolean parse_slots(Interp *in, gchar **joules, gsize n,
                            const gchar *what, GArray *slots) {
  gboolean params = g_str_equal(what, "parameter");
  const gchar *by = NULL;
  for (gsize i = 0; i < n; i++) {
    if (g_str_equal(joules[i], "set_val") ||
        g_str_equal(joules[i], "set_var")) {
      return params ? fail(in,
                           "a fn line has no %s: its parameters on the "
                           "stack come first, then with_val and those on "
                           "the heap it only reads, then with and those it "
                           "can change, as in '%s'",
                           joules[i], WITH_EXAMPLE)
                    : fail(in,
                           "a ret value is a value, so it has no %s; to "
                           "change the caller's own, the fn gets it after "
                           "with, as in '%s'",
                           joules[i], WITH_EXAMPLE);
    }
    if (g_str_equal(joules[i], "with") || g_str_equal(joules[i], "with_val")) {
      const gchar *mark = g_str_equal(joules[i], "with") ? "with" : "with_val";
      if (!params) {
        return fail(in, "%s is of the parameters, before ret, as in '%s'", mark,
                    WITH_EXAMPLE);
      }
      if (by != NULL && g_str_equal(by, mark)) {
        return fail(in,
                    "%s comes once, before every parameter of its kind, as "
                    "in '%s'",
                    mark, WITH_EXAMPLE);
      }
      if (by != NULL && g_str_equal(by, "with")) {
        return fail(in,
                    "with_val comes before with: the stack first, then "
                    "with_val, then with, as in '%s'",
                    WITH_EXAMPLE);
      }
      if (i + 1 == n || g_str_equal(joules[i + 1], "with")) {
        return fail(in, "%s needs a parameter on the heap after it, as in '%s'",
                    mark, WITH_EXAMPLE);
      }
      by = mark;
      continue;
    }
    const gchar *name = joules[i];
    const gchar *underscore = strrchr(name, '_');
    CorelaType found;
    guint t = type_suffix(name, &found) ? (guint)found : G_N_ELEMENTS(types);
    const gchar *mark = g_strrstr(name, OPTIONAL_MARK);
    if (mark != NULL && !g_str_has_suffix(name, ARA_SUFFIX)) {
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
      // The longest type before _ara
      g_autofree gchar *stem =
          g_strndup(name, strlen(name) - strlen(ARA_SUFFIX));
      CorelaType elem;
      if (type_suffix(stem, &elem)) {
        // A TYPE_ara holds TYPE, always there,
        // and an optional_TYPE_ara optional_TYPE
        if (!optional_of(elem, NULL) && types[elem].kind != KIND_OPTIONAL) {
          return fail(in,
                      "%s '%s': an ara is of %s, or of an optional of one, "
                      "for now",
                      what, name, OPTIONAL_TYPES);
        }
        ara = TRUE;
        t = elem;
      }
    }
    if (ara && !params) {
      return fail(in,
                  "ret value '%s' is an ara, and a fn can't return an "
                  "array; the caller passes it in, after with, as in '%s'",
                  name, WITH_EXAMPLE);
    }
    if (ara && by == NULL) {
      return fail(in,
                  "parameter '%s' is an ara, which is on the heap, so it "
                  "comes after with_val or with, as in '%s'",
                  name, WITH_EXAMPLE);
    }
    Aka *aka = NULL;
    const gchar *tail = aka_tail(name);
    const gchar *base_end = underscore;
    if (ara) {
      tail = NULL;
    } else if (tail != NULL) {
      g_autofree gchar *aka_name = aka_tail_name(tail);
      const gchar *suffix = types[aka_tail_type(tail)].suffix;
      aka = find_aka(in, aka_name);
      if (aka == NULL) {
        return fail(in, "%s '%s' ends in _%s%s%s, but there is no aka_%s %s",
                    what, name, aka_name, AKA_MARK, suffix, suffix, aka_name);
      }
      if (!check_visible(in, aka->name, aka->scope, aka->pub)) {
        return FALSE;
      }
      if (aka->type != aka_tail_type(tail)) {
        return fail(in,
                    "%s '%s': %s is an aka_%s, so it is written as "
                    "'%.*s_%s%s%s'",
                    what, name, aka->name, types[aka->type].suffix,
                    (int)(tail - name), name, aka->name, AKA_MARK,
                    types[aka->type].suffix);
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
                    "%s '%s' ends in %s, an aka_%s, so it is written as "
                    "'%s_%s%s%s'",
                    what, name, aka->name, types[aka->type].suffix, base,
                    aka->name, AKA_MARK, types[aka->type].suffix);
      }
    }
    if ((underscore == NULL || underscore == name ||
         t == G_N_ELEMENTS(types)) &&
        aka == NULL) {
      return fail(
          in,
          "%s '%s' needs its type at the end, as in count_i32 (i32, "
          "i64, u32, u64, f32, f64, bool, str, hex_str, hex8_str or shift)",
          what, name);
    }
    if (aka != NULL && !params) {
      const gchar *suffix = types[aka->type].suffix;
      return fail(in,
                  "ret value '%s' ends in %s, an aka_%s, which is only the "
                  "type of a parameter; return %s, as in '%.*s_%s'",
                  name, aka->name, suffix, type_name(aka->type),
                  (int)(base_end - name), name, suffix);
    }
    if (aka != NULL && by != NULL) {
      return fail(in,
                  "parameter '%s' is %s, an aka_%s, which is passed as a "
                  "copy, so it comes before with_val and with",
                  name, aka->name, types[aka->type].suffix);
    }
    if (aka != NULL) {
      aka->used = TRUE;
      t = aka->type;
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

void fn_free(gpointer p) {
  Fn *fn = p;
  g_array_unref(fn->params);
  g_array_unref(fn->rets);
  g_free(fn);
}

void aka_free(gpointer p) {
  Aka *aka = p;
  g_array_unref(aka->except);
  g_free(aka);
}

// An example of a value of each type of an aka
static const gchar *aka_example(CorelaType type) {
  switch (type) {
    case CORELA_TYPE_I32:
      return "180_i32";
    case CORELA_TYPE_I64:
      return "180_i64";
    case CORELA_TYPE_U32:
      return "180_u32";
    case CORELA_TYPE_U64:
      return "180_u64";
    case CORELA_TYPE_F32:
      return "0d5_f32";
    case CORELA_TYPE_F64:
      return "0d5_f64";
    case CORELA_TYPE_BOOL:
      return "true_bool";
    case CORELA_TYPE_HEX:
      return "\"FF8800\"_hex_str";
    case CORELA_TYPE_HEX8:
      return "\"FF880080\"_hex8_str";
    default:
      return "\"none\"_str";
  }
}

// A value of an aka: a literal of its type, or true_bool, false_bool
// or a str constant, as str_empty
static gboolean aka_value(Interp *in, const Aka *aka, const gchar *joule,
                          CorelaValue *out) {
  gboolean constant = g_str_equal(joule, "true_bool") ||
                      g_str_equal(joule, "false_bool") ||
                      (g_str_has_prefix(joule, "str_") && is_keyword(joule));
  if (is_literal(joule) || constant) {
    if (!eval_atom(in, joule, out)) {
      return FALSE;
    }
    if (out->type == aka->type) {
      return TRUE;
    }
  }
  return fail(in,
              "the values of an aka_%s are %s literals, as in %s, so '%s' "
              "can't be one",
              types[aka->type].suffix, types[aka->type].suffix,
              aka_example(aka->type), joule);
}

static gboolean aka_name_check(Interp *in, const gchar *name) {
  gboolean une = g_str_has_prefix(name, UNE_PREFIX);
  const gchar *word = une ? name + strlen(UNE_PREFIX) : name;
  for (gsize t = 0; t < G_N_ELEMENTS(types); t++) {
    if (g_str_equal(word, types[t].suffix)) {
      return une ? fail(in, "'%s' ends in %s, which is already a type", name,
                        word)
                 : fail(in, "'%s' is already a type", name);
    }
  }
  if (*word == '\0' || strchr(word, '_') != NULL || g_str_equal(word, "fn")) {
    return fail(in,
                "the name of an aka is one word, or one word after %s, as "
                "parameters end with it, like view_fov_aka_i32 of fov, so it "
                "can't be '%s'",
                UNE_PREFIX, name);
  }
  if (is_keyword(name)) {
    return fail(in, "'%s' is a keyword and can't be the name of an aka", name);
  }
  if (!check_identifier(in, name, "aka")) {
    return FALSE;
  }
  const Aka *other = find_aka(in, name);
  if (other != NULL) {
    g_autofree gchar *where = line_name(in, other->line);
    return fail(in, "aka_%s '%s' already exists at %s",
                types[other->type].suffix, name, where);
  }
  return TRUE;
}

// An except of a range is inside it, so the range starts and ends at
// values of the aka; a whole number steps by 1 to its next, and a real
// number has no next, so its except is only not at from
static gboolean aka_check_edges(Interp *in, const Aka *aka) {
  if (!aka->ranged || aka->except->len == 0) {
    return TRUE;
  }
  if (is_real(aka->type)) {
    if (!aka_has(aka, &aka->from)) {
      g_autofree gchar *from = value_to_string(&aka->from);
      return fail(in,
                  "except is for values inside the range, and %s is where it "
                  "starts, so from is a value after it",
                  from);
    }
    return TRUE;
  }
  CorelaValue first = aka->from;
  while (compare_numbers(&first, &aka->to) < 0 && !aka_has(aka, &first)) {
    int_set(aka->type, int_get(&first) + 1, &first);
  }
  if (compare_numbers(&first, &aka->to) == 0) {
    return fail(in, "%s has no values, as except has them all", aka->name);
  }
  CorelaValue end = aka->to, last;
  while (int_set(aka->type, int_get(&end) - 1, &last) &&
         compare_numbers(&last, &first) >= 0 && !aka_has(aka, &last)) {
    end = last;
  }
  if (compare_numbers(&first, &aka->from) != 0 ||
      compare_numbers(&end, &aka->to) != 0) {
    g_autofree gchar *from = value_to_string(&first);
    g_autofree gchar *to = value_to_string(&end);
    return fail(in,
                "except is for values inside the range, and this one is at "
                "its edge, so write from %s to %s",
                from, to);
  }
  return TRUE;
}

static gboolean pub_check(Interp *in, gchar **joules, gsize n) {
  if (n == 1 ||
      (!g_str_equal(joules[1], "fn") &&
       !aka_type(joules[1], &(CorelaType){0}) &&
       !g_str_equal(joules[1], "val") && !g_str_equal(joules[1], "set_val"))) {
    return fail(in,
                "pub goes before fn, an aka, val or set_val, as in 'pub fn "
                "area_fn side_i32 ret area_i32'");
  }
  if (scope_at(in, in->line) == 0) {
    return fail(in, "pub is only in a module, a file read with mod");
  }
  return TRUE;
}

// aka_TYPE NAME, then for a number its range, from FIRST to END, and for
// any type the values of that range or type it doesn't have, after except;
// with neither, it is the type by another name
static gboolean parse_aka(Interp *in, gchar **joules, gsize n, gboolean pub) {
  CorelaType type = CORELA_TYPE_I32;
  aka_type(joules[0], &type);
  const gchar *suffix = types[type].suffix;
  if (n < 2) {
    return fail(in,
                "expected 'aka_%s NAME', then 'from FIRST to END' for a "
                "number, and 'except VALUE ...', as in 'aka_i32 fov from "
                "1_i32 to 180_i32'",
                suffix);
  }
  if (!aka_name_check(in, joules[1])) {
    return FALSE;
  }
  Aka *aka = g_new0(Aka, 1);
  g_strlcpy(aka->name, joules[1], sizeof aka->name);
  aka->line = in->line;
  aka->type = type;
  aka->scope = scope_at(in, in->line);
  aka->pub = pub;
  aka->except = g_array_new(FALSE, FALSE, sizeof(CorelaValue));
  g_ptr_array_add(in->akas, aka);
  gsize k = 2;
  if (k < n && g_str_equal(joules[k], "from")) {
    if (!is_number(type)) {
      return fail(in,
                  "an aka_%s has no range, as only a number has one; except "
                  "names the values it doesn't have, as in 'aka_%s %s except "
                  "%s'",
                  suffix, suffix, aka->name, aka_example(type));
    }
    if (n < 6 || !g_str_equal(joules[4], "to")) {
      return fail(in,
                  "expected 'aka_%s NAME from FIRST to END', as in 'aka_i32 "
                  "fov from 1_i32 to 180_i32'",
                  suffix);
    }
    if (!aka_value(in, aka, joules[3], &aka->from) ||
        !aka_value(in, aka, joules[5], &aka->to)) {
      return FALSE;
    }
    if (compare_numbers(&aka->from, &aka->to) >= 0) {
      g_autofree gchar *from = value_to_string(&aka->from);
      g_autofree gchar *to = value_to_string(&aka->to);
      return fail(in,
                  "from %s to %s has no values, as from is inclusive and to "
                  "is exclusive",
                  from, to);
    }
    aka->ranged = TRUE;
    k = 6;
  }
  if (k == n) {
    return TRUE;
  }
  if (!g_str_equal(joules[k], "except") || k + 1 == n) {
    return fail(in,
                "expected 'except VALUE ...' after the name or range of an "
                "aka, as in 'aka_i32 dice from 1_i32 to 7_i32 except 3_i32', "
                "not '%s'",
                joules[k]);
  }
  for (gsize j = k + 1; j < n; j++) {
    CorelaValue value;
    if (!aka_value(in, aka, joules[j], &value)) {
      return FALSE;
    }
    g_autofree gchar *text = value_to_string(&value);
    if (aka->ranged && !aka_has(aka, &value) &&
        (compare_numbers(&value, &aka->from) < 0 ||
         compare_numbers(&value, &aka->to) >= 0)) {
      g_autofree gchar *from = value_to_string(&aka->from);
      g_autofree gchar *to = value_to_string(&aka->to);
      return fail(in, "%s is not in from %s to %s, so it needs no except", text,
                  from, to);
    }
    for (guint e = 0; e < aka->except->len; e++) {
      const CorelaValue *before = &g_array_index(aka->except, CorelaValue, e);
      // Numbers increase, so the reader finds one as in a sorted list
      if (is_number(type) ? compare_numbers(&value, before) <= 0
                          : values_same(&value, before)) {
        g_autofree gchar *other = value_to_string(before);
        return fail(in,
                    is_number(type)
                        ? "the values of except are once each and increase, "
                          "so %s can't follow %s"
                        : "the values of except are once each, so %s can't "
                          "follow %s",
                    text, other);
      }
    }
    g_array_append_val(aka->except, value);
  }
  if (type == CORELA_TYPE_BOOL && aka->except->len == 2) {
    return fail(in, "%s has no values, as except has them all", aka->name);
  }
  return aka_check_edges(in, aka);
}

gboolean scan_akas(Interp *in) {
  for (gsize i = 0; in->lines[i] != NULL; i++) {
    in->line = i + 1;
    if (!g_str_has_prefix(in->lines[i], AKA_PREFIX) &&
        !g_str_has_prefix(in->lines[i], "pub")) {
      continue;
    }
    g_autofree gchar *copy = g_strdup(in->lines[i]);
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    if (!split_joules(in, copy, joule_list)) {
      return FALSE;
    }
    gchar **joules = (gchar **)joule_list->pdata;
    gsize n = joule_list->len;
    gboolean pub = g_str_equal(joules[0], "pub");
    if (pub && !pub_check(in, joules, n)) {
      return FALSE;
    }
    if (pub) {
      joules++;
      n--;
    }
    if (aka_type(joules[0], &(CorelaType){0}) &&
        !parse_aka(in, joules, n, pub)) {
      return FALSE;
    }
  }
  return TRUE;
}

gboolean check_aka_literals(Interp *in) {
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
    if (g_str_equal(joules[0], "fn") || g_str_equal(joules[0], "pub")) {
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
        if (slot->aka == NULL || !is_literal(joules[j])) {
          continue;
        }
        if (!eval_atom(in, joules[j], &value)) {
          return FALSE;
        }
        if (value.type == slot->aka->type && !aka_has(slot->aka, &value)) {
          return aka_refusal(in, fn->name, slot->aka, &value);
        }
      }
    }
  }
  return TRUE;
}

gboolean check_akas_used(Interp *in) {
  for (guint i = 0; i < in->akas->len; i++) {
    const Aka *aka = g_ptr_array_index(in->akas, i);
    if (!aka->used && !g_str_has_prefix(aka->name, UNE_PREFIX)) {
      in->line = aka->line;
      return fail(in,
                  "'%s' is never the type of a parameter; a name that starts "
                  "with %s can go unused, as in %s%s",
                  aka->name, UNE_PREFIX, UNE_PREFIX, aka->name);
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
  in->raw_path = shown;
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
  in->raw_path = NULL;
  return ok;
}

static gsize lega_needed(GHashTable *language, const gchar *joule, gchar *buf,
                         gsize buf_size, const gchar **needed) {
  if (joule[0] == '"') {
    needed[0] = strrchr(joule, '"') + 1;
    return needed[0][0] != '\0';
  }
  if (joule[0] == '-' || g_ascii_isdigit(joule[0])) {
    const gchar *end = number_end(joule);
    while (end[0] == '_' && end[1] == '_') {
      end++;
    }
    const gchar *rest = *end == '_' ? end : NULL;
    g_autofree gchar *index =
        rest == NULL ? NULL : g_strndup(joule, rest - joule);
    if (rest == NULL || g_hash_table_contains(language, rest) ||
        !is_index(index) || !g_ascii_isalpha(rest[1]) ||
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

// An expect_fail is the first line of code of a program, so it is read
// before anything else, and every failure after it is compared to it
gboolean read_expect(Interp *in, const gchar *source) {
  static const gchar usage[] =
      "expected 'expect_fail TEXT_str', with some of the text of the "
      "failure, as in 'expect_fail \"is never read\"_str'";
  g_auto(GStrv) lines = g_strsplit(source, "\n", -1);
  gsize i = 0;
  while (lines[i] != NULL && !is_code(g_strstrip(lines[i]))) {
    i++;
  }
  if (lines[i] == NULL) {
    return TRUE;
  }
  in->line = i + 1;
  g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
  if (!split_joules(in, lines[i], joule_list)) {
    return FALSE;
  }
  gchar **joules = (gchar **)joule_list->pdata;
  gsize n = joule_list->len;
  if (!g_str_equal(joules[0], "expect_fail")) {
    return TRUE;
  }
  // Only literals: no variable exists yet to look up
  if (n != 2 || joules[1][0] != '"') {
    return fail(in, "%s", usage);
  }
  CorelaValue text;
  if (!eval_atom(in, joules[1], &text)) {
    return FALSE;
  }
  if (text.type != CORELA_TYPE_STR) {
    return fail(in, "%s", usage);
  }
  if (*text.s == '\0') {
    return fail(in,
                "expect_fail needs some of the text of the failure, as "
                "in 'expect_fail \"is never read\"_str'");
  }
  in->expect_at = in->line;
  in->expect_text = g_strdup(text.s);
  return TRUE;
}

// With an expect_fail, the program passes when its first failure has the
// text in its message, wherever it is: the expect_fail counts as an assert
// that passed, and a failed assert it expects doesn't count
gboolean expect_end(Interp *in, gboolean ok) {
  if (in->expect_text == NULL) {
    return ok;
  }
  g_autofree gchar *text = g_steal_pointer(&in->expect_text);
  g_autofree gchar *path = g_steal_pointer(&in->failure_path);
  g_autofree gchar *msg = g_steal_pointer(&in->failure_msg);
  CorelaResult *result = in->result;
  if (msg == NULL) {
    if (ok) {
      g_printerr("corela: %s:%" G_GSIZE_FORMAT
                 ": expect_fail wants a failure with \"%s\", but the "
                 "program ran to its end\n",
                 in->path, in->expect_at, text);
    }
    return FALSE;
  }
  if (strstr(msg, text) == NULL) {
    g_printerr("corela: %s:%" G_GSIZE_FORMAT
               ": expect_fail wants a failure with \"%s\", got "
               "%s:%" G_GSIZE_FORMAT ": %s\n",
               in->path, in->expect_at, text, path, in->failure_line, msg);
    return FALSE;
  }
  if (in->trace) {
    g_printerr("trace: expect_fail %s:%" G_GSIZE_FORMAT ": %s\n", path,
               in->failure_line, msg);
  }
  result->asserts_total++;
  result->asserts_passed++;
  result->gfx_main = FALSE;
  result->exit_failure = FALSE;
  return TRUE;
}

gboolean lega_step(Interp *in) {
  g_autoptr(GHashTable) language =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr(GHashTable) words =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  if (!lega_read(in, LEGA_LANGUAGE_PATH, CORELA_LEGA_LANGUAGE, NULL,
                 language)) {
    return FALSE;
  }
  g_autofree gchar *dir = g_path_get_dirname(in->path);
  g_autofree gchar *path = g_build_path("/", dir, LEGA_FILE, NULL);
  g_autofree gchar *text = NULL;
  gsize len = 0;
  g_autoptr(GError) error = NULL;
  if (!g_file_get_contents(path, &text, &len, &error)) {
    g_printerr(
        "corela: %s: %s, and every corela application has a %s in its "
        "directory\n",
        path,
        error->code == G_FILE_ERROR_NOENT ? "No such file or directory"
                                          : error->message,
        LEGA_FILE);
    return FALSE;
  }
  return check_text(in, path, text, len) &&
         lega_read(in, path, text, language, words) &&
         lega_check(in, language, words);
}

static Fn *parse_fn_header(Interp *in, gchar **joules, gsize n, gboolean pub) {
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
    g_autofree gchar *where = line_name(in, other->line);
    fail(in, "'%s' is already defined at %s", name, where);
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
  fn->scope = scope_at(in, in->line);
  fn->pub = pub;
  fn->params = g_array_new(FALSE, FALSE, sizeof(Slot));
  fn->rets = g_array_new(FALSE, FALSE, sizeof(Slot));
  if (!parse_slots(in, joules + 2, k - 2, "parameter", fn->params) ||
      (k < n &&
       !parse_slots(in, joules + k + 1, n - k - 1, "ret value", fn->rets))) {
    fn_free(fn);
    return NULL;
  }
  if (fn->params->len > CORELA_PARAMS_MAX) {
    fail(in, "'%s' takes %u parameters, and a fn takes at most %d", name,
         fn->params->len, CORELA_PARAMS_MAX);
    fn_free(fn);
    return NULL;
  }
  return fn;
}

static const gchar OUTPUT_EXAMPLE[] =
    "\"loaded B2 into slot \"_str str_add 3_u32 str_add str_new_line";

// The expected_output block, from its line at i: it is in the program, as
// what it checks is what the program prints, there is at most one, and its
// body ends at its do
static gboolean scan_expected(Interp *in, gsize n, gsize i, gsize *end) {
  if (scope_at(in, in->line) != 0 || source_at(in, in->line)->first != 0) {
    return fail(in,
                "expected_output is in the program, not in a file it "
                "reads");
  }
  if (in->expected_output.line != 0) {
    return fail(in,
                "a program has at most one expected_output, with all that "
                "it prints, so its lines join those of the one at line %zu",
                in->expected_output.line);
  }
  if (n != 1) {
    return fail(in, "'expected_output' must be on a line of its own");
  }
  gsize d = i + 1;
  while (same_source(in, d, i) && !is_code(in->lines[d])) {
    d++;
  }
  if (!same_source(in, d, i) || !g_str_equal(in->lines[d], "di")) {
    return fail(in,
                "expected 'di' after 'expected_output', then lines as print "
                "takes its values, as in '%s', and 'do'",
                OUTPUT_EXAMPLE);
  }
  gsize e = d + 1;
  while (same_source(in, e, i) && !g_str_equal(in->lines[e], "do")) {
    if (g_str_equal(in->lines[e], "di")) {
      in->line = e + 1;
      return fail(in,
                  "an expected_output has lines of output, and no block "
                  "inside it");
    }
    e++;
  }
  if (!same_source(in, e, i)) {
    return fail(in, "'expected_output' has no 'do'");
  }
  in->expected_output =
      (ExpectedOutput){.line = i + 1, .first = d + 1, .end = e};
  *end = e;
  return TRUE;
}

gboolean scan_program(Interp *in, gsize *main_di, gsize *main_line) {
  *main_line = 0;
  gsize chain_from = G_MAXSIZE;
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
    gboolean pub = g_str_equal(joules[0], "pub");
    if (pub) {
      joules++;
      n--;
    }
    const gchar *head = joules[0];
    // A val of the top level goes on, on lines of then,
    // str_add and shift_or, as one in a body does
    if (is_continuation(head) && !pub && chain_from != G_MAXSIZE &&
        same_source(in, i, chain_from)) {
      continue;
    }
    if (is_continuation(head)) {
      return fail(in,
                  "'%s' goes on from a val of the top level, on the lines "
                  "right after it, as in 'val half to 3d0_f32' and then "
                  "'then math_multiply 0d5_f32'",
                  head);
    }
    chain_from = G_MAXSIZE;
    gboolean is_main =
        g_str_equal(head, "main") || g_str_equal(head, "gfx_main");
    if (g_str_equal(head, "expected_output") && !pub) {
      if (!scan_expected(in, n, i, &i)) {
        return FALSE;
      }
      continue;
    }
    // The expected_output ends the program; the files it reads come
    // after its lines
    if (in->expected_output.line != 0 && scope_at(in, in->line) == 0 &&
        source_at(in, in->line)->first == 0) {
      return fail(in,
                  "the expected_output ends the program, so '%s' comes "
                  "before it",
                  head);
    }
    if (aka_type(head, &(CorelaType){0}) || is_reader(head)) {
      continue;
    }
    // A val or set_val ara of the top level is worked out once
    // the scan knows the program
    if (g_str_equal(head, "val") || g_str_equal(head, "set_val")) {
      g_array_append_val(in->top_val_lines, i);
      chain_from = g_str_equal(head, "val") ? i : G_MAXSIZE;
      continue;
    }
    if (g_str_equal(head, "var") || g_str_equal(head, "set_var")) {
      return fail(in,
                  "a %s at the top level would be global, and corela has "
                  "no mutable globals; a value there is a val, which never "
                  "changes, as in 'val speed to 2d5_f32', and an ara a "
                  "set_val, as in '%s'",
                  head, TOP_ARA_EXAMPLE);
    }
    if (g_str_equal(head, "expect_fail")) {
      if (in->line == in->expect_at && !pub) {
        continue;
      }
      if (scope_at(in, in->line) != 0 || source_at(in, in->line)->first != 0) {
        return fail(in,
                    "expect_fail is in the program, not in a file it reads");
      }
      return fail(in,
                  "expect_fail is the first line of code of a program, and "
                  "there is only one, as in 'expect_fail \"is never "
                  "read\"_str'");
    }
    if (!is_main && !g_str_equal(head, "fn")) {
      return fail(
          in,
          "expected an aka, as aka_i32, or 'val', 'set_val', 'fn', 'main', "
          "'gfx_main', 'pub', 'mod', 'io_raw_import' or "
          "'expected_output' at the top level, got '%s'",
          head);
    }
    if (is_main && scope_at(in, in->line) != 0) {
      return fail(in, "'%s' is in the program, not in a file read with mod",
                  head);
    }
    if (is_main && source_at(in, in->line)->first != 0) {
      return fail(in,
                  "'%s' is in the program, not in a file read with "
                  "io_raw_import",
                  head);
    }
    if (is_main && n != 1) {
      return fail(in, "'%s' must be on a line of its own", head);
    }
    if (is_main && *main_line != 0) {
      return fail(in,
                  "only one 'main' or 'gfx_main' block is allowed; the first "
                  "is at line %" G_GSIZE_FORMAT,
                  local_line(in, *main_line));
    }

    Fn *fn = NULL;
    if (!is_main) {
      fn = parse_fn_header(in, joules, n, pub);
      if (fn == NULL) {
        return FALSE;
      }
      g_ptr_array_add(in->fns, fn);
    } else {
      in->result->gfx_main = g_str_equal(head, "gfx_main");
      *main_line = in->line;
#ifndef CORELA_GFX
      if (in->result->gfx_main) {
        return fail(in,
                    "gfx_main opens a window, and this corela was built "
                    "without one, with --no-gfx or on Windows for now; "
                    "cargo rbuild builds it with one on Linux");
      }
#endif
    }
    const gchar *name = fn != NULL             ? fn->name
                        : in->result->gfx_main ? "gfx_main"
                                               : "main";
    gsize header_line = in->line;

    gsize d = i + 1;
    while (same_source(in, d, i) && !is_code(in->lines[d])) {
      d++;
    }
    if (!same_source(in, d, i)) {
      return fail(in, "'%s' has no 'di'", name);
    }
    if (!g_str_equal(in->lines[d], "di")) {
      in->line = d + 1;
      g_autofree gchar *got =
          g_strndup(in->lines[d], strcspn(in->lines[d], " \t\r"));
      return fail(
          in, "expected 'di' after '%s' (line %" G_GSIZE_FORMAT "), got '%s'",
          name, local_line(in, header_line), got);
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

// What a val of the top level can't be: it is worked out before main, so it
// calls no fn and is of no frame, and an ara is a set_var of a block
static gboolean top_val_value(Interp *in, gchar **joules, gsize n) {
  for (gsize k = 0; k < n; k++) {
    if (g_str_has_suffix(joules[k], "_fn")) {
      return fail(in,
                  "a val of the top level is worked out before main, so it "
                  "calls no fn, as '%s'",
                  joules[k]);
    }
  }
  if (is_ara_type(joules[0])) {
    return fail(in,
                "an ara of the top level is a set_val, as in '%s'; a val is "
                "one value",
                TOP_ARA_EXAMPLE);
  }
  if (g_str_equal(joules[0], "gfx_next_frame") ||
      g_str_has_prefix(joules[0], "gfx_key_") ||
      g_str_has_prefix(joules[0], "gfx_mouse_")) {
    return fail(in,
                "'%s' is of a frame of gfx_main, and a val of the top level "
                "is worked out before it",
                joules[0]);
  }
  return TRUE;
}

// Each val of the top level, in the order of its lines, so
// a val can read the vals above it
typedef struct {
  Interp *in;
  const guint *rank;
} TopOrder;

static gint by_scope(gconstpointer a, gconstpointer b, gpointer data) {
  const TopOrder *order = data;
  gsize x = *(const gsize *)a;
  gsize y = *(const gsize *)b;
  guint rx = order->rank[scope_at(order->in, x + 1)];
  guint ry = order->rank[scope_at(order->in, y + 1)];
  if (rx != ry) {
    return rx < ry ? -1 : 1;
  }
  return x < y ? -1 : x > y;
}

// The vals of a module come before those of every file that reads it,
// so a val there can use them; in a file, a val uses the vals above it
gboolean eval_top_vals(Interp *in) {
  g_autofree guint *rank = scope_order(in);
  TopOrder order = {in, rank};
  g_array_sort_with_data(in->top_val_lines, by_scope, &order);
  for (guint v = 0; v < in->top_val_lines->len; v++) {
    gsize i = g_array_index(in->top_val_lines, gsize, v);
    in->line = i + 1;
    g_autofree gchar *copy = g_strdup(in->lines[i]);
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    if (!split_joules(in, copy, joule_list)) {
      return FALSE;
    }
    gchar **joules = (gchar **)joule_list->pdata;
    gsize n = joule_list->len;
    gboolean pub = g_str_equal(joules[0], "pub");
    if (pub) {
      joules++;
      n--;
    }
    gboolean set_val = g_str_equal(joules[0], "set_val");
    if (n < 4 || !g_str_equal(joules[2], "to")) {
      return set_val ? fail(in,
                            "expected 'set_val NAME_ara to TYPE_ara with "
                            "ELEMENT ...', as in '%s'",
                            TOP_ARA_EXAMPLE)
                     : fail(in,
                            "expected 'val NAME to VALUE', as in 'val speed "
                            "to 2d5_f32'");
    }
    if (set_val && !is_ara_type(joules[3])) {
      return fail(in,
                  "a set_val of the top level is an ara, as in '%s'; one "
                  "value there is a val, as in 'val speed to 2d5_f32'",
                  TOP_ARA_EXAMPLE);
    }
    const gchar *name = joules[1];
    if (!check_identifier(in, name, set_val ? "ara" : "val")) {
      return FALSE;
    }
    if (g_str_has_suffix(name, "_fn")) {
      return fail(in, "'%s': names ending in '_fn' are reserved for fns", name);
    }
    const TopVal *other = find_top_val(in, name);
    if (other != NULL) {
      return fail(in,
                  "'%s' is already a %s of the top level, at line "
                  "%" G_GSIZE_FORMAT,
                  name, top_kind(other), local_line(in, other->line));
    }
    if (find_aka(in, name) != NULL) {
      return fail(in, "'%s' is already an aka", name);
    }
    // The elements of a set_val ara come after with,
    // which make_top_ara checks is there
    gsize from = set_val ? 5 : 3;
    if (n > from && !top_val_value(in, joules + from, n - from)) {
      return FALSE;
    }
    CorelaValue value = {0};
    CorelaVar *ara = NULL;
    body_open(in, name, NULL, FRAME_MAIN, in->line, TRUE);
    gboolean ok = set_val ? (ara = make_top_ara(in, joules, n)) != NULL
                          : eval_expr(in, joules + 3, n - 3, &value) &&
                                exec_top_chain(in, name, i, &value);
    body_close(in);
    if (!ok) {
      return FALSE;
    }
    TopVal top = {
        .value = ara != NULL ? ara->value : value,
        .line = in->line,
        .scope = scope_at(in, in->line),
        .pub = pub,
        .ara = ara,
    };
    g_strlcpy(top.name, name, sizeof top.name);
    g_array_append_val(in->top_vals, top);
  }
  return TRUE;
}

// The check pass reads every fn, so a val of the top level
// that none of them reads is never read
gboolean check_top_vals_read(Interp *in) {
  for (guint v = 0; v < in->top_vals->len; v++) {
    const TopVal *top = &g_array_index(in->top_vals, TopVal, v);
    gboolean read = top->read || (top->ara != NULL && top->ara->read);
    if (!read && !g_str_has_prefix(top->name, UNE_PREFIX)) {
      in->line = top->line;
      return fail(in,
                  "'%s' is never read; a name that starts with %s can go "
                  "unread, as in %s%s",
                  top->name, UNE_PREFIX, UNE_PREFIX, top->name);
    }
  }
  return TRUE;
}

// The text of the expected_output, worked out before the program runs, as
// print joins values: literals, str_new_line and the vals of the top level
gboolean eval_expected_output(Interp *in) {
  ExpectedOutput *block = &in->expected_output;
  if (block->line == 0) {
    return TRUE;
  }
  g_autoptr(GString) text = g_string_new(NULL);
  body_open(in, "expected_output", NULL, FRAME_MAIN, block->line, TRUE);
  for (gsize k = block->first; k < block->end; k++) {
    in->line = k + 1;
    if (!is_code(in->lines[k])) {
      continue;
    }
    g_autofree gchar *copy = g_strdup(in->lines[k]);
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    CorelaValue line;
    if (!split_joules(in, copy, joule_list) ||
        !join_text(in, (gchar **)joule_list->pdata, joule_list->len,
                   "a line of expected_output", OUTPUT_EXAMPLE, &line)) {
      body_close(in);
      return FALSE;
    }
    g_string_append(text, line.s);
  }
  body_close(in);
  block->text = g_string_free(g_steal_pointer(&text), FALSE);
  // Checked after its lines, so that a
  // test of expect_fail can expect a failure of those
  if (in->expect_text != NULL) {
    in->line = block->line;
    return fail(in,
                "a program of expect_fail ends at its failure, so it has no "
                "expected_output");
  }
  in->printed = g_string_new(NULL);
  return TRUE;
}

static gchar *shown_text(const gchar *text, gsize len) {
  g_autofree gchar *part = g_strndup(text, len);
  g_autofree gchar *escaped = g_strescape(part, NULL);
  return g_strdup_printf("\"%s\"", escaped);
}

// The expected_output is an assert that what the program printed
// is its text, all of it and nothing more
void check_expected_output(Interp *in) {
  const ExpectedOutput *block = &in->expected_output;
  in->result->asserts_total++;
  if (g_str_equal(in->printed->str, block->text)) {
    in->result->asserts_passed++;
    return;
  }
  in->line = block->line;
  g_autofree gchar *g = shown_text(in->printed->str, in->printed->len);
  g_autofree gchar *e = shown_text(block->text, strlen(block->text));
  g_autofree gchar *msg =
      g_strdup_printf("expected_output failed: printed %s, expected %s", g, e);
  report_failure(in, msg);
}
