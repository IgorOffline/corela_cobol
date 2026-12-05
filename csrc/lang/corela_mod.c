#include "corela_interp.h"

gboolean is_reader(const gchar *joule) {
  return g_str_equal(joule, "mod") || g_str_equal(joule, "io_raw_import");
}

const Source *source_at(Interp *in, gsize line) {
  if (in->sources == NULL || in->sources->len == 0) {
    return NULL;
  }
  guint index = 0;
  if (line > 0 && line <= in->line_source->len) {
    index = g_array_index(in->line_source, guint, line - 1);
  }
  return &g_array_index(in->sources, Source, index);
}

gsize local_line(Interp *in, gsize line) {
  const Source *source = source_at(in, line);
  if (source == NULL || line <= source->first) {
    return line;
  }
  return line - source->first;
}

gchar *line_name(Interp *in, gsize line) {
  const Source *here = source_at(in, in->line);
  const Source *there = source_at(in, line);
  if (here == there) {
    return g_strdup_printf("line %" G_GSIZE_FORMAT, local_line(in, line));
  }
  return g_strdup_printf("line %" G_GSIZE_FORMAT " of %s", local_line(in, line),
                         there->path);
}

void place_now(Interp *in, const gchar **path, gsize *line) {
  const Source *source = source_at(in, in->line);
  if (in->raw_path != NULL || source == NULL) {
    *path = in->raw_path != NULL ? in->raw_path : in->path;
    *line = in->line;
    return;
  }
  *path = source->path;
  *line = local_line(in, in->line);
}

guint scope_at(Interp *in, gsize line) {
  const Source *source = source_at(in, line);
  return source == NULL ? 0 : source->scope;
}

gboolean same_source(Interp *in, gsize index, gsize home) {
  return in->lines[index] != NULL &&
         g_array_index(in->line_source, guint, index) ==
             g_array_index(in->line_source, guint, home);
}

static const gchar *scope_path(Interp *in, guint scope) {
  guint source = g_array_index(in->scopes, Scope, scope).source;
  return g_array_index(in->sources, Source, source).path;
}

static gboolean reads(Interp *in, guint reader, guint module) {
  for (guint r = 0; r < in->reads->len; r++) {
    const Read *read = &g_array_index(in->reads, Read, r);
    if (read->reader == reader && read->module == module) {
      return TRUE;
    }
  }
  return FALSE;
}

// Whether scope reads module with mod,
// itself or through the modules it reads
static gboolean reaches(Interp *in, guint scope, guint module) {
  for (guint r = 0; r < in->reads->len; r++) {
    const Read *read = &g_array_index(in->reads, Read, r);
    if (read->reader == scope &&
        (read->module == module || reaches(in, read->module, module))) {
      return TRUE;
    }
  }
  return FALSE;
}

// Whether an item of scope is seen at the current line: in its own file,
// and when pub in every file that reads it with mod
gboolean is_visible(Interp *in, guint scope, gboolean pub) {
  guint at = scope_at(in, in->line);
  return at == scope || (pub && reads(in, at, scope));
}

gboolean check_visible(Interp *in, const gchar *name, guint scope,
                       gboolean pub) {
  if (is_visible(in, scope, pub)) {
    return TRUE;
  }
  if (!pub) {
    return fail(in, "'%s' is private to %s, as it isn't pub", name,
                scope_path(in, scope));
  }
  g_autofree gchar *base = g_path_get_basename(scope_path(in, scope));
  return fail(in,
              "'%s' is pub in %s, which this file doesn't read; a file sees "
              "it once it reads it, as with 'mod \"%s\"_str'",
              name, base, base);
}

// The scopes in the order their vals of the top level are evaluated:
// a module before every file that reads it
static void order_from(Interp *in, guint scope, gboolean *seen, guint *rank,
                       guint *next) {
  seen[scope] = TRUE;
  for (guint r = 0; r < in->reads->len; r++) {
    const Read *read = &g_array_index(in->reads, Read, r);
    if (read->reader == scope && !seen[read->module]) {
      order_from(in, read->module, seen, rank, next);
    }
  }
  rank[scope] = (*next)++;
}

guint *scope_order(Interp *in) {
  g_autofree gboolean *seen = g_new0(gboolean, in->scopes->len);
  guint *rank = g_new0(guint, in->scopes->len);
  guint next = 0;
  order_from(in, 0, seen, rank, &next);
  return rank;
}

