# Auditoría y Plan de Reparación: Módulo `csnwphase` (Interfaz Fase W)

**Alcance auditado**:
- `ew_gui_tools/csnwphase/` (`csnwphase.h`, `csnwphase_cfg.c`, `csnwphase_prep.c`, `csnwphase_pz.c`, `csnwphase_sac.c`, `csnwphase_wave.c`, `csnwphase_run.c`, `csnwphase_parse.c`, `csnwphase_log.c`, `csnwphase_main.c`, `Makefile`, `test_*.c`, `tests/*.sh`, `tools/*.sh`).
- Configuración operativa: `run_working_v8/params/csnwphase.d` y `run_working_v8/params/estaciones_107.txt`.
- Frontera mínima con el llamador Qt: `ew_gui_tools/csnhypodbpQT/c/bpq_mww.c`, `ew_gui_tools/csnhypodbp/csnhypodbp_mww_over.{h,c}` y `ew_gui_tools/csnhypodbp/csnhypodbp_mwwerr.c`.

---

## Resumen Ejecutivo de Hallazgos

| ID | Severidad | Componente | Título resumido |
|---|---|---|---|
| **H-01** | **CRÍTICO** | `csnwphase_wave.c` | División entera en `MS_HPTIME2EPOCH` trunca la fracción de segundo de **cada registro miniSEED** leído del SDS (desfase/huecos de hasta ~1 s por registro). |
| **H-02** | **CRÍTICO** | `csnwphase_run.c` + `bpq_mww.c` | Reutilización sucia de `rundir`: mezcla `.SAC`/`SAC_PZs` de corridas previas y, si una re-corrida falla, muestra como exitosa la solución vieja. |
| **H-03** | **CRÍTICO** | `csnwphase_parse.c` | Prioridad invertida de logs (`wpinversion.noth.log` antes de `wpinversion.log`), mezcla cruzada CMT/log entre pasos y acumulación sucia de `n_sta`. |
| **H-04** | **CRÍTICO** | `csnwphase_run.c` + `csnwphase_pz.c` | Estaciones multi-location (`00`/`10` en `IU`/`II` dentro de `estaciones_107.txt`): colisión de nombre `.SAC` en `DATA_org/` y aplicación de `.pz` con ganancia equivocada hasta ×3.24. |
| **H-05** | **ALTO** | `csnwphase_log.c` + `bpq_mww.c` + `csnhypodbp_mwwerr.c` | Ceguera total de errores del motor en GUI: `full_output.txt` omite `run.log` (anulando el fallback de `bpq_mww.c`), `why()` tiene condición invertida (`!= 0`) y `out.err` pisa timeouts/errores reales, y `mwwerr` hace falso positivo contra el eco de `run.sh`. |
| **H-06** | **ALTO** | `csnwphase_run.c` | Tope fijo `CSNWPHASE_MAX_SAMPLES` (240 000) descarta **en silencio** todas las estaciones de 100 sps (`HH*`) al ampliar `WinPre+WinPost > 2400 s` (la GUI permite hasta 10 800 s) y usa `static float buf[]` no reentrante. |
| **H-07** | **ALTO** | `csnwphase_pz.c` | `read_pz()` rompe con archivos SAC PZ estándar que omiten ceros `(0,0)` implícitos en el origen, mezcla `fgets`/`fscanf` y acepta `.pz` sin `CONSTANT` (usando `1.0` × `1e9`). |
| **H-08** | **ALTO** | `csnwphase_parse.c` | `strtod` acepta `NaN`/`Inf` en soluciones degeneradas: marca `converged=1`/`have_mt=1`, escribe JSON inválido (`nan`/`inf`) en `wphase.json` y habilita guardado en BD / dibujo de playera con `NaN` o tensor nulo. |
| **H-09** | **ALTO** | `csnwphase_wave.c` | `sds_get()`: sobrelectura de heap si un registro miniSEED trae `sampletype == 'a'` (ASCII, 1 B/muestra leído como `int32_t` de 4 B) y escalón artificial `0 → DC` cuando los datos comienzan después de `t0` o tienen micro-cortes. |
| **H-10** | **MEDIO** | `csnwphase_prep.c` | Formato de `WP_WIN` en `csnwphase_i_master_text()` genera doble punto (`"1.5."`) o redondeo `%.1f` que dispara falso error de ABI (`"¿objetos desfasados?"`) en `csnwphase_i_master_selfcheck()`. |
| **H-11** | **MEDIO** | `csnwphase_prep.c` | `csnwphase_gfdir_guard()` puede eludirse con `rundir` relativo, symlinks, `GfdirRel = "."` (borra el propio `rundir`) o contención padre/hijo con `GfDir`. |
| **H-12** | **MEDIO** | `csnwphase_sac.c` | `I_NZMSEC` fijo en `0` desalinea hasta ~1 s `nz*` frente a `F_O`; `az`/`baz` quedan en `[-180, 180]` en vez de `[0, 360)`. |
| **H-13** | **MEDIO** | `csnwphase_run.c` | `run.sh` comparte `LOG/gs_o_wpinversion.log` entre pasada 3D y 2D, carece de guardas `[ -s ... ]` entre etapas (reporta error engañoso de `-old 13 columnas` cuando el screening deja 0 trazas), no valida `npz == 0`, y `csnwphase_run()` no decodifica `WEXITSTATUS` ni timeout (`124`). |
| **H-14** | **MEDIO** | `csnwphase_cfg.c` + `csnwphase_prep.c` | `.d` ignora claves desconocidas (typos silenciosos), `--print-config` omite `ResponseInNm`, faltan validaciones `Dmin < Dmax` y `WinPre >= Idec2[2]`, y `second >= 59.995` formatea `:60.00` en `CMTSOLUTION`. |
| **H-15** | **MENOR** | `csnwphase_main.c` + `tools/run_corpus.sh` + `tests/test_wave_sds.sh` + `docs/WPHASE.md` | `--run` trunca segundos fraccionarios, `--prep` deja `origin_epoch=0`, `bpq_mww_new` no invoca `csnwphase_abi_check`, `run_corpus.sh` busca `"n_used":` en vez de `"n_used_rec":` (rompe `check-corpus` al reanudar), typo en `test_wave_sds.sh` y firmas CLI desactualizadas en docs/header. |

---

## Detalle de Hallazgos y Especificación de Reparación

---

### H-01 (CRÍTICO): Truncamiento entero en `MS_HPTIME2EPOCH` corrompe ondas leídas del SDS

- **Archivo y línea**: `ew_gui_tools/csnwphase/csnwphase_wave.c:165`.
- **Código actual**:
  ```c
  while (ms_readmsr_r(&msfp, &msr, path, 0, NULL, NULL, 1, 1, 0) ==
         MS_NOERROR) {
      double rstart = MS_HPTIME2EPOCH(msr_starttime(msr));
  ```
- **Causa raíz**:
  En `ew_8.0/include/libmseed2.h:71-80`:
  ```c
  #define HPTMODULUS 1000000
  #define HPTERROR -2145916800000000LL
  #define MS_HPTIME2EPOCH(X) X / HPTMODULUS
  ```
  `msr_starttime(msr)` devuelve `hptime_t` (`int64_t`) y `HPTMODULUS` es `int` (`1000000`). La división `X / HPTMODULUS` se evalúa como **división entera** antes de convertirse a `double`, descartando los microsegundos (`0.000000` a `0.999999 s`) de **cada** registro miniSEED. Además, no se comprueba `HPTERROR`. *(Nota: este mismo defecto ya se había corregido en el lector SDS de `csnhypodbp`, según consta en `AGENTS.md`, pero quedó vivo en `csnwphase_wave.c`)*.
- **Detalle del síntoma**:
  Un archivo diario SDS contiene miles de registros miniSEED de 512 B (~2–5 s cada uno) cuyos inicios caen en fracciones arbitrarias de segundo (p. ej. `01:50:12.730`). Al truncar `rstart` a `01:50:12.000`, `off = lround((rstart - t0) * rate)` desplaza cada registro hasta **99 muestras hacia atrás** (a 100 sps):
  1. Pisa el final del registro anterior.
  2. Deja huecos de `0` (provenientes de `calloc`) de hasta casi 1 s antes del siguiente registro.
  3. Como las cuentas crudas (`int32_t`) suelen tener un nivel DC distinto de cero (decenas o cientos de miles de cuentas), cada hueco de `0` introduce un pulso rectangular de amplitud `-DC`. Al integrar y deconvolucionar la respuesta instrumental hasta 0.001 Hz (1000 s de período) en `rec_dec_filt`, esos escalones disparan derivas de baja frecuencia que distorsionan la forma de onda o hacen que el screening (`-med`, `-th`, `-nr`) descarte estaciones válidas.
- **Cómo se repara**:
  En `ew_gui_tools/csnwphase/csnwphase_wave.c` dentro de `sds_get()`:
  ```c
  hptime_t hp = msr_starttime(msr);
  double rstart;

  if (hp == HPTERROR)
      continue;
  rstart = (double)hp / (double)HPTMODULUS;
  ```

---

### H-02 (CRÍTICO): Reutilización sucia de `rundir` mezcla trazas viejas y muestra resultados obsoletos cuando falla una re-corrida

- **Archivos y líneas**:
  - `ew_gui_tools/csnwphase/csnwphase_run.c:62-68` (`csnwphase_input_prep`) y `217-225` (`csnwphase_run_script`).
  - `ew_gui_tools/csnhypodbpQT/c/bpq_mww.c:125-135` (`build_rundir`) y `565-569` (`bpq_mww_run`).
- **Causa raíz**:
  1. `bpq_mww.c:build_rundir()` construye un directorio determinista por solución (`<MwwWorkDir>/E<qid>_<version>_<YYYYMMDD>_<HHMMSS>`), sin timestamp de ejecución.
  2. Cuando el usuario edita parámetros en el formulario `Mww` sobre la misma solución (por ejemplo reduce `Dmax` de `50` a `20`, cambia `t0`, `WinPre`, `WinPost` o `ScreenTh`) y pulsa `Calculate` de nuevo, `csnwphase_input_prep()` hace `mkdir -p <rundir>/DATA_org` **sin borrar** los `*.SAC` ni `SAC_PZs_*` anteriores, y `run.sh` hace `mkdir -p DATA LOG SYNTH` **sin limpiar** `DATA/`, `LOG/`, `SYNTH/`, `gs_SYNTH/` ni las soluciones previas (`xy_WCMTSOLUTION`, `WCMTSOLUTION`, etc.).
  3.En `bpq_mww.c:567`, aunque `run_mww_script` termine con `rc != 0`, se llama igualmente a `csnwphase_parse(m->rundir, &m->res.out)`.
