#include "corela_interp.h"

// gfx_main draws a frame, then shows it whole with gfx_next_frame,
// which waits for the next frame and gives the seconds between them;
// the input of that frame is asked with
// gfx_action_held, gfx_action_pressed and gfx_action_released,
// of an action that [action] of regina.ini binds to a key or a button of the
// mouse. Nothing is global: what a frame keeps for the next, a variable of
// gfx_main keeps, and a fn gets it as a parameter
//
// A frame draws in 2D, in pixels of the window, and in 3D in the block of
// gfx_camera_3d, which sees from its eye to its target with y up; what is
// drawn later is drawn over what is drawn before, and in 3D the nearer cube
// hides the farther
//
// The coordinates are those of Godot. 2D is in pixels from the top left of
// the window, x right and y down. 3D is right-handed, x right, y up and z
// toward the one who looks, so forward is -z; a camera turned as Godot turns
// one, by rotation.y and rotation.x, looks along -sin y cos x, sin x and
// -cos y cos x. The locked mouse moves x right and y down
//
// A gfx statement takes its values by name,
// so its line says what each one is,
// and a value is a name or a literal, as in a call

static const gchar TRIANGLE_EXAMPLE[] =
    "gfx_draw_triangle x1: x1, y1: y1, x2: x2, y2: y2, x3: x3, y3: y3, "
    "color: ink";
static const gchar CAMERA_EXAMPLE[] =
    "gfx_camera_3d eye_x: eye_x, eye_y: eye_y, eye_z: eye_z, target_x: "
    "target_x, target_y: target_y, target_z: target_z";
static const gchar RECTANGLE_EXAMPLE[] =
    "gfx_draw_rectangle left: left, top: top, width: width, height: height, "
    "color: shade";
static const gchar TEXT_WIDTH_EXAMPLE[] =
    "val width to gfx_text_width font: font_label, size: 18d0_f32, text: "
    "label";
static const gchar FONT_EXAMPLE[] =
    "label = \"font/IntelOneMono-Medium.ttf\"_str";
static const gchar CUBE_EXAMPLE[] =
    "gfx_draw_cube x: x, y: y, z: z, width: width, height: height, depth: "
    "depth, color: leaves";

// The names a gfx statement takes its values by, in their order
typedef struct {
  const gchar *head;
  const gchar *names[CORELA_GFX_VALUES_MAX];
  guint count;
} GfxNames;

static const GfxNames gfx_names[] = {
    {"gfx_draw_triangle", {"x1", "y1", "x2", "y2", "x3", "y3", "color"}, 7},
    {"gfx_draw_rectangle", {"left", "top", "width", "height", "color"}, 5},
    {"gfx_draw_text",
     {"x", "baseline", "align", "font", "size", "color", "text"},
     7},
    {"gfx_draw_cube", {"x", "y", "z", "width", "height", "depth", "color"}, 7},
    {"gfx_camera_3d",
     {"eye_x", "eye_y", "eye_z", "target_x", "target_y", "target_z"},
     6},
    {"gfx_text_width", {"font", "size", "text"}, 3},
};

// A gfx statement of several values takes each as 'NAME: VALUE',
// and buf gets the statement with its values in their order
gboolean gfx_named(Interp *in, gchar ***joules, gsize *n, gchar **buf) {
  const gchar *head = (*joules)[0];
  Joule *d = decoded(in, head);
  if (d != NULL && d->gfx != NULL && d->gfx_n == *n) {
    *joules = d->gfx;
    *n = d->gfx_len;
    return TRUE;
  }
  for (gsize g = 0; g < G_N_ELEMENTS(gfx_names); g++) {
    const GfxNames *names = &gfx_names[g];
    if (!g_str_equal(head, names->head)) {
      continue;
    }
    buf[0] = (*joules)[0];
    if (!named_values(in, head, head, names->names, names->count, *joules + 1,
                      *n - 1, buf + 1)) {
      return FALSE;
    }
    if (d != NULL) {
      g_free(d->gfx);
      d->gfx = g_memdup2(buf, (names->count + 1) * sizeof *buf);
      d->gfx_n = *n;
      d->gfx_len = names->count + 1;
    }
    *joules = buf;
    *n = names->count + 1;
    return TRUE;
  }
  return TRUE;
}

