#!/bin/sh
# test_layout.sh - C15: la ventana no infla su minimo (trampa de WSLg: si el
# minimo no cabe en el area maximizada, GDK/GDK-Qt matan el proceso con
# Error 71) y el reparto deja sitio a las dos columnas.
#
# Gate del modulo GTK equivalente: gap Details->Ring <= 40 px y el panel de
# anillos >= 200 px de alto.
set -u

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
params=$root/run_working_v8/params
bin=$here/../ew_controllerQT
[ -x "$bin" ] || bin=$root/ew_8.0/bin/ew_controllerQT

if [ ! -x "$bin" ]; then
    echo "FALLA no existe $bin (make -C ew_gui_tools/ew_controllerQT)"
    exit 1
fi

# Aislamiento estricto: nunca tocar CONTROL_RING ni params/ de produccion.
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/params" "$tmp/log"
cp "$params/earthworm.d.base" "$tmp/params/earthworm.d"
[ -f "$params/earthworm_global.d" ] && cp "$params/earthworm_global.d" "$tmp/params/"
grep -q 'MOD_EW_CONTROLLERQT' "$tmp/params/earthworm.d" || \
    printf ' Module   MOD_EW_CONTROLLERQT   173    # test\n' >> "$tmp/params/earthworm.d"
grep -q 'TEST_CTRL_RING' "$tmp/params/earthworm.d" || \
    printf ' Ring   TEST_CTRL_RING     1061\n' >> "$tmp/params/earthworm.d"

cat > "$tmp/params/test_layout.d" <<EOF
MyModuleId      MOD_EW_CONTROLLERQT
Ring            TEST_CTRL_RING
HeartBeatInt    30
PollInt         3600
LogFile         0
LogDir          $tmp/log
EOF

fail=0
ok()  { echo "ok   $*"; }
bad() { echo "FALLA $*"; fail=$((fail + 1)); }

metric() {  # metric <out> <nombre>
    printf '%s\n' "$1" | awk -v k="metric $2" '$1" "$2==k {print $3}'
}

for scale in 1 1.5 2; do
    out=$(cd "$tmp/params" && \
          EW_PARAMS="$tmp/params" EW_LOG="$tmp/log" \
          QT_QPA_PLATFORM=offscreen QT_SCALE_FACTOR="$scale" ECQ_MODE=--layout \
          /usr/bin/timeout 30 "$bin" test_layout.d 2>/dev/null)
    rc=$?

    if [ "$rc" -ne 0 ]; then
        bad "[scale=$scale] --layout devolvio rc=$rc"
        printf '%s\n' "$out" | tail -5
        continue
    fi

    gap=$(metric "$out" gap_details_ring)
    rings=$(metric "$out" rings_height)
    minw=$(metric "$out" window_min_width)
    minh=$(metric "$out" window_min_height)

    [ -n "$gap" ] && [ "$gap" -ge 0 ] && [ "$gap" -le 40 ] \
        && ok "[scale=$scale] gap Details->Ring = ${gap}px (<= 40)" \
        || bad "[scale=$scale] gap Details->Ring = '${gap}' (esperado 0..40)"

    [ -n "$rings" ] && [ "$rings" -ge 200 ] \
        && ok "[scale=$scale] alto del panel de anillos = ${rings}px (>= 200)" \
        || bad "[scale=$scale] alto del panel de anillos = '${rings}' (esperado >= 200)"

    [ -n "$minw" ] && [ "$minw" -le 700 ] \
        && ok "[scale=$scale] ancho minimo de la ventana = ${minw}px (<= 700)" \
        || bad "[scale=$scale] ancho minimo de la ventana = '${minw}' (esperado <= 700)"

    [ -n "$minh" ] && [ "$minh" -le 640 ] \
        && ok "[scale=$scale] alto minimo de la ventana = ${minh}px (<= 640)" \
        || bad "[scale=$scale] alto minimo de la ventana = '${minh}' (esperado <= 640)"
done

exit "$fail"
