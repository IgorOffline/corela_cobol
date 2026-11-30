#ifndef CORELA_LANG_H
#define CORELA_LANG_H

#include <glib.h>

typedef struct {
  guint asserts_total;
  guint asserts_passed;
  gboolean gfx_main;
  gboolean exit_failure;
} CorelaResult;

gboolean corela_run(const gchar *path, const gchar *source,
                    CorelaResult *result);

#endif