gboolean check_fns_visible(Interp *in) {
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
    for (guint k = 0; k < joule_list->len; k++) {
      const Fn *fn = find_fn(in, g_ptr_array_index(joule_list, k));
      if (fn != NULL && !check_visible(in, fn->name, fn->scope, fn->pub)) {
        return FALSE;
      }
    }
  }
  return TRUE;
}

static guint add_source(Interp *in, GPtrArray *all, gchar *path,
                        const gchar *text, guint scope) {
  gchar **lines = g_strsplit(text, "\n", -1);
  guint index = in->sources->len;
  Source source = {.path = path, .first = all->len, .scope = scope};
  for (gsize i = 0; lines[i] != NULL; i++) {
    g_strstrip(lines[i]);
    g_ptr_array_add(all, lines[i]);
    g_array_append_val(in->line_source, index);
    source.count++;
  }
  g_free(lines);
  g_array_append_val(in->sources, source);
  return index;
}

static gboolean has_item(const gchar *text) {
  g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
  for (gsize i = 0; lines[i] != NULL; i++) {
    g_strstrip(lines[i]);
    gsize len = strcspn(lines[i], " \t\r");
    g_autofree gchar *head = g_strndup(lines[i], len);
    if (g_str_equal(head, "def") || g_str_equal(head, "pub") ||
        g_str_equal(head, "rec")) {
      return TRUE;
    }
  }
  return FALSE;
}

// The source of a file already read, or 0 when it isn't read yet
static guint read_before(Interp *in, const gchar *name) {
  for (guint s = 1; s < in->sources->len; s++) {
    g_autofree gchar *base =
        g_path_get_basename(g_array_index(in->sources, Source, s).path);
    if (g_str_equal(base, name)) {
      return s;
    }
  }
  return 0;
}

// The scope of a source read with mod, or 0 when io_raw_import read it
static guint module_of(Interp *in, guint source) {
  guint scope = g_array_index(in->sources, Source, source).scope;
  return scope != 0 && g_array_index(in->scopes, Scope, scope).source == source
             ? scope
             : 0;
}

// A module read before is read again by one more file, and is still read once;
// io_raw_import reads a file once, as its lines are written there
static gboolean read_again(Interp *in, const gchar *word, const gchar *name,
                           guint source, guint scope) {
  guint module = module_of(in, source);
  if (!g_str_equal(word, "mod") || module == 0) {
    return fail(in,
                "%s is already read, with %s, and a file that io_raw_import "
                "reads is read once, as its lines are written there; files "
                "that share one read it with mod, as in 'mod \"%s\"_str'",
                name, module == 0 ? "io_raw_import" : "mod", name);
  }
  g_autofree gchar *reader = g_path_get_basename(scope_path(in, scope));
  if (module == scope) {
    return fail(in, "%s can't read itself with mod", reader);
  }
  if (reads(in, scope, module)) {
    return fail(in,
                "%s already reads %s with mod, and one 'mod \"%s\"_str' is "
                "enough",
                reader, name, name);
  }
  if (reaches(in, module, scope)) {
    return fail(in,
                "%s can't read %s with mod, as %s reads %s, itself or "
                "through the modules it reads; what both use goes in a "
                "module that both read",
                reader, name, name, reader);
  }
  Read read = {.reader = scope, .module = module};
  g_array_append_val(in->reads, read);
  return TRUE;
}

static gchar *file_name(Interp *in, gchar **joules, gsize n) {
  const gchar *word = joules[0];
  const gchar *literal = n == 2 ? joules[1] : "";
  gsize len = strlen(literal);
  if (n != 2 || literal[0] != '"' || len < 6 ||
      !g_str_has_suffix(literal, "\"_str")) {
    fail(in,
         "expected '%s \"NAME.corela\"_str', as in '%s \"camera.corela\"_str'",
         word, word);
    return NULL;
  }
  gchar *name = g_strndup(literal + 1, len - 6);
  gsize name_len = strlen(name);
  if (name_len <= strlen(CORELA_SUFFIX) || name[0] == '.' ||
      !g_str_has_suffix(name, CORELA_SUFFIX) || strchr(name, '/') != NULL ||
      strchr(name, '\\') != NULL) {
    fail(in,
         "%s takes the name of a .corela file in the directory of the "
         "program, as in %s \"camera.corela\"_str",
         word, word);
    g_free(name);
    return NULL;
  }
  return name;
}

