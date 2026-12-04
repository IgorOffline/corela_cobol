#ifndef CORELA_REPORT_H
#define CORELA_REPORT_H

#include <glib.h>

// What the window runs on, as its OpenGL context tells
typedef struct {
  const gchar *display;
  const gchar *version;
  const gchar *glsl;
  const gchar *vendor;
  const gchar *renderer;
} CorelaReport;

// Printed as the window opens, before what gfx_main prints
void corela_report_print(const CorelaReport *report);

#endif