- **Detalle del síntoma**:
  - **Contaminación de datos**: Si la corrida 1 usó `Dmax=50` (90 estaciones) y la corrida 2 baja `Dmax=20` (25 estaciones) o cambia la ventana temporal, `DATA_org/` y `DATA/` conservan los 90 archivos SAC de la corrida 1. `for f in DATA_org/*.SAC` vuelve a diezmar los 90 archivos y los canales que en la nueva ventana no tenían datos conservan la onda vieja.
  - **Falso éxito con solución fantasma**: Si la corrida 1 convergió (dejando `xy_WCMTSOLUTION` y `LOG/gs_o_wpinversion.log`) y la corrida 2 **falla** en cualquier paso (p. ej. `ScreenTh` muy estricto deja 0 trazas), `csnwphase_parse()` lee el `xy_WCMTSOLUTION` de la corrida 1 y la GUI reporta éxito mostrando el `Mw`, tensor y playera de la corrida 1 como si correspondieran a los nuevos parámetros.
- **Cómo se repara**:
  1. **En `csnwphase_input_prep()` (`csnwphase_run.c`)**: antes de poblar `DATA_org` y escribir `i_master`/`CMTSOLUTION`, crear una función auxiliar en C puro (`clean_rundir_for_prep(const char *rundir)`) usando `<dirent.h>` + `unlink()` (sin `system("rm -rf ...")` para evitar riesgos con rutas) que elimine:
     - Todos los archivos regulares en `<rundir>/DATA_org/` (`*.SAC`, `SAC_PZs_*`), `<rundir>/DATA/`, `<rundir>/LOG/`, `<rundir>/SYNTH/`, `<rundir>/gs_SYNTH/`.
     - Los artefactos de salida previos en `<rundir>/`: `WCMTSOLUTION`, `WCMTSOLUTION.noth`, `WCMTSOLUTION.screen`, `xy_WCMTSOLUTION`, `xyz_WCMTSOLUTION`, `ts_WCMTSOLUTION`, `_tmp_CMTSOLUTION.xyz`, `o_wpinversion`, `o_wpinv`, `o_wpinv.screen`, `p_wpinversion`, `p_wpinversion.noth`, `p_wpinversion.screen`, `i_wpinversion`, `coeffs_rec_lut`, `pz_fil_list`, `scr_dat_fil_list`, `dec_bp_dat_fil_list`, `grid_search_ts_out`, `grid_search_xy_out`, `grid_search_xyz_out`, `fort.15.noth`, `fort.15.screen`, `wphase.json`, `full_output.txt`, `run.log`.
  2. **En `csnwphase_run_script()` (`csnwphase_run.c`)**: al inicio de `run.sh` (justo después de `cd "$rundir"`), añadir limpieza defensiva de salidas del motor (`rm -rf DATA LOG SYNTH gs_SYNTH` seguido de `rm -f WCMTSOLUTION* xy_WCMTSOLUTION xyz_WCMTSOLUTION ts_WCMTSOLUTION _tmp_CMTSOLUTION.xyz o_wpinv* p_wpinv* i_wpinversion coeffs_rec_lut *_fil_list grid_search_*_out fort.15*` antes de `mkdir -p DATA LOG SYNTH`), para que incluso invocando `run.sh` manualmente nunca queden residuos de una ejecución previa.

---

### H-03 (CRÍTICO): Prioridad invertida de logs (`noth.log` antes de `wpinversion.log`) y mezcla cruzada CMT/log en `csnwphase_parse()`

- **Archivo y líneas**: `ew_gui_tools/csnwphase/csnwphase_parse.c:149-227`.
- **Código actual**:
  ```c
  static const char *cmt_names[] = { "xy_WCMTSOLUTION", "WCMTSOLUTION" };
  static const char *log_names[] = { "LOG/gs_o_wpinversion.log",
                                     "LOG/wpinversion.noth.log",
                                     "LOG/wpinversion.log" };
  ```
- **Causa raíz**:
  1. **Orden invertido**: En `run.sh`, el paso 6 (`-med`, pre-screening sin filtro RMS) escribe `WCMTSOLUTION.noth` y `LOG/wpinversion.noth.log`, mientras que el paso 7 (screening final `-th` y `-nr`) escribe `WCMTSOLUTION` y `LOG/wpinversion.log` (tal como dice el propio comentario de `csnwphase_run.c:245`: *"El log final es LOG/wpinversion.log: es el que lee el parser como ultimo recurso cuando no hay grid search"*). Sin embargo, `log_names[]` pone `LOG/wpinversion.noth.log` **antes** que `LOG/wpinversion.log`.
  2. **Desacople entre CMT y LOG**: `cmt_names[]` y `log_names[]` se buscan en dos bucles independientes.
  3. **Mutación sucia en `read_log()`**: `read_log()` modifica directamente `out->n_sta++`, `out->n_used`, `out->m0`, `out->global_rms`, y si ese log no tiene `Wmag` devuelve `0`; el bucle continúa al siguiente log **sin limpiar** los campos ya mutados (acumulando `out->n_sta` de varios archivos).
- **Detalle del síntoma**:
  - Con `GridSearch 0`: el parser lee el tensor de momentos `Mrr..Mtp` y centroide de `WCMTSOLUTION` (**paso 7, con screening**), pero lee `Mw`, `M0`, planos nodales, autovalores, `n_used` y `global_rms` de `LOG/wpinversion.noth.log` (**paso 6, sin screening**). La playera dibujada con `Mrr..Mtp` no coincide con los planos nodales ni con el `Mw` mostrados al lado.
  - Con `GridSearch 1`, si el grid search falla a mitad de camino dejando un `LOG/gs_o_wpinversion.log` parcial sin `Wmag` (o dejando `xy_WCMTSOLUTION` de la pasada 3D mientras la pasada 2D falla), el parser combina el CMT de un paso con el log de otro paso y suma `n_sta` de ambos logs.
- **Cómo se repara** *(manteniendo compatibilidad con `test_parse.c:test_not_converged()`, que coloca `WCMTSOLUTION` + `LOG/gs_o_wpinversion.log` sin `Wmag` y verifica `out.ok == 1`, `out.converged == 0`, `out.n_used == 3`)*:
  1. Hacer que `read_log()` parsee sobre una estructura temporal `CsnwphaseOut tmp` (o limpie exclusivamente los campos derivados del log: `mw`, `m0`, `n_used`, `n_sta`, `eig`, `global_rms`, `strike1..rake2`, `have_planes`, `converged`) al abrir un archivo existente, distinguiendo claramente tres retornos: `-1` = archivo no existe (`fopen == NULL`), `0` = archivo leído pero sin `Wmag` (no convergió), `1` = archivo leído con `Wmag` finito (convergió).
  2. Emparejar CMT y LOG respetando la jerarquía real del pipeline:
     - Si existe `xy_WCMTSOLUTION`: su log primario es `LOG/gs_o_wpinversion.log` (y **no** debe mezclarse con `wpinversion.log` ni `wpinversion.noth.log` de epicentro fijo).
     - Si no existe `xy_WCMTSOLUTION` pero sí `xyz_WCMTSOLUTION`: usar `xyz_WCMTSOLUTION` con `LOG/gs_xyz_wpinversion.log` (ver **H-13**).
     - Si se usa `WCMTSOLUTION`: buscar primero `LOG/wpinversion.log` (**paso 7**), luego `LOG/wpinversion.noth.log` (**paso 6**), y solo si ninguno de esos dos archivos existe en disco (`rc == -1`), probar `LOG/gs_o_wpinversion.log` (preservando exactamente `test_not_converged()` en `test_parse.c`).
     - Si ningún archivo CMT existe pero hay algún log en `LOG/` (`LOG/gs_o_wpinversion.log`, `LOG/wpinversion.log`, `LOG/wpinversion.noth.log`), probar en ese orden para diagnósticos de corrida sin CMT.

---

### H-04 (CRÍTICO): Colisión de `.SAC` y ganancia instrumental errónea (hasta ×3.24) en estaciones multi-location (`00` vs `10`)

- **Archivos y líneas**:
  - `run_working_v8/params/estaciones_107.txt:113-130`.
  - `run_working_v8/params/csnwphase.d:23` (`ResponsePattern %S_%C_%N.pz`).
  - `ew_gui_tools/csnwphase/csnwphase_run.c:132-146`.
  - `ew_gui_tools/csnwphase/csnwphase_pz.c:124-140`.
- **Causa raíz**:
  En `estaciones_107.txt` las estaciones GSN (`IU` e `II`: `CASY`, `LCO`, `PAYG`, `PMSA`, `RCBR`, `SBA`, `EFI`, `NNA`) aparecen **dos veces** para el mismo canal `HHZ`, con location `00` (sensor primario) y `10` (sensor secundario), cuyas ganancias (`sens`, 8.ª columna) difieren drásticamente:
  - `LCO IU HHZ 00`: `5.457690e+09` vs `10`: `1.983070e+09` (factor **2.75×**).
  - `PAYG IU HHZ 00`: `1.984740e+09` vs `10`: `6.119480e+08` (factor **3.24×**).
  - `PMSA IU HHZ 00`: `4.167500e+09` vs `10`: `2.447800e+09` (factor **1.70×**).
  - `NNA II HHZ 00`: `3.247780e+09` vs `10`: `2.492940e+09` (factor **1.30×**).

  Ocurren dos errores encadenados:
  1. **Colisión de archivo `.SAC`**: `csnwphase_run.c:132` nombra la traza `%s/%s.%s.%s.SAC` (`NET.STA.CHAN.SAC`, **sin `loc`**). La iteración de `10` **sobrescribe** el archivo `.SAC` recién escrito por `00` (dejando `KHOLE="10"` y las cuentas de ganancia `10`, además de inflar `ntrace++` contando dos trazas cuando en disco queda una).
  2. **Respuesta `.pz` sin location**: `ResponsePattern` es `%S_%C_%N.pz` (sin `%L`). `csnwphase_pz_write()` lee el mismo archivo `LCO_HHZ_IU.pz` (generado para `00`, ganancia `5.46e9`) y lo emite como `SAC_PZs_IU_LCO_HHZ_10_2000.001_2100.001` para la traza `10` (ganancia real `1.98e9`).
