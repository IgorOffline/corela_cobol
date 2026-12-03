#include "corela_interp.h"

// gfx_main draws a frame, then shows it whole with gfx_next_frame, which
// waits for the next frame and gives the seconds between them; the input of
// that frame is asked with gfx_key_held, gfx_key_pressed and
// gfx_key_released. Nothing is global: what a frame keeps for the next,
// a variable of gfx_main keeps, and a fn gets it as a parameter

static const gchar TRIANGLE_EXAMPLE[] =
    "gfx_draw_triangle 256d0_f32 40d0_f32 96d0_f32 248d0_f32 416d0_f32 "
    "248d0_f32 \"FF8800\"_hex_str";

// The keys that [key] of regina.ini names, as walk = "W", with the codes of
// sokol_app
static const struct {
  const gchar *name;
  guint code;
} named_keys[] = {
    {"SPACE", 32},          {"ESCAPE", 256},       {"ENTER", 257},
    {"TAB", 258},           {"BACKSPACE", 259},    {"RIGHT", 262},
    {"LEFT", 263},          {"DOWN", 264},         {"UP", 265},
    {"LEFT_SHIFT", 340},    {"LEFT_CONTROL", 341}, {"RIGHT_SHIFT", 344},
    {"RIGHT_CONTROL", 345},
};

static const gchar KEY_NAMES[] =
    "A to Z, 0 to 9, F1 to F12, SPACE, ENTER, ESCAPE, TAB, BACKSPACE, LEFT, "
    "RIGHT, UP, DOWN, LEFT_SHIFT, RIGHT_SHIFT, LEFT_CONTROL or RIGHT_CONTROL";

const gchar *key_names(void) { return KEY_NAMES; }

gboolean key_code(const gchar *name, guint *code) {
  if ((g_ascii_isupper(name[0]) || g_ascii_isdigit(name[0])) &&
      name[1] == '\0') {
    // A to Z are 65 to 90, and 0 to 9 are 48 to 57, as in ASCII
    *code = (guint)name[0];
    return TRUE;
  }
  if (name[0] == 'F' && g_ascii_isdigit(name[1])) {
    guint64 f;
    if (g_ascii_string_to_unsigned(name + 1, 10, 1, 12, &f, NULL) &&
        name[1] != '0') {
      *code = 289 + (guint)f;
      return TRUE;
    }
  }
  for (gsize i = 0; i < G_N_ELEMENTS(named_keys); i++) {
    if (g_str_equal(name, named_keys[i].name)) {
      *code = named_keys[i].code;
      return TRUE;
    }
  }
  return FALSE;
}

// A hex_str is opaque, and a hex8_str has its alpha last, so
// both are 0xRRGGBBAA here
static guint32 rgba_of(const CorelaValue *color) {
  guint32 rgba = (guint32)g_ascii_strtoull(color->s, NULL, 16);
  return color->type == CORELA_TYPE_HEX ? rgba << 8 | 0xFF : rgba;
}

static gboolean eval_typed(Interp *in, const gchar *joule, CorelaType type,
                           const gchar *what, CorelaValue *out) {
  if (!eval_atom(in, joule, out)) {
    return FALSE;
  }
  if (out->type != type) {
    return fail(in, "%s, but '%s' is %s", what, joule, type_name(out->type));
  }
  return TRUE;
}

static gboolean eval_color(Interp *in, const gchar *head, const gchar *joule,
                           guint32 *out) {
  CorelaValue color;
  if (!eval_atom(in, joule, &color)) {
    return FALSE;
  }
  if (color.type != CORELA_TYPE_HEX && color.type != CORELA_TYPE_HEX8) {
    return fail(in,
                "%s takes its color as a hex_str or a hex8_str, as in "
                "\"FF8800\"_hex_str, but '%s' is %s",
                head, joule, type_name(color.type));
  }
  *out = rgba_of(&color);
  return TRUE;
}

// The window, its frames and its input, only gfx_main has
static gboolean needs_window(Interp *in, const gchar *head) {
  if (!in->result->gfx_main) {
    return fail(in,
                "%s is of the window, which a program of gfx_main has, and "
                "this one has main",
                head);
  }
  return TRUE;
}

gboolean exec_sleep(Interp *in, gchar **joules, gsize n) {
  if (n != 2) {
    return fail(in, "expected 'sleep_ms MS', as in 'sleep_ms 2_000_u32'");
  }
  CorelaValue ms;
  if (!eval_typed(in, joules[1], CORELA_TYPE_U32,
                  "sleep_ms takes its milliseconds as a u32, as in "
                  "'sleep_ms 2_000_u32'",
                  &ms)) {
    return FALSE;
  }
  if (in->checking) {
    return TRUE;
  }
  // The window shows its last frame while gfx_main sleeps
  if (in->host != NULL && in->result->gfx_main) {
    if (!in->host->sleep((guint32)ms.u)) {
      in->window_closed = TRUE;
      return FALSE;
    }
    return TRUE;
  }
  g_usleep((gulong)ms.u * 1000);
  return TRUE;
}

