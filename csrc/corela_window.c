/* corela_window.c — sokol window: 512x288, not resizable, not maximizable,
 * capped at 30 fps, cleared to #1E1E2E. Linux/X11 + OpenGL (GLX). */
#define _POSIX_C_SOURCE 200809L /* clock_nanosleep, CLOCK_MONOTONIC */

#define SOKOL_IMPL
#define SOKOL_GLCORE
#define SOKOL_NO_ENTRY /* main() lives in corela.c; we call sapp_run() */
#include "sokol_app.h"
#include "sokol_gfx.h"
#include "sokol_glue.h"
#include "sokol_log.h"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <stdint.h>
#include <time.h>

#include "corela_window.h"

enum { WIN_W = 512, WIN_H = 288, MAX_FPS = 30 };

static const int64_t frame_ns = 1000000000LL / MAX_FPS;
static struct timespec next_deadline;

static int64_t
ts_to_ns (struct timespec ts)
{
  return (int64_t) ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static struct timespec
ns_to_ts (int64_t ns)
{
  return (struct timespec){ .tv_sec = ns / 1000000000LL, .tv_nsec = ns % 1000000000LL };
}

/* sokol_app has no "resizable" switch, so tell the X11 window manager directly:
 * min size == max size disables resizing (and with it maximizing), and the
 * Motif hints drop the resize/maximize functions and the maximize button. */
static void
lock_window_size (void)
{
  Display *dpy = (Display *) sapp_x11_get_display ();
  Window win = (Window) (uintptr_t) sapp_x11_get_window ();

  XSizeHints *hints = XAllocSizeHints ();
  hints->flags = PMinSize | PMaxSize | PWinGravity;
  hints->min_width = hints->max_width = WIN_W;
  hints->min_height = hints->max_height = WIN_H;
  hints->win_gravity = CenterGravity;
  XSetWMNormalHints (dpy, win, hints);
  XFree (hints);

  enum { MWM_HINTS_FUNCTIONS = 1L << 0, MWM_HINTS_DECORATIONS = 1L << 1 };
  enum { MWM_FUNC_MOVE = 1L << 2, MWM_FUNC_MINIMIZE = 1L << 3, MWM_FUNC_CLOSE = 1L << 5 };
  enum { MWM_DECOR_BORDER = 1L << 1, MWM_DECOR_TITLE = 1L << 3,
         MWM_DECOR_MENU = 1L << 4, MWM_DECOR_MINIMIZE = 1L << 5 };
  long motif[5] = {
    MWM_HINTS_FUNCTIONS | MWM_HINTS_DECORATIONS,
    MWM_FUNC_MOVE | MWM_FUNC_MINIMIZE | MWM_FUNC_CLOSE,
    MWM_DECOR_BORDER | MWM_DECOR_TITLE | MWM_DECOR_MENU | MWM_DECOR_MINIMIZE,
    0, 0,
  };
  Atom motif_atom = XInternAtom (dpy, "_MOTIF_WM_HINTS", False);
  XChangeProperty (dpy, win, motif_atom, motif_atom, 32, PropModeReplace,
                   (unsigned char *) motif, 5);

  XResizeWindow (dpy, win, WIN_W, WIN_H);
  XFlush (dpy);
}

static void
init (void)
{
  sg_setup (&(sg_desc){
    .environment = sglue_environment (),
    .logger.func = slog_func,
  });
  lock_window_size ();
  clock_gettime (CLOCK_MONOTONIC, &next_deadline);
}

static void
frame (void)
{
  sg_begin_pass (&(sg_pass){
    .action = {
      .colors[0] = {
        .load_action = SG_LOADACTION_CLEAR,
        .clear_value = { 0x1E / 255.0f, 0x1E / 255.0f, 0x2E / 255.0f, 1.0f },
      },
    },
    .swapchain = sglue_swapchain (),
  });
  sg_end_pass ();
  sg_commit ();

  /* Frame cap: sleep until the next 1/30 s deadline. Deadlines advance by a
   * fixed step so the average rate is exactly 30 fps; if we fall behind
   * (e.g. the window was hidden), restart from now instead of bursting. */
  struct timespec now;
  clock_gettime (CLOCK_MONOTONIC, &now);
  int64_t deadline = ts_to_ns (next_deadline) + frame_ns;
  if (deadline < ts_to_ns (now))
    deadline = ts_to_ns (now);
  next_deadline = ns_to_ts (deadline);
  while (clock_nanosleep (CLOCK_MONOTONIC, TIMER_ABSTIME, &next_deadline, NULL) != 0)
    ; /* retry if interrupted by a signal */
}

static void
cleanup (void)
{
  sg_shutdown ();
}

void
corela_window_run (void)
{
  sapp_run (&(sapp_desc){
    .init_cb = init,
    .frame_cb = frame,
    .cleanup_cb = cleanup,
    .width = WIN_W,
    .height = WIN_H,
    .high_dpi = false,
    .window_title = "Corela COBOL (Sokol, OpenGL)",
    .gl = { .major_version = CORELA_GL_MAJOR, .minor_version = CORELA_GL_MINOR },
    .logger.func = slog_func,
  });
}