- **Detalle del síntoma**:
  En todas las estaciones `IU`/`II` con `00` y `10` en el SDS, la traza que queda en `DATA_org/` es la de `10`, pero `rec_dec_filt` la deconvoluciona con los polos/ceros y `CONSTANT` de `00`, **subestimando o sobrestimando la amplitud de desplazamiento hasta en un factor 3.24×** (sesgo directo en $M_0$ y $M_{ww}$, o rechazo sistemático de las estaciones telesísmicas/regionales GSN en el screening `-nr`).
- **Cómo se repara**:
  1. **Incluir `loc` en el nombre del `.SAC` en `csnwphase_run.c:132`**:
     ```c
     const char *loc_tag = (stas[i].loc[0]) ? stas[i].loc : "--";
     snprintf(path, sizeof(path), "%s/%s.%s.%s.%s.SAC",
              dir, stas[i].net, stas[i].sta, loc_tag, chans[c]);
     ```
     *(El motor lee `kstnm/knetwk/khole/kcmpnm` de la cabecera SAC vía `DATA/_sac_files_list`, igual que hacía con los nombres largos de `rdseed` que también incluían `LOC`)*.
  2. **Resolver respuestas por location cuando existan y proteger contra mezcla `00`/`10` con `.pz` único**:
     - En `csnwphase_pz_write()` (`csnwphase_pz.c`): si `cfg->resp_pattern` **no** contiene `%L` y `loc` es un location explícito distinto de vacío/`"--"` (p. ej. `"00"`, `"10"`, `"04"`), intentar **primero** abrir la variante con location antes del sufijo `.pz` (p. ej. `<STA>_<CHAN>_<NET>_<LOC>.pz`, como `LCO_HHZ_IU_10.pz` / `LCO_HHZ_IU_00.pz`) y, solo si no existe en disco, caer al `cfg->resp_pattern` (`%S_%C_%N.pz`).
     - En `csnwphase_input_prep()` (`csnwphase_run.c`): si `cfg->resp_pattern` no contiene `%L` y tampoco existe `<STA>_<CHAN>_<NET>_<LOC>.pz` específico para esa location, cuando `StaFile` trae múltiples filas para el mismo `(net, sta, chan)` (p. ej. `00` seguido de `10`), **no** reutilizar el `.pz` genérico en la segunda location si la primera location ya produjo traza+respuesta válida (o si `stas[i].sens` difiere en > 5 % respecto de la primera fila de ese `(net, sta, chan)`), emitiendo un aviso claro en `stderr`. Así `00` usa su `.pz` real y `10` nunca se contamina con la constante de `00` ni la pisa.

---

### H-05 (ALTO): Los errores reales del motor quedan ocultos en la GUI (`full_output.txt` sin `run.log` + `why()` invertido + falso positivo en `mwwerr`)

- **Archivos y líneas**:
  - `ew_gui_tools/csnwphase/csnwphase_log.c:44-87`.
  - `ew_gui_tools/csnhypodbpQT/c/bpq_mww.c:253-265`, `326-343`, `563-577`.
  - `ew_gui_tools/csnhypodbp/csnhypodbp_mwwerr.c:12-108`.
- **Causa raíz** (tres fallos combinados):
  1. **`full_output.txt` no incluye `run.log` y anula el fallback de `bpq_mww.c`**:
     - `csnwphase_log.c:74` escribe `# (los comandos exactos los agrega csnwphase_run)`, pero `files[]` **no incluye `"run.log"`** y `csnwphase_run` nunca toca `full_output.txt`.
     - En `bpq_mww.c:331-342`, el código intenta caer a `run.log` solo si `csnwphase_log_write()` devuelve `<= 0`. Pero `csnwphase_input_prep()` **siempre** escribió antes `i_master` (~240 B) y `CMTSOLUTION` (~415 B), ambos incluidos en `files[]`. Por tanto, `csnwphase_log_write()` devuelve `~655` (`> 0`) **incluso cuando el motor falla en el paso 1**, la rama `else` que lee `run.log` es **código muerto**, y el visor `Salida del motor` solo muestra `i_master`, `CMTSOLUTION` y doce carteles `(ausente)`, ocultando por completo `run.log`.
  2. **Prioridad errónea y condición booleana invertida en `bpq_mww.c:why()` (`253-265`)**:
     ```c
     if (m->res.out.err[0])
         copy_str(out, n, m->res.out.err);
     else if (m->runerr[0])
         copy_str(out, n, m->runerr);
     else if (csnhypodbp_mww_first_error(m->rundir, out, n) != 0)
         return;                              /* ya dejo el texto */
     else
         snprintf(out, n, "sin resultado (run dir %s)", m->rundir);
     ```
     - Cuando el script falla o vence por timeout (`-3`), `bpq_mww_run` guarda el motivo en `m->runerr` (`"timeout tras 1800 s..."` o `"run.sh termino con rc=..."`) pero acto seguido llama a `csnwphase_parse()`, que llena `m->res.out.err` con `"sin xy_WCMTSOLUTION/WCMTSOLUTION ni LOG/*.log en ..."`. Como `why()` evalúa primero `m->res.out.err[0]`, **pisa siempre el timeout y el error del motor** con el mensaje genérico de archivos ausentes.
     - Además, `csnhypodbp_mww_first_error()` devuelve **`0` cuando encuentra un error** y **`-1` cuando NO encuentra nada** (`csnhypodbp_mwwerr.c:107`). La condición `!= 0` está **invertida**: si no halla error devuelve `""` vacío; si sí halla el error (`0`), cae al `else` y lo sobrescribe con `"sin resultado (run dir ...)"`.
  3. **Falso positivo de `csnhypodbp_mww_first_error()` sobre el eco de `run.sh`**:
     Tanto `csnwphase_run.c:342-348` como `bpq_mww.c:389-395` vuelcan el código fuente completo de `run.sh` al principio de `run.log` bajo `##### run.sh (ejecucion) #####` sin marca de fin de volcado. Al escanear `run.log` desde la línea 1, `scan_file()` en `csnhypodbp_mwwerr.c` evalúa la definición de la función shell en la línea 11 de `run.sh`:
     `run() { n=$((n+1)); echo "##### paso $n: $* #####"; set +e; "$@"; rc=$?; \`
     Esa línea contiene `"##### paso "` y `"rc="` y no `"rc=0"`, por lo que `line_is_error()` da **falso positivo inmediato** en la definición de `run()` (y si se saltara, los comentarios `# ... aborta ...` de `run.sh` también disparan el marcador `"abort"`).
- **Cómo se repara**:
  1. **En `csnwphase_log.c`**: añadir `"run.log"` a `files[]` (al final o al principio de la lista, más `"LOG/gs_xyz_wpinversion.log"` si se separa en H-13), pero hacer que `csnwphase_log_write()` siga devolviendo `> 0` cuando al menos un archivo existe. Así `full_output.txt` contiene **siempre** tanto los ficheros del motor como la traza completa de comandos y `stdout`/`stderr` de `run.log` (en CLI y en GUI, tanto en éxito como en fallo). *(Nota: `test_parse.c:203-214` solo verifica `strstr` de secciones concretas y `> 0`, por lo que sigue pasando intacto)*.
  2. **En `csnwphase_run.c` y `bpq_mww.c`**: al volcar `run.sh` en `run.log`, cerrar el bloque con una marca explícita:
     ```c
     fprintf(log, "##### fin script run.sh #####\n");
     ```
  3. **En `csnhypodbp_mwwerr.c:scan_file()`**:
     - Si ve `##### run.sh (` ignorar todas las líneas hasta pasar `##### fin script run.sh #####` (y además ignorar comentarios shell que empiecen con `#`).
  4. **En `bpq_mww.c:why()`**:
     - Priorizar errores específicos en este orden:
       1) Si hubo cancelación o timeout en `m->runerr` (o fallo en `input_prep`, donde aún no corrió `run.sh`), devolver `m->runerr`.
       2) Si `csnhypodbp_mww_first_error(m->rundir, out, n) == 0` (**`== 0`, corregido**), devolver ese primer error real del motor extraído de `run.log`.
       3) Si `m->runerr[0]` no es vacío, devolver `m->runerr`.
       4) Si `m->res.out.err[0]` no es vacío, devolver `m->res.out.err`.
       5) Fallback `"sin resultado (run dir %s)"`.

---

### H-06 (ALTO): `CSNWPHASE_MAX_SAMPLES` (240 000) descarta en silencio estaciones de 100/200 sps y usa buffer `static` no reentrante

- **Archivos y líneas**:
  - `ew_gui_tools/csnwphase/csnwphase.h:32` (`#define CSNWPHASE_MAX_SAMPLES 240000`).
  - `ew_gui_tools/csnwphase/csnwphase_run.c:97, 106-112`.
  - `ew_gui_tools/csnhypodbp/csnhypodbp_mww_over.c:114-115`.
- **Causa raíz**:
  En `csnwphase_input_prep()`:
  ```c
  static float buf[CSNWPHASE_MAX_SAMPLES];
  ...
  if (tr.n > CSNWPHASE_MAX_SAMPLES) {
      csnwphase_trace_free(&tr);
      continue;
  }
  ```
  1. La GUI (`mww_field_limits`) permite editar `WinPre` hasta `3600 s` y `WinPost` hasta `7200 s` (`10 800 s` en total). Para distancias telesísmicas (`Dmax >= 50°..90°`), la ventana W ($t_P + 15\Delta$) supera `1200 s` y el analista sube `WinPost` p. ej. a `2400 s` (`300 + 2400 = 2700 s`).
  2. A `100 sps` (`HHZ/HHN/HHE`, la inmensa mayoría de estaciones `C1`/`CX`/`TC`/`IU`/`II` en `estaciones_107.txt`), `2700 s × 100 sps = 270 000 muestras > 240 000`. Incluso con la ventana por defecto (`300 + 900 = 1200 s`), un canal de `200 sps` en `sds_get` reserva `cap = 1200 * 200 + 2 = 240 002 > 240 000`.
  3. Además, `static float buf[...]` ocupa 960 KB fijos en `.bss` y **no es thread-safe** si dos hilos llaman a `csnwphase_input_prep`.
