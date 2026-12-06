#include "corela_interp.h"

// A corela application has its settings in the directory of its programs,
// next to lega.corela, in two ini files:
//
// Each value of both is a corela value with its type, as a val is, as
// 512_u32, 1d25_f32, "W"_str or true_bool
//
// regina.ini is the same for every application, and every application has
// one, and each of its keys takes one type. Its group meta names the
// application and the corela it is written for, and it runs on that corela
// only, unless skip_version_check = true_bool
//
//   [meta]
//   name = "shapes"_str
//   version = "0.3.0"_str
//
// An application of gfx_main has the group gfx too, the size of its window
// in pixels and, if not 30, the most frames it shows a second, and if not
// 60, how many degrees gfx_camera_3d sees from top to bottom; and it can
// have the group action, its Input Map
//
//   [gfx]
//   width = 512_u32
//   height = 288_u32
//   fps_max = 60_u32
//   fov = 75_u32
//
//   [action]
//   walk = "W"_str
//   fire = "MOUSE_LEFT"_str
//   quit = "ESCAPE"_str
//
// It can have the group font, which names the TrueType fonts of
// gfx_draw_text, each a file in the directory of the application or below
// it, as font_label; and the group mouse, how far gfx_mouse_move_x and
// gfx_mouse_move_y say the locked mouse moved, and whether either way is
// turned around. Sensitivity: An f32 that the
// pixels the mouse moved are multiplied by, 1d0_f32 if not given, so a
// program that turns 0.022 degrees a pixel, turns as
// it does with the same sensitivity
//
//   [font]
//   label = "font/IntelOneMono-Medium.ttf"_str
//
//   [mouse]
//   sensitivity = 1d25_f32
//   invert_x = false_bool
//   invert_y = true_bool
//
// mono.ini is the application's own, with the groups and keys it chooses,
// and an application has one or none. The programs read its values as
// mono_GROUP_KEY, as mono_player_walk_speed
//
//   [player]
//   walk_speed = 2d5_f32
//   run_speed = 5d0_f32

static const gchar REGINA_FILE[] = "regina.ini";
static const gchar MONO_FILE[] = "mono.ini";

typedef gboolean (*IniGroup)(Interp *in, const gchar *group, gpointer data);
typedef gboolean (*IniKey)(Interp *in, const gchar *group, const gchar *key,
                           const gchar *value, gpointer data);

// The lines of an ini file are blank, # comments, [GROUP] or KEY = VALUE,
// and each group, and each key of a group, is there once
static gboolean ini_read(Interp *in, const gchar *text, IniGroup on_group,
                         IniKey on_key, gpointer data) {
  g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
  g_autoptr(GHashTable) seen =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  g_autofree gchar *group = NULL;
  for (gsize i = 0; lines[i] != NULL; i++) {
    in->line = i + 1;
    gchar *line = g_strstrip(lines[i]);
    if (*line == '\0' || *line == '#') {
      continue;
    }
    gpointer at;
    if (*line == '[') {
      gsize len = strlen(line);
      if (len < 3 || line[len - 1] != ']') {
        return fail(in,
                    "a group is a name in brackets, as in [meta], so not "
                    "'%s'",
                    line);
      }
      line[len - 1] = '\0';
      const gchar *name = g_strstrip(line + 1);
      if (g_hash_table_lookup_extended(seen, name, NULL, &at)) {
        return fail(in, "the group %s is already at line %" G_GSIZE_FORMAT,
                    name, GPOINTER_TO_SIZE(at));
      }
      g_hash_table_insert(seen, g_strdup(name), GSIZE_TO_POINTER(in->line));
      g_free(group);
      group = g_strdup(name);
      if (!on_group(in, group, data)) {
        return FALSE;
      }
      continue;
    }
    gchar *equals = strchr(line, '=');
    if (equals == NULL) {
      return fail(in, "expected [GROUP], KEY = VALUE or a # comment, got '%s'",
                  line);
    }
    *equals = '\0';
    const gchar *key = g_strstrip(line);
    const gchar *value = g_strstrip(equals + 1);
    if (*key == '\0') {
      return fail(in,
                  "a key has a name before its =, as in name = \"shapes\"_str");
    }
    if (group == NULL) {
      return fail(in,
                  "'%s' is outside a group; a key follows the [GROUP] it is "
                  "in",
                  key);
    }
    g_autofree gchar *full = g_strdup_printf("%s\n%s", group, key);
    if (g_hash_table_lookup_extended(seen, full, NULL, &at)) {
      return fail(in, "%s is already at line %" G_GSIZE_FORMAT, key,
                  GPOINTER_TO_SIZE(at));
    }
    g_hash_table_insert(seen, g_steal_pointer(&full),
                        GSIZE_TO_POINTER(in->line));
    if (!on_key(in, group, key, value, data)) {
      return FALSE;
    }
  }
  return TRUE;
}

