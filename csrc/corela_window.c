#define _POSIX_C_SOURCE 200809L /* clock_nanosleep, CLOCK_MONOTONIC */

#define SOKOL_IMPL
#define SOKOL_GLCORE
#define SOKOL_NO_ENTRY /* main() lives in corela.c; we call sapp_run() */
#include "corela_window.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "corela_report.h"
#include "sokol_app.h"
#include "sokol_gfx.h"
#include "sokol_glue.h"
#include "sokol_log.h"
#include "util/sokol_gl.h"

#define FONTSTASH_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#include "fontstash.h"
#pragma GCC diagnostic pop
#include "util/sokol_fontstash.h"

/* The program runs in a thread of its own, and the window here in the main
 * thread, as X11 wants. gfx_next_frame hands over the frame the program drew,
 * which each frame of the window shows until the next is handed over, and
 * waits until it was shown, which gfx_next_frame_with_free spends freeing
 * strs first; it gets back the keys of that frame */
static GMutex lock;
static GCond changed;
static gboolean opened, reported, program_done, window_closed;
static gint closed_flag; /* window_closed, read without the lock */
static CorelaWindow window;
static gchar *title;

static uint32_t background = CORELA_BACKGROUND;
static GArray *handed; /* the draws of the last frame handed over, under
                          the lock */
static GArray *shown;  /* its copy, which a frame draws outside the lock */
static GString *handed_text, *shown_text; /* the text of those draws */
static guint64 handed_id; /* frames handed over, and of them shown */
static guint64 shown_id;
static gint64 last_frame_us;

/* The keys since the last frame handed over, under the lock */
static guint8 held[CORELA_KEYS];
static guint8 pressed[CORELA_KEYS];
static guint8 released[CORELA_KEYS];

/* The mouse: what the program asked last, whether it is locked, and how
 * far it moved locked since the last frame handed over, under the lock */
static CorelaMouse mouse_request;
static gboolean mouse_locked;
static float mouse_x, mouse_y;

/* The fonts of [font], as fontstash numbers them */
static FONScontext *fons;
static int font_ids[CORELA_FONTS_MAX];

static int64_t frame_ns;
static struct timespec next_deadline;
/* 2D draws over all before it; 3D hides what is behind, and shows the faces
 * of a cube that face the eye */
static sgl_pipeline flat, depth;

/* How near and far gfx_camera_3d sees, in units */
#define CAMERA_NEAR 0.1f
#define CAMERA_FAR 1000.0f

static void host_open(const CorelaWindow *w) {
  g_mutex_lock(&lock);
  window = *w;
  for (guint f = 0; f < window.fonts; f++) {
    g_bytes_ref(window.font_data[f]);
  }
  title = g_strdup(w->title);
  opened = TRUE;
  g_cond_broadcast(&changed);
  /* The report comes before what gfx_main prints */
  while (!reported && !window_closed) {
    g_cond_wait(&changed, &lock);
  }
  g_mutex_unlock(&lock);
}

static void host_show_frame(const CorelaScene *scene) {
  g_mutex_lock(&lock);
  background = scene->background;
  g_array_set_size(handed, scene->draws->len);
  if (scene->draws->len > 0) {
    memcpy(handed->data, scene->draws->data,
           scene->draws->len * sizeof(CorelaDraw));
  }
  g_string_truncate(handed_text, 0);
  g_string_append_len(handed_text, scene->text->str, (gssize)scene->text->len);
  if (scene->mouse != CORELA_MOUSE_KEEP) {
    mouse_request = scene->mouse;
  }
  ++handed_id;
  g_mutex_unlock(&lock);
}

