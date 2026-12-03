#!/bin/bash
# Invariantes de FUENTE de csnhypodbpQT (sin compilar y sin DISPLAY).
#
# Verifica la frontera C/C++ (c/bpq_capi.h), ausencia de Qt en c/,
# ausencia de EarthWorm/GTK/cairo/headers internos en ui/, prohibicion de
# QComboBox/QSettings (WSLg #1299 / configuracion por .d), y reglas del Makefile.
set -u

ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
DIR="$ROOT/ew_gui_tools/csnhypodbpQT"
fail=0

ok()  { echo "ok  : $1"; }
bad() { echo "FAIL: $1"; fail=1; }

# --- 1. frontera C -> C++ ---------------------------------------------------
if grep -rEn '#include[[:space:]]*[<"](gtk|adwaita|cairo|earthworm|transport|kom|rw_mag|libpq|sys/shm|csnhypodbp_|ewgui/)' \
        "$DIR/ui" >/dev/null 2>&1; then
    bad "ui/ incluye EarthWorm/GTK/cairo/libpq o headers C internos"
else
    ok "ui/ solo Qt + ewguiqt + bpq_capi.h/bpq_pin.h"
fi

if grep -rEn '#include[[:space:]]*<Q|QApplication|QString|QWidget' \
        "$DIR/c" >/dev/null 2>&1; then
    bad "c/ incluye Qt"
else
    ok "c/ no conoce Qt"
fi

if grep -E '^#include' "$DIR/c/bpq_capi.h" \
        | grep -qE '<(Q|gtk|adwaita|cairo)'; then
    bad "bpq_capi.h incluye Qt/GTK/cairo"
else
    ok "bpq_capi.h sin Qt/GTK/cairo"
fi

# --- 2. cairo solo en c/ y sin QComboBox / QSettings ------------------------
if grep -rEn 'cairo_[a-z]|#include[[:space:]]*<cairo' "$DIR/ui" >/dev/null 2>&1; then
    bad "ui/ usa cairo (debe quedar en c/)"
else
    ok "ui/ no toca cairo"
fi

if grep -rEn '^[^/*]*\b(QComboBox|QMenuButton|GtkDropDown)\b' "$DIR/ui" >/dev/null 2>&1; then
    bad "ui/ usa QComboBox/desplegables prohibidos (WSLg #1299)"
else
    ok "sin QComboBox"
fi

if grep -rEn 'QSettings' "$DIR/ui" >/dev/null 2>&1; then
    bad "ui/ usa QSettings (la configuracion vive en el .d)"
else
    ok "sin QSettings"
fi

# --- 3. Makefile ------------------------------------------------------------
grep -qE '^MOD_KIT[[:space:]]*=[[:space:]]*qt6' "$DIR/Makefile" \
    && ok "MOD_KIT = qt6" || bad "MOD_KIT no es qt6"
grep -qE '^TARGET[[:space:]]*=[[:space:]]*csnhypodbpQT' "$DIR/Makefile" \
    && ok "TARGET = csnhypodbpQT" || bad "TARGET incorrecto"
grep -q 'install_bin.sh' "$DIR/Makefile" \
    && ok "instala con install_bin.sh" || bad "no usa install_bin.sh"
grep -q 'libewguiqt.a' "$DIR/Makefile" \
    && ok "enlaza libewguiqt.a" || bad "no enlaza libewguiqt.a"
if grep -qE '^[[:space:]]*(EWLIBS|LDFLAGS)[^#]*libewgui_gtk4\.a' "$DIR/Makefile"; then
    bad "enlaza libewgui_gtk4.a (arrastraria GTK)"
else
    ok "no enlaza libewgui_gtk4.a"
fi

if [ "$fail" -eq 0 ]; then
    echo "OK: invariantes de csnhypodbpQT"
fi
exit "$fail"
