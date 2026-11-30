#ifndef CORELA_WINDOW_H
#define CORELA_WINDOW_H

/* OpenGL core version the sokol window requests (sokol's Linux default);
 * corela_report.c probes the same version. */
#define CORELA_GL_MAJOR 4
#define CORELA_GL_MINOR 3

/* Opens the fixed-size 512x288 sokol window (#1E1E2E background, <= 30 fps)
 * and blocks until it is closed. */
void corela_window_run (void);

#endif
