#!/bin/sh
# Builds corela (sources in csrc/) with C11 clang against GLib 2.91.0 (compiled from ../glib-2.91.0)
# and sokol (header-only, from ../sokol; needs X11, Xi, Xcursor, GL dev packages).
#
# No meson/ninja needed: if build/libglib-2.0.a is missing, it is built by hand
# from the GLib sources using glib-config/config.h and glib-config/gen_glibconfig.py.
# build/ is disposable; delete it to force a full GLib rebuild.
set -e
cd "$(dirname "$0")"
G=../glib-2.91.0
S=../sokol
C=csrc
B=build

if [ ! -f "$B/libglib-2.0.a" ]; then
  echo "build.sh: building GLib 2.91.0 into $B/ (one-time, a few seconds)..."
  rm -rf "$B"
  mkdir -p "$B/glib" "$B/obj"
  cp glib-config/config.h "$B/config.h"
  python3 -I glib-config/gen_glibconfig.py "$G/glib/glibconfig.h.in" "$B/glib/glibconfig.h"
  python3 -I "$G/tools/gen-visibility-macros.py" 2.91.0 versions-macros \
    "$G/glib/gversionmacros.h.in" "$B/glib/gversionmacros.h"
  python3 -I "$G/tools/gen-visibility-macros.py" 2.91.0 visibility-macros GLIB \
    "$B/glib/glib-visibility.h"

  # Core sources from glib/meson.build, minus gregex.c (needs PCRE2), plus the
  # Unix/Linux and deprecated sources meson adds on this platform.
  SRCS=$(sed -n "/^glib_sources += files(/,/^)/p" "$G/glib/meson.build" \
         | grep -o "'[^']*\.c'" | tr -d "'" | grep -v '^gregex\.c$')
  SRCS="$SRCS glib-unix.c giounix.c gspawn-posix.c gjournal-private.c
        deprecated/gallocator.c deprecated/gcache.c deprecated/gcompletion.c
        deprecated/grel.c deprecated/gthread-deprecated.c libcharset/localcharset.c"

  for f in $SRCS; do
    clang -std=gnu11 -O2 -fPIC -w -DGLIB_COMPILATION -DG_LOG_DOMAIN='"GLib"' \
      -DGLIB_CHARSETALIAS_DIR='"/usr/local/lib"' \
      -I"$B" -I"$B/glib" -I"$G" -I"$G/glib" \
      -c "$G/glib/$f" -o "$B/obj/$(echo "$f" | tr / _).o" &
  done
  wait
  for f in $SRCS; do
    [ -f "$B/obj/$(echo "$f" | tr / _).o" ] || { echo "build.sh: failed to compile $f" >&2; rm -rf "$B"; exit 1; }
  done
  ar rcs "$B/libglib-2.0.a" "$B"/obj/*.o
fi

# corela.c: GLib side (compiled against the GLib headers above)
clang -std=c11 -Wall -Wextra -O2 \
  -I"$B" -I"$B/glib" -I"$G" -I"$G/glib" \
  -c "$C/corela.c" -o "$B/corela.o"

# corela_lang.c: the .corela interpreter
clang -std=c11 -Wall -Wextra -O2 \
  -I"$B" -I"$B/glib" -I"$G" -I"$G/glib" \
  -c "$C/corela_lang.c" -o "$B/corela_lang.o"

# corela_report.c: startup report (GLib + GLX probe)
clang -std=c11 -Wall -Wextra -O2 \
  -I"$B" -I"$B/glib" -I"$G" -I"$G/glib" \
  -c "$C/corela_report.c" -o "$B/corela_report.o"

# corela_window.c: sokol side (header-only, implementation compiled here)
clang -std=c11 -Wall -Wextra -O2 -pthread -I"$S" \
  -c "$C/corela_window.c" -o "$B/corela_window.o"

clang -pthread "$B/corela.o" "$B/corela_lang.o" "$B/corela_report.o" "$B/corela_window.o" "$B/libglib-2.0.a" \
  -lX11 -lXi -lXcursor -lGL -ldl -lm -o corela