static gboolean host_next_frame(CorelaInput *input) {
  g_mutex_lock(&lock);
  while (!window_closed && shown_id < handed_id) {
    g_cond_wait(&changed, &lock);
  }
  gboolean open = !window_closed;
  memcpy(input->held, held, sizeof held);
  memcpy(input->pressed, pressed, sizeof pressed);
  memcpy(input->released, released, sizeof released);
  memset(pressed, 0, sizeof pressed);
  memset(released, 0, sizeof released);
  input->mouse_locked = mouse_locked;
  input->mouse_x = mouse_x;
  input->mouse_y = mouse_y;
  mouse_x = 0.0f;
  mouse_y = 0.0f;
  g_mutex_unlock(&lock);

  /* The first frame came a frame after none, as at fps_max */
  gint64 now = g_get_monotonic_time();
  input->delta_time = last_frame_us == 0 ? 1.0f / (float)window.fps_max
                                         : (float)(now - last_frame_us) /
                                               (float)G_TIME_SPAN_SECOND;
  last_frame_us = now;
  return open;
}

static gboolean host_sleep(guint32 ms) {
  gint64 end = g_get_monotonic_time() + (gint64)ms * G_TIME_SPAN_MILLISECOND;
  g_mutex_lock(&lock);
  while (!window_closed && g_cond_wait_until(&changed, &lock, end)) {
    /* woken early, by a frame, a close or spuriously */
  }
  gboolean open = !window_closed;
  g_mutex_unlock(&lock);
  return open;
}

static gboolean host_closed(void) { return g_atomic_int_get(&closed_flag); }

static gfloat host_text_width(const CorelaWindow *w, guint font, gfloat size,
                              const gchar *text);

static const CorelaHost host = {
    .open = host_open,
    .show_frame = host_show_frame,
    .next_frame = host_next_frame,
    .sleep = host_sleep,
    .closed = host_closed,
    .text_width = host_text_width,
};

static void close_window(void) {
  g_mutex_lock(&lock);
  window_closed = TRUE;
  g_atomic_int_set(&closed_flag, TRUE);
  g_cond_broadcast(&changed);
  g_mutex_unlock(&lock);
}