// Reads the ini file of the directory, which is there once, in lower case;
// one that may be left out and isn't there leaves *text NULL
static gboolean ini_file(Interp *in, const gchar *file, gboolean required,
                         gchar **path, gchar **text) {
  g_autofree gchar *dir = g_path_get_dirname(in->path);
  *path = g_build_path("/", dir, file, NULL);
  *text = NULL;
  in->raw_path = *path;
  in->line = 0;
  gint found = find_file(in, dir, file);
  if (found <= 0) {
    return found == 0 &&
           (!required ||
            fail(in,
                 "No such file or directory, and every corela application "
                 "has a %s in its directory",
                 file));
  }
  g_autoptr(GError) error = NULL;
  gsize len = 0;
  if (!g_file_get_contents(*path, text, &len, &error)) {
    return fail(in, "%s", error->message);
  }
  return check_text(in, *path, *text, len);
}

typedef struct {
  gsize meta;
  gsize gfx;
  gchar *name;
  gchar *version;
  gsize version_line;
  gboolean skip;
} Regina;

static gboolean regina_group(Interp *in, const gchar *group, gpointer data) {
  Regina *regina = data;
  if (g_str_equal(group, "meta")) {
    regina->meta = in->line;
  } else if (g_str_equal(group, "gfx")) {
    regina->gfx = in->line;
    in->has_gfx = TRUE;
  } else if (!g_str_equal(group, "action") && !g_str_equal(group, "font") &&
             !g_str_equal(group, "mouse")) {
    return fail(in,
                "%s has the groups meta, gfx, action, font and mouse for now, "
                "not '%s'",
                REGINA_FILE, group);
  }
  return TRUE;
}

// A value of regina.ini, one corela value of the type of its key,
// as width = 512_u32; example is what a message shows after KEY =
static gboolean regina_value(Interp *in, const gchar *key, const gchar *value,
                             CorelaType want, const gchar *example,
                             CorelaValue *out) {
  if (!parse_ini_value(in, key, value, example, out)) {
    return FALSE;
  }
  if (out->type != want) {
    return fail(in, "%s is %s, as in %s = %s, not %s", key, type_name(want),
                key, example, type_name(out->type));
  }
  return TRUE;
}

// A str with text in it, as "shapes"_str
static gboolean regina_text(Interp *in, const gchar *key, const gchar *value,
                            const gchar *example, gchar **out) {
  CorelaValue v;
  if (!regina_value(in, key, value, CORELA_TYPE_STR, example, &v)) {
    return FALSE;
  }
  if (v.s[0] == '\0') {
    return fail(in, "%s is a str with text in it, as in %s = %s", key, key,
                example);
  }
  *out = g_strdup(v.s);
  return TRUE;
}

// A u32 from min to max, which range says, as 1_920_u32
static gboolean regina_number(Interp *in, const gchar *key, const gchar *value,
                              guint32 min, guint32 max, const gchar *range,
                              const gchar *example, guint32 *out) {
  CorelaValue v;
  if (!regina_value(in, key, value, CORELA_TYPE_U32, example, &v)) {
    return FALSE;
  }
  if (v.u < min || v.u > max) {
    return fail(in, "%s is from %s, as in %s = %s, not '%s'", key, range, key,
                example, value);
  }
  *out = (guint32)v.u;
  return TRUE;
}

