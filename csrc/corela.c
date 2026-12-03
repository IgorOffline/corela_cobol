#include <glib.h>
#include <stdlib.h>

#include "corela_lang.h"
#ifdef CORELA_GFX
#include "corela_report.h"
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
  if (!corela_run(path, contents, length, &result)) {
    return EXIT_FAILURE;
  }

  g_print("%u/%u\n\n", result.asserts_total, result.asserts_passed);
  if (result.asserts_passed != result.asserts_total || result.exit_failure) {
    return EXIT_FAILURE;
  }
  if (!result.gfx_main) {
    return EXIT_SUCCESS;
  }

  // Without a window, as on Windows for now, corela_run refuses gfx_main
#ifdef CORELA_GFX
  corela_report_print();
  corela_window_run();
#endif
  return EXIT_SUCCESS;
}
