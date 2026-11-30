#include <glib.h>
#include <stdlib.h>

#include "corela_report.h"
#include "corela_window.h"

int
main (int argc, char **argv)
{
  const char *path = argc > 1 ? argv[1] : "src/input.corela";
  g_autofree gchar *contents = NULL;
  g_autoptr (GError) error = NULL;

  if (!g_file_get_contents (path, &contents, NULL, &error))
    {
      g_printerr ("corela: %s\n", error->message);
      return EXIT_FAILURE;
    }

  gint64 sum = 0;
  g_auto (GStrv) lines = g_strsplit (contents, "\n", -1);

  for (gsize i = 0; lines[i] != NULL; i++)
    {
      gchar *line = g_strstrip (lines[i]);
      if (*line == '\0' || g_str_has_prefix (line, "//"))
        continue;

      g_auto (GStrv) tokens = g_strsplit_set (line, " \t\r", -1);
      for (gsize j = 0; tokens[j] != NULL; j++)
        {
          if (*tokens[j] == '\0')
            continue;

          gint64 value;
          if (!g_ascii_string_to_signed (tokens[j], 10, G_MININT64, G_MAXINT64,
                                         &value, &error))
            {
              g_printerr ("corela: %s:%" G_GSIZE_FORMAT ": %s\n",
                          path, i + 1, error->message);
              return EXIT_FAILURE;
            }
          sum += value;
        }
    }

  g_print ("%" G_GINT64_FORMAT "\n\n", sum);

  if (sum == 6)
    {
      corela_report_print ();
      corela_window_run ();
    }

  return EXIT_SUCCESS;
}
