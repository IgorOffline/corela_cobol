#include "corela_report.h"

void corela_report_print(const CorelaReport *report) {
  g_print("Corela COBOL - https://github.com/IgorOffline/corela_cobol\n");
  g_print("GLib %u.%u.%u - sokol_gfx (GLCORE) - X11 display %s\n",
          glib_major_version, glib_minor_version, glib_micro_version,
          report->display);
  g_print("OpenGL API %s - GLSL %s - Using Device: %s - %s\n\n",
          report->version, report->glsl, report->vendor, report->renderer);
}
