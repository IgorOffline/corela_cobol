#include <glib.h>
#include <stdlib.h>

#include "corela_lang.h"
#ifdef CORELA_GFX
#include "corela_window.h"
#endif

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "src/input.corela";
  g_autofree gchar *contents = NULL;
  gsize length = 0;
  g_autoptr(GError) error = NULL;

  if (!g_file_get_contents(path, &contents, &length, &error)) {
    g_printerr("corela: %s\n", error->message);
    return EXIT_FAILURE;
  }

  CorelaResult result;
  // With a window, the program runs beside it; without one, as on Windows for
  // now or when built with --no-gfx, corela_run refuses gfx_main
#ifdef CORELA_GFX
  gboolean ok = corela_window_main(path, contents, length, &result);
#else
  gboolean ok = corela_run(path, contents, length, NULL, &result);
#endif
  if (!ok) {
    return EXIT_FAILURE;
  }

  g_print("%s%u/%u\n\n", result.line_open ? "\n" : "", result.asserts_total,
          result.asserts_passed);
  if (result.asserts_passed != result.asserts_total || result.exit_failure) {
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