gboolean exec_gfx_clear(Interp *in, gchar **joules, gsize n) {
  if (!needs_window(in, joules[0])) {
    return FALSE;
  }
  if (n != 2) {
    return fail(in,
                "expected 'gfx_clear COLOR', as in 'gfx_clear "
                "\"1E1E2E\"_hex_str'");
  }
  guint32 rgba;
  if (!eval_color(in, joules[0], joules[1], &rgba)) {
    return FALSE;
  }
  if (!in->checking) {
    in->scene.background = rgba;
    g_array_set_size(in->scene.triangles, 0);
  }
  return TRUE;
}

// draw_triangle: three corners, then the color,
// in pixels from the top left of the window
gboolean exec_gfx_triangle(Interp *in, gchar **joules, gsize n) {
  if (!needs_window(in, joules[0])) {
    return FALSE;
  }
  if (n != 8) {
    return fail(in,
                "expected 'gfx_draw_triangle X1 Y1 X2 Y2 X3 Y3 COLOR', as "
                "in '%s'",
                TRIANGLE_EXAMPLE);
  }
  CorelaTriangle t;
  for (gsize i = 0; i < 6; i++) {
    CorelaValue v;
    if (!eval_typed(in, joules[i + 1], CORELA_TYPE_F32,
                    "gfx_draw_triangle takes its corners as f32 pixels, as "
                    "in 256d0_f32",
                    &v)) {
      return FALSE;
    }
    t.xy[i] = (gfloat)v.f;
  }
  if (!eval_color(in, joules[0], joules[7], &t.rgba)) {
    return FALSE;
  }
  if (in->checking) {
    return TRUE;
  }
  if (in->scene.triangles->len == CORELA_TRIANGLES_MAX) {
    G_STATIC_ASSERT(CORELA_TRIANGLES_MAX == 65536);
    return fail(in,
                "a frame holds 65_536 triangles at most; gfx_next_frame "
                "shows them and begins the next");
  }
  g_array_append_val(in->scene.triangles, t);
  return TRUE;
}

// Shows the frame, waits for the next, and gives the seconds between them
static gboolean next_frame(Interp *in, gfloat *delta) {
  if (in->checking) {
    *delta = 1.0f / (gfloat)in->window.fps_max;
    return TRUE;
  }
  if (!in->host->next_frame(&in->scene, &in->input)) {
    in->window_closed = TRUE;
    return FALSE;
  }
  in->scene.background = CORELA_BACKGROUND;
  g_array_set_size(in->scene.triangles, 0);
  *delta = in->input.delta_time;
  return TRUE;
}

gboolean exec_gfx_next_frame(Interp *in, gchar **joules, gsize n) {
  if (!needs_window(in, joules[0])) {
    return FALSE;
  }
  if (n != 1) {
    return fail(in,
                "'gfx_next_frame' is on a line of its own, or gives the "
                "seconds since the frame before, as in 'val delta to "
                "gfx_next_frame'");
  }
  gfloat delta;
  return next_frame(in, &delta);
}

gboolean is_gfx_value(const gchar *joule) {
  return g_str_equal(joule, "gfx_next_frame") ||
         g_str_equal(joule, "gfx_key_held") ||
         g_str_equal(joule, "gfx_key_pressed") ||
         g_str_equal(joule, "gfx_key_released") ||
         g_str_equal(joule, "gfx_width") || g_str_equal(joule, "gfx_height");
}

static gboolean eval_key(Interp *in, gchar **joules, gsize n,
                         CorelaValue *out) {
  const gchar *head = joules[0];
  if (n != 2 || !g_str_has_prefix(joules[1], KEY_PREFIX)) {
    return fail(in,
                "%s takes a key of regina.ini, as in '%s key_walk' of walk = "
                "\"W\" in [key]",
                head, head);
  }
  gpointer code;
  if (!g_hash_table_lookup_extended(in->keys, joules[1], NULL, &code)) {
    const gchar *word = joules[1] + strlen(KEY_PREFIX);
    return fail(in,
                "'%s' is not in [key] of regina.ini, where %s = \"W\" is %s",
                joules[1], word, joules[1]);
  }
  const guint8 *keys = g_str_equal(head, "gfx_key_held") ? in->input.held
                       : g_str_equal(head, "gfx_key_pressed")
                           ? in->input.pressed
                           : in->input.released;
  *out = (CorelaValue){.type = CORELA_TYPE_BOOL,
                       .b = !in->checking && keys[GPOINTER_TO_UINT(code)]};
  return TRUE;
}

gboolean eval_gfx(Interp *in, gchar **joules, gsize n, CorelaValue *out) {
  const gchar *head = joules[0];
  if (!needs_window(in, head)) {
    return FALSE;
  }
  if (g_str_has_prefix(head, "gfx_key_")) {
    return eval_key(in, joules, n, out);
  }
  if (n != 1) {
    return fail(in, "'%s' is one value, with nothing after it", head);
  }
  if (g_str_equal(head, "gfx_next_frame")) {
    gfloat delta;
    if (!next_frame(in, &delta)) {
      return FALSE;
    }
    *out = (CorelaValue){.type = CORELA_TYPE_F32, .f = delta};
    return TRUE;
  }
  // The size of the window, in [gfx] of regina.ini, as f32 pixels
  guint32 pixels =
      g_str_equal(head, "gfx_width") ? in->window.width : in->window.height;
  *out = (CorelaValue){.type = CORELA_TYPE_F32, .f = (gdouble)pixels};
  return TRUE;
}