- **Detalle del síntoma**:
  Al subir `WinPost` por encima de `2100 s` (con `WinPre=300`), `csnwphase_input_prep()` **descarta en completo silencio el 100 % de los canales `HH*` de 100 sps**, dejando solo estaciones `BH*` de 20/40 sps o abortando con `"sin ondas para el evento (0 trazas)"` pese a haber leído todas las trazas del SDS/store.
- **Cómo se repara**:
  Eliminar la dependencia del arreglo estático fijo en `csnwphase_input_prep()`:
  - Reservar un buffer dinámico reutilizable en el heap (`float *buf = NULL; long buf_cap = 0;`) que crezca con `realloc` a `tr.n` cuando `tr.n > buf_cap` (con un tope de sanidad amplio contra cabeceras corruptas, p. ej. `#define CSNWPHASE_MAX_SAMPLES_HARD 10800000L` = 3 horas a 1000 sps, emitiendo `fprintf(stderr, ...)` si una traza lo supera), y liberar `free(buf)` al salir de `csnwphase_input_prep()`.
  - Mantener `#define CSNWPHASE_MAX_SAMPLES 240000` en `csnwphase.h` solo si algún código externo lo referencia, o actualizar su comentario indicando que la conversión SAC usa memoria dinámica.

---

### H-07 (ALTO): `read_pz()` falla o altera la función de transferencia ante ceros implícitos en `(0, 0)` y `.pz` sin `CONSTANT`

- **Archivo y líneas**: `ew_gui_tools/csnwphase/csnwphase_pz.c:39-77`.
- **Código actual**:
  ```c
  while (fgets(line, sizeof(line), f)) {
      if (strncmp(line, "CONSTANT", 8) == 0) {
          sscanf(line + 8, "%lf", constant);
      } else if (strncmp(line, "ZEROS", 5) == 0) {
          if (sscanf(line + 5, "%d", &n) != 1 || n < 0 || n > CSNWPHASE_MAX_PZ)
              break;
          for (i = 0; i < n; i++) {
              if (fscanf(f, "%lf %lf", &zeros[i].re, &zeros[i].im) != 2)
                  break;
          }
          *nz = i;
      } ...
  ```
- **Causa raíz**:
  1. **Ceros implícitos en el origen**: En el estándar SAC PoleZero (`rdseed`, FDSN `sacpz`, IRIS, ObsPy), los ceros en `(0.0, 0.0)` al final del bloque `ZEROS <n>` son opcionales y suelen omitirse (p. ej. `ZEROS 3` seguido directamente de `POLES 5`, o `ZEROS 3` con solo 1 cero fuera del origen seguido de `POLES 5`). Con el código actual:
     - Si los 3 ceros están en el origen y se omiten, `fscanf` choca con `"POLES"`, sale con `i = 0`, asigna `*nz = 0` y `read_pz()` devuelve `-1` (descarta la estación).
     - **Peor aún**: si hay 1 cero fuera del origen y 2 ceros implícitos en `(0, 0)`, `i` queda en `1` y `*nz = i` **sobrescribe `n = 3` con `1`**, **eliminando los dos ceros en el origen** y cambiando la respuesta de desplazamiento a velocidad/aceleración (error de $s^2$ en frecuencia o rechazo en `make_resp_lookup_table`).
  2. **Mezcla de `fgets` y `fscanf`**: tras el último `fscanf(f, "%lf %lf", ...)`, el `\n` queda sin consumir o el cursor queda a mitad de línea.
  3. **`CONSTANT` no validado ni espacios iniciales tolerados**: `*constant` se inicializa en `1.0`; si falta la línea `CONSTANT` (o viene indentada con espacios/tabulador, o tiene valor inválido/0), `read_pz` devuelve `0` con `*constant = 1.0` (que con `ResponseInNm 1` pasa a `1e9`, desviando $M_{ww}$ en varias unidades).
- **Cómo se repara**:
  Reescribir `read_pz()` puramente línea a línea con `fgets()` (sin `fscanf`):
  - Saltar espacios/tabs iniciales en cada línea (`while (*p == ' ' || *p == '\t') p++;`) e ignorar líneas vacías o comentarios (`*` o `#`).
  - Al leer `ZEROS <n>` (`0 < n <= CSNWPHASE_MAX_PZ`): inicializar `zeros[0..n-1] = {0.0, 0.0}`, fijar `*nz = n`, `have_zeros = 1`, y entrar en estado `SECT_ZEROS` con `idx = 0`. Mientras lleguen líneas que no sean palabras clave (`ZEROS`/`POLES`/`CONSTANT`) y `sscanf(p, "%lf %lf", &re, &im) == 2` con `isfinite(re) && isfinite(im)`: si `idx < *nz`, guardar `zeros[idx++] = {re, im}` (los `n - idx` restantes ya quedan rellenos en `(0.0, 0.0)`, y `csnwphase_pz_write` los escribirá explícitamente para `make_resp_lookup_table`).
  - Hacer lo análogo para `POLES <n>` (`have_poles = 1`).
  - Para `CONSTANT <val>`: exigir `sscanf(p + 8, "%lf", constant) == 1 && isfinite(*constant) && *constant != 0.0` (`have_const = 1`).
  - Retornar `0` **solo si** `have_const && have_zeros && have_poles && *nz > 0 && *np > 0`.

---

### H-08 (ALTO): Propagación de `NaN`/`Inf` desde salidas degeneradas del motor hacia `CsnwphaseOut`, `wphase.json`, playera Cairo y PostgreSQL

- **Archivos y líneas**:
  - `ew_gui_tools/csnwphase/csnwphase_parse.c:22-38`, `58-78`, `136-142`, `229-273`.
  - `ew_gui_tools/csnhypodbpQT/c/bpq_mww.c:639-642`.
- **Causa raíz**:
  1. En C99/POSIX, `strtod("nan", &end)`, `strtod("-nan", &end)` y `strtod("inf", &end)` avanzan `end != p` y devuelven `NAN`/`INFINITY`. Tal como documenta `tests/test_engine_gs.sh:66`, con pocas trazas (1–4 trazas) el motor de fase W puede emitir `NaN` en el tensor o en `Wmag`.
  2. `grab_double()` y `grab_doubles()` no verifican `isfinite(v)`, por lo que `Wmag: -nan` marca `have_mw = 1` (`out->converged = 1`) y `Mrr: nan` marca `out->have_mt = 1`.
  3. Además, `read_cmt()` usa `strstr(line, key)` sin anclar al inicio de línea y marca `out->have_mt = 1` si **cualquiera** de las 6 componentes aparece, incluso si faltan las otras 5 o si las 6 valen `0.0` (como en el `CMTSOLUTION` semilla).
  4. `csnwphase_json_write()` imprime `%.4f` / `%.6e` sin comprobar `isfinite()`, escribiendo literales `nan` / `-nan` / `inf` que violan RFC 8259 (JSON inválido).
- **Detalle del síntoma**:
  En corridas degeneradas, `wphase.json` queda corrupto para cualquier lector JSON estándar, `bpq_mww_tensor_ready()` devuelve `1` con componentes `NaN` o todas `0.0`, el renderizador Cairo recibe un tensor degenerado y `bpq_mww_save()` permite persistir `NaN` en la base hipocentral.
- **Cómo se repara**:
  1. En `grab_double()` y `grab_doubles()` (`csnwphase_parse.c`): incluir `<math.h>` y comprobar `if (!isfinite(v)) return 0;`.
  2. En `read_cmt()` (`csnwphase_parse.c`):
     - Crear un helper `grab_cmt_field(const char *line, const char *field_colon, double *out)` que salte blancos iniciales y exija `strncmp(p, field_colon, strlen(field_colon)) == 0` (p. ej. `"time shift:"`, `"half duration:"`, `"latitude:"`, `"longitude:"`, `"depth:"`, `"Mrr:"`..`"Mtp:"`), evitando falsas coincidencias dentro de `PDE` o `event name:`.
     - Contar máscara de las 6 componentes del tensor (`mt_mask |= (1 << k)`) y fijar `out->have_mt = 1` **solo si** `mt_mask == 0x3F` (las 6 componentes leídas y finitas) **y** al menos una componente es `!= 0.0`.
  3. En `csnwphase_json_write()`: crear un pequeño helper `json_num(double v)` (o formatear `0.0` / `null` si `!isfinite(v)`) para garantizar que `wphase.json` sea **siempre** JSON válido según RFC 8259.
  4. En `bpq_mww_tensor_ready()` (`bpq_mww.c:639`): exigir además `m->res.out.converged && isfinite(m->res.out.mw)`.

---

### H-09 (ALTO): Sobrelectura de heap con `sampletype == 'a'` y escalón artificial `0 → DC` al inicio/huecos en `sds_get()`

- **Archivo y líneas**: `ew_gui_tools/csnwphase/csnwphase_wave.c:178-228`.
- **Código actual**:
  ```c
  if (msr->sampletype == 'f')
      v = (int32_t)lround((double)((float *)msr->datasamples)[i]);
  else if (msr->sampletype == 'd')
      v = (int32_t)lround(((double *)msr->datasamples)[i]);
  else
      v = ((int32_t *)msr->datasamples)[i];
  buf[k] = v;
  ```