static gboolean read_one(Interp *in, GPtrArray *all, gchar **joules, gsize n,
                         guint scope, const gchar *dir, const gchar *program) {
  const gchar *word = joules[0];
  g_autofree gchar *name = file_name(in, joules, n);
  if (name == NULL) {
    return FALSE;
  }
  if (g_str_equal(name, LEGA_FILE)) {
    return fail(in, "%s is the lega of the directory, so %s can't read it",
                LEGA_FILE, word);
  }
  if (g_str_equal(name, program)) {
    return fail(in, "a program can't read itself with %s", word);
  }
  guint before = read_before(in, name);
  if (before != 0) {
    return read_again(in, word, name, before, scope);
  }
  gchar *path = g_str_equal(dir, ".") && !g_str_has_prefix(in->path, "./")
                    ? g_strdup(name)
                    : g_build_path("/", dir, name, NULL);
  gint found = find_file(in, dir, name);
  if (found <= 0) {
    if (found == 0) {
      fail(in, "can't read %s: No such file or directory", path);
    }
    g_free(path);
    return FALSE;
  }
  g_autofree gchar *text = NULL;
  gsize len = 0;
  g_autoptr(GError) error = NULL;
  if (!g_file_get_contents(path, &text, &len, &error)) {
    fail(in, "can't read %s: %s", path,
         error->code == G_FILE_ERROR_NOENT ? "No such file or directory"
                                           : error->message);
    g_free(path);
    return FALSE;
  }
  if (!check_text(in, path, text, len)) {
    g_free(path);
    return FALSE;
  }
  if (!has_item(text)) {
    fail(in, "%s has no fn or rec, and a file read with %s has at least one",
         name, word);
    g_free(path);
    return FALSE;
  }
  if (g_str_equal(word, "mod")) {
    Scope module = {.source = in->sources->len};
    Read read = {.reader = scope, .module = in->scopes->len};
    g_array_append_val(in->scopes, module);
    g_array_append_val(in->reads, read);
    scope = read.module;
  }
  add_source(in, all, path, text, scope);
  return TRUE;
}

// 1 when dir has the file name, 0 when it hasn't, and -1 after a failure
// It is there once and in that case, as Windows ignores case: there, mod
// "shape.corela"_str would read Shape.corela, and of shape.corela and
// Shape.corela, only one is seen
gint find_file(Interp *in, const gchar *dir, const gchar *name) {
  g_autoptr(GError) error = NULL;
  GDir *listing = g_dir_open(dir, 0, &error);
  if (listing == NULL) {
    fail(in, "can't read the directory %s: %s", dir, error->message);
    return -1;
  }
  g_autoptr(GPtrArray) found = g_ptr_array_new_with_free_func(g_free);
  for (const gchar *entry; (entry = g_dir_read_name(listing)) != NULL;) {
    if (g_ascii_strcasecmp(entry, name) == 0) {
      g_ptr_array_add(found, g_strdup(entry));
    }
  }
  g_dir_close(listing);
  if (found->len > 1) {
    g_ptr_array_sort(found, (GCompareFunc)g_strcmp0);
    g_ptr_array_add(found, NULL);
    g_autofree gchar *names = g_strjoinv(", ", (gchar **)found->pdata);
    fail(in,
         "the directory has %u files named %s in any case, %s, and Windows, "
         "which ignores case, sees one",
         found->len - 1, name, names);
    return -1;
  }
  if (found->len == 1 && !g_str_equal(g_ptr_array_index(found, 0), name)) {
    fail(in, "the file is %s, not %s, and only Windows ignores the difference",
         (const gchar *)g_ptr_array_index(found, 0), name);
    return -1;
  }
  return (gint)found->len;
}

// The line of a byte of text
static gsize line_at(const gchar *text, gsize offset) {
  gsize line = 1;
  for (gsize i = 0; i < offset; i++) {
    line += text[i] == '\n';
  }
  return line;
}