// What [action] of regina.ini binds an action to, as walk = "W", other than
// A to Z, 0 to 9 and F1 to F12: its name there, its code, and its label,
// which str_add joins, as Godot shows an event of its Input Map
static const struct {
  const gchar *name;
  guint code;
  const gchar *label;
} named_bindings[] = {
    {"SPACE", 32, "Space"},
    {"ESCAPE", 256, "Escape"},
    {"ENTER", 257, "Enter"},
    {"TAB", 258, "Tab"},
    {"BACKSPACE", 259, "Backspace"},
    {"RIGHT", 262, "Right"},
    {"LEFT", 263, "Left"},
    {"DOWN", 264, "Down"},
    {"UP", 265, "Up"},
    {"LEFT_SHIFT", 340, "Left Shift"},
    {"LEFT_CONTROL", 341, "Left Ctrl"},
    {"RIGHT_SHIFT", 344, "Right Shift"},
    {"RIGHT_CONTROL", 345, "Right Ctrl"},
    {"MOUSE_LEFT", CORELA_MOUSE_CODE, "Left Mouse Button"},
    {"MOUSE_RIGHT", CORELA_MOUSE_CODE + 1, "Right Mouse Button"},
    {"MOUSE_MIDDLE", CORELA_MOUSE_CODE + 2, "Middle Mouse Button"},
};

static const gchar BINDING_NAMES[] =
    "A to Z, 0 to 9, F1 to F12, SPACE, ENTER, ESCAPE, TAB, BACKSPACE, LEFT, "
    "RIGHT, UP, DOWN, LEFT_SHIFT, RIGHT_SHIFT, LEFT_CONTROL, RIGHT_CONTROL, "
    "MOUSE_LEFT, MOUSE_RIGHT or MOUSE_MIDDLE";

const gchar *binding_names(void) { return BINDING_NAMES; }

gboolean binding_code(const gchar *name, guint *code) {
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
  for (gsize i = 0; i < G_N_ELEMENTS(named_bindings); i++) {
    if (g_str_equal(name, named_bindings[i].name)) {
      *code = named_bindings[i].code;
      return TRUE;
    }
  }
  return FALSE;
}

static gboolean needs_window(Interp *in, const gchar *head);

// An action joins as the label of
// what it is bound to, as W, F5, Escape or Left Mouse Button
gboolean action_text(Interp *in, const gchar *joule, CorelaValue *out) {
  if (!needs_window(in, joule)) {
    return FALSE;
  }
  gpointer found;
  if (!g_hash_table_lookup_extended(in->actions, joule, NULL, &found)) {
    const gchar *word = joule + strlen(ACTION_PREFIX);
    return fail(in,
                "'%s' is not in [action] of regina.ini, where %s = \"W\"_str "
                "is %s",
                joule, word, joule);
  }
  guint code = GPOINTER_TO_UINT(found);
  gchar label[4];
  const gchar *text = label;
  if (code >= 290 && code <= 301) {
    g_snprintf(label, sizeof label, "F%u", code - 289);
  } else if (code < 128) {
    label[0] = (gchar)code;
    label[1] = '\0';
  }
  for (gsize i = 0; i < G_N_ELEMENTS(named_bindings); i++) {
    if (named_bindings[i].code == code) {
      text = named_bindings[i].label;
    }
  }
  *out = (CorelaValue){.type = CORELA_TYPE_STR, .s = str_intern(in, text)};
  return TRUE;
}

// A hex_str is opaque, and a hex8_str has its alpha last, so
// both are 0xRRGGBBAA here
static guint32 rgba_of(const CorelaValue *color) {
  guint32 rgba = (guint32)g_ascii_strtoull(color->s, NULL, 16);
  return color->type == CORELA_TYPE_HEX ? rgba << 8 | 0xFF : rgba;
}

// A value of the type a statement takes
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

// The check pass knows a value written as a literal, as in 1d0_f32,
// and a value a name holds only as the program runs
static gboolean known(Interp *in, const gchar *joule) {
  return !in->checking ||
         (is_literal(joule) && g_str_has_suffix(joule, "_f32"));
}

