#ifndef CORELA_REPORT_H
#define CORELA_REPORT_H

/* Prints a startup report (project, GLib, sokol backend,
 * OpenGL driver and device) to stdout. Probes OpenGL with a short-lived
 * offscreen context matching the one the sokol window will create. */
void corela_report_print (void);

#endif
