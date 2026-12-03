#!/bin/bash
# El binario Qt no debe arrastrar GTK/libadwaita (arrastraria el mundo GTK).
set -u

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
BIN="$ROOT/ew_gui_tools/csnstaevdispQT/csnstaevdispQT"
fail=0

ok()  { echo "ok  : $1"; }
bad() { echo "FAIL: $1"; fail=1; }

if [ ! -x "$BIN" ]; then
    bad "falta $BIN (compila antes de este test)"
    exit 1
fi

FORBIDDEN='libgtk-4|libgtk-3|libgdk-|libadwaita|libgobject|libgio'
deps=$(ldd "$BIN" 2>/dev/null | awk '{print $1}')
hit=$(printf '%s\n' "$deps" | grep -E "$FORBIDDEN" || true)
if [ -n "$hit" ]; then
    bad "el binario enlaza GTK/GDK/Adwaita/GObject: $(printf '%s ' $hit)"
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
