#!/bin/sh
# SANITIZE=1 ./build.sh builds corela with AddressSanitizer + UndefinedBehavior-
# Sanitizer (-O1 -g, stops at the first error). GLib itself stays uninstrumented,
# but its mallocs still go through ASan, so leaks and bad frees are caught.
set -e
cd "$(dirname "$0")"
G=../glib-2.91.0
S=../sokol
C=csrc
B=build

CFLAGS="-std=c11 -Wall -Wextra -O2"
LDFLAGS=""
if [ "${SANITIZE:-0}" = 1 ]; then
  SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
  CFLAGS="-std=c11 -Wall -Wextra -O1 -g -fno-omit-frame-pointer $SAN"
  LDFLAGS="$SAN"
  echo "build.sh: SANITIZE=1 (ASan + UBSan)"
fi

clang-format -i "$C"/*.c "$C"/*.h "$C"/lang/*.c "$C"/lang/*.h
(cd rtest && cargo fmt)
(cd rformat && cargo fmt && cargo run -q)  # rformat: formats src/**/*.corela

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

clang $CFLAGS \
  -I"$B" -I"$B/glib" -I"$G" -I"$G/glib" \
  -c "$C/corela.c" -o "$B/corela.o"

python3 -I -c 'import json, sys; open(sys.argv[2], "w").write("static const char CORELA_LEGA_LANGUAGE[] = " + json.dumps(open(sys.argv[1]).read()) + ";\n")' \
  corela_lega/lega.corela "$B/corela_lega.h"

for f in corela_eval corela_lang corela_mod corela_scan; do
  clang $CFLAGS \
    -I"$C" -I"$B" -I"$B/glib" -I"$G" -I"$G/glib" \
    -c "$C/lang/$f.c" -o "$B/$f.o"
done


clang $CFLAGS \
  -I"$B" -I"$B/glib" -I"$G" -I"$G/glib" \
  -c "$C/corela_report.c" -o "$B/corela_report.o"


clang $CFLAGS -pthread -I"$S" \
  -c "$C/corela_window.c" -o "$B/corela_window.o"

clang $LDFLAGS -pthread "$B/corela.o" "$B/corela_eval.o" "$B/corela_lang.o" "$B/corela_mod.o" "$B/corela_scan.o" "$B/corela_report.o" "$B/corela_window.o" "$B/libglib-2.0.a" \
  -lX11 -lXi -lXcursor -lGL -ldl -lm -o corela