// A file corela reads is UTF-8 text up to 1 MiB, without NUL bytes
gboolean check_text(Interp *in, const gchar *path, const gchar *text,
                    gsize len) {
  const gchar *raw_path = in->raw_path;
  gsize line = in->line;
  in->raw_path = path;
  const gchar *nul = memchr(text, '\0', len);
  const gchar *end = NULL;
  gboolean ok = TRUE;
  if (len > CORELA_FILE_MAX) {
    in->line = 0;
    ok = fail(in,
              "the file has %" G_GSIZE_FORMAT
              " bytes, and corela reads at most 1 MiB, 1_048_576 bytes",
              len);
  } else if (nul != NULL) {
    in->line = line_at(text, (gsize)(nul - text));
    ok = fail(in, "this line has a NUL byte, which text has none of");
  } else if (!g_utf8_validate_len(text, len, &end)) {
    in->line = line_at(text, (gsize)(end - text));
    ok = fail(in, "this line is not UTF-8, and corela reads UTF-8 text");
  }
  if (ok) {
    in->raw_path = raw_path;
    in->line = line;
  }
  return ok;
}

// A line that starts with with gives more to the line right above it,
// in its file:
// more 'NAME: VALUE' pairs to a call, a gfx statement or a rec,
// or more elements to an ara, so every pass reads them as one line, at the first
static gboolean join_with_lines(Interp *in, GPtrArray *all) {
  gsize into = G_MAXSIZE;
  for (gsize i = 0; i < all->len; i++) {
    gchar *line = g_ptr_array_index(all, i);
    gboolean with = g_str_has_prefix(line, "with") &&
                    (line[4] == '\0' || line[4] == ' ' || line[4] == '\t');
    if (!with) {
      into = is_code(line) ? i : G_MAXSIZE;
      continue;
    }
    in->line = i + 1;
    // A line of one word, as di or return, takes nothing more
    if (into == G_MAXSIZE ||
        strpbrk(g_ptr_array_index(all, into), " \t") == NULL ||
        g_array_index(in->line_source, guint, into) !=
            g_array_index(in->line_source, guint, i)) {
      return fail(in,
                  "a line that starts with with gives more to the line right "
                  "above it, as in 'call burst_fn with x: x, y: y' and then "
                  "'with z: z'");
    }
    // The line is stripped, so a with of nothing ends it
    if (line[4] == '\0') {
      return fail(in,
                  "with gives more to the line above it, so a pair or an "
                  "element follows it, as in 'with z: z'");
    }
    gchar *joined = g_strconcat(g_ptr_array_index(all, into), " ", line, NULL);
    g_free(g_ptr_array_index(all, into));
    all->pdata[into] = joined;
    g_free(line);
    all->pdata[i] = g_strdup("");
  }
  return TRUE;
}

// The value of a line that starts a chain,
// after the to of a val, var,
// pub val or 'NAME to', or NULL
static const gchar *chain_value(const gchar *line, gsize *prefix) {
  const gchar *to = strstr(line, " to ");
  if (to == NULL || memchr(line, '"', (gsize)(to - line)) != NULL) {
    return NULL;
  }
  g_autofree gchar *head = g_strndup(line, (gsize)(to - line));
  g_auto(GStrv) words = g_strsplit(head, " ", -1);
  guint n = g_strv_length(words);
  gboolean declares =
      g_str_equal(words[0], "val") || g_str_equal(words[0], "var");
  gboolean starts =
      n == 1 || (n == 2 && declares) ||
      (n == 3 && g_str_equal(words[0], "pub") && g_str_equal(words[1], "val"));
  if (!starts) {
    return NULL;
  }
  *prefix = (gsize)(to - line) + 4;
  return to + 4;
}

// One joule: a name, a number or a str, with nothing after it
static gboolean one_joule(const gchar *value) {
  if (value[0] == '"') {
    const gchar *end = strchr(value + 1, '"');
    return end != NULL && strchr(end, ' ') == NULL;
  }
  return strchr(value, ' ') == NULL;
}

// The next line of code after i, or all->len
static gsize next_code(GPtrArray *all, gsize i) {
  gsize next = i + 1;
  while (next < all->len && !is_code(g_ptr_array_index(all, next))) {
    next++;
  }
  return next;
}

