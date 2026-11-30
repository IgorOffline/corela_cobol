/* corela_report.c — Startup report, printed before the window opens.
 *
 * OpenGL strings only exist inside a GL context, and sokol creates its context
 * together with the window. So this creates a throwaway offscreen (pbuffer)
 * context of the same kind sokol uses (CORELA_GL_MAJOR.CORELA_GL_MINOR core,
 * forward-compatible), reads the driver strings, and destroys it. */
#include <glib.h>

#include <GL/gl.h>
#include <GL/glx.h>
#include <GL/glxext.h>
#include <X11/Xlib.h>

#include "corela_report.h"
#include "corela_window.h"

typedef struct
{
  gchar *vendor;
  gchar *renderer;
  gchar *version;
  gchar *glsl;
} GlInfo;

static void
gl_info_clear (GlInfo *info)
{
  g_clear_pointer (&info->vendor, g_free);
  g_clear_pointer (&info->renderer, g_free);
  g_clear_pointer (&info->version, g_free);
  g_clear_pointer (&info->glsl, g_free);
}

G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC (GlInfo, gl_info_clear)

static gboolean x_error_seen;

static int
ignore_x_error (Display *dpy, XErrorEvent *ev)
{
  (void) dpy;
  (void) ev;
  x_error_seen = TRUE;
  return 0;
}

static gchar *
gl_string (GLenum name)
{
  const GLubyte *s = glGetString (name);
  return g_strdup (s ? (const gchar *) s : "unknown");
}

/* Fills *info; on failure returns FALSE with a short reason in *why. */
static gboolean
probe_gl (Display *dpy, GlInfo *info, const gchar **why)
{
  static const int fb_attribs[] = {
    GLX_DRAWABLE_TYPE, GLX_PBUFFER_BIT,
    GLX_RENDER_TYPE, GLX_RGBA_BIT,
    GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8,
    None,
  };
  int n = 0;
  GLXFBConfig *configs = glXChooseFBConfig (dpy, DefaultScreen (dpy), fb_attribs, &n);
  if (configs == NULL || n == 0)
    {
      *why = "no suitable GLX framebuffer config";
      return FALSE;
    }
  GLXFBConfig config = configs[0];
  XFree (configs);

  PFNGLXCREATECONTEXTATTRIBSARBPROC create_context = (PFNGLXCREATECONTEXTATTRIBSARBPROC)
    glXGetProcAddressARB ((const GLubyte *) "glXCreateContextAttribsARB");
  if (create_context == NULL)
    {
      *why = "glXCreateContextAttribsARB not supported";
      return FALSE;
    }

  static const int pbuf_attribs[] = { GLX_PBUFFER_WIDTH, 1, GLX_PBUFFER_HEIGHT, 1, None };
  const int ctx_attribs[] = {
    GLX_CONTEXT_MAJOR_VERSION_ARB, CORELA_GL_MAJOR,
    GLX_CONTEXT_MINOR_VERSION_ARB, CORELA_GL_MINOR,
    GLX_CONTEXT_PROFILE_MASK_ARB, GLX_CONTEXT_CORE_PROFILE_BIT_ARB,
    GLX_CONTEXT_FLAGS_ARB, GLX_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB,
    None,
  };

  /* A failed context creation is reported as an X error, which would
   * otherwise kill the process; catch it and report it instead. */
  int (*old_handler) (Display *, XErrorEvent *) = XSetErrorHandler (ignore_x_error);
  x_error_seen = FALSE;
  GLXPbuffer pbuf = glXCreatePbuffer (dpy, config, pbuf_attribs);
  GLXContext ctx = create_context (dpy, config, NULL, True, ctx_attribs);
  XSync (dpy, False);
  XSetErrorHandler (old_handler);

  gboolean ok = FALSE;
  if (ctx == NULL || x_error_seen)
    *why = "could not create an OpenGL " G_STRINGIFY (CORELA_GL_MAJOR) "."
           G_STRINGIFY (CORELA_GL_MINOR) " core context";
  else if (!glXMakeContextCurrent (dpy, pbuf, pbuf, ctx))
    *why = "could not make the OpenGL context current";
  else
    {
      info->vendor = gl_string (GL_VENDOR);
      info->renderer = gl_string (GL_RENDERER);
      info->version = gl_string (GL_VERSION);
      info->glsl = gl_string (GL_SHADING_LANGUAGE_VERSION);
      glXMakeContextCurrent (dpy, None, None, NULL);
      ok = TRUE;
    }

  if (ctx != NULL)
    glXDestroyContext (dpy, ctx);
  if (pbuf != None)
    glXDestroyPbuffer (dpy, pbuf);
  return ok;
}

void
corela_report_print (void)
{
  g_print ("Corela COBOL - https://github.com/IgorOffline/corela_cobol\n");

  Display *dpy = XOpenDisplay (NULL);
  g_print ("GLib %u.%u.%u - sokol_gfx (GLCORE) - X11 display %s\n",
           glib_major_version, glib_minor_version, glib_micro_version,
           dpy ? DisplayString (dpy) : "unavailable");

  g_auto (GlInfo) info = { 0 };
  const gchar *why = "no X11 display";
  if (dpy != NULL && probe_gl (dpy, &info, &why))
    g_print ("OpenGL API %s - GLSL %s - Using Device: %s - %s\n",
             info.version, info.glsl, info.vendor, info.renderer);
  else
    g_print ("OpenGL API unavailable: %s\n", why);

  if (dpy != NULL)
    XCloseDisplay (dpy);
  g_print ("\n");
}