- **Causa raíz**:
  1. **Seguridad de memoria**: En `libmseed2`, `msr->sampletype` puede ser `'i'` (int32, 4 B), `'f'` (float, 4 B), `'d'` (double, 8 B) o **`'a'` (ASCII, 1 B por muestra)**. Si un archivo SDS contiene un registro de log/ASCII con `sampletype == 'a'` (o `msr->datasamples == NULL`), la rama `else` lo indexa como `int32_t *`, leyendo **4 veces más allá del buffer asignado por `libmseed2`** (heap buffer over-read / `SIGSEGV`).
  2. **Escalón artificial al inicio y en micro-huecos**: `buf` se inicializa con `calloc` (todo `0`) para `[t0, t1]` y al final se fija `out->t0 = t0`, `out->n = filled`.
     - Si una estación empieza a tener datos en `t0 + 45 s` (`first_k > 0`), las primeras `45 * rate` muestras quedan en `0` y de golpe saltan al nivel DC real del digitalizador (p. ej. `+150 000` cuentas), sesgando la media pre-evento de `IDEC_2` (280 s) e inyectando un escalón artificial gigante en `rec_dec_filt`.
     - Si falta un paquete intermedio de pocos segundos (`seen[k] == 0` entre dos tramos con datos), esas muestras quedan en `0` en lugar de mantener continuidad con el nivel DC vecino.
- **Cómo se repara**:
  En `sds_get()` (`csnwphase_wave.c`):
  1. Validar antes del bucle de copia:
     ```c
     if (!msr->datasamples ||
         (msr->sampletype != 'i' && msr->sampletype != 'f' && msr->sampletype != 'd'))
         continue;
     ```
  2. Mantener un arreglo paralelo `uint8_t *seen = calloc((size_t)cap, 1);` (liberado antes de salir) y rastrear `long first_k = cap`:
     - Al escribir `buf[k] = v;`: marcar `seen[k] = 1;` y `if (k < first_k) first_k = k;`.
     - Al terminar de leer los días: si `filled <= 0 || first_k >= filled`, liberar y devolver `0`.
     - **Recortar ceros iniciales no escritos**: si `first_k > 0`, desplazar `memmove(buf, buf + first_k, (size_t)(filled - first_k) * sizeof(int32_t))` (y `seen`), actualizar `filled -= first_k;` y fijar el tiempo real del primer sample: `out->t0 = t0 + (double)first_k / rate;`.
     - **Interpolar linealmente huecos interiores cortos** (o todos los tramos `seen[k] == 0` entre dos muestras válidas `k_prev` y `k_next` dentro de `[0, filled)`): interpolar linealmente entre `buf[k_prev]` y `buf[k_next]` elimina por completo los pulsos rectangulares `0 → DC` ante micro-cortes de telemetría; opcionalmente, si la fracción de muestras reales (`n_seen / (double)filled`) es muy baja (p. ej. `< 0.5`), descartar el canal devolviendo `0` para no alimentar al motor trazas mayoritariamente sintéticas.

---

### H-10 (MEDIO): Formato de `WP_WIN` en `csnwphase_i_master_text()` dispara falso error de ABI rota en `csnwphase_i_master_selfcheck()`

- **Archivo y líneas**: `ew_gui_tools/csnwphase/csnwphase_prep.c:177-184`, `227-249`, `268-274`, `293-294`.
- **Código actual**:
  ```c
  snprintf(tend, sizeof(tend), "%g.", cfg->wpwin[0]);
  ...
  n += snprintf(out + n, outsz - (size_t)n, "WP_WIN:  %s %.1f %.1f\n",
                tend, cfg->wpwin[1], cfg->wpwin[2]);
  ```
- **Causa raíz**:
  1. `snprintf(tend, ..., "%g.", cfg->wpwin[0])` concatena incondicionalmente un punto `.` al final de `%g`. Para `0` produce `"0."` (igual al fixture del CSN), pero para **cualquier valor con decimales** en `csnwphase.d` (p. ej. `WpWin 0.5 15.0 12.0` o `1.5`) produce **`"0.5."` (dos puntos decimales)**.
  2. `wpwin[1]` y `wpwin[2]` se imprimen con `%.1f` (1 decimal), mientras que `csnwphase_i_master_selfcheck()` los relee y compara contra `cfg->wpwin[1..2]` con tolerancia `near_val` de **`1e-6`**. Si en `.d` se configura `WpWin 0. 15.25 12.0`, `%.1f` escribe `15.2` y `|15.2 - 15.25| = 0.05 >> 1e-6`. Lo mismo ocurre en `IDEC_2`/`IDEC_3` si un float tiene más de 6 cifras significativas (`%g` redondea a 6 cifras, en el borde exacto de `1e-6`).
- **Detalle del síntoma**:
  Cualquier ajuste decimal legítimo en `WpWin` (o >6 cifras en `Idec2`/`Idec3`) en `csnwphase.d` aborta inmediatamente la preparación con el mensaje engañoso:
  `i_master inconsistente: WP_WIN ilegible / no coincide con el .d (¿objetos desfasados? recompila el modulo con make clean && make)`.
- **Cómo se repara** *(manteniendo coincidencia byte a byte con `tests/data/i_master_illapel.txt`: `WP_WIN:  0. 15.0 12.0`)*:
  1. Para `tend` (`wpwin[0]`): añadir `.` **solo** si `%g` no emitió ya punto ni exponente:
     ```c
     snprintf(tend, sizeof(tend), "%g", cfg->wpwin[0]);
     if (!strpbrk(tend, ".eEni") && strlen(tend) + 1 < sizeof(tend))
         strcat(tend, ".");
     ```
     *(Con `0.0` sigue dando `"0."`, con `1.0` sigue dando `"1."`, y con `0.5` da `"0.5"` válido)*.
  2. Para `wpwin[1]` y `wpwin[2]`: formatear ambos con `py_num()` (ya definida en `csnwphase_prep.c:29`!). Para `15.0` y `12.0`, `py_num` produce exactamente `"15.0"` y `"12.0"` (**idéntico byte a byte al fixture `i_master_illapel.txt`**), y para `15.25` produce `"15.25"` sin pérdida de precisión.
  3. En `near_val()` (`csnwphase_prep.c:177`): relajar la tolerancia relativa de `1e-6` a `1e-5` (suficiente para absorber el redondeo a 6 cifras de `%g` en `IDEC_2`/`IDEC_3`, manteniendo detección total de corrupción de memoria ABI).

---

### H-11 (MEDIO): Huecos en `csnwphase_gfdir_guard()` (rutas relativas, symlinks, `GfdirRel = "."` y contención de directorios)

- **Archivo y líneas**: `ew_gui_tools/csnwphase/csnwphase_prep.c:347-444`.
- **Causa raíz**:
  `prep_kernels` ejecuta `crea_dir(GFDIR)` (equivalente a borrar y recrear `GFDIR`). La guarda actual tiene cuatro flancos abiertos:
  1. Si `rundir` es relativo (p. ej. invocación CLI `csnwphase csnwphase.d --run ./corrida ...`) y `GfDir` es absoluto, `path_normalize(joined)` produce una ruta relativa sin `/` inicial mientras `base` empieza con `/`, por lo que `strcmp(cand, base)` **nunca coincide** aunque apunten al mismo directorio físico.
  2. `path_normalize()` es puramente lexicográfico: no resuelve enlaces simbólicos (`realpath`).
  3. Permite `GfdirRel = "."` o `"./"` (o `sub/..`): `cand` coincide con el propio `rundir` y `prep_kernels` **borraría todo el `rundir`** (incluidos `i_master`, `CMTSOLUTION` y `DATA/`).
  4. Solo comprueba igualdad exacta `strcmp(cand, base) == 0`, no contención: si `cand` es directorio **padre** de `GfDir` (p. ej. `..`) o un **subdirectorio** dentro de `GfDir` (p. ej. `H003.5`), `crea_dir()` destruiría igualmente la base de funciones de Green (~21 GB).
- **Cómo se repara** *(conservando todos los casos de `test_cfg.c:test_gfdir_guard()`)*:
  1. Como `access(cfg->gf_dir, R_OK | X_OK) == 0` ya verificó que `GfDir` existe, resolver `GfDir` con `realpath(cfg->gf_dir, base)` (cayendo a `path_normalize` solo si `realpath` fallara).
  2. Para `rundir`: si `rundir` no empieza con `'/'`, anteponer `getcwd()` antes de normalizar; y si `rundir` ya existe en disco, resolverlo con `realpath` para obtener `norm_run`, luego unir `norm_run + "/" + cfg->gfdir_rel` y normalizar a `cand` (y si `cand` ya existe en disco, resolver también `realpath(cand, ...)`).
  3. Rechazar si:
     - `strcmp(cand, norm_run) == 0` (`GfdirRel` resuelve al propio `rundir`, p. ej. `.`), o `cand` es ancestro de `norm_run` (`GfdirRel` escapa hacia arriba con `..`: de hecho, exigir que `cand` esté estrictamente **dentro** de `norm_run/`, es decir `strncmp(cand, norm_run, strlen(norm_run)) == 0 && cand[strlen(norm_run)] == '/'`, bloquea de raíz `..`, `.` y cualquier escape fuera del `rundir`!).
     - `cand` es igual a `base`, ancestro de `base` (`strncmp(base, cand, strlen(cand)) == 0 && base[strlen(cand)] == '/'`) o descendiente de `base` (`strncmp(cand, base, strlen(base)) == 0 && cand[strlen(base)] == '/'`).
  *(Verificación contra `test_cfg.c:148-169`: `./GF` dentro de `/tmp/csnwphase_guard/run` cumple estar bajo `norm_run` y disjunto de `base` → `0`; `GF_0.1d` → rechazado por nombre → `-1`; `../base/GF_0.1d` → escapa de `norm_run` y además coincide con `base` → `-1`; ruta absoluta → `-1`; `GfDir` inexistente → `-1`. Todos los asserts de `test_cfg.c` siguen en verde)*.

---

### H-12 (MEDIO): `I_NZMSEC` fijo en `0` y acimuts negativos en `csnwphase_sac.c`

- **Archivo y líneas**: `ew_gui_tools/csnwphase/csnwphase_sac.c:146-152`, `172-206`, `236-250`.
- **Causa raíz**:
  1. `t = (time_t)s->start_epoch;` trunca el inicio de la traza al segundo entero y `put_i(h, I_NZMSEC, 0);` descarta los milisegundos, mientras `F_B = 0.0f` y `F_O = (float)(s->origin_epoch - s->start_epoch)` usa el `start_epoch` sin truncar. Como `trim_sac_files` referencia el tiempo por `nz* + b` contra el PDE de `CMTSOLUTION` y `wpinversion` usa `o`, hay una discrepancia de hasta `0.999 s` siempre que `start_epoch` tenga fracción (`wstore` siempre devuelve el timestamp exacto de muestra, y `sds_get` también cuando `origin_epoch` tiene centésimas).
  2. En `csnwphase_distaz()`, `atan2(...) * r2d` devuelve ángulos en `[-180, +180]`. El estándar SAC exige `AZ` y `BAZ` en `[0, 360)`.
  3. `csnwphase_sac_write()` hace un `malloc` + copia elemento a elemento innecesario de `s->data` antes de `fwrite`.