// A chain starts with an operation, and each then line does one more,
// so a value alone on its first line goes into the first operation;
// a call of a fn that takes nothing is an operation of its own
static gboolean check_chain_starts(Interp *in, GPtrArray *all) {
  for (gsize i = 0; i < all->len; i++) {
    const gchar *line = g_ptr_array_index(all, i);
    gsize next = next_code(all, i);
    if (!is_code(line) || next == all->len ||
        !g_str_has_prefix(g_ptr_array_index(all, next), "then ")) {
      continue;
    }
    gsize prefix = 0;
    const gchar *value = chain_value(line, &prefix);
    if (value == NULL || !one_joule(value) || g_str_has_suffix(value, "_fn")) {
      continue;
    }
    const gchar *step =
        (const gchar *)g_ptr_array_index(all, next) + strlen("then ");
    // A str goes on with str_add lines, which exec_then says
    if (g_str_has_prefix(step, "str_add")) {
      continue;
    }
    gsize after = next_code(all, next);
    gboolean more = after < all->len &&
                    g_str_has_prefix(g_ptr_array_index(all, after), "then ");
    // as, some_or and some_else follow their value, and the others lead it
    gboolean follows = g_str_has_prefix(step, "as ") ||
                       g_str_has_prefix(step, "some_or ") ||
                       g_str_has_prefix(step, "some_else ");
    g_autofree gchar *start = g_strndup(line, prefix);
    g_autofree gchar *op = g_strdup(step);
    gchar *rest = strchr(op, ' ');
    if (rest != NULL) {
      *rest++ = '\0';
    }
    g_autofree gchar *meant =
        follows        ? g_strdup_printf("%s%s %s", start, value, step)
        : rest != NULL ? g_strdup_printf("%s%s %s %s", start, op, value, rest)
                       : g_strdup_printf("%s%s %s", start, op, value);
    in->line = i + 1;
    return fail(in,
                "a chain starts with an operation, so '%s' goes into the "
                "first one, as in '%s'%s",
                value, meant,
                more ? ", and the then lines after that one stay" : "");
  }
  return TRUE;
}

// A block and what checks its pass: the line of its head and of its di,
// how many lines it holds of its own, and the line of its pass
typedef struct {
  gsize head;
  gsize open;
  gsize count;
  gsize pass;
} PassBlock;

// The word of an if, else if or else that heads a block, or NULL
static const gchar *branch_word(const gchar *head) {
  return g_str_has_prefix(head, "if ")        ? "if"
         : g_str_has_prefix(head, "else if ") ? "else if"
         : g_str_equal(head, "else")          ? "else"
                                              : NULL;
}

// A block that does nothing holds pass, so an empty one is never a body left
// out by mistake, and pass fills a block that holds nothing else, where a
// block has to be, as the body of a fn or of gfx_camera_3d; an if, else if
// or else that does nothing goes, or asks the opposite when an else follows
// it. A rec lists its fields and an expected_output the lines it prints,
// which have their own checks
static gboolean check_pass(Interp *in, GPtrArray *all) {
  g_autoptr(GArray) blocks = g_array_new(FALSE, FALSE, sizeof(PassBlock));
  gsize last = all->len;
  for (gsize i = 0; i < all->len; i++) {
    const gchar *line = g_ptr_array_index(all, i);
    if (!is_code(line)) {
      continue;
    }
    if (g_str_equal(line, "di")) {
      // The head of a block is its first line, before its and and or lines
      gsize head = last;
      while (head < all->len &&
             (g_str_has_prefix(g_ptr_array_index(all, head), "and ") ||
              g_str_has_prefix(g_ptr_array_index(all, head), "or "))) {
        gsize back = head;
        while (back > 0 && !is_code(g_ptr_array_index(all, back - 1))) {
          back--;
        }
        head = back > 0 ? back - 1 : all->len;
      }
      PassBlock block = {.head = head, .open = i, .count = 0, .pass = all->len};
      g_array_append_val(blocks, block);
    } else if (g_str_equal(line, "do") && blocks->len > 0) {
      PassBlock block = g_array_index(blocks, PassBlock, blocks->len - 1);
      g_array_set_size(blocks, blocks->len - 1);
      const gchar *head =
          block.head < all->len ? g_ptr_array_index(all, block.head) : "";
      const gchar *word = branch_word(head);
      gboolean listing = g_str_has_prefix(head, "rec ") ||
                         g_str_has_prefix(head, "pub rec ") ||
                         g_str_equal(head, "expected_output");
      gboolean nothing = block.count == 0 || block.pass < all->len;
      if (block.count == 0 && word == NULL && !listing) {
        in->line = block.open + 1;
        return fail(in,
                    "a block that does nothing holds pass, as in 'di', then "
                    "'pass', then 'do'");
      }
      if (block.pass < all->len && block.count > 1) {
        in->line = block.pass + 1;
        return fail(in,
                    "pass fills a block that holds nothing else, and this "
                    "one holds other lines, so pass goes");
      }
      if (nothing && word != NULL) {
        gsize next = i + 1;
        while (next < all->len && !is_code(g_ptr_array_index(all, next))) {
          next++;
        }
        gboolean followed =
            next < all->len &&
            (g_str_has_prefix(g_ptr_array_index(all, next), "else ") ||
             g_str_equal(g_ptr_array_index(all, next), "else"));
        in->line = block.head + 1;
        if (followed && !g_str_equal(word, "else")) {
          return fail(in,
                      "an %s that does nothing asks the opposite instead, "
                      "and holds the block of what follows it, as in 'if "
                      "count ge 3_i32' and that block for 'if count lt "
                      "3_i32', 'di', 'pass', 'do', then 'else' and that "
                      "block",
                      word);
        }
        return fail(in, "an %s that does nothing goes, with its block", word);
      }
    } else if (blocks->len > 0) {
      PassBlock *block = &g_array_index(blocks, PassBlock, blocks->len - 1);
      block->count++;
      if (g_str_equal(line, "pass")) {
        block->pass = i;
      }
    }
    last = i;
  }
  return TRUE;
}

