#ifndef CORELA_LANG_H
#define CORELA_LANG_H

#include <glib.h>

typedef struct {
  guint asserts_total;
  guint asserts_passed;
  gboolean gfx_main;
  gboolean exit_failure;
  // print left a line open, so the counts of the asserts start a new one
  gboolean line_open;
} CorelaResult;

#define CORELA_VERSION "0.1.0"

// The triangles a frame of gfx_main holds
#define CORELA_TRIANGLES_MAX 65536
// The keys of sokol_app, whose codes are below this
#define CORELA_KEYS 512
// What a frame starts as, until gfx_clear
#define CORELA_BACKGROUND 0x1E1E2EFFu

// A color is 0xRRGGBBAA, and a corner is in pixels from the top left
typedef struct {
  gfloat xy[6];
  guint32 rgba;
} CorelaTriangle;

// A frame that gfx_main draws, then shows whole with gfx_next_frame
typedef struct {
  guint32 background;
  GArray *triangles;
} CorelaScene;

// Of the frame that gfx_next_frame begins: which keys are down, and which
// went down or up since the frame before
typedef struct {
  guint8 held[CORELA_KEYS];
  guint8 pressed[CORELA_KEYS];
  guint8 released[CORELA_KEYS];
  gfloat delta_time;
} CorelaInput;

// The group gfx of regina.ini, and its name for the title
typedef struct {
  const gchar *title;
  guint32 width;
  guint32 height;
  guint32 fps_max;
} CorelaWindow;

// The window of gfx_main, from the thread that runs the program
typedef struct {
  // Every check passed, and gfx_main starts
  void (*open)(const CorelaWindow *window);
  // Shows the scene, waits for the next frame, and gives its input; FALSE
  // when the window was closed, which ends the program
  gboolean (*next_frame)(const CorelaScene *scene, CorelaInput *input);
  // FALSE when the window was closed meanwhile
  gboolean (*sleep)(guint32 ms);
  gboolean (*closed)(void);
} CorelaHost;

// host is NULL where corela has no window
gboolean corela_run(const gchar *path, const gchar *source, gsize length,
                    const CorelaHost *host, CorelaResult *result);

#endif