// An f32 from min to max, which range says, as 1d25_f32
static gboolean regina_real(Interp *in, const gchar *key, const gchar *value,
                            gdouble min, gdouble max, const gchar *range,
                            const gchar *example, gdouble *out) {
  CorelaValue v;
  if (!regina_value(in, key, value, CORELA_TYPE_F32, example, &v)) {
    return FALSE;
  }
  if (v.f < min || v.f > max) {
    return fail(in, "%s is from %s, as in %s = %s, not '%s'", key, range, key,
                example, value);
  }
  *out = v.f;
  return TRUE;
}

static gboolean gfx_key(Interp *in, const gchar *key, const gchar *value) {
  if (g_str_equal(key, "width")) {
    return regina_number(in, key, value, 16, 8192, "16_u32 to 8_192_u32",
                         "512_u32", &in->window.width);
  }
  if (g_str_equal(key, "height")) {
    return regina_number(in, key, value, 16, 8192, "16_u32 to 8_192_u32",
                         "288_u32", &in->window.height);
  }
  if (g_str_equal(key, "fps_max")) {
    return regina_number(in, key, value, 1, 240, "1_u32 to 240_u32", "30_u32",
                         &in->window.fps_max);
  }
  if (g_str_equal(key, "fov")) {
    return regina_number(in, key, value, 1, 179, "1_u32 to 179_u32", "60_u32",
                         &in->window.fov);
  }
  return fail(in,
              "the group gfx has only the keys width, height, fps_max and "
              "fov, not '%s'",
              key);
}

static gboolean mono_word(Interp *in, const gchar *what, const gchar *word);

// An action of the group action is a word, and the program reads it as
// action_WORD; it is bound to a key or a button of the mouse
static gboolean action_key(Interp *in, const gchar *key, const gchar *value) {
  if (!mono_word(in, "action", key)) {
    return FALSE;
  }
  g_autofree gchar *name = g_strconcat(ACTION_PREFIX, key, NULL);
  if (strlen(name) >= CORELA_NAME_MAX) {
    return fail(in, "%s is longer than the %d bytes of a name", name,
                CORELA_NAME_MAX - 1);
  }
  g_autofree gchar *text = NULL;
  if (!regina_text(in, key, value, "\"W\"_str", &text)) {
    return FALSE;
  }
  guint code;
  if (!binding_code(text, &code)) {
    return fail(in,
                "%s is bound to a key or a button of the mouse, as in %s = "
                "\"W\"_str: %s",
                key, key, binding_names());
  }
  g_hash_table_insert(in->actions, g_steal_pointer(&name),
                      GUINT_TO_POINTER(code));
  return TRUE;
}

// A TrueType file starts with the version of its outlines
static gboolean is_font(GBytes *bytes) {
  gsize len;
  const guint8 *data = g_bytes_get_data(bytes, &len);
  return len >= 12 &&
         (memcmp(data, "\x00\x01\x00\x00", 4) == 0 ||
          memcmp(data, "true", 4) == 0 || memcmp(data, "OTTO", 4) == 0);
}

// A key of the group font is a word, and the program reads it as font_WORD;
// its file is in the directory of the application or below it
static gboolean font_key(Interp *in, const gchar *key, const gchar *value) {
  static const gchar EXAMPLE[] = "\"font/IntelOneMono-Medium.ttf\"_str";
  if (!mono_word(in, "font", key)) {
    return FALSE;
  }
  g_autofree gchar *name = g_strconcat(FONT_PREFIX, key, NULL);
  if (strlen(name) >= CORELA_NAME_MAX) {
    return fail(in, "%s is longer than the %d bytes of a name", name,
                CORELA_NAME_MAX - 1);
  }
  if (in->window.fonts == CORELA_FONTS_MAX) {
    G_STATIC_ASSERT(CORELA_FONTS_MAX == 16);
    return fail(in, "[font] has 16 fonts at most");
  }
  g_autofree gchar *file = NULL;
  if (!regina_text(in, key, value, EXAMPLE, &file)) {
    return FALSE;
  }
  g_auto(GStrv) parts = g_strsplit(file, "/", -1);
  gboolean below = !g_path_is_absolute(file) && strchr(file, '\\') == NULL;
  for (gsize i = 0; below && parts[i] != NULL; i++) {
    below = parts[i][0] != '\0' && !g_str_equal(parts[i], ".") &&
            !g_str_equal(parts[i], "..");
  }
  if (!below) {
    return fail(in,
                "a font is in the directory of the application or below it, "
                "with / between its folders, as in %s = %s, so not \"%s\"_str",
                key, EXAMPLE, file);
  }
  g_autofree gchar *dir = g_path_get_dirname(in->path);
  g_autofree gchar *path = g_build_filename(dir, file, NULL);
  g_autofree gchar *data = NULL;
  gsize size = 0;
  g_autoptr(GError) error = NULL;
  if (!g_file_get_contents(path, &data, &size, &error)) {
    return fail(in, "%s: %s", file, error->message);
  }
  GBytes *bytes = g_bytes_new_take(g_steal_pointer(&data), size);
  if (size > G_MAXINT || !is_font(bytes)) {
    g_bytes_unref(bytes);
    return fail(in, "%s is not a TrueType font, as a .ttf file is", file);
  }
  in->window.font_data[in->window.fonts++] = bytes;
  g_hash_table_insert(in->fonts, g_steal_pointer(&name),
                      GUINT_TO_POINTER(in->window.fonts));
  return TRUE;
}

