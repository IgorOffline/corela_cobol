#include "corela_interp.h"
#include "corela_lega.h"

static const gchar MUT_EXAMPLE[] =
    "def fill_fn: value_i32, mut into_i32_ara, from_i32_ara";
static const gchar DEF_EXAMPLE[] = "def add_fn: a_i32, b_i32 ret sum_i32";

// The parameters of a fn, each a copy of the caller's value,
// or an ara the fn reads where the caller keeps it,
// or one with mut before it,
// the caller's own var, which the fn changes,
// as in
// 'def fill_fn: value_i32, mut into_i32_ara, from_i32_ara'
static gboolean parse_slots(Interp *in, gchar **joules, gsize n,
                            const gchar *what, GArray *slots) {
  gboolean params = g_str_equal(what, "parameter");
  gboolean field = g_str_equal(what, "field");
  gboolean mut = FALSE;
  for (gsize i = 0; i < n; i++) {
    if (g_str_equal(joules[i], "mut")) {
      if (!params) {
        return fail(in,
                    "mut goes before a parameter the fn changes, and a %s "
                    "is a value it gives, as in '%s'",
                    what, MUT_EXAMPLE);
      }
      if (mut || i + 1 == n) {
        return fail(in, "mut goes before one ara, as in '%s'", MUT_EXAMPLE);
      }
      mut = TRUE;
      continue;
    }
    const gchar *name = joules[i];
    const gchar *underscore = strrchr(name, '_');
    CorelaType found;
    guint t = type_suffix(name, &found) ? (guint)found : G_MAXUINT;
    const gchar *mark = g_strrstr(name, OPTIONAL_MARK);
    CorelaType rec;
    if (mark != NULL && !g_str_has_suffix(name, ARA_SUFFIX) &&
        rec_word(mark + strlen(OPTIONAL_MARK), &rec) && is_rec(rec)) {
      t = rec + 1;
    } else if (mark != NULL && !g_str_has_suffix(name, ARA_SUFFIX)) {
      t = G_MAXUINT;
      for (gsize o = 0; o < G_N_ELEMENTS(optionals); o++) {
        if (g_str_equal(mark + strlen(OPTIONAL_MARK),
                        type_info(optionals[o].inner)->suffix)) {
          t = optionals[o].optional;
        }
      }
      if (t == G_MAXUINT) {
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
        if (!optional_of(elem, NULL) &&
            type_info(elem)->kind != KIND_OPTIONAL) {
          return fail(in,
                      "%s '%s': an ara is of %s, or of an optional of one, "
                      "for now",
                      what, name, OPTIONAL_TYPES);
        }
        ara = TRUE;
        t = elem;
      }
    }
    if (ara && field) {
      return fail(in,
                  "field '%s' is an ara, and a rec holds values, each there "
                  "or optional; the ara holds the recs instead, as in "
                  "'var spots_ara to optional_place_rec_ara max_len 8_u32'",
                  name);
    }
    if (ara && !params) {
      return fail(in,
                  "ret value '%s' is an ara, and a fn can't return an "
                  "array; the caller passes it in, with mut before it, as "
                  "in '%s'",
                  name, MUT_EXAMPLE);
    }
    if (underscore == NULL || underscore == name || t == G_MAXUINT) {
      return fail(
          in,
          "%s '%s' needs its type at the end, as in count_i32 (i32, "
          "i64, u32, u64, f32, f64, bool, str, hex_str, hex8_str or shift)",
          what, name);
    }
    if (!check_identifier(in, name, what)) {
      return FALSE;
    }
    // A value comes as a copy,
    // and what a fn makes of it goes back after ret,
    // so only an ara, which the fn gets where the caller keeps it,
    // can be changed
    if (!ara && mut) {
      return fail(in,
                  "mut goes before an ara the fn changes, and '%s' is a "
                  "value, which comes as a copy; what the fn makes of it goes "
                  "back after ret, as in 'def add_fn: amount_i32, total_i32 "
                  "ret sum_i32'",
                  name);
    }
    const gchar *by = !ara ? NULL : mut ? "mut" : "val";
    mut = FALSE;
    RecType *rt = rec_type((CorelaType)t);
    if (rt != NULL) {
      if (!check_visible(in, rt->word, rt->scope, rt->pub)) {
        return FALSE;
      }
      rt->used = TRUE;
    }
    guint index;
    if (find_slot(slots, name, &index)) {
      return fail(in, "%s '%s' is listed twice", what, name);
    }
    Slot slot = {.type = (CorelaType)t, .by = by, .ara = ara};
    name_copy(slot.name, name, sizeof slot.name);
    gsize bare = strlen(name) - strlen(type_info((CorelaType)t)->suffix) - 1 -
                 (ara ? strlen(ARA_SUFFIX) : 0);
    name_copy(slot.bare, name, MIN(bare + 1, sizeof slot.bare));
    // A call gives two or more values by these names, and a return two or
    // more, so no two are the same
    guint other;
    if (!field && find_bare(slots, slot.bare, &other)) {
      return fail(in,
                  "%s '%s' and '%s' are both given as '%s:'; name one of "
                  "them otherwise",
                  what, g_array_index(slots, Slot, other).name, name,
                  slot.bare);
    }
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

static gboolean pub_check(Interp *in, gchar **joules, gsize n) {
  if (n == 1 ||
      (!g_str_equal(joules[1], "def") && !g_str_equal(joules[1], "val") &&
       !g_str_equal(joules[1], "rec"))) {
    return fail(in,
                "pub goes before def, rec or val, as in 'pub def "
                "area_fn: side_i32 ret area_i32'");
  }
  if (scope_at(in, in->line) == 0) {
    return fail(in, "pub is only in a module, a file read with mod");
  }
  return TRUE;
}

// The lines of each rec's fields, between its di and do
typedef struct {
  RecType *rec;
  gsize first;
  gsize end;
} RecLines;

// rec NAME, or pub rec NAME, then di, a NAME_TYPE on each line, and do
static gboolean rec_header(Interp *in, gchar **joules, gsize n, gboolean pub,
                           gsize i, GArray *found) {
  if (n != 2) {
    return fail(in, "expected 'rec NAME' on a line of its own: %s",
                REC_DECLARE_EXAMPLE);
  }
  const gchar *name = joules[1];
  if (!check_identifier(in, name, "rec")) {
    return FALSE;
  }
  if (g_str_has_suffix(name, REC_SUFFIX) ||
      g_str_has_suffix(name, ARA_SUFFIX) || g_str_has_suffix(name, "_fn")) {
    return fail(in,
                "a rec is named as a thing is, as place, and its type adds "
                "_rec, as in place_rec");
  }
  CorelaType other;
  g_autofree gchar *word = g_strdup_printf("%s%s", name, REC_SUFFIX);
  if (type_suffix(word, &other) &&
      g_str_equal(type_info(other)->suffix, word)) {
    RecType *before = rec_type(other);
    g_autofree gchar *where = line_name(in, before->line);
    return fail(in, "rec %s is already declared at %s", name, where);
  }
  for (guint t = 0; t < CORELA_TYPE_BUILTIN_COUNT; t++) {
    if (g_str_equal(name, type_info((CorelaType)t)->suffix)) {
      return fail(in, "'%s' is already a type", name);
    }
  }
  gsize d = i + 1;
  while (same_source(in, d, i) && !is_code(in->lines[d])) {
    d++;
  }
  if (!same_source(in, d, i) || !g_str_equal(in->lines[d], "di")) {
    return fail(in, "expected di after 'rec %s': %s", name,
                REC_DECLARE_EXAMPLE);
  }
  gsize e = d + 1;
  while (same_source(in, e, i) && !g_str_equal(in->lines[e], "do")) {
    e++;
  }
  if (!same_source(in, e, i)) {
    return fail(in, "rec %s has no do: %s", name, REC_DECLARE_EXAMPLE);
  }
  RecLines lines = {rec_new(in, name, pub), d + 1, e};
  g_array_append_val(found, lines);
  return TRUE;
}

// A field of rec: one NAME_TYPE, as a parameter is
static gboolean rec_field(Interp *in, RecType *rt, const gchar *line) {
  g_autofree gchar *copy = g_strdup(line);
  g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
  if (!split_joules(in, copy, joule_list)) {
    return FALSE;
  }
  gchar **joules = (gchar **)joule_list->pdata;
  if (joule_list->len != 1) {
    return fail(in,
                "a field of a rec is one NAME_TYPE on a line of its own, as "
                "x_f32");
  }
  g_autoptr(GArray) slots = g_array_new(FALSE, FALSE, sizeof(Slot));
  if (!parse_slots(in, joules, 1, "field", slots)) {
    return FALSE;
  }
  const Slot *slot = &g_array_index(slots, Slot, 0);
  RecField f = {.type = slot->type, .line = in->line};
  name_copy(f.name, slot->bare, sizeof f.name);
  for (guint k = 0; k < rt->fields->len; k++) {
    if (g_str_equal(g_array_index(rt->fields, RecField, k).name, f.name)) {
      return fail(in, "%s has a field '%s' already", rt->word, f.name);
    }
  }
  RecType *sub = rec_type(f.type);
  if (rt->pub && sub != NULL && !sub->pub) {
    return fail(in,
                "pub rec %s has the field '%s', of %s, which isn't pub; a "
                "file that reads %s reads the recs in it too, so they are "
                "pub, as in 'pub rec %s'",
                rt->name, slot->name, sub->word, rt->word, sub->name);
  }
  if (rt->fields->len == CORELA_REC_FIELDS_MAX) {
    return fail(in, "%s has more than %d fields, which a rec has at most",
                rt->word, CORELA_REC_FIELDS_MAX);
  }
  g_array_append_val(rt->fields, f);
  return TRUE;
}

// Every rec is known before any field is read, as a field can be of a rec
// declared further on, and the fields of each before any is laid out
gboolean scan_recs(Interp *in) {
  g_autoptr(GArray) found = g_array_new(FALSE, FALSE, sizeof(RecLines));
  for (gsize i = 0; in->lines[i] != NULL; i++) {
    in->line = i + 1;
    if (!is_code(in->lines[i]) || (!g_str_has_prefix(in->lines[i], "rec") &&
                                   !g_str_has_prefix(in->lines[i], "pub"))) {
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
    if (g_str_equal(joules[0], "rec") &&
        !rec_header(in, joules, n, pub, i, found)) {
      return FALSE;
    }
  }
  for (guint r = 0; r < found->len; r++) {
    const RecLines *lines = &g_array_index(found, RecLines, r);
    for (gsize i = lines->first; i < lines->end; i++) {
      in->line = i + 1;
      if (g_str_equal(in->lines[i], "di")) {
        return fail(in, "a rec has fields, and no block inside it");
      }
      if (is_code(in->lines[i]) && !rec_field(in, lines->rec, in->lines[i])) {
        return FALSE;
      }
    }
    if (lines->rec->fields->len == 0) {
      in->line = lines->rec->line;
      return fail(in, "%s has no fields: %s", lines->rec->word,
                  REC_DECLARE_EXAMPLE);
    }
  }
  for (guint r = 0; r < found->len; r++) {
    if (!rec_lay_out(in, g_array_index(found, RecLines, r).rec)) {
      return FALSE;
    }
  }
  return TRUE;
}

gboolean check_recs_used(Interp *in) {
  for (guint i = 0; i < in->recs->len; i++) {
    const RecType *rt = g_ptr_array_index(in->recs, i);
    if (!rt->used && !g_str_has_prefix(rt->name, UNE_PREFIX)) {
      in->line = rt->line;
      return fail(in,
                  "%s is never used; a name that starts with %s can go "
                  "unused, as in rec %s%s",
                  rt->word, UNE_PREFIX, UNE_PREFIX, rt->name);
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
  for (gsize t = 0; t < CORELA_TYPE_BUILTIN_COUNT; t++) {
    if (g_str_equal(joule, type_info(t)->suffix)) {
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
      // A lega lists words, and ':' and ',' are marks, as '"' is
      if (g_str_equal(joule, REC_COLON) || g_str_equal(joule, REC_COMMA)) {
        continue;
      }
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

static const gchar CASE_EXAMPLE[] =
    "'expect_fail \"is never read\"_str', then 'di', a program that fails, "
    "and 'do'";

// The next line of code after i in lines, or n
static gsize next_code_line(gchar **lines, gsize n, gsize i) {
  gsize next = i + 1;
  while (next < n && !is_code(g_strstrip(lines[next]))) {
    next++;
  }
  return next;
}

// The text of 'expect_fail "TEXT"_str',
// which is some of the text of the failure, so not empty
static gboolean case_text(Interp *in, gchar **joules, gsize n, gchar **text) {
  const gchar *literal = n == 2 ? joules[1] : "";
  gsize len = strlen(literal);
  gboolean str = len >= 6 && literal[0] == '"' &&
                 g_str_has_suffix(literal, "\"_str") &&
                 memchr(literal + 1, '"', len - 6) == NULL;
  if (!str) {
    return fail(in,
                "expected 'expect_fail TEXT_str', with some of the text of "
                "the failure, as in %s",
                CASE_EXAMPLE);
  }
  if (len == 6) {
    return fail(in,
                "expect_fail needs some of the text of the failure, as in "
                "%s",
                CASE_EXAMPLE);
  }
  *text = g_strndup(literal + 1, len - 6);
  return TRUE;
}

void expect_case_free(gpointer p) {
  ExpectCase *c = p;
  g_free(c->source);
  g_free(c->text);
  g_free(c);
}

// Each block of expect_fail at the top level is a program that fails,
// a case:
// it gets the lines of its block where the file has them,
// and every
// other line blank, so its failures name the lines of the file. outer gets
// the file with the blocks blank, but for their expect_fail lines
gboolean split_cases(Interp *in, const gchar *source, gchar **outer,
                     GPtrArray *cases) {
  g_auto(GStrv) lines = g_strsplit(source, "\n", -1);
  gsize n = g_strv_length(lines);
  g_autofree gboolean *blank = g_new0(gboolean, n);
  gsize depth = 0;
  for (gsize i = 0; i < n; i++) {
    g_autofree gchar *line = g_strstrip(g_strdup(lines[i]));
    depth += g_str_equal(line, "di");
    depth -= depth > 0 && g_str_equal(line, "do");
    if (!g_str_has_prefix(line, "expect_fail") ||
        (line[11] != '\0' && line[11] != ' ' && line[11] != '\t')) {
      continue;
    }
    in->line = i + 1;
    if (depth > 0) {
      return fail(in,
                  "expect_fail is at the top level, around a program that "
                  "fails, as in %s",
                  CASE_EXAMPLE);
    }
    g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
    g_autofree gchar *text = NULL;
    if (!split_joules(in, line, joule_list) ||
        !case_text(in, (gchar **)joule_list->pdata, joule_list->len, &text)) {
      return FALSE;
    }
    gsize d = next_code_line(lines, n, i);
    if (d == n || !g_str_equal(lines[d], "di")) {
      return fail(in,
                  "expected 'di' after 'expect_fail', then the program that "
                  "fails, and 'do', as in %s",
                  CASE_EXAMPLE);
    }
    gsize e = d + 1;
    for (gsize open = 1; e < n; e++) {
      g_strstrip(lines[e]);
      open += g_str_equal(lines[e], "di");
      open -= g_str_equal(lines[e], "do");
      if (open == 0) {
        break;
      }
    }
    if (e == n) {
      return fail(in, "'expect_fail' block has no closing 'do'");
    }
    if (next_code_line(lines, n, d) == e) {
      return fail(in, "an expect_fail holds a program that fails, as in %s",
                  CASE_EXAMPLE);
    }
    g_autoptr(GString) program = g_string_new(NULL);
    for (gsize k = 0; k < n; k++) {
      g_string_append(program, k > d && k < e ? lines[k] : "");
      g_string_append_c(program, k + 1 < n ? '\n' : '\0');
      blank[k] |= k >= d && k <= e;
    }
    ExpectCase *c = g_new0(ExpectCase, 1);
    c->source = g_string_free(g_steal_pointer(&program), FALSE);
    c->text = g_steal_pointer(&text);
    c->line = i + 1;
    g_ptr_array_add(cases, c);
    i = e;
  }
  g_autoptr(GString) rest = g_string_new(NULL);
  for (gsize k = 0; k < n; k++) {
    g_string_append(rest, blank[k] ? "" : lines[k]);
    if (k + 1 < n) {
      g_string_append_c(rest, '\n');
    }
  }
  *outer = g_string_free(g_steal_pointer(&rest), FALSE);
  return TRUE;
}

// A case passes when the first failure of its program has the text
// of its expect_fail in its message, wherever it is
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

// The NAME_TYPE of a list of parameters or ret values,
// with a ',' between two, and mut before an ara that the fn changes,
// as in
// 'def fill_fn: value_i32, mut into_i32_ara, from_i32_ara';
// out gets the
// joules of the list without its ','
static gboolean comma_list(Interp *in, gchar **joules, gsize n,
                           const gchar *what, GPtrArray *out) {
  gboolean after_name = FALSE;
  for (gsize i = 0; i < n; i++) {
    if (g_str_equal(joules[i], REC_COLON)) {
      return fail(in,
                  "a fn line has one ':', right after the name of the fn, as "
                  "in '%s'",
                  DEF_EXAMPLE);
    }
    if (g_str_equal(joules[i], REC_COMMA)) {
      if (i > 0 && g_str_equal(joules[i - 1], "mut")) {
        return fail(in, "mut goes before one ara, as in '%s'", MUT_EXAMPLE);
      }
      if (!after_name || i + 1 == n) {
        return fail(in, "',' goes between two %ss, as in '%s'", what,
                    DEF_EXAMPLE);
      }
      after_name = FALSE;
      continue;
    }
    if (after_name) {
      return fail(in, "'%s' and '%s' need a ',' between them, as in '%s'",
                  joules[i - 1], joules[i], DEF_EXAMPLE);
    }
    after_name = !g_str_equal(joules[i], "mut");
    g_ptr_array_add(out, joules[i]);
  }
  return TRUE;
}

// def NAME_fn, then ':' and its parameters, then ret and its values,
// each
// list with a ',' between two, as in 'def add_fn: a_i32, b_i32 ret sum_i32'
static Fn *parse_fn_header(Interp *in, gchar **joules, gsize n, gboolean pub) {
  if (n < 2) {
    fail(in, "expected 'def NAME_fn: PARAM, ... ret NAME, ...', as in '%s'",
         DEF_EXAMPLE);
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
  gboolean listed = n > 2 && g_str_equal(joules[2], REC_COLON);
  if (n > 2 && !listed && !g_str_equal(joules[2], "ret")) {
    fail(in,
         "the parameters of a fn come after a ':' right after its name, "
         "as in '%s'",
         DEF_EXAMPLE);
    return NULL;
  }
  gsize first = listed ? 3 : 2;
  gsize k = first;
  while (k < n && !g_str_equal(joules[k], "ret")) {
    k++;
  }
  if (listed && k == first) {
    fail(in,
         "':' goes before the parameters of a fn, and a fn of none goes "
         "without it, as in 'def answer_fn ret answer_i64'");
    return NULL;
  }
  if (k + 1 == n) {
    fail(in,
         "'ret' needs at least one name, as in 'ret sum_i32'; leave 'ret' out "
         "when the fn returns nothing");
    return NULL;
  }
  g_autoptr(GPtrArray) params = g_ptr_array_new();
  g_autoptr(GPtrArray) rets = g_ptr_array_new();
  if (!comma_list(in, joules + first, k - first, "parameter", params) ||
      (k < n &&
       !comma_list(in, joules + k + 1, n - k - 1, "ret value", rets))) {
    return NULL;
  }
  Fn *fn = g_new0(Fn, 1);
  name_copy(fn->name, name, sizeof fn->name);
  fn->line = in->line;
  fn->scope = scope_at(in, in->line);
  fn->pub = pub;
  fn->params = g_array_new(FALSE, FALSE, sizeof(Slot));
  fn->rets = g_array_new(FALSE, FALSE, sizeof(Slot));
  if (!parse_slots(in, (gchar **)params->pdata, params->len, "parameter",
                   fn->params) ||
      !parse_slots(in, (gchar **)rets->pdata, rets->len, "ret value",
                   fn->rets)) {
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

// The expected_output block, from its line at i: it is in the program,
// as what it checks is what the program prints,
// there is at most one,
// and its body ends at its do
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
  gboolean items = FALSE;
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
    // The block of an expect_fail is a case, which runs on its own,
    // so the program has only its line
    if (g_str_equal(head, "expect_fail") && !pub) {
      if (scope_at(in, in->line) != 0 || source_at(in, in->line)->first != 0) {
        return fail(in,
                    "expect_fail is in the program, not in a file it reads");
      }
      continue;
    }
    items = TRUE;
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
    if (is_reader(head)) {
      continue;
    }
    // scan_recs has read a rec, to its do
    if (g_str_equal(head, "rec")) {
      while (!g_str_equal(in->lines[i], "do")) {
        i++;
      }
      continue;
    }
    // A val of the top level, a value or an ara, is worked out
    // once the scan knows the program; an ara has its elements on its line
    if (g_str_equal(head, "val")) {
      g_array_append_val(in->top_val_lines, i);
      chain_from = n < 4 || !is_ara_type(joules[3]) ? i : G_MAXSIZE;
      continue;
    }
    if (g_str_equal(head, "var")) {
      return fail(in,
                  "a var at the top level would be global, and corela has "
                  "no mutable globals; a value or an ara there is a val, "
                  "which never changes, as in 'val speed to 2d5_f32' or "
                  "'%s'",
                  TOP_ARA_EXAMPLE);
    }
    if (!is_main && !g_str_equal(head, "def")) {
      return fail(
          in,
          "expected 'rec', 'val', 'def', 'main', 'gfx_main', "
          "'pub', 'mod', 'io_raw_import' or 'expected_output' at the top "
          "level, got '%s'",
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
  // A file of only cases has no program of its own
  if (*main_line == 0 && (items || !in->cases)) {
    in->line = 1;
    return fail(in, "no 'main' or 'gfx_main' block");
  }
  return TRUE;
}

// What a val of the top level can't be: it is worked out before main,
// so it calls no fn and is of no frame
static gboolean top_val_value(Interp *in, gchar **joules, gsize n) {
  for (gsize k = 0; k < n; k++) {
    if (g_str_has_suffix(joules[k], "_fn")) {
      return fail(in,
                  "a val of the top level is worked out before main, so it "
                  "calls no fn, as '%s'",
                  joules[k]);
    }
  }
  if (g_str_has_prefix(joules[0], "gfx_next_frame") ||
      g_str_has_prefix(joules[0], "gfx_action_") ||
      g_str_has_prefix(joules[0], "gfx_mouse_")) {
    return fail(in,
                "'%s' is of a frame of gfx_main, and a val of the top level "
                "is worked out before it",
                joules[0]);
  }
  return TRUE;
}

// Each val of the top level, in the order of its lines,
// so a val can read the vals above it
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
    if (n < 4 || !g_str_equal(joules[2], "to")) {
      return fail(in,
                  "expected 'val NAME to VALUE', as in 'val speed to "
                  "2d5_f32', or 'val NAME_ara to TYPE_ara with ELEMENT ...', "
                  "as in '%s'",
                  TOP_ARA_EXAMPLE);
    }
    gboolean ara_line = is_ara_type(joules[3]);
    const gchar *name = joules[1];
    if (!check_identifier(in, name, ara_line ? "ara" : "val")) {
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
    // The elements of a val ara come after with,
    // which make_top_ara checks is there
    gsize from = ara_line ? 5 : 3;
    if (n > from && !top_val_value(in, joules + from, n - from)) {
      return FALSE;
    }
    CorelaValue value = {0};
    CorelaVar *ara = NULL;
    body_open(in, name, NULL, FRAME_MAIN, in->line, TRUE);
    gboolean ok = ara_line ? (ara = make_top_ara(in, joules, n)) != NULL
                           : eval_expr(in, joules + 3, n - 3, &value) &&
                                 exec_top_chain(in, name, i, &value);
    TopVal top = {
        .line = in->line,
        .scope = scope_at(in, in->line),
        .pub = pub,
        .ara = ara,
    };
    // The val keeps the leaves of a rec,
    // which were on the stack of its chain, before the body ends
    if (ok) {
      value_put(&top.value, &top.store, &top.store_cap,
                ara != NULL ? &ara->value : &value);
    }
    body_close(in);
    if (!ok) {
      return FALSE;
    }
    name_copy(top.name, name, sizeof top.name);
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

// The text of the expected_output, worked out before the program runs,
// as print joins values: literals, str_new_line and the vals of the top level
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
  // Checked after its lines, so that a case can expect a failure of those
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