// 'count to count' leaves count as it was,
// so a line changes a name to what it is not
static gboolean check_self_assign(Interp *in, GPtrArray *all) {
  for (gsize i = 0; i < all->len; i++) {
    const gchar *line = g_ptr_array_index(all, i);
    const gchar *to = strstr(line, " to ");
    gsize len = to != NULL ? (gsize)(to - line) : 0;
    if (!is_code(line) || to == NULL || strchr(line, ' ') != to ||
        strlen(to + 4) != len || strncmp(line, to + 4, len) != 0) {
      continue;
    }
    in->line = i + 1;
    return fail(in, "'%s' leaves %.*s as it is, so the line goes", line,
                (int)(to - line), line);
  }
  return TRUE;
}

gboolean read_sources(Interp *in, const gchar *source, GPtrArray *all) {
  in->sources = g_array_new(FALSE, TRUE, sizeof(Source));
  in->scopes = g_array_new(FALSE, TRUE, sizeof(Scope));
  in->reads = g_array_new(FALSE, TRUE, sizeof(Read));
  in->line_source = g_array_new(FALSE, FALSE, sizeof(guint));
  Scope top = {0};
  g_array_append_val(in->scopes, top);
  add_source(in, all, g_strdup(in->path), source, 0);
  g_autofree gchar *dir = g_path_get_dirname(in->path);
  g_autofree gchar *program = g_path_get_basename(in->path);
  for (guint s = 0; s < in->sources->len; s++) {
    Source here = g_array_index(in->sources, Source, s);
    guint depth = 0;
    for (gsize i = here.first; i < here.first + here.count; i++) {
      const gchar *line = g_ptr_array_index(all, i);
      in->line = i + 1;
      if (g_str_equal(line, "di")) {
        depth++;
      } else if (g_str_equal(line, "do") && depth > 0) {
        depth--;
      }
      if (depth > 0 || !is_code(line)) {
        continue;
      }
      g_autofree gchar *copy = g_strdup(line);
      g_autoptr(GPtrArray) joule_list = g_ptr_array_new();
      if (!split_joules(in, copy, joule_list)) {
        return FALSE;
      }
      gchar **joules = (gchar **)joule_list->pdata;
      if (is_reader(joules[0]) && !read_one(in, all, joules, joule_list->len,
                                            here.scope, dir, program)) {
        return FALSE;
      }
    }
  }
  if (!join_with_lines(in, all) || !check_pass(in, all) ||
      !check_self_assign(in, all) || !check_chain_starts(in, all)) {
    return FALSE;
  }
  g_ptr_array_add(all, NULL);
  in->lines = (gchar **)all->pdata;
  return TRUE;
}

void sources_free(Interp *in) {
  for (guint s = 0; in->sources != NULL && s < in->sources->len; s++) {
    g_free(g_array_index(in->sources, Source, s).path);
  }
  g_clear_pointer(&in->sources, g_array_unref);
  g_clear_pointer(&in->scopes, g_array_unref);
  g_clear_pointer(&in->reads, g_array_unref);
  g_clear_pointer(&in->line_source, g_array_unref);
}
