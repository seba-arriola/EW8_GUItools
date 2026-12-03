#!/bin/sh
# test_no_gtk_link.sh - AC2: el binario del prototipo NO debe enlazar GTK,
# libadwaita, gobject ni gio.
#
# Nota: libglib-2.0 SI aparece en ldd, pero viene de Qt6Gui
# (QEventDispatcherGlib), no de nuestro codigo ni de GTK. Se comprueba que no
# haya libgtk-4, libadwaita, libgobject ni libgio.
#
# Uso: sh test_no_gtk_link.sh [ruta-al-binario]

set -u

here=$(cd "$(dirname "$0")" && pwd)
bin=${1:-$here/../csnhypodbpQT}
fail=0

ok()  { echo "ok  : $1"; }
bad() { echo "FAIL: $1"; fail=1; }

if [ ! -x "$bin" ]; then
    bad "falta $bin (compila antes de este test)"
    exit 1
fi

if ! command -v ldd >/dev/null 2>&1; then
    echo "SKIP: no hay ldd"
    exit 0
fi

FORBIDDEN='libgtk-4|libgtk-3|libgdk-|libadwaita|libgobject|libgio'
deps=$(ldd "$bin" 2>/dev/null | awk '{print $1}')
hit=$(printf '%s\n' "$deps" | grep -E "$FORBIDDEN" || true)
if [ -n "$hit" ]; then
    bad "$bin enlaza GTK/GDK/Adwaita/GObject/GIO: $(printf '%s ' $hit)"
else
    ok "sin GTK/GDK/Adwaita/GObject/GIO"
fi
if printf '%s\n' "$deps" | grep -q 'libQt6Widgets'; then
    ok "enlaza Qt6Widgets"
else
    bad "no enlaza Qt6Widgets"
fi
if printf '%s\n' "$deps" | grep -q 'libcairo'; then
    ok "enlaza cairo (la capa C dibuja)"
else
    bad "no enlaza cairo"
fi

if [ "$fail" -eq 0 ]; then
    echo "OK: el binario Qt no arrastra GTK"
fi
exit "$fail"
