#!/bin/sh
# Builds corela.c with C11 clang against GLib 2.91.0 compiled from ../glib-2.91.0.
#
# No meson/ninja needed: if build/libglib-2.0.a is missing, it is built by hand
# from the GLib sources using glib-config/config.h and glib-config/gen_glibconfig.py.
# build/ is disposable; delete it to force a full GLib rebuild.
set -e
cd "$(dirname "$0")"
G=../glib-2.91.0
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

clang -std=c11 -Wall -Wextra -O2 \
  -I"$B" -I"$B/glib" -I"$G" -I"$G/glib" \
  corela.c "$B/libglib-2.0.a" -lm -o corela
