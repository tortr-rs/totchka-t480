#!/bin/sh
set -eu
cd "$(dirname "$0")"

set --
if [ -n "${X11_PREFIX:-}" ]; then
    set -- "-I$X11_PREFIX/include" "-L$X11_PREFIX/lib" "-Wl,-rpath,$X11_PREFIX/lib"
elif command -v pkg-config >/dev/null && pkg-config --exists x11; then
    set -- $(pkg-config --cflags --libs x11)
else
    for prefix in /usr/X11R6 /opt/X11 /usr/local /opt/local /opt/pkg /usr/pkg; do
        if [ -f "$prefix/include/X11/Xlib.h" ]; then
            set -- "-I$prefix/include" "-L$prefix/lib" "-Wl,-rpath,$prefix/lib"
            break
        fi
    done
fi

${CC:-cc} ${CPPFLAGS:-} ${CFLAGS:--O2} -std=c99 -Wall -Wextra -Wpedantic "$@" \
    totchka.c ${LDFLAGS:-} -lX11 -o totchka