- **Cómo se repara**:
  1. Calcular milisegundos redondeados con acarreo limpio al segundo y residuo sub-milisegundo en `F_B` (o `F_B = 0.0f` con precisión de 1 ms en `NZMSEC`):
     ```c
     double sec_floor = floor(s->start_epoch);
     int msec = (int)lround((s->start_epoch - sec_floor) * 1000.0);
     if (msec >= 1000) {
         sec_floor += 1.0;
         msec -= 1000;
     }
     t = (time_t)sec_floor;
     gmtime_r(&t, &tm);
     ...
     put_i(h, I_NZMSEC, msec);
     ```
     *(Para `test_sac.c`, `s.start_epoch = 1442444000.0` tiene fracción `.0`, por lo que `msec = 0`, `b = 0`, `o = 60` y `tests/test_sac_engine.sh` sigue dando exactamente los mismos valores)*.
  2. En `csnwphase_distaz()`: normalizar `*az` y `*baz` al rango `[0, 360)`:
     ```c
     if (az) {
         double a = atan2(sin(dl) * cos(p2),
                          cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl)) * r2d;
         if (a < 0.0) a += 360.0;
         *az = a;
     }
     if (baz) {
         double b = atan2(sin(-dl) * cos(p1),
                          cos(p2) * sin(p1) - sin(p2) * cos(p1) * cos(-dl)) * r2d;
         if (b < 0.0) b += 360.0;
         *baz = b;
     }
     ```
  3. Escribir `fwrite(s->data, sizeof(float), (size_t)s->npts, f)` directamente sin el `malloc` intermedio.

---

### H-13 (MEDIO): Robustez de orquestación en `csnwphase_run.c` (logs compartidos 3D/2D, listas vacías sin diagnóstico, `npz == 0` y `WEXITSTATUS` / timeout)

- **Archivo y líneas**: `ew_gui_tools/csnwphase/csnwphase_run.c:134-160`, `218-305`, `357-383`.
- **Causas raíz y síntomas**:
  1. **`npz == 0` no controlado en `csnwphase_input_prep()`**: si hay ondas en store/SDS pero `ResponseDir` no es accesible (p. ej. unidad no montada o patrón erróneo), `csnwphase_sac_write` escribe los `.SAC`, `csnwphase_pz_write` falla emitiendo solo avisos a `stderr`, `ntrace > 0` da éxito, y luego `run.sh` falla de forma críptica en `ls DATA/SAC_PZs*` (`No such file or directory`). Además, una traza cuyo `.pz` no existe no debería contabilizarse como traza utilizable ni dejarse huérfana en `DATA_org/` (conviene borrar el `.SAC` con `unlink(path)` si `csnwphase_pz_write != 0`).
  2. **Diezmado mudo en paso 2 de `run.sh`**: `for f in DATA_org/*.SAC; do "$WBIN/decim_one_sac_file_to_1sps" ... || echo "aviso..."` traga todos los fallos (p. ej. binario ausente o falta `libgfortran.so`) y recién aborta en `ls DATA/*.SAC > DATA/_sac_files_list` sin marca `##### paso #####`.
  3. **Listas intermedias vacías dan errores engañosos**: si `trim_sac_files` descarta todas las trazas (p. ej. `WinPost` demasiado corto para `Dmin..Dmax`), o `rec_dec_filt` deja `dec_bp_dat_fil_list` vacío, o el screening `-th`/`-nr` del paso 7 descarta todas las trazas dejando `o_wpinversion` vacío, el script continúa y en el paso 8 imprime el mensaje equivocado:
     `##### -old exige 13 columnas en o_wpinversion (hay 0) #####` (que además `csnhypodbp_mwwerr.c` ni siquiera reconoce como línea `ERROR`).
  4. **Mismo `-log LOG/gs_o_wpinversion.log` en paso 8 (3D) y paso 9 (2D fina)**: mezcla/sobrescribe los logs de ambas pasadas.
  5. **`pclose()` crudo y `timeout` en `csnwphase_run()`**:
     - `int rc = pclose(p);` devuelve el word de `waitpid` (`256` en vez de `1`, `31744` cuando `timeout` sale con `124`), sin informar timeout explícito.
     - `/usr/bin/timeout` sin `-k 5` no envía `SIGKILL` si un binario Fortran/C ignora `SIGTERM`.
     - Si `cfg->timeout_sec <= 0`, pasar `<= 0` a `timeout` falla si es negativo (`invalid time interval`).
     - `cfg->cmtfile` se interpola sin comillas en `run.sh` (líneas 275, 295, 297).
- **Cómo se repara**:
  1. En `csnwphase_input_prep()`: si `csnwphase_pz_write(...) != 0`, hacer `unlink(path);` (no dejar `.SAC` sin respuesta) y llevar contador `npz_missing`; si al terminar `ntrace == 0` y `npz_missing > 0`, reportar explícitamente `"ondas leidas pero faltan respuestas .pz en %s (%d canales sin .pz)"`.
  2. En `csnwphase_run_script()`:
     - Verificar al inicio `[ -x "$WBIN/decim_one_sac_file_to_1sps" ] || { echo "ERROR: no existe $WBIN/decim_one_sac_file_to_1sps"; exit 127; }`.
     - Tras el bucle de diezmado, comprobar `ls DATA/*.SAC >/dev/null 2>&1 || { echo "ERROR: ninguna traza pudo diezmarse a 1 sps"; exit 1; }`.
     - Añadir guardas con prefijo `ERROR:` tras cada etapa crítica:
       - Tras `trim_sac_files`: `[ -s scr_dat_fil_list ] || { echo "ERROR: 0 trazas tras trim_sac_files (revisa WinPre/WinPost para DMIN..DMAX)"; exit 1; }`
       - Tras `rec_dec_filt`: `[ -s dec_bp_dat_fil_list ] || { echo "ERROR: 0 trazas tras deconvolucion/filtrado (rec_dec_filt)"; exit 1; }`
       - Tras `wpinversion -med` y tras `wpinversion -th -nr`: `[ -s o_wpinversion ] || { echo "ERROR: 0 trazas sobrevivieron al screening de wpinversion"; exit 1; }`
       - En la guarda de `-old`: cambiar el mensaje para que incluya `ERROR:` (`echo "ERROR: -old exige 13 columnas en o_wpinversion (hay ${ncol:-0})"`), manteniendo la subcadena **`13 columnas en o_wpinversion`** que verifica `tests/test_run_dry.sh:105`!
     - En el paso 8 (grid search 3D), usar `-log LOG/gs_xyz_wpinversion.log`, dejando `-log LOG/gs_o_wpinversion.log` exclusivamente para el paso 9 (pasada xy fina). *(Mantiene intactos `tests/test_run_dry.sh` y `tests/test_engine_gs.sh:155`, que comprueba `^Wmag:` en `LOG/gs_o_wpinversion.log`)*.
     - Entrecomillar `"%s"` alrededor de `cfg->cmtfile`? **¡ATENCIÓN CON `tests/test_run_dry.sh:66`!**:
       En `tests/test_run_dry.sh:66` hay un `grep` literal:
       `grep -q 'tail -n +8 CMTSOLUTION >> _tmp_CMTSOLUTION.xyz' "$D/run.sh"`
       **NO poner comillas alrededor de `%s` en `tail -n +8 %s >> _tmp_CMTSOLUTION.xyz`** para no romper ese `grep` literal de `test_run_dry.sh`; en su lugar, validar en `csnwphase_cfg_load()` que `cfg->cmtfile` sea un nombre de archivo simple sin espacios ni `/` (`strpbrk(cfg->cmtfile, " \t/'\"") == NULL`).
  3. En `csnwphase_run()`:
     - Si `cfg->timeout_sec > 0`, invocar `/usr/bin/timeout -k 5 %d /bin/sh ...`; si `cfg->timeout_sec <= 0`, ejecutar `/bin/sh ...` sin `timeout`.
     - Decodificar `status = pclose(p)` con `<sys/wait.h>`:
       ```c
       int exit_rc = -1;
       if (WIFEXITED(status)) exit_rc = WEXITSTATUS(status);
       else if (WIFSIGNALED(status)) exit_rc = 128 + WTERMSIG(status);
       ```
       Si `cfg->timeout_sec > 0 && (exit_rc == 124 || exit_rc == 137)`, escribir en `err`: `"timeout tras %d s (ver %s/run.log)"`.

---

### H-14 (MEDIO): Validación de configuración `.d`, `ResponseInNm` en `--print-config`, validaciones cruzadas `Dmin/Dmax`/`WinPre` y redondeo `:60.00`

- **Archivos y líneas**:
  - `ew_gui_tools/csnwphase/csnwphase_cfg.c:167-297`.
  - `ew_gui_tools/csnwphase/csnwphase_main.c:31-82`.
  - `ew_gui_tools/csnwphase/csnwphase_prep.c:302-340`, `493-543`.
  - `ew_gui_tools/csnhypodbpQT/c/bpq_mww.c:162-180`.
