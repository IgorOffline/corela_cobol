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

static guint parent_of(Interp *in, guint scope) {
  return g_array_index(in->scopes, Scope, scope).parent;
}

static const gchar *scope_path(Interp *in, guint scope) {
  guint source = g_array_index(in->scopes, Scope, scope).source;
  return g_array_index(in->sources, Source, source).path;
}

// Whether an item of scope is seen at the current line: in its own file,
// and when pub in the file that reads it with mod
gboolean is_visible(Interp *in, guint scope, gboolean pub) {
  guint at = scope_at(in, in->line);
  return at == scope || (pub && at == parent_of(in, scope));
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
  return fail(in,
              "'%s' is pub in %s, so only %s, which reads it with mod, sees "
              "it",
              name, scope_path(in, scope),
              scope_path(in, parent_of(in, scope)));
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
    if ((len == 2 && g_str_has_prefix(lines[i], "fn")) ||
        (len == 3 && g_str_has_prefix(lines[i], "pub")) ||
        (len == 7 && g_str_has_prefix(lines[i], "aka_i32"))) {
      return TRUE;
    }
  }
  return FALSE;
}

static gboolean already_read(Interp *in, const gchar *name) {
  for (guint s = 1; s < in->sources->len; s++) {
    g_autofree gchar *base =
        g_path_get_basename(g_array_index(in->sources, Source, s).path);
    if (g_str_equal(base, name)) {
      return TRUE;
    }
  }
  return FALSE;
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
  if (already_read(in, name)) {
    return fail(in, "%s is already read, with mod or io_raw_import", name);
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
    fail(in,
         "%s has no fn or aka_i32, and a file read with %s has at least one",
         name, word);
    g_free(path);
    return FALSE;
  }
  if (g_str_equal(word, "mod")) {
    Scope module = {.parent = scope, .source = in->sources->len};
    scope = in->scopes->len;
    g_array_append_val(in->scopes, module);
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

gboolean read_sources(Interp *in, const gchar *source, GPtrArray *all) {
  in->sources = g_array_new(FALSE, TRUE, sizeof(Source));
  in->scopes = g_array_new(FALSE, TRUE, sizeof(Scope));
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
  g_clear_pointer(&in->line_source, g_array_unref);
}
