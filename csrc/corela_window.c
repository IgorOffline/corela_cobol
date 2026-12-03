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

/* The program runs in a thread of its own, and the window here in the main
 * thread, as X11 wants. gfx_next_frame hands over the frame the program drew,
 * which each frame of the window shows until the next is handed over, and
 * waits until it was shown; it gets back the keys of that frame */
static GMutex lock;
static GCond changed;
static gboolean opened, program_done, window_closed;
static gint closed_flag; /* window_closed, read without the lock */
static CorelaWindow window;
static gchar *title;

static uint32_t background = CORELA_BACKGROUND;
static GArray *handed;    /* the last frame handed over, under the lock */
static GArray *shown;     /* its copy, which a frame draws outside the lock */
static guint64 handed_id; /* frames handed over, and of them shown */
static guint64 shown_id;
static gint64 last_frame_us;

/* The keys since the last frame handed over, under the lock */
static guint8 held[CORELA_KEYS];
static guint8 pressed[CORELA_KEYS];
static guint8 released[CORELA_KEYS];

static int64_t frame_ns;
static struct timespec next_deadline;
static sgl_pipeline blend;

static void host_open(const CorelaWindow *w) {
  g_mutex_lock(&lock);
  window = *w;
  title = g_strdup(w->title);
  opened = TRUE;
  g_cond_broadcast(&changed);
  g_mutex_unlock(&lock);
}

static gboolean host_next_frame(const CorelaScene *scene, CorelaInput *input) {
  g_mutex_lock(&lock);
  background = scene->background;
  g_array_set_size(handed, scene->triangles->len);
  if (scene->triangles->len > 0) {
    memcpy(handed->data, scene->triangles->data,
           scene->triangles->len * sizeof(CorelaTriangle));
  }
  guint64 id = ++handed_id;
  while (!window_closed && shown_id < id) {
    g_cond_wait(&changed, &lock);
  }
  gboolean open = !window_closed;
  memcpy(input->held, held, sizeof held);
  memcpy(input->pressed, pressed, sizeof pressed);
  memcpy(input->released, released, sizeof released);
  memset(pressed, 0, sizeof pressed);
  memset(released, 0, sizeof released);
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

static const CorelaHost host = {
    .open = host_open,
    .next_frame = host_next_frame,
    .sleep = host_sleep,
    .closed = host_closed,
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

static void init(void) {
  sg_setup(&(sg_desc){
      .environment = sglue_environment(),
      .logger.func = slog_func,
  });
  sgl_setup(&(sgl_desc_t){
      .max_vertices = 3 * CORELA_TRIANGLES_MAX,
      .logger.func = slog_func,
  });
  /* A hex8_str has alpha, so a triangle blends over what is under it */
  blend = sgl_make_pipeline(&(sg_pipeline_desc){
      .colors[0].blend =
          {
              .enabled = true,
              .src_factor_rgb = SG_BLENDFACTOR_SRC_ALPHA,
              .dst_factor_rgb = SG_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
          },
  });
  lock_window_size();
  frame_ns = 1000000000LL / window.fps_max;
  clock_gettime(CLOCK_MONOTONIC, &next_deadline);
}

/* A key that is down comes up when the window loses focus, so none stays
 * held while the window can't see it */
static void event(const sapp_event *e) {
  int code = (int)e->key_code;
  gboolean key = code > 0 && code < CORELA_KEYS;
  g_mutex_lock(&lock);
  if (e->type == SAPP_EVENTTYPE_KEY_DOWN && key) {
    /* a key held long repeats, and that is no new press */
    pressed[code] |= !held[code];
    held[code] = 1;
  } else if (e->type == SAPP_EVENTTYPE_KEY_UP && key) {
    released[code] |= held[code];
    held[code] = 0;
  } else if (e->type == SAPP_EVENTTYPE_UNFOCUSED) {
    for (int k = 0; k < CORELA_KEYS; k++) {
      released[k] |= held[k];
      held[k] = 0;
    }
  }
  g_mutex_unlock(&lock);
}

static float channel(uint32_t rgba, int shift) {
  return (float)((rgba >> shift) & 0xFF) / 255.0f;
}

static void frame(void) {
  g_mutex_lock(&lock);
  if (program_done) {
    sapp_request_quit();
  }
  uint32_t clear = background;
  g_array_set_size(shown, handed->len);
  if (handed->len > 0) {
    memcpy(shown->data, handed->data, handed->len * sizeof(CorelaTriangle));
  }
  guint64 id = handed_id;
  g_mutex_unlock(&lock);

  sgl_defaults();
  sgl_load_pipeline(blend);
  sgl_matrix_mode_projection();
  sgl_ortho(0.0f, (float)window.width, (float)window.height, 0.0f, -1.0f, 1.0f);
  sgl_begin_triangles();
  for (guint i = 0; i < shown->len; i++) {
    const CorelaTriangle *t = &g_array_index(shown, CorelaTriangle, i);
    sgl_c4b((uint8_t)(t->rgba >> 24), (uint8_t)(t->rgba >> 16),
            (uint8_t)(t->rgba >> 8), (uint8_t)t->rgba);
    sgl_v2f(t->xy[0], t->xy[1]);
    sgl_v2f(t->xy[2], t->xy[3]);
    sgl_v2f(t->xy[4], t->xy[5]);
  }
  sgl_end();

  sg_begin_pass(&(sg_pass){
      .action =
          {
              .colors[0] =
                  {
                      .load_action = SG_LOADACTION_CLEAR,
                      .clear_value = {channel(clear, 24), channel(clear, 16),
                                      channel(clear, 8), channel(clear, 0)},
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
      .gl = {.major_version = CORELA_GL_MAJOR,
             .minor_version = CORELA_GL_MINOR},
      .logger.func = slog_func,
  });
}

gboolean corela_window_main(const gchar *path, const gchar *source,
                            gsize length, CorelaResult *result) {
  handed = g_array_new(FALSE, FALSE, sizeof(CorelaTriangle));
  shown = g_array_new(FALSE, FALSE, sizeof(CorelaTriangle));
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
    corela_report_print();
    show_window();
  }
  close_window();
  g_thread_join(thread);
  g_array_unref(shown);
  g_array_unref(handed);
  g_free(title);
  return program.ok;
}