- **Causas raíz y síntomas**:
  1. **Claves desconocidas ignoradas en `.d`**: `csnwphase_cfg_load()` no tiene rama `else` al final de la cadena `if (k_its(...))`. Un error de tipeo en `csnwphase.d` (`GsTSAuto 0`, `ScreenTH 1.5`) se ignora sin aviso. Además `k_err()` solo se consulta al salir del bucle `while (k_rd())`, sin indicar en qué línea ocurrió el fallo, y `k_str()` sin argumento devuelve `NULL` sin marcar `k_err()`.
  2. **`--print-config` omite `ResponseInNm`**: `print_config()` en `csnwphase_main.c:41` imprime `ResponsePattern` y salta directo a `Dmin`, omitiendo `ResponseInNm`.
  3. **Falta validar `Dmin < Dmax` y `WinPre` vs `Idec2[2]`**: en la GUI `DMIN` y `DMAX` se editan en cajas separadas (`[0, 180]`); si `DMIN >= DMAX`, la corrida busca 0 estaciones con mensaje confuso. Igualmente, si el usuario baja `WinPre` por debajo de `idec2_preevent` (default `280 s`), `rec_dec_filt` calcula la línea base pre-evento pisando la señal del sismo.
  4. **Redondeo `second >= 59.995` produce `60.00` en `CMTSOLUTION` y en la tabla**: en `bpq_mww.c:162-174`, `t = (time_t)sol->otime` trunca al segundo mientras `in.second = fmod(sol->otime, 60.0)`. Si `otime` termina en `.996` del segundo `59` (p. ej. `01:50:59.996`), `%5.2f` / `%05.2f` imprime `01 50 60.00` en vez de `01 51 00.00`.
- **Cómo se repara**:
  1. En `csnwphase_cfg_load()`:
     - Añadir rama `else` que imprima `fprintf(stderr, "csnwphase: clave desconocida '%s' en %s\n", com, path); rc = -1;`.
     - Comprobar `if (k_err())` al final de **cada** iteración del `while (k_rd())`, reportando la línea `k_com()`.
     - Validar invariantes básicos al cerrar el archivo: `dmin_deg >= 0.0 && dmax_deg > dmin_deg`, `win_pre_sec >= 0 && win_post_sec > 0`, `cmtfile[0] != '\0' && !strpbrk(cmtfile, " \t/'\"")`.
  2. En `csnwphase_main.c:print_config()`: añadir `printf("ResponseInNm %d\n", c->resp_in_nm);` justo después de `ResponsePattern`. *(Verificado en `tests/test_engine_gs.sh` y `tools/*.sh`: solo extraen claves con `awk '/^Clave/{print $2}'`, por lo que añadir `ResponseInNm` es 100 % compatible)*.
  3. En `csnwphase_prep_write()` / `csnwphase_input_prep()`:
     - Si `cfg->dmin_deg >= cfg->dmax_deg`, fallar de inmediato con `snprintf(err, errlen, "DMIN (%g) debe ser menor que DMAX (%g)", cfg->dmin_deg, cfg->dmax_deg); return -1;`.
     - Si `(double)cfg->win_pre_sec < cfg->idec2_preevent`, ajustar en una copia local de `cfg` al generar `i_master` (o advertir/validar): si `win_pre_sec < idec2_preevent`, o bien rechazar con error claro `"ventana pre (%d s) menor que IDEC_2 preevent (%g s)"` para que el operador suba `WinPre`.
  4. Para evitar `:60.00` al descomponer `origin_epoch` (tanto en `bpq_mww.c:bpq_mww_seed()` como en `csnwphase_main.c`): redondear primero `double ot_cs = floor(otime * 100.0 + 0.5) / 100.0;`, usar `time_t t = (time_t)floor(ot_cs); gmtime_r(&t, &tm);` y `in.second = (double)tm.tm_sec + (ot_cs - floor(ot_cs));`. Así `59.996` acarrea limpiamente a `minute + 1` y `second = 0.00`.

---

### H-15 (MENOR): Bugs en CLI `csnwphase_main.c`, `bpq_mww_new` (`abi_check`), `tools/run_corpus.sh`, `tests/test_wave_sds.sh` y documentación

- **Archivos y líneas**:
  - `ew_gui_tools/csnwphase/csnwphase_main.c:84-109`, `223-240`, `315-320`.
  - `ew_gui_tools/csnhypodbpQT/c/bpq_mww.c:64-91`.
  - `ew_gui_tools/csnwphase/tools/run_corpus.sh:92-98`.
  - `ew_gui_tools/csnwphase/tests/test_wave_sds.sh:28-45`.
  - `ew_gui_tools/csnwphase/csnwphase.h:14-15` y `docs/WPHASE.md:58-61`.
- **Causas raíz, síntomas y reparaciones**:
  1. **`tools/run_corpus.sh:95` rompe `make check-corpus` al reanudar corridas**:
     - Código actual: `nu=$(sed -n 's/.*"n_used": *\([0-9]*\).*/\1/p' "$json" | head -1)` y en la línea 97 pasa `${cv:-}` tanto para `ok` como para `converged`.
     - Pero `csnwphase_json_write()` (`csnwphase_parse.c:249`) escribe la clave **`"n_used_rec":`**, NO `"n_used":`. Al reanudar un corpus con `wphase.json` ya generados, `nu` queda vacío (`0`) para todos los eventos y `corpus_report.sh` falla con `FALLO: ninguna corrida alcanzo 7 trazas`.
     - **Reparación**: cambiar `"n_used":` por `"n_used_rec":` en `tools/run_corpus.sh:95` y extraer también `ok=$(sed -n 's/.*"ok": *\([0-9]*\).*/\1/p' "$json" | head -1)` para la columna `ok`.
  2. **`csnwphase_main.c` pierde fracción de segundo en `--run` y deja `origin_epoch = 0` en `--prep`**:
     - En `--run` (`líneas 223-239`), `epoch_of()` lee los decimales de segundo pero luego `in.second = tm.tm_sec;` los trunca a entero en `CMTSOLUTION`.
     - En `--prep` (`línea 315`), `parse_time()` llena `year..second` pero deja `in.origin_epoch = 0.0`, y no valida rangos de fecha.
     - **Reparación**: eliminar `parse_time()` y `epoch_of()` (salvo para `--fetch t0 t1`, donde también puede reutilizarse `csnwphase_time_parse` sobre un `CsnwphaseInput tmp` tomando `tmp.origin_epoch`) y usar `csnwphase_time_parse(argv[4], &in)` tanto en `--run` como en `--prep`.
  3. **`bpq_mww_new()` no llama a `csnwphase_abi_check()`**:
     - `csnwphase.h:189` exporta `csnwphase_abi_check(sizeof(CsnwphaseCfg), sizeof(CsnwphaseInput))` expresamente para detectar objetos compilados con un `csnwphase.h` viejo, pero `bpq_mww.c` nunca la invoca.
     - **Reparación**: al inicio de `bpq_mww_new()` (`bpq_mww.c:70`), comprobar:
       ```c
       if (csnwphase_abi_check(sizeof(CsnwphaseCfg), sizeof(CsnwphaseInput)) != 0) {
           if (err && errn)
               snprintf(err, errn, "Mww: ABI desfasada con libcsnwphase (make clean && make)");
           return NULL;
       }
       ```
  4. **`tests/test_wave_sds.sh:30` y `41`**:
     - Línea 30: `C AI FAR1 HHZ` tiene 4 campos para `while read -r net sta chan` (la estación en `estaciones_107.txt:1` es `C FAR1 HHZ`). Corregir a `C FAR1 HHZ`.
     - Línea 41: `grep -qE 'max=[1-9]'` falla si un canal válido tiene offset DC negativo (p. ej. `min=-65000 max=-35000`). Cambiar la comprobación de amplitud no nula a `! echo "$OUT" | grep -q 'min=0 max=0'` (o verificar en `--fetch` que `mx > mn`).
  5. **`csnwphase_sta_select()` (`csnwphase_wave.c:325-336`)**:
     - Ignorar también `\r` (`line[0] == '\r'`) por si `StaFile` tiene saltos CRLF.
     - Si un `StaFile` futuro supera `max` (512) estaciones dentro de `[Dmin, Dmax]`, `if (n >= max) break;` corta en orden de archivo **antes** de ordenar por distancia. Si `n == max`, reemplazar la estación más lejana actual en `out[0..max-1]` cuando la nueva tenga menor `dist_km`, garantizando que siempre queden las `max` estaciones **más cercanas**.
  6. **Claves muertas en config (`KeepTmp`, `MaxConcurrent`, `Debug`) y firmas CLI en `csnwphase.h` / `docs/WPHASE.md`**:
     - Actualizar el comentario de `csnwphase.h:14-15` y `docs/WPHASE.md:58-61` con la sintaxis real de `--prep`, `--fetch`, `--run` y `--parse`.
     - Para `Debug`: si `cfg->debug`, activar `set -x` en `run.sh` e imprimir trazas de selección/fetch en `csnwphase_input_prep`. (Para `KeepTmp`, documentar explícitamente en `csnwphase.d` y `docs/WPHASE.md` que el directorio bajo `MwwWorkDir` conserva las salidas livianas de auditoría, o si `KeepTmp == 0` borrar únicamente los directorios pesados intermedios `GF/`, `DATA_org/`, `DATA/`, `SYNTH/`, `gs_SYNTH/`, `fort.15*` tras terminar `csnwphase_run` + `parse` + `log_write`, teniendo cuidado de no romper `test_engine_gs.sh` cuando busca run dirs con `DATA/*.SAC` bajo `MwwWorkDir` — si `test_engine_gs.sh` depende de `DATA/` y `GF/` en corridas previas, es preferible **no** borrar `DATA/`/`GF/` con `KeepTmp 0` por defecto o dejar `KeepTmp 1` en `csnwphase.d`).

---

## Plan de Implementación Paso a Paso (Orden Recomendado para el Agente Ejecutor)

> **Regla de oro antes de empezar**: No tocar nada dentro de `ew_8.0/` ni fuera de `ew_gui_tools/csnwphase`, `ew_gui_tools/csnhypodbp/csnhypodbp_mwwerr.c`, `ew_gui_tools/csnhypodbpQT/c/bpq_mww.c` y `docs/WPHASE.md`. Mantener intactos los fixtures de `ew_gui_tools/csnwphase/tests/data/`.

### Fase 1: Capa de ondas, respuestas `.pz` y escritura SAC (`H-01`, `H-07`, `H-09`, `H-12`, parte de `H-15`)
1. **`ew_gui_tools/csnwphase/csnwphase_wave.c`**:
   - En `sds_get()`: reemplazar `MS_HPTIME2EPOCH(msr_starttime(msr))` por chequeo de `HPTERROR` + `(double)hp / (double)HPTMODULUS` (**H-01**).
   - En `sds_get()`: validar `msr->datasamples != NULL` y `sampletype` en `{'i','f','d'}`; agregar máscara `seen` para recortar ceros iniciales no escritos (ajustando `out->t0 = t0 + first_k / rate`) e interpolar linealmente huecos interiores cortos entre muestras válidas (**H-09**).
   - En `csnwphase_sta_select()`: ignorar líneas con `\r` y, si `n == max`, sustituir la estación más lejana en vez de hacer `break` antes de ordenar (**H-15.5**).