static int64_t ts_to_ns(struct timespec ts) {
  return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static struct timespec ns_to_ts(int64_t ns) {
  return (struct timespec){.tv_sec = ns / 1000000000LL,
                           .tv_nsec = ns % 1000000000LL};
}

/* sokol_app has no "resizable" switch, so tell the X11 window manager directly:
 * min size == max size disables resizing (and with it maximizing), and the
 * Motif hints drop the resize/maximize functions and the maximize button */
static void lock_window_size(void) {
  Display *dpy = (Display *)sapp_x11_get_display();
  Window win = (Window)(uintptr_t)sapp_x11_get_window();

  XSizeHints *hints = XAllocSizeHints();
  hints->flags = PMinSize | PMaxSize | PWinGravity;
  hints->min_width = hints->max_width = (int)window.width;
  hints->min_height = hints->max_height = (int)window.height;
  hints->win_gravity = CenterGravity;
  XSetWMNormalHints(dpy, win, hints);
  XFree(hints);

  enum { MWM_HINTS_FUNCTIONS = 1L << 0, MWM_HINTS_DECORATIONS = 1L << 1 };
  enum {
    MWM_FUNC_MOVE = 1L << 2,
    MWM_FUNC_MINIMIZE = 1L << 3,
    MWM_FUNC_CLOSE = 1L << 5
  };
  enum {
    MWM_DECOR_BORDER = 1L << 1,
    MWM_DECOR_TITLE = 1L << 3,
    MWM_DECOR_MENU = 1L << 4,
    MWM_DECOR_MINIMIZE = 1L << 5
  };
  long motif[5] = {
      MWM_HINTS_FUNCTIONS | MWM_HINTS_DECORATIONS,
      MWM_FUNC_MOVE | MWM_FUNC_MINIMIZE | MWM_FUNC_CLOSE,
      MWM_DECOR_BORDER | MWM_DECOR_TITLE | MWM_DECOR_MENU | MWM_DECOR_MINIMIZE,
      0,
      0,
  };
  Atom motif_atom = XInternAtom(dpy, "_MOTIF_WM_HINTS", False);
  XChangeProperty(dpy, win, motif_atom, motif_atom, 32, PropModeReplace,
                  (unsigned char *)motif, 5);

  XResizeWindow(dpy, win, (int)window.width, (int)window.height);
  XFlush(dpy);
}

static const char *gl_text(GLenum name) {
  const GLubyte *text = glGetString(name);
  return text != NULL ? (const char *)text : "unknown";
}

/* What the window runs on, from the OpenGL context sokol_app made */
static void report(void) {
  Display *dpy = (Display *)sapp_x11_get_display();
  corela_report_print(&(CorelaReport){
      .display = DisplayString(dpy),
      .version = gl_text(GL_VERSION),
      .glsl = gl_text(GL_SHADING_LANGUAGE_VERSION),
      .vendor = gl_text(GL_VENDOR),
      .renderer = gl_text(GL_RENDERER),
  });
  g_mutex_lock(&lock);
  reported = TRUE;
  g_cond_broadcast(&changed);
  g_mutex_unlock(&lock);
}

/* The atlas of the glyphs grows as more sizes are drawn, and starts over
 * when it can't */
static void atlas_full(void *user, int error, int value) {
  (void)user;
  (void)value;
  if (error != FONS_ATLAS_FULL) {
    return;
  }
  int width, height;
  fonsGetAtlasSize(fons, &width, &height);
  if (width < 4096) {
    fonsExpandAtlas(fons, width * 2, height * 2);
  } else {
    fonsResetAtlas(fons, width, height);
  }
}

/* gfx_text_width measures in the thread of the program,
 * with a fontstash of its own that draws nothing,
 * so its widths are those of draw_text */
static FONScontext *measure;
static int measure_ids[CORELA_FONTS_MAX];

static void measure_full(void *user, int error, int value) {
  (void)user;
  (void)value;
  if (error == FONS_ATLAS_FULL) {
    int width, height;
    fonsGetAtlasSize(measure, &width, &height);
    fonsResetAtlas(measure, width, height);
  }
}

static gfloat host_text_width(const CorelaWindow *w, guint font, gfloat size,
                              const gchar *text) {
  if (measure == NULL) {
    measure = fonsCreateInternal(
        &(FONSparams){.width = 512, .height = 512, .flags = FONS_ZERO_TOPLEFT});
    fonsSetErrorCallback(measure, measure_full, NULL);
    for (guint f = 0; f < w->fonts; f++) {
      gsize len;
      const void *data = g_bytes_get_data(w->font_data[f], &len);
      g_autofree gchar *name = g_strdup_printf("%u", f);
      measure_ids[f] =
          fonsAddFontMem(measure, name, (unsigned char *)data, (int)len, 0);
    }
  }
  if (measure_ids[font] == FONS_INVALID) {
    return 0.0f;
  }
  fonsClearState(measure);
  fonsSetFont(measure, measure_ids[font]);
  fonsSetSize(measure, size);
  return fonsTextBounds(measure, 0.0f, 0.0f, text, NULL, NULL);
}

static void init_fonts(void) {
  fons = sfons_create(&(sfons_desc_t){.width = 512, .height = 512});
  fonsSetErrorCallback(fons, atlas_full, NULL);
  for (guint f = 0; f < window.fonts; f++) {
    gsize size;
    const void *data = g_bytes_get_data(window.font_data[f], &size);
    g_autofree gchar *name = g_strdup_printf("%u", f);
    /* The window keeps the bytes, so fontstash doesn't free them */
    font_ids[f] =
        fonsAddFontMem(fons, name, (unsigned char *)data, (int)size, 0);
    if (font_ids[f] == FONS_INVALID) {
      g_printerr(
          "corela: font %u of [font] can't be read, so its text is "
          "not drawn\n",
          f + 1);
    }
  }
}

static void init(void) {
  sg_setup(&(sg_desc){
      .environment = sglue_environment(),
      .logger.func = slog_func,
  });
  /* A cube is 6 faces of 2 triangles, and a glyph of text 2 triangles */
  sgl_setup(&(sgl_desc_t){
      .max_vertices = 3 * CORELA_TRIANGLES_MAX + 36 * CORELA_CUBES_MAX +
                      6 * CORELA_TEXT_MAX,
      .logger.func = slog_func,
  });
  /* A hex8_str has alpha, so what is drawn blends over what is under it */
  sg_blend_state alpha = {
      .enabled = true,
      .src_factor_rgb = SG_BLENDFACTOR_SRC_ALPHA,
      .dst_factor_rgb = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
  };
  flat = sgl_make_pipeline(&(sg_pipeline_desc){
      .colors[0].blend = alpha,
  });
  depth = sgl_make_pipeline(&(sg_pipeline_desc){
      .colors[0].blend = alpha,
      .depth =
          {
              .compare = SG_COMPAREFUNC_LESS_EQUAL,
              .write_enabled = true,
          },
      .cull_mode = SG_CULLMODE_BACK,
      .face_winding = SG_FACEWINDING_CCW,
  });
  init_fonts();
  report();
  lock_window_size();
  frame_ns = 1000000000LL / window.fps_max;
  clock_gettime(CLOCK_MONOTONIC, &next_deadline);
}

/* A key or a button that is down comes up when the window loses focus,
 * so none stays held while the window can't see it;
 * a button of the mouse has the code CORELA_MOUSE_CODE and on */
static void event(const sapp_event *e) {
  gboolean down = e->type == SAPP_EVENTTYPE_KEY_DOWN ||
                  e->type == SAPP_EVENTTYPE_MOUSE_DOWN;
  gboolean up =
      e->type == SAPP_EVENTTYPE_KEY_UP || e->type == SAPP_EVENTTYPE_MOUSE_UP;
  gboolean mouse = e->type == SAPP_EVENTTYPE_MOUSE_DOWN ||
                   e->type == SAPP_EVENTTYPE_MOUSE_UP;
  int b = (int)e->mouse_button;
  int code = mouse ? (b >= 0 && b < CORELA_BUTTONS ? CORELA_MOUSE_CODE + b : 0)
                   : (int)e->key_code;
  gboolean bound = code > 0 && code < CORELA_KEYS;
  g_mutex_lock(&lock);
  if (down && bound) {
    /* a key held long repeats, and that is no new press */
    pressed[code] |= !held[code];
    held[code] = 1;
  } else if (up && bound) {
    released[code] |= held[code];
    held[code] = 0;
  } else if (e->type == SAPP_EVENTTYPE_MOUSE_MOVE && sapp_mouse_locked()) {
    mouse_x += e->mouse_dx;
    mouse_y += e->mouse_dy;
  } else if (e->type == SAPP_EVENTTYPE_UNFOCUSED) {
    for (int k = 0; k < CORELA_KEYS; k++) {
      released[k] |= held[k];
      held[k] = 0;
    }
    /* sokol_app would lock it again as the focus comes back,
     * and the program locks it again when it wants */
    sapp_lock_mouse(false);
    mouse_locked = FALSE;
  }
  g_mutex_unlock(&lock);
}

static float channel(uint32_t rgba, int shift) {
  return (float)((rgba >> shift) & 0xFF) / 255.0f;
}

/* The faces of a cube, each 4 of its corners counterclockwise as seen from
 * outside, with -1 and 1 for the low and high side of x, y and z; each face
 * is shaded by which way it faces, so the edges show where faces meet */
static const struct {
  int8_t corner[4][3];
  float shade;
} faces[6] = {
    {{{-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, -1}}, 1.00f},     /* top */
    {{{-1, 1, 1}, {-1, -1, 1}, {1, -1, 1}, {1, 1, 1}}, 0.86f},     /* +z */
    {{{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}}, 0.76f},     /* +x */
    {{{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}}, 0.66f}, /* -x */
    {{{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}}, 0.58f}, /* -z */
    {{{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}}, 0.48f}, /* bottom */
};

static void color(uint32_t rgba, float shade) {
  sgl_c4b((uint8_t)((float)(rgba >> 24 & 0xFF) * shade),
          (uint8_t)((float)(rgba >> 16 & 0xFF) * shade),
          (uint8_t)((float)(rgba >> 8 & 0xFF) * shade), (uint8_t)rgba);
}

static void draw_cube(const CorelaDraw *d) {
  for (int f = 0; f < 6; f++) {
    color(d->rgba, faces[f].shade);
    float v[4][3];
    for (int c = 0; c < 4; c++) {
      for (int axis = 0; axis < 3; axis++) {
        v[c][axis] =
            d->v[axis] + 0.5f * d->v[3 + axis] * faces[f].corner[c][axis];
      }
    }
    static const int order[6] = {0, 1, 2, 0, 2, 3};
    for (int k = 0; k < 6; k++) {
      sgl_v3f(v[order[k]][0], v[order[k]][1], v[order[k]][2]);
    }
  }
}

/* 2D is in pixels from the top left, x right and y down, over all before it */
static void begin_2d(void) {
  sgl_load_pipeline(flat);
  sgl_matrix_mode_projection();
  sgl_load_identity();
  sgl_ortho(0.0f, (float)window.width, (float)window.height, 0.0f, -1.0f, 1.0f);
  sgl_matrix_mode_modelview();
  sgl_load_identity();
}

static void draw_text(const CorelaDraw *d) {
  int id = font_ids[d->font];
  if (id == FONS_INVALID) {
    return;
  }
  static const int aligns[] = {FONS_ALIGN_LEFT, FONS_ALIGN_CENTER,
                               FONS_ALIGN_RIGHT};
  const char *text = shown_text->str + d->text;
  fonsClearState(fons);
  fonsSetFont(fons, id);
  fonsSetSize(fons, d->v[2]);
  fonsSetColor(fons,
               sfons_rgba((uint8_t)(d->rgba >> 24), (uint8_t)(d->rgba >> 16),
                          (uint8_t)(d->rgba >> 8), (uint8_t)d->rgba));
  fonsSetAlign(fons, aligns[d->align] | FONS_ALIGN_BASELINE);
  fonsDrawText(fons, d->v[0], d->v[1], text, text + d->text_len);
}

/* 3D is seen from the eye of the camera, which looks at its target; it is
 * right-handed with y up */
static void begin_3d(const CorelaDraw *camera) {
  sgl_load_pipeline(depth);
  sgl_matrix_mode_projection();
  sgl_load_identity();
  sgl_perspective(sgl_rad((float)window.fov),
                  (float)window.width / (float)window.height, CAMERA_NEAR,
                  CAMERA_FAR);
  sgl_matrix_mode_modelview();
  sgl_load_identity();
  const float *v = camera->v;
  sgl_lookat(v[0], v[1], v[2], v[3], v[4], v[5], 0.0f, 1.0f, 0.0f);
}

static void draw_scene(void) {
  sgl_defaults();
  /* The draws in order: a camera begins 3D, and a triangle or text after
   * it 2D; triangles and cubes go in runs, between which text is drawn */
  gboolean is_2d = FALSE, run = FALSE;
  for (guint i = 0; i < shown->len; i++) {
    const CorelaDraw *d = &g_array_index(shown, CorelaDraw, i);
    if (d->kind != CORELA_DRAW_CUBE && run &&
        !(d->kind == CORELA_DRAW_TRIANGLE && is_2d)) {
      sgl_end();
      run = FALSE;
    }
    if ((d->kind == CORELA_DRAW_TRIANGLE || d->kind == CORELA_DRAW_TEXT) &&
        !is_2d) {
      begin_2d();
      is_2d = TRUE;
    }
    switch (d->kind) {
      case CORELA_DRAW_TRIANGLE:
        if (!run) {
          sgl_begin_triangles();
          run = TRUE;
        }
        color(d->rgba, 1.0f);
        sgl_v2f(d->v[0], d->v[1]);
        sgl_v2f(d->v[2], d->v[3]);
        sgl_v2f(d->v[4], d->v[5]);
        break;
      case CORELA_DRAW_TEXT:
        draw_text(d);
        break;
      case CORELA_DRAW_CAMERA:
        begin_3d(d);
        is_2d = FALSE;
        sgl_begin_triangles();
        run = TRUE;
        break;
      case CORELA_DRAW_CUBE:
        draw_cube(d);
        break;
    }
  }
  if (run) {
    sgl_end();
  }
}

static void frame(void) {
  g_mutex_lock(&lock);
  if (program_done) {
    sapp_request_quit();
  }
  uint32_t clear = background;
  g_array_set_size(shown, handed->len);
  if (handed->len > 0) {
    memcpy(shown->data, handed->data, handed->len * sizeof(CorelaDraw));
  }
  g_string_truncate(shown_text, 0);
  g_string_append_len(shown_text, handed_text->str, (gssize)handed_text->len);
  guint64 id = handed_id;
  CorelaMouse request = mouse_request;
  mouse_request = CORELA_MOUSE_KEEP;
  g_mutex_unlock(&lock);

  /* sokol_app locks or unlocks the mouse as it next looks at the window's
   * events, so the program sees it from the frame after */
  if (request != CORELA_MOUSE_KEEP) {
    sapp_lock_mouse(request == CORELA_MOUSE_LOCK);
  }
  draw_scene();
  sfons_flush(fons);

  sg_begin_pass(&(sg_pass){
      .action =
          {
              .colors[0] =
                  {
                      .load_action = SG_LOADACTION_CLEAR,
                      .clear_value = {channel(clear, 24), channel(clear, 16),
                                      channel(clear, 8), channel(clear, 0)},
                  },
              .depth =
                  {
                      .load_action = SG_LOADACTION_CLEAR,
                      .clear_value = 1.0f,
                  },
          },
      .swapchain = sglue_swapchain(),
  });
  sgl_draw();
  sg_end_pass();
  sg_commit();

  /* The frame handed over is shown, so gfx_next_frame can go on */
  g_mutex_lock(&lock);
  shown_id = id;
  mouse_locked = sapp_mouse_locked();
  g_cond_broadcast(&changed);
  g_mutex_unlock(&lock);

  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  int64_t deadline = ts_to_ns(next_deadline) + frame_ns;
  if (deadline < ts_to_ns(now)) {
    deadline = ts_to_ns(now);
  }
  next_deadline = ns_to_ts(deadline);
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next_deadline,
                         NULL) != 0) {
    /* retry if interrupted by a signal */
  }
}