static gboolean regina_bool(Interp *in, const gchar *key, const gchar *value,
                            gboolean *out) {
  CorelaValue v;
  if (!regina_value(in, key, value, CORELA_TYPE_BOOL, "true_bool", &v)) {
    return FALSE;
  }
  *out = v.b;
  return TRUE;
}

static gboolean mouse_key(Interp *in, const gchar *key, const gchar *value) {
  if (g_str_equal(key, "sensitivity")) {
    return regina_real(in, key, value, 0.01, 20.0, "0d01_f32 to 20d0_f32",
                       "1d25_f32", &in->mouse_sensitivity);
  }
  if (g_str_equal(key, "invert_x")) {
    return regina_bool(in, key, value, &in->mouse_invert_x);
  }
  if (g_str_equal(key, "invert_y")) {
    return regina_bool(in, key, value, &in->mouse_invert_y);
  }
  return fail(in,
              "the group mouse has only the keys sensitivity, invert_x and "
              "invert_y, not '%s'",
              key);
}

static gboolean regina_key(Interp *in, const gchar *group, const gchar *key,
                           const gchar *value, gpointer data) {
  Regina *regina = data;
  if (g_str_equal(group, "gfx")) {
    return gfx_key(in, key, value);
  }
  if (g_str_equal(group, "action")) {
    return action_key(in, key, value);
  }
  if (g_str_equal(group, "font")) {
    return font_key(in, key, value);
  }
  if (g_str_equal(group, "mouse")) {
    return mouse_key(in, key, value);
  }
  if (g_str_equal(key, "name")) {
    return regina_text(in, key, value, "\"shapes\"_str", &regina->name);
  }
  if (g_str_equal(key, "version")) {
    regina->version_line = in->line;
    g_autofree gchar *example = g_strdup_printf("\"%s\"_str", CORELA_VERSION);
    return regina_text(in, key, value, example, &regina->version);
  }
  if (g_str_equal(key, "skip_version_check")) {
    return regina_bool(in, key, value, &regina->skip);
  }
  return fail(in,
              "the group meta has only the keys name, version and "
              "skip_version_check, not '%s'",
              key);
}

