#ifndef CORELA_LANG_H
#define CORELA_LANG_H

#include <glib.h>

typedef struct {
  guint asserts_total;
  guint asserts_passed;
  gboolean gfx_main;
  gboolean exit_failure;
} CorelaResult;

#define CORELA_VERSION "0.1.0"

gboolean corela_run(const gchar *path, const gchar *source, gsize length,
                    CorelaResult *result);

#endif