static void cleanup(void) {
  close_window();
  sfons_destroy(fons);
  sgl_shutdown();
  sg_shutdown();
}

typedef struct {
  const gchar *path;
  const gchar *source;
  gsize length;
  CorelaResult *result;
  gboolean ok;
} Program;

static gpointer run_program(gpointer data) {
  Program *p = data;
  p->ok = corela_run(p->path, p->source, p->length, &host, p->result);
  g_mutex_lock(&lock);
  program_done = TRUE;
  g_cond_broadcast(&changed);
  g_mutex_unlock(&lock);
  return NULL;
}

static void show_window(void) {
  sapp_run(&(sapp_desc){
      .init_cb = init,
      .frame_cb = frame,
      .cleanup_cb = cleanup,
      .event_cb = event,
      .width = (int)window.width,
      .height = (int)window.height,
      .high_dpi = false,
      .window_title = title,
      .logger.func = slog_func,
  });
}

gboolean corela_window_main(const gchar *path, const gchar *source,
                            gsize length, CorelaResult *result) {
  handed = g_array_new(FALSE, FALSE, sizeof(CorelaDraw));
  shown = g_array_new(FALSE, FALSE, sizeof(CorelaDraw));
  handed_text = g_string_new(NULL);
  shown_text = g_string_new(NULL);
  Program program = {path, source, length, result, FALSE};
  GThread *thread = g_thread_new("corela", run_program, &program);

  /* The window opens once gfx_main starts, after every check passed */
  g_mutex_lock(&lock);
  while (!opened && !program_done) {
    g_cond_wait(&changed, &lock);
  }
  gboolean open = opened;
  g_mutex_unlock(&lock);
  if (open) {
    show_window();
  }
  close_window();
  g_thread_join(thread);
  if (measure != NULL) {
    fonsDeleteInternal(measure);
  }
  g_array_unref(shown);
  g_array_unref(handed);
  g_string_free(shown_text, TRUE);
  g_string_free(handed_text, TRUE);
  for (guint f = 0; f < window.fonts; f++) {
    g_bytes_unref(window.font_data[f]);
  }
  g_free(title);
  return program.ok;
}
