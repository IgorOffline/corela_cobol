#include <glib.h>
#include <stdlib.h>

#include "corela_lang.h"
#include "corela_report.h"
#include "corela_window.h"

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "src/input.corela";
  g_autofree gchar *contents = NULL;
  g_autoptr(GError) error = NULL;

  if (!g_file_get_contents(path, &contents, NULL, &error)) {
    g_printerr("corela: %s\n", error->message);
    return EXIT_FAILURE;
  }

  CorelaResult result;
  if (!corela_run(path, contents, &result)) {
    return EXIT_FAILURE;
  }

  g_print("%u/%u\n\n", result.asserts_total, result.asserts_passed);
  if (result.asserts_passed != result.asserts_total || result.exit_failure) {
    return EXIT_FAILURE;
  }
  if (!result.gfx_main) {
    return EXIT_SUCCESS;
  }

  corela_report_print();
  corela_window_run();
  return EXIT_SUCCESS;
}
