# offline_pipeline — Procesamiento sismológico offline (SDS / wavestore)

Pipeline completo en modo offline sin tocar los anillos en vivo:

```text
SDS (/mnt/sds/archive) o wavestore (run_working_v8/wstore)
   ├──► wave2traces + pick_FP (P) ──┐
   └──► pickml (iquique/eqt/phasenet)┼─► merge/dedup ─► csnloc ─► hyp2000_ring / nlloc_ring ─► wave2traces (3C) + csnmags
```

## Compilación de `wave2traces`

```bash
source ./ew8_unix.sh
make -C offline_pipeline
```

`wave2traces` enlaza con `libmseed2.a`, `libwavestore.a` y `ewgui_sds.c` para leer ventanas desde SDS o `wavestore` y escribir paquetes `TRACEBUF2` troceados a `<= 500` muestras (requisito de `WaveMsg2MakeLocal` en `pick_FP`).

## Uso

```bash
source ./ew8_unix.sh

python3 offline_pipeline/offline_pipeline.py \
  --t0 2026-11-30T15:45:00 \
  --t1 2026-11-30T16:00:00 \
  --source sds \
  --root /mnt/sds/archive \
  --lat-min -35 --lat-max -31 \
  --pickers pick_fp,iquique \
  --locator hyp2000
```

También incluye un script de ejemplo listo para ejecutar:

```bash
bash offline_pipeline/run_example.sh
```

## Opciones principales

| Opción | Default | Descripción |
|---|---|---|
| `--t0`, `--t1` | — (obligatorias) | Inicio y fin UTC (`YYYY-MM-DDTHH:MM:SS` o epoch) |
| `--source` | `sds` | Fuente de ondas: `sds` o `store` (`wavestore`) |
| `--root` | `/mnt/sds/archive` o `run_working_v8/wstore` | Directorio raíz de la fuente |
| `--pickers` | `pick_fp,iquique` | Pickers separados por coma: `pick_fp`, `iquique`, `eqt`, `phasenet` |
| `--iquique-phases` | `S` | Fases de `pickml` al combinar con `pick_fp` (`S` o `PS`) |
| `--locator` | `hyp2000` | Refinador: `hyp2000`, `nlloc` o `none` |
| `--stations` | — | Lista de estaciones separadas por coma (ej. `FAR1,LMEL`) |
| `--stations-file` | — | Archivo con nombres de estación (uno por línea) |
| `--lat-min` / `--lat-max` | — | Filtro geográfico por latitud (desde `estaciones_107.txt`) |
| `--lon-min` / `--lon-max` | — | Filtro geográfico por longitud |
| `--out-dir` | `offline_pipeline/run_<timestamp>` | Carpeta de salida (`catalog.csv`, `catalog.jsonl`, `arcs/`, `log/`) |
| `--keep-traces` | `false` | Conservar los `.traces` intermedios tras la corrida |
