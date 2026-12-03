#ifndef CORELA_WINDOW_H
#define CORELA_WINDOW_H

#include "corela_lang.h"

#define CORELA_GL_MAJOR 4
#define CORELA_GL_MINOR 3

// Runs the program, and while its gfx_main runs, shows its window; the
// window closes when gfx_main ends, and closing it ends the program
gboolean corela_window_main(const gchar *path, const gchar *source,
                            gsize length, CorelaResult *result);

#endif
