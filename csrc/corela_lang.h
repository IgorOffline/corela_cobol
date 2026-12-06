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

#define CORELA_VERSION "0.4.0"

// What a frame of gfx_main holds at most: triangles, cubes, and blocks of
// gfx_camera_3d, which the cubes are seen from
#define CORELA_TRIANGLES_MAX 65536
#define CORELA_CUBES_MAX 8192
#define CORELA_CAMERAS_MAX 256
// The bytes of text a frame holds at most, and the fonts of regina.ini
#define CORELA_TEXT_MAX 16384
#define CORELA_FONTS_MAX 16
// The codes of what [action] of regina.ini binds,
// each below this: the keys of sokol_app, below 349,
// and the buttons of the mouse from CORELA_MOUSE_CODE, left, right and middle,
// as sokol_app numbers them
#define CORELA_KEYS 512
#define CORELA_MOUSE_CODE 500
#define CORELA_BUTTONS 3
// What a frame starts as, until gfx_clear
#define CORELA_BACKGROUND 0x1E1E2EFFu

typedef enum {
  // Three corners in 2D: x and y in pixels from the top left of the window
  CORELA_DRAW_TRIANGLE,
  // The eye, then the target it looks at, in 3D units with y up; the cubes
  // after it are seen from there, until the next triangle or camera
  CORELA_DRAW_CAMERA,
  // The center, then the width, height and depth, in 3D units
  CORELA_DRAW_CUBE,
  // A line of text in 2D: x and the y of its baseline in pixels, then its
  // size in pixels
  CORELA_DRAW_TEXT,
} CorelaDrawKind;

// Where the x of a line of text is: at its left, its center or its right
typedef enum {
  CORELA_ALIGN_LEFT,
  CORELA_ALIGN_CENTER,
  CORELA_ALIGN_RIGHT,
} CorelaAlign;

// A color is 0xRRGGBBAA; a camera has none. A line of text is the bytes
// from text in the text of its scene, in the font of that number
typedef struct {
  CorelaDrawKind kind;
  gfloat v[6];
  guint32 rgba;
  guint32 text;
  guint32 text_len;
  guint8 font;
  guint8 align;
} CorelaDraw;

// What gfx_mouse_lock and gfx_mouse_unlock asked of the window last,
// in a frame
typedef enum {
  CORELA_MOUSE_KEEP,
  CORELA_MOUSE_LOCK,
  CORELA_MOUSE_UNLOCK,
} CorelaMouse;

// A frame that gfx_main draws, then shows whole with gfx_next_frame,
// in the order drawn
typedef struct {
  guint32 background;
  GArray *draws;
  GString *text;
  guint triangles;
  guint cubes;
  guint cameras;
  CorelaMouse mouse;
} CorelaScene;

// Of the frame that gfx_next_frame begins:
// which keys and buttons of the mouse are down,
// and which went down or up since the frame before
typedef struct {
  guint8 held[CORELA_KEYS];
  guint8 pressed[CORELA_KEYS];
  guint8 released[CORELA_KEYS];
  gfloat delta_time;
  // The mouse is locked to the window, and how far it moved since
  // the frame before, in pixels, right and down
  gboolean mouse_locked;
  gfloat mouse_x;
  gfloat mouse_y;
} CorelaInput;

// The group gfx of regina.ini, its name for the title, and its fonts
typedef struct {
  const gchar *title;
  guint32 width;
  guint32 height;
  guint32 fps_max;
  // How wide gfx_camera_3d sees, top to bottom, in degrees
  guint32 fov;
  // The fonts of [font], as their files hold them
  guint fonts;
  GBytes *font_data[CORELA_FONTS_MAX];
} CorelaWindow;

// The window of gfx_main, from the thread that runs the program
typedef struct {
  // Every check passed, and gfx_main starts
  void (*open)(const CorelaWindow *window);
  // Hands over the scene to show, which the window then shows on its own
  void (*show_frame)(const CorelaScene *scene);
  // Waits until the scene handed over was shown, and gives the input of the
  // next frame; FALSE when the window was closed, which ends the program
  gboolean (*next_frame)(CorelaInput *input);
  // FALSE when the window was closed meanwhile
  gboolean (*sleep)(guint32 ms);
  gboolean (*closed)(void);
  // How wide text is in pixels, drawn with a font of the window at a size
  gfloat (*text_width)(const CorelaWindow *window, guint font, gfloat size,
                       const gchar *text);
} CorelaHost;

// host is NULL where corela has no window
gboolean corela_run(const gchar *path, const gchar *source, gsize length,
                    const CorelaHost *host, CorelaResult *result);

#endif