static gboolean regina_step(Interp *in) {
  g_autofree gchar *path = NULL;
  g_autofree gchar *text = NULL;
  Regina regina = {0};
  in->window.fps_max = 30;
  in->window.fov = 60;
  in->mouse_sensitivity = 1.0;
  gboolean ok = ini_file(in, REGINA_FILE, TRUE, &path, &text) &&
                ini_read(in, text, regina_group, regina_key, &regina);
  if (ok && regina.gfx != 0 &&
      (in->window.width == 0 || in->window.height == 0)) {
    in->line = regina.gfx;
    ok = fail(in, "the group gfx needs the key %s, as in %s = %s",
              in->window.width == 0 ? "width" : "height",
              in->window.width == 0 ? "width" : "height",
              in->window.width == 0 ? "512_u32" : "288_u32");
  }
  if (ok && regina.meta == 0) {
    in->line = 0;
    ok = fail(in,
              "%s needs the group meta, as in [meta] with name = "
              "\"shapes\"_str and version = \"%s\"_str",
              REGINA_FILE, CORELA_VERSION);
  } else if (ok && (regina.name == NULL || regina.version == NULL)) {
    in->line = regina.meta;
    ok = regina.name == NULL
             ? fail(in,
                    "the group meta needs the key name, as in name = "
                    "\"shapes\"_str")
             : fail(in,
                    "the group meta needs the key version, as in version = "
                    "\"%s\"_str",
                    CORELA_VERSION);
  } else if (ok && !regina.skip &&
             !g_str_equal(regina.version, CORELA_VERSION)) {
    in->line = regina.version_line;
    ok = fail(in,
              "'%s' is written for corela %s, but this is corela %s; "
              "skip_version_check = true_bool runs it all the same",
              regina.name, regina.version, CORELA_VERSION);
  }
  if (ok) {
    in->window.title = g_string_chunk_insert_const(in->strings, regina.name);
  }
  g_free(regina.name);
  g_free(regina.version);
  return ok;
}

// A group or key of mono.ini is a word of a name, as player or walk_speed
static gboolean mono_word(Interp *in, const gchar *what, const gchar *word) {
  gboolean ok = g_ascii_islower(word[0]);
  for (const gchar *p = word; ok && *p != '\0'; p++) {
    ok = g_ascii_islower(*p) || g_ascii_isdigit(*p) ||
         (*p == '_' && p[1] != '_' && p[1] != '\0');
  }
  if (!ok) {
    return fail(in,
                "the %s '%s' is lower case letters, digits and single _, from "
                "a letter, as in player or walk_speed",
                what, word);
  }
  return TRUE;
}

static gboolean mono_group(Interp *in, const gchar *group, gpointer data) {
  (void)data;
  return mono_word(in, "group", group);
}

static gboolean mono_key(Interp *in, const gchar *group, const gchar *key,
                         const gchar *value, gpointer data) {
  (void)data;
  if (!mono_word(in, "key", key)) {
    return FALSE;
  }
  g_autofree gchar *name = g_strdup_printf("%s%s_%s", MONO_PREFIX, group, key);
  if (strlen(name) >= CORELA_NAME_MAX) {
    return fail(in, "%s is longer than the %d bytes of a name", name,
                CORELA_NAME_MAX - 1);
  }
  const MonoValue *other = g_hash_table_lookup(in->mono, name);
  if (other != NULL) {
    return fail(in,
                "%s is already the name of the value at line %" G_GSIZE_FORMAT
                ", so this group or key needs another word",
                name, other->line);
  }
  MonoValue *mono = g_new0(MonoValue, 1);
  mono->line = in->line;
  if (!parse_ini_value(in, key, value, "2d5_f32, \"fast\"_str or true_bool",
                       &mono->value)) {
    g_free(mono);
    return FALSE;
  }
  g_hash_table_insert(in->mono, g_steal_pointer(&name), mono);
  return TRUE;
}

static gboolean mono_step(Interp *in) {
  g_autofree gchar *path = NULL;
  g_autofree gchar *text = NULL;
  if (!ini_file(in, MONO_FILE, FALSE, &path, &text)) {
    return FALSE;
  }
  in->has_mono = text != NULL;
  return text == NULL || ini_read(in, text, mono_group, mono_key, NULL);
}

gboolean ini_step(Interp *in) {
  gboolean ok = regina_step(in) && mono_step(in);
  in->raw_path = NULL;
  return ok;
}

gboolean mono_value(Interp *in, const gchar *joule, CorelaValue *out) {
  const MonoValue *mono = g_hash_table_lookup(in->mono, joule);
  if (mono != NULL) {
    *out = mono->value;
    return TRUE;
  }
  if (!in->has_mono) {
    return fail(in,
                "'%s' is a value of %s, which this application doesn't "
                "have",
                joule, MONO_FILE);
  }
  return fail(in,
              "'%s' is not in %s, where KEY = VALUE in [GROUP] is "
              "mono_GROUP_KEY",
              joule, MONO_FILE);
}