2. **`ew_gui_tools/csnwphase/csnwphase_pz.c`**:
   - Reescribir `read_pz()` con `fgets` puro, tolerando blancos iniciales, rellenando con `(0.0, 0.0)` los ceros/polos implícitos omitidos hasta completar `n`, y exigiendo `CONSTANT` presente, finito y `!= 0.0` (**H-07**).
   - En `csnwphase_pz_write()`: si `cfg->resp_pattern` no contiene `%L` y `loc` no es vacío ni `"--"`, buscar primero la variante con `_%L` antes de `.pz` (p. ej. `<STA>_<CHAN>_<NET>_<LOC>.pz`) y caer luego a `cfg->resp_pattern` (**H-04**).
3. **`ew_gui_tools/csnwphase/csnwphase_sac.c`**:
   - Poblar `I_NZMSEC` con los milisegundos redondeados de `s->start_epoch` (con acarreo a `time_t` cuando `msec == 1000`), normalizar `az` y `baz` a `[0, 360)` en `csnwphase_distaz()`, y escribir `s->data` directo en `fwrite` (**H-12**).

### Fase 2: Configuración y preparación de `i_master` / `CMTSOLUTION` / guarda de `GfDir` (`H-10`, `H-11`, `H-14`)
1. **`ew_gui_tools/csnwphase/csnwphase_cfg.c`**:
   - Añadir rechazo de claves desconocidas, chequeo de `k_err()` línea por línea con impresión de `k_com()`, y validaciones `dmin_deg < dmax_deg` y `cmtfile` seguro (**H-14**).
2. **`ew_gui_tools/csnwphase/csnwphase_prep.c`**:
   - En `csnwphase_i_master_text()`: corregir `tend` para no duplicar `.` cuando `wpwin[0]` no es entero, usar `py_num()` para `wpwin[1]` y `wpwin[2]`, y ajustar `near_val()` a `1e-5` (**H-10**).
   - En `csnwphase_gfdir_guard()`: resolver rutas reales/relativas (`realpath` + `getcwd`), exigir que `cand` quede estrictamente bajo `rundir/` (bloqueando `.` y `..`) y verificar ausencia de contención en ambos sentidos con `GfDir` (**H-11**).
   - En `csnwphase_prep_write()`: validar `cfg->dmin_deg < cfg->dmax_deg` y `(double)cfg->win_pre_sec >= cfg->idec2_preevent` con mensajes claros en `err` (**H-14**).

### Fase 3: Orquestación `csnwphase_run.c`, parser `csnwphase_parse.c` y log `csnwphase_log.c` (`H-02`, `H-03`, `H-04`, `H-06`, `H-08`, `H-13`)
1. **`ew_gui_tools/csnwphase/csnwphase_run.c`**:
   - Añadir limpieza previa en C de `DATA_org/`, `DATA/`, `LOG/`, `SYNTH/`, `gs_SYNTH/` y artefactos de salida en `csnwphase_input_prep()`, más limpieza equivalente al arranque de `run.sh` (**H-02**).
   - Reemplazar `static float buf[CSNWPHASE_MAX_SAMPLES]` por buffer dinámico en heap ajustado a `tr.n` (**H-06**).
   - Nombrar los SAC en `DATA_org/` como `<NET>.<STA>.<LOC>.<CHAN>.SAC`; evitar aplicar un `.pz` sin `%L` a una segunda location de la misma `(net, sta, chan)` con distinta sensibilidad; borrar `.SAC` huérfano si falla `csnwphase_pz_write` y fallar con diagnóstico explícito si 0 canales obtuvieron `.pz` (**H-04**, **H-13**).
   - En `csnwphase_run_script()`: añadir chequeo de binario `decim_one_sac_file_to_1sps`, guardas `[ -s ... ]` con prefijo `ERROR:` tras cada paso, y log separado `-log LOG/gs_xyz_wpinversion.log` en el paso 8 manteniendo `-log LOG/gs_o_wpinversion.log` en el paso 9 (**H-13**). *(Cuidado: conservar intactas las cadenas verificadas por `tests/test_run_dry.sh`, especialmente `tail -n +8 CMTSOLUTION >> _tmp_CMTSOLUTION.xyz` y `13 columnas en o_wpinversion`)*.
   - En `csnwphase_run()`: escribir marca `##### fin script run.sh #####` tras volcar `run.sh` en `run.log`, usar `/usr/bin/timeout -k 5` solo cuando `timeout_sec > 0`, y decodificar `WEXITSTATUS`/`WTERMSIG` reportando timeout explícito cuando `exit_rc == 124` (**H-05**, **H-13**).
2. **`ew_gui_tools/csnwphase/csnwphase_parse.c`**:
   - Filtrar `!isfinite(v)` en `grab_double()` y `grab_doubles()`; anclar claves al inicio de línea en `read_cmt()`; exigir las 6 componentes finitas y no todas cero para `have_mt = 1`; blindar `csnwphase_json_write()` contra no-finitos (**H-08**).
   - Corregir `csnwphase_parse()` para limpiar campos de log en cada intento de `read_log()`, poner `LOG/wpinversion.log` **antes** que `LOG/wpinversion.noth.log`, y asociar `xy_WCMTSOLUTION` únicamente con `LOG/gs_o_wpinversion.log` (manteniendo compatibilidad con `test_parse.c:test_not_converged`) (**H-03**).
3. **`ew_gui_tools/csnwphase/csnwphase_log.c`**:
   - Añadir `"LOG/gs_xyz_wpinversion.log"` y `"run.log"` a `files[]` para que `full_output.txt` contenga siempre la ejecución completa (**H-05**).

### Fase 4: CLI, Scripts y Frontera con `csnhypodbpQT` (`H-05`, `H-14`, `H-15`)
1. **`ew_gui_tools/csnwphase/csnwphase_main.c`**:
   - Imprimir `ResponseInNm` en `print_config()` (**H-14**).
   - Usar `csnwphase_time_parse()` en `--run` y `--prep` para conservar segundos fraccionarios y fijar `in.origin_epoch` con validación de rango (**H-15**).
2. **`ew_gui_tools/csnhypodbp/csnhypodbp_mwwerr.c`**:
   - Saltar el bloque de eco del script hasta `##### fin script run.sh #####` e ignorar líneas de comentario `#` (**H-05**).
3. **`ew_gui_tools/csnhypodbpQT/c/bpq_mww.c`**:
   - Llamar a `csnwphase_abi_check(sizeof(CsnwphaseCfg), sizeof(CsnwphaseInput))` en `bpq_mww_new()` (**H-15**).
   - Redondear `sol->otime` a centésimas antes de `gmtime_r` en `bpq_mww_seed()` para evitar `second = 60.00` (**H-14**).
   - Escribir `##### fin script run.sh #####` tras volcar `run.sh` en `run_mww_script()` (**H-05**).
   - Corregir `why()` (`== 0` en `csnhypodbp_mww_first_error` y orden de prioridad: cancel/timeout/`input_prep` → primer error real del log → `runerr` → `out.err`) (**H-05**).
   - Exigir `converged && isfinite(mw)` en `bpq_mww_tensor_ready()` (**H-08**).
4. **`ew_gui_tools/csnwphase/tools/run_corpus.sh`**, **`tests/test_wave_sds.sh`** y **`docs/WPHASE.md`**:
   - Corregir `"n_used_rec":` y `"ok":` en `tools/run_corpus.sh` (**H-15.1**).
   - Corregir `C FAR1 HHZ` y chequeo de amplitud en `tests/test_wave_sds.sh` (**H-15.4**).
   - Actualizar firmas CLI en `csnwphase.h` y `docs/WPHASE.md` §3 (**H-15.6**).

### Fase 5: Nuevos Tests Unitarios y Verificación Completa
Ampliar los tests existentes en `ew_gui_tools/csnwphase/` para dejar fijados todos los bugs:
1. **`test_cfg.c`**:
   - Clave desconocida en `.d` devuelve `-1`.
   - `Dmin >= Dmax` devuelve `-1`.
   - `csnwphase_gfdir_guard()` rechaza `GfdirRel = "."`, subdirectorios de `GfDir`, padres de `GfDir` y `rundir` relativo que apunte a `GfDir`.
2. **`test_prep.c`**:
   - `WpWin 0.5 15.25 12.75` pasa `csnwphase_i_master_text()` + `csnwphase_i_master_selfcheck()` sin falso error de ABI, mientras los defaults siguen coincidiendo **byte a byte** con `tests/data/i_master_illapel.txt` y `cmt_illapel.txt`.
3. **`test_pz.c` (o bloque unitario dedicado)**:
   - Archivo `.pz` con `ZEROS 3` sin filas `0.0 0.0` (ceros implícitos en el origen) genera `SAC_PZs_*` con `ZEROS 3` y las tres líneas `0.000000e+00 0.000000e+00` explícitas.
   - Archivo `.pz` sin línea `CONSTANT` devuelve `-1`.
4. **`test_parse.c`**:
   - Con `WCMTSOLUTION` + `LOG/wpinversion.noth.log` (`Wmag: 7.10`) + `LOG/wpinversion.log` (`Wmag: 7.48`) en el mismo `rundir`, `csnwphase_parse()` elige `LOG/wpinversion.log` (`mw == 7.48`) y no `noth.log`, y `n_sta` no suma ambos archivos.
   - Un log o CMT con `-nan` / `inf` o tensor todo `0.0` deja `converged == 0` / `have_mt == 0` y `csnwphase_json_write()` produce JSON válido sin literales `nan`/`inf`.
   - `csnwphase_log_write()` incluye `===== run.log =====`.
5. **Comandos de validación a ejecutar en entorno Linux/WSL**:
   ```bash
   source ./ew8_unix.sh
   make -C ew_gui_tools/csnwphase clean && make -C ew_gui_tools/csnwphase check
   make -C ew_gui_tools/csnhypodbpQT clean && make -C ew_gui_tools/csnhypodbpQT test
   ```
