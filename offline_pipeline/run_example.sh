#!/usr/bin/env bash
# Ejemplo de corrida offline sobre 15 minutos del archivo SDS (zona centro, -35 a -31).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT_DIR"

# Cargar entorno EarthWorm (EW_HOME, EW_VERSION, EW_PARAMS, PATH)
source ./ew8_unix.sh >/dev/null

# Compilar wave2traces si aun no existe
if [ ! -x offline_pipeline/wave2traces ]; then
    make -C offline_pipeline
fi

python3 offline_pipeline/offline_pipeline.py \
    --t0 2026-11-30T15:45:00 \
    --t1 2026-11-30T16:00:00 \
    --source sds \
    --root /mnt/sds/archive \
    --lat-min -35 \
    --lat-max -31 \
    --pickers pick_fp,iquique \
    --locator hyp2000 \
    --out-dir offline_pipeline/run_example