static gboolean eval_color(Interp *in, const gchar *head, const gchar *joule,
                           guint32 *out) {
  CorelaValue color;
  if (!eval_atom(in, joule, &color)) {
    return FALSE;
  }
  if (color.type != CORELA_TYPE_HEX && color.type != CORELA_TYPE_HEX8) {
    return fail(in,
                "%s takes its color as a hex_str or a hex8_str, as in 'val "
                "color to \"FF8800\"_hex_str', but '%s' is %s",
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

// The block of gfx_camera_3d is open: as the program runs, around this line
// or around a call that led to it; in the check pass, which checks a fn
// apart from its calls, around this line
gboolean in_camera_block(Interp *in) {
  if (!in->checking) {
    return in->camera;
  }
  for (guint f = 0; f < in->body->frames_len; f++) {
    if (in->body->frames[f].kind == FRAME_CAMERA) {
      return TRUE;
    }
  }
  return FALSE;
}

// 2D, and the start and end of a frame,
// are outside the block of gfx_camera_3d
static gboolean outside_camera(Interp *in, const gchar *head, const gchar *why,
                               const gchar *where) {
  if (in_camera_block(in)) {
    return fail(in, "%s %s, so it is outside the block of gfx_camera_3d, %s",
                head, why, where);
  }
  return TRUE;
}

static void scene_clear(CorelaScene *scene) {
  g_array_set_size(scene->draws, 0);
  g_string_truncate(scene->text, 0);
  scene->triangles = 0;
  scene->cubes = 0;
  scene->cameras = 0;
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
  if (!eval_color(in, joules[0], joules[1], &rgba) ||
      !outside_camera(in, joules[0], "starts the frame over", "before it")) {
    return FALSE;
  }
  if (!in->checking) {
    in->scene.background = rgba;
    scene_clear(&in->scene);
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
    return fail(in, "gfx_draw_triangle takes each value by name, as in '%s'",
                TRIANGLE_EXAMPLE);
  }
  CorelaDraw t = {.kind = CORELA_DRAW_TRIANGLE};
  for (gsize i = 0; i < 6; i++) {
    CorelaValue v;
    if (!eval_typed(in, joules[i + 1], CORELA_TYPE_F32,
                    "gfx_draw_triangle takes its corners as f32 pixels, as "
                    "in 256d0_f32",
                    &v)) {
      return FALSE;
    }
    t.v[i] = (gfloat)v.f;
  }
  if (!eval_color(in, joules[0], joules[7], &t.rgba) ||
      !outside_camera(in, joules[0], "draws in 2D, in pixels of the window",
                      "after its do")) {
    return FALSE;
  }
  if (in->checking) {
    return TRUE;
  }
  if (in->scene.triangles == CORELA_TRIANGLES_MAX) {
    G_STATIC_ASSERT(CORELA_TRIANGLES_MAX == 65536);
    return fail(in,
                "a frame holds 65_536 triangles at most; gfx_next_frame "
                "shows them and begins the next");
  }
  g_array_append_val(in->scene.draws, t);
  in->scene.triangles++;
  return TRUE;
}

// draw_rectangle: its left, its top, its width and its height in f32 pixels
// from the top left of the window, then its color; it is 2 triangles
gboolean exec_gfx_rectangle(Interp *in, gchar **joules, gsize n) {
  if (!needs_window(in, joules[0])) {
    return FALSE;
  }
  if (n != 6) {
    return fail(in, "gfx_draw_rectangle takes each value by name, as in '%s'",
                RECTANGLE_EXAMPLE);
  }
  gfloat v[4];
  for (gsize i = 0; i < 4; i++) {
    CorelaValue value;
    if (!eval_typed(in, joules[i + 1], CORELA_TYPE_F32,
                    "gfx_draw_rectangle takes its corner and size as f32 "
                    "pixels, as in 160d0_f32",
                    &value)) {
      return FALSE;
    }
    v[i] = (gfloat)value.f;
  }
  guint32 rgba;
  if (!eval_color(in, joules[0], joules[5], &rgba) ||
      !outside_camera(in, joules[0], "draws in 2D, in pixels of the window",
                      "after its do")) {
    return FALSE;
  }
  // A bar that is empty is 0 wide, so a rectangle can be
  for (gsize i = 2; i < 4; i++) {
    if (known(in, joules[i + 1]) && !(v[i] >= 0.0f)) {
      return fail(in,
                  "a rectangle is 0 or more wide and high, as in 160d0_f32, "
                  "but '%s' is %g",
                  joules[i + 1], (gdouble)v[i]);
    }
  }
  if (in->checking) {
    return TRUE;
  }
  if (in->scene.triangles + 2 > CORELA_TRIANGLES_MAX) {
    return fail(in,
                "a frame holds 65_536 triangles at most, and a rectangle is "
                "2; gfx_next_frame shows them and begins the next");
  }
  gfloat right = v[0] + v[2], bottom = v[1] + v[3];
  CorelaDraw upper = {.kind = CORELA_DRAW_TRIANGLE,
                      .v = {v[0], v[1], right, v[1], right, bottom},
                      .rgba = rgba};
  CorelaDraw lower = {.kind = CORELA_DRAW_TRIANGLE,
                      .v = {v[0], v[1], right, bottom, v[0], bottom},
                      .rgba = rgba};
  g_array_append_val(in->scene.draws, upper);
  g_array_append_val(in->scene.draws, lower);
  in->scene.triangles += 2;
  return TRUE;
}

static gboolean eval_align(Interp *in, const gchar *joule, CorelaAlign *out) {
  static const gchar *const names[] = {"gfx_align_left", "gfx_align_center",
                                       "gfx_align_right"};
  for (gsize i = 0; i < G_N_ELEMENTS(names); i++) {
    if (g_str_equal(joule, names[i])) {
      *out = (CorelaAlign)i;
      return TRUE;
    }
  }
  return fail(in,
              "gfx_draw_text takes where its x is, gfx_align_left, "
              "gfx_align_center or gfx_align_right, as in '%s', but '%s' is "
              "none of them",
              TEXT_EXAMPLE, joule);
}

static gboolean eval_font(Interp *in, const gchar *head, const gchar *example,
                          const gchar *joule, guint8 *out) {
  if (!g_str_has_prefix(joule, FONT_PREFIX)) {
    return fail(in,
                "%s takes a font of regina.ini, as in '%s' of %s in [font], "
                "but '%s' is none",
                head, example, FONT_EXAMPLE, joule);
  }
  gpointer number = g_hash_table_lookup(in->fonts, joule);
  if (number == NULL) {
    return fail(in,
                "'%s' is not in [font] of regina.ini, where %s is "
                "font_label",
                joule, FONT_EXAMPLE);
  }
  *out = (guint8)(GPOINTER_TO_UINT(number) - 1);
  return TRUE;
}

// draw_text: the x, and the y of the baseline, in f32 pixels from the top
// left of the window, then which side of the text the x is at, the font of
// regina.ini, the size in pixels, the color and the str, which is one line
gboolean exec_gfx_text(Interp *in, gchar **joules, gsize n) {
  if (!needs_window(in, joules[0])) {
    return FALSE;
  }
  if (n != 8) {
    return fail(in, "gfx_draw_text takes each value by name, as in '%s'",
                TEXT_EXAMPLE);
  }
  CorelaDraw text = {.kind = CORELA_DRAW_TEXT};
  for (gsize i = 0; i < 2; i++) {
    CorelaValue v;
    if (!eval_typed(in, joules[i + 1], CORELA_TYPE_F32,
                    "gfx_draw_text takes its x and the y of its baseline as "
                    "f32 pixels, as in 32d0_f32",
                    &v)) {
      return FALSE;
    }
    text.v[i] = (gfloat)v.f;
  }
  CorelaAlign align;
  CorelaValue size, str;
  if (!eval_align(in, joules[3], &align) ||
      !eval_font(in, joules[0], TEXT_EXAMPLE, joules[4], &text.font) ||
      !eval_typed(in, joules[5], CORELA_TYPE_F32,
                  "gfx_draw_text takes its size as f32 pixels, as in "
                  "18d0_f32",
                  &size) ||
      !eval_color(in, joules[0], joules[6], &text.rgba) ||
      !eval_typed(in, joules[7], CORELA_TYPE_STR,
                  "gfx_draw_text draws a str, as in 'val text to "
                  "\"Hello\"_str'",
                  &str) ||
      !outside_camera(in, joules[0], "draws in 2D, in pixels of the window",
                      "after its do")) {
    return FALSE;
  }
  text.align = (guint8)align;
  text.v[2] = (gfloat)size.f;
  if (known(in, joules[5]) && !(text.v[2] > 0.0f)) {
    return fail(in,
                "a text is more than 0 pixels in size, as in 18d0_f32, but "
                "'%s' is %g",
                joules[5], (gdouble)text.v[2]);
  }
  if (in->checking) {
    return TRUE;
  }
  if (strpbrk(str.s, "\n\t") != NULL) {
    return fail(in,
                "gfx_draw_text draws one line, so its text has no "
                "str_new_line or str_tab; the next line is another "
                "gfx_draw_text");
  }
  gsize len = strlen(str.s);
  if (in->scene.text->len + len > CORELA_TEXT_MAX) {
    G_STATIC_ASSERT(CORELA_TEXT_MAX == 16384);
    return fail(in,
                "a frame holds 16_384 bytes of text at most; gfx_next_frame "
                "shows them and begins the next");
  }
  text.text = (guint32)in->scene.text->len;
  text.text_len = (guint32)len;
  g_string_append_len(in->scene.text, str.s, (gssize)len);
  g_array_append_val(in->scene.draws, text);
  return TRUE;
}

// gfx_mouse_lock hides the mouse and keeps it in the window, so it can move
// on and on, as gfx_mouse_move_x and gfx_mouse_move_y tell; gfx_mouse_unlock
// lets it go, and so does the window as it loses the focus. The window does
// either as it shows the frame, so gfx_mouse_locked tells of it from a frame
// or two later
gboolean exec_gfx_mouse(Interp *in, gchar **joules, gsize n) {
  if (!needs_window(in, joules[0])) {
    return FALSE;
  }
  if (n != 1) {
    return fail(in, "'%s' is on a line of its own", joules[0]);
  }
  if (!in->checking) {
    in->scene.mouse = g_str_equal(joules[0], "gfx_mouse_lock")
                          ? CORELA_MOUSE_LOCK
                          : CORELA_MOUSE_UNLOCK;
  }
  return TRUE;
}

// gfx_camera_3d: the eye, then the target it looks at, and its block draws
// what that eye sees; y is up, so the target is beside the eye. The block
// opens in open_block, and the cubes after its camera are seen from there
gboolean begin_camera(Interp *in, gchar **joules, gsize n) {
  Head *h = &in->body->head;
  if (!needs_window(in, joules[0])) {
    return FALSE;
  }
  if (n != 7) {
    return fail(in, "gfx_camera_3d takes each value by name, as in '%s'",
                CAMERA_EXAMPLE);
  }
  if (!h->live) {
    return TRUE;
  }
  for (gsize i = 0; i < 6; i++) {
    CorelaValue v;
    if (!eval_typed(in, joules[i + 1], CORELA_TYPE_F32,
                    "gfx_camera_3d takes its eye and target as f32 units, as "
                    "in 8d0_f32",
                    &v)) {
      return FALSE;
    }
    h->camera[i] = (gfloat)v.f;
  }
  if (in_camera_block(in)) {
    return fail(in,
                "gfx_camera_3d sees from one eye at a time, so its block "
                "holds no other gfx_camera_3d");
  }
  gboolean beside = !known(in, joules[1]) || !known(in, joules[3]) ||
                    !known(in, joules[4]) || !known(in, joules[6]) ||
                    h->camera[3] != h->camera[0] ||
                    h->camera[5] != h->camera[2];
  if (!beside) {
    return fail(in,
                "gfx_camera_3d keeps y up, so its target is beside its eye, "
                "not at it or straight above or below it, as in '%s'",
                CAMERA_EXAMPLE);
  }
  if (in->checking) {
    return TRUE;
  }
  if (in->scene.cameras == CORELA_CAMERAS_MAX) {
    G_STATIC_ASSERT(CORELA_CAMERAS_MAX == 256);
    return fail(in,
                "a frame holds 256 blocks of gfx_camera_3d at most; "
                "gfx_next_frame shows them and begins the next");
  }
  CorelaDraw camera = {.kind = CORELA_DRAW_CAMERA};
  memcpy(camera.v, h->camera, sizeof camera.v);
  g_array_append_val(in->scene.draws, camera);
  in->scene.cameras++;
  return TRUE;
}

// draw_cube: the center, then the width, height and depth, then the color,
// in 3D units with y up, in the block of gfx_camera_3d
gboolean exec_gfx_cube(Interp *in, gchar **joules, gsize n) {
  if (!needs_window(in, joules[0])) {
    return FALSE;
  }
  if (n != 8) {
    return fail(in, "gfx_draw_cube takes each value by name, as in '%s'",
                CUBE_EXAMPLE);
  }
  CorelaDraw cube = {.kind = CORELA_DRAW_CUBE};
  for (gsize i = 0; i < 6; i++) {
    CorelaValue v;
    if (!eval_typed(in, joules[i + 1], CORELA_TYPE_F32,
                    "gfx_draw_cube takes its center and size as f32 units, as "
                    "in 1d0_f32",
                    &v)) {
      return FALSE;
    }
    cube.v[i] = (gfloat)v.f;
  }
  if (!eval_color(in, joules[0], joules[7], &cube.rgba)) {
    return FALSE;
  }
  // The check pass checks a fn apart from its calls,
  // so a fn that draws a cube is called in the block as the program runs
  if (!in_camera_block(in) && !(in->checking && in->body->fn != NULL)) {
    return fail(in,
                "gfx_draw_cube draws in 3D, so it is in the block of "
                "gfx_camera_3d, between its di and do");
  }
  for (gsize i = 3; i < 6; i++) {
    if (known(in, joules[i + 1]) && !(cube.v[i] > 0.0f)) {
      return fail(in,
                  "a cube is more than 0 wide, high and deep, as in 1d0_f32, "
                  "but '%s' is %g",
                  joules[i + 1], (gdouble)cube.v[i]);
    }
  }
  if (in->checking) {
    return TRUE;
  }
  if (in->scene.cubes == CORELA_CUBES_MAX) {
    G_STATIC_ASSERT(CORELA_CUBES_MAX == 8192);
    return fail(in,
                "a frame holds 8_192 cubes at most; gfx_next_frame shows "
                "them and begins the next");
  }
  g_array_append_val(in->scene.draws, cube);
  in->scene.cubes++;
  return TRUE;
}

// Shows the frame, waits for the next, and gives the seconds between them
// gfx_next_frame_with_free also frees the strs that no value holds,
// while the window shows the frame, in the time the program waits for it
static gboolean next_frame(Interp *in, const gchar *head, gfloat *delta) {
  if (!outside_camera(in, head, "shows the frame once it is drawn",
                      "after its do")) {
    return FALSE;
  }
  gboolean with_free = g_str_equal(head, "gfx_next_frame_with_free");
  if (in->checking) {
    *delta = 1.0f / (gfloat)in->window.fps_max;
    return !with_free || str_free_here(in, head);
  }
  in->host->show_frame(&in->scene);
  if (with_free && !str_free_here(in, head)) {
    return FALSE;
  }
  if (!in->host->next_frame(&in->input)) {
    in->window_closed = TRUE;
    return FALSE;
  }
  in->scene.background = CORELA_BACKGROUND;
  in->scene.mouse = CORELA_MOUSE_KEEP;
  scene_clear(&in->scene);
  *delta = in->input.delta_time;
  return TRUE;
}

gboolean exec_gfx_next_frame(Interp *in, gchar **joules, gsize n) {
  if (!needs_window(in, joules[0])) {
    return FALSE;
  }
  if (n != 1) {
    return fail(in,
                "'%s' is on a line of its own, or gives the seconds since "
                "the frame before, as in 'val delta to %s'",
                joules[0], joules[0]);
  }
  gfloat delta;
  return next_frame(in, joules[0], &delta);
}

gboolean is_gfx_value(const gchar *joule) {
  // Most joules are no gfx word, which their first letters tell
  if (!g_str_has_prefix(joule, "gfx_")) {
    return FALSE;
  }
  return g_str_equal(joule, "gfx_next_frame") ||
         g_str_equal(joule, "gfx_next_frame_with_free") ||
         g_str_equal(joule, "gfx_action_held") ||
         g_str_equal(joule, "gfx_action_pressed") ||
         g_str_equal(joule, "gfx_action_released") ||
         g_str_equal(joule, "gfx_text_width") ||
         g_str_equal(joule, "gfx_mouse_locked") ||
         g_str_equal(joule, "gfx_mouse_move_x") ||
         g_str_equal(joule, "gfx_mouse_move_y") ||
         g_str_equal(joule, "gfx_width") || g_str_equal(joule, "gfx_height");
}

static gboolean eval_action(Interp *in, gchar **joules, gsize n,
                            CorelaValue *out) {
  const gchar *head = joules[0];
  if (n != 2 || !g_str_has_prefix(joules[1], ACTION_PREFIX)) {
    return fail(in,
                "%s takes an action of regina.ini, as in '%s action_walk' of "
                "walk = \"W\"_str in [action]",
                head, head);
  }
  gpointer code;
  if (!g_hash_table_lookup_extended(in->actions, joules[1], NULL, &code)) {
    const gchar *word = joules[1] + strlen(ACTION_PREFIX);
    return fail(in,
                "'%s' is not in [action] of regina.ini, where %s = \"W\"_str "
                "is %s",
                joules[1], word, joules[1]);
  }
  const guint8 *codes = g_str_equal(head, "gfx_action_held") ? in->input.held
                        : g_str_equal(head, "gfx_action_pressed")
                            ? in->input.pressed
                            : in->input.released;
  *out = (CorelaValue){.type = CORELA_TYPE_BOOL,
                       .b = !in->checking && codes[GPOINTER_TO_UINT(code)]};
  return TRUE;
}

// How wide a text is in pixels,
// drawn with a font of regina.ini at a size,
// as gfx_draw_text draws it, so a panel can fit it
static gboolean eval_text_width(Interp *in, gchar **joules, gsize n,
                                CorelaValue *out) {
  gchar *buf[CORELA_GFX_VALUES_MAX + 1];
  if (!gfx_named(in, &joules, &n, buf)) {
    return FALSE;
  }
  if (n != 4) {
    return fail(in, "gfx_text_width takes each value by name, as in '%s'",
                TEXT_WIDTH_EXAMPLE);
  }
  guint8 font;
  CorelaValue size, str;
  if (!eval_font(in, joules[0], TEXT_WIDTH_EXAMPLE, joules[1], &font) ||
      !eval_typed(in, joules[2], CORELA_TYPE_F32,
                  "gfx_text_width takes its size as f32 pixels, as in "
                  "18d0_f32",
                  &size) ||
      !eval_typed(in, joules[3], CORELA_TYPE_STR,
                  "gfx_text_width measures a str, as in 'val text to "
                  "\"Hello\"_str'",
                  &str)) {
    return FALSE;
  }
  if (known(in, joules[2]) && !(size.f > 0.0)) {
    return fail(in,
                "a text is more than 0 pixels in size, as in 18d0_f32, but "
                "'%s' is %g",
                joules[2], size.f);
  }
  *out = (CorelaValue){.type = CORELA_TYPE_F32, .f = 0.0};
  if (in->checking) {
    return TRUE;
  }
  if (strpbrk(str.s, "\n\t") != NULL) {
    return fail(in,
                "gfx_text_width measures one line, so its text has no "
                "str_new_line or str_tab");
  }
  out->f = in->host->text_width(&in->window, font, (gfloat)size.f, str.s);
  return TRUE;
}

gboolean eval_gfx(Interp *in, gchar **joules, gsize n, CorelaValue *out) {
  const gchar *head = joules[0];
  if (!needs_window(in, head)) {
    return FALSE;
  }
  if (g_str_has_prefix(head, "gfx_action_")) {
    return eval_action(in, joules, n, out);
  }
  if (g_str_equal(head, "gfx_text_width")) {
    return eval_text_width(in, joules, n, out);
  }
  if (n != 1) {
    return fail(in, "'%s' is one value, with nothing after it", head);
  }
  if (g_str_has_prefix(head, "gfx_next_frame")) {
    gfloat delta;
    if (!next_frame(in, head, &delta)) {
      return FALSE;
    }
    *out = (CorelaValue){.type = CORELA_TYPE_F32, .f = delta};
    return TRUE;
  }
  if (g_str_equal(head, "gfx_mouse_locked")) {
    *out = (CorelaValue){.type = CORELA_TYPE_BOOL,
                         .b = !in->checking && in->input.mouse_locked};
    return TRUE;
  }
  // How far the locked mouse moved since the frame before, in pixels right
  // and down, as the relative of a mouse motion in Godot, times the
  // sensitivity of [mouse] in regina.ini
  if (g_str_has_prefix(head, "gfx_mouse_move_")) {
    gboolean x = g_str_equal(head, "gfx_mouse_move_x");
    gdouble moved = x ? in->input.mouse_x : in->input.mouse_y;
    gboolean invert = x ? in->mouse_invert_x : in->mouse_invert_y;
    gdouble scale = in->mouse_sensitivity;
    gfloat f = in->checking ? 0.0f : (gfloat)(moved * scale);
    *out = (CorelaValue){.type = CORELA_TYPE_F32, .f = invert ? -f : f};
    return TRUE;
  }
  // The size of the window, in [gfx] of regina.ini, as f32 pixels
  guint32 pixels =
      g_str_equal(head, "gfx_width") ? in->window.width : in->window.height;
  *out = (CorelaValue){.type = CORELA_TYPE_F32, .f = (gdouble)pixels};
  return TRUE;
}
