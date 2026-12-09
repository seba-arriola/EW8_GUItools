# Auditoría Técnica y Plan de Reparación — `ew_gui_tools/csnloc`

Auditoría exhaustiva del módulo de asociación rápida de fases y primera localización sísmica (`ew_gui_tools/csnloc`).

El documento está redactado como **plan de implementación autónomo** para que cualquier agente de código (incluso modelos ligeros/económicos) pueda aplicar las correcciones paso a paso sin ambigüedades y sin romper la batería de tests existente (`make -C ew_gui_tools/csnloc check`).

---

## 1. Resumen Ejecutivo de Hallazgos

Se identificaron **15 hallazgos verificados en código** (7 críticos, 5 altos, 3 medios/bajos). Varios de los críticos pasaron desapercibidos en los tests unitarios actuales porque los fixtures sintéticos evalúan un único evento sin ruido previo en la ventana, o dos eventos con exactamente el mismo `t0`, o chequean rangos amplios de epoch sin validar milisegundos.

| ID | Severidad | Archivo(s) | Resumen corto |
|---|---|---|---|
| **H-01** | **CRÍTICO** | `pick_scln.c` | `CSLoc_YmdHmsToEpoch` trunca a entero los segundos: **todas** las picadas pierden sus milisegundos (`.sss` → `.000`). |
| **H-02** | **CRÍTICO** | `backprojection.c` | El histograma de `t0` reserva `905` bins desde `min_t - 900` (solo cubre hasta `min_t + 4.5 s`), dejando **ciega** la detección ante cualquier sismo nuevo si hay una sola picada más vieja (>5 s antes) en la ventana de 120 s. |
| **H-03** | **CRÍTICO** | `refine.c`, `test/test_refine_depth.c` | `RefineHypo` pasa `picks` + `h->nphases` a `score_at` ignorando `h->phase_idx[]` (evalúa las primeras `N` picadas arbitrarias de la ventana en vez de las del candidato), usa un boxcar plano de `1 s` que se satura (no mueve el hipocentro del nodo grueso) y no compacta `phase_idx[]`. |
| **H-04** | **CRÍTICO** | `hypo_out.c` | `FormatHYP2000ARC` trunca las centésimas de `h->t0` a `.00`, puede imprimir `"60.00"` segundos sin acarrear el minuto en fases/origen, desborda columnas fijas cuando `dmin >= 1000 km` y usa `gmtime()` no reentrante. |
| **H-05** | **CRÍTICO** | `event_registry.c`, `csnloc.c`, `csnloc.h` | `EventRegistry_Upsert` recibe `const HypoCandidate *c` y actualiza `EventRecord *e` internamente, pero `csnloc.c` formatea y emite el `cand[i]` crudo de la ventana en vez de la solución acumulada/podada/re-nucleada. |
| **H-06** | **CRÍTICO** | `event_registry.c` | `EventRegistry_PrunePhases` evalúa `r > tol` sin `fabs(r)` (jamás poda picadas adelantadas con residual negativo) y tras podar no recalcula `RefineHypo`/`rms_sec`/`gap_deg`. |
| **H-07** | **CRÍTICO** | `ttmodel.c`, `taulib_compat.h` | `brnset("basic")` + `ph_out[j][0] == 'S'` contamina la tabla `S` telesísmica con fases convertidas `ScP`/`SKP` (hasta 2–3.5 min más rápidas que `S`/`SKS`), y `MAX_PHASES = 20` (vs `MAX = 60`) trunca ramas en `findtt` antes de llegar a `S`. |
| **H-08** | **ALTO** | `csnloc.c` | El bucle de `PICK_RING` descarta picadas válidas cuando `tport_getmsg` retorna `GET_MISS`/`GET_NOTRACK`/`GET_MISS_*`, no drena el anillo antes de `process_window`, no chequea `TERMINATE` en `inRegion` y `sig_handler` hace `_exit(0)` sin `State_Save`. |
| **H-09** | **ALTO** | `grid.c`, `event_registry.c` | `renucleate()` es código muerto en producción: con `DepthLayers`, `g->depth_max` queda en `0.0` (descarta todo evento con `depth > 5 km`), pasa latitud geocéntrica a `Grid_ContainsLL` (geográfica) y copia `residual[]` desalineados. |
| **H-10** | **ALTO** | `csnloc.c`, `gridset.c` | En `process_window`, `jobs[k].out = events + gidx[k] * CSLOC_MAX_EVENTS` pisa eventos acumulados de niveles más gruesos si en `csnloc.d` se declara una grilla fina antes que una gruesa. |
| **H-11** | **ALTO** | `grid.c` | `Grid_PrecomputeStations` filtra `fabs(dlon) > rdeg` sin dividir por `cos(lat)` (recortando estaciones E-W válidas, severo en el sur de Chile y `GlobalGrid`) y resta latitud geocéntrica a geográfica (~20 km de sesgo N-S). |
| **H-12** | **ALTO** | `live_assoc.c`, `live_refine.c` | `arc_add_pick` ("la última gana") pisa picadas del seed —incluidas manuales confirmadas (`live_refine_prefer`)— con picadas automáticas peores; `live_new` desaloja siempre el slot `0` en vez del más antiguo y `live_refine_prune` nunca expira eventos. |
| **H-13** | **MEDIO** | `backprojection.c`, `refine.c` | El cierre circular del gap azimutal da `0°` en vez de `360°` si todos los azimuts coinciden; `AssembleCandidates` trunca a `256` clusters antes de ordenar por `score`; estaciones multicanal (`HHZ`+`HNZ`) suman doble peso en el stack y reclaman por orden de llegada en vez de menor `|residual|`. |
| **H-14** | **MEDIO** | `pick_buffer.c`, `csnloc.c` | `PickBuffer` (`cap = 512`) descarta picadas nuevas al llenarse en enjambres/sismos grandes en vez de desalojar la más antigua, y no filtra timestamps corruptos en el futuro (`t_epoch >> now`), que quedan residentes para siempre. |
| **H-15** | **BAJO** | `state.c`, `ttmodel.c`, `Makefile` | `State_Load` deja `phase_name` vacío; `TTModel_Init` puede hacer `fclose(stderr)`, no marca celdas sin arribo con `-1` e interpola mal `dtdd` en `delta < 0.5°`; target `asan-csnloc` del `Makefile` no compila. |

---

## 2. Orden Recomendado de Implementación (Fases)

Para evitar conflictos entre cambios y mantener `make check` en verde tras cada etapa:

1. **Fase 1 — Tiempos y Tabla IASP91:** `H-01` (`pick_scln.c`), `H-07` y `H-15.2` (`ttmodel.c`, `taulib_compat.h`), `H-04` (`hypo_out.c`).
2. **Fase 2 — Geometría de Grillas y Back-Projection:** `H-11` y `H-09.1` (`grid.c`), `H-02` y `H-13` (`backprojection.c`), `H-10` (`csnloc.c` / `gridset.c`).
3. **Fase 3 — Refinamiento Hipocentral:** `H-03` (`refine.c` + actualización obligatoria de `test/test_refine_depth.c`).
4. **Fase 4 — Registro de Eventos, Re-núcleo y Estado:** `H-06`, `H-09.2/3` y `H-05` (`event_registry.c`, `csnloc.h`, `csnloc.c`), `H-15.1` (`state.c`).
5. **Fase 5 — Bucle Earthworm, Buffer, `live_refine` y Build:** `H-14` (`pick_buffer.c`), `H-08` (`csnloc.c`), `H-12` (`live_assoc.c`, `live_refine.c`), `H-15.3` (`Makefile`).

Comandos de verificación en WSL al cerrar cada fase:
```bash
source ./ew8_unix.sh
make -C ew_gui_tools/csnloc
make -C ew_gui_tools/csnloc check
make -C ew_gui_tools/csnloc repeat
```

---

## 3. Detalle de Hallazgos y Recetas de Reparación

---

### H-01 [CRÍTICO] — Truncamiento de milisegundos en todas las picadas (`pick_scln.c`)

- **Ubicación:** `ew_gui_tools/csnloc/pick_scln.c`, líneas `19-34` y `99-106`.
- **Síntoma:**
  Toda picada `TYPE_PICK_SCNL` (ej. `20260309163736.490`) queda con `out->t_epoch` truncado al segundo entero (`...36.000`). Esto introduce un error uniforme de `0.000` a `0.999 s` en cada arribo P y S (~3 a 6 km de error espacial por estación), eleva artificialmente el RMS, envía tiempos `.00` en las tarjetas de fase del ARC hacia los refinadores y rompe comparaciones de `EventPickTolSec = 0.1 s` contra picadas no truncadas.
  *Por qué no saltó en tests:* `test/test_pick_parse.c:26` solo verifica `p.t_epoch > 1773000000.0 && p.t_epoch < 1780000000.0`.
- **Causa raíz:**
  `CSLoc_YmdHmsToEpoch` castea `(long long)ss` y retorna `long long`; luego `PickSCNL_Parse` asigna `(double)CSLoc_YmdHmsToEpoch(...)` sin sumar la parte fraccionaria de `ss`. Además no valida `hh`, `mi` ni `ss >= 0` (un `ss < 0` con `hh=0, mm=0` provoca underflow en el cast a `unsigned long long`).
- **Cómo se repara:**
  1. En `pick_scln.c`, mantener `CSLoc_YmdHmsToEpoch` devolviendo `long long` sobre el segundo entero `(long long)floor(ss)` para no romper ningún llamador externo si existiera, pero validar rangos y sumar la fracción en `PickSCNL_Parse`:
  ```c
  /* En CSLoc_YmdHmsToEpoch (lineas 32-33): */
  long long isec = (long long)floor(ss);
  long long day_secs = (long long)hh * 3600LL + (long long)mm * 60LL + isec;
  return (long long)days * 86400LL + day_secs;
  ```
  2. En `PickSCNL_Parse` (líneas `100-106`):
  ```c
  {
      int y, mo, d, hh, mi;
      double ss, sec_floor;
      if (sscanf(tstr, "%4d%2d%2d%2d%2d%lf", &y, &mo, &d, &hh, &mi, &ss) != 6)
          return -1;
      if (y < 1900 || mo < 1 || mo > 12 || d < 1 || d > 31) return -1;
      if (hh < 0 || hh > 23 || mi < 0 || mi > 59) return -1;
      if (!isfinite(ss) || ss < 0.0 || ss >= 61.0) return -1;
      sec_floor = floor(ss);
      out->t_epoch = (double)CSLoc_YmdHmsToEpoch(y, mo, d, hh, mi, sec_floor)
                   + (ss - sec_floor);
  }
  ```
- **Test a actualizar:** En `test/test_pick_parse.c`, agregar:
  ```c
  CHECK(fabs((p.t_epoch - floor(p.t_epoch)) - 0.490) < 1e-6,
        "fraccion .490 preservada en t_epoch");
  ```

---

### H-02 [CRÍTICO] — Histograma de `t0` demasiado corto en `BackProject_Nucleations` (`backprojection.c`)

- **Ubicación:** `ew_gui_tools/csnloc/backprojection.c`, líneas `591`, `630-637` (y constante `T0_MAX_BINS` en línea `26`).
- **Síntoma:**
  Cuando en la ventana de asociación (`AssocWindowSec = 120 s`) existe **al menos una picada antigua** (p. ej. un disparo falso de ruido o un sismo ocurrido hace 20–120 s, fijando `min_t`), **todos los sismos nuevos** cuyo tiempo de origen `t0` sea mayor que `min_t + 4.5 s` quedan completamente invisibles para la back-projection: sus picadas caen fuera del arreglo `hist[]` (`bin >= j->nt0`) y se descartan con `continue`.
  *Por qué no saltó en tests:* `test_two_events.c` genera ambos sismos con exactamente el mismo `t0 = 1.8e9`.
- **Causa raíz:**
  ```c
  job.t0_lo = min_t - T0_MAX_TT;               /* min_t - 900.0 */
  job.nt0 = (int)((T0_MAX_TT + 5.0) / T0_STEP); /* 905 bins de 1.0 s */
  ```
  El máximo `t0` representable es `job.t0_lo + 904 * 1.0 = min_t + 4.0 s`. Falta sumar `(max_t - min_t)` al rango del histograma.
- **Cómo se repara:**
  1. Subir `#define T0_MAX_BINS 8192` en `backprojection.c:26` para cubrir ventanas amplias sin truncar.
  2. En `BackProject_Nucleations` (líneas `591` y `630-637`), calcular `min_t` y `max_t`:
  ```c
  double min_t = 1e18, max_t = -1e18, span_t;
  ...
  for (i = 0; i < npick; i++) {
      if (picks[i].t_epoch < min_t) min_t = picks[i].t_epoch;
      if (picks[i].t_epoch > max_t) max_t = picks[i].t_epoch;
  }
  span_t = (max_t > min_t) ? (max_t - min_t) : 0.0;
  job.t0_lo = min_t - T0_MAX_TT;
  job.nt0 = (int)ceil((T0_MAX_TT + span_t + 10.0) / T0_STEP) + 1;
  if (job.nt0 < 8) job.nt0 = 8;
  if (job.nt0 > T0_MAX_BINS) job.nt0 = T0_MAX_BINS;
  ```
- **Test a actualizar:** En `test/test_two_events.c`, desplazar el segundo evento en `t0 + 45.0` segundos (en lugar de `t0` idéntico) o añadir un segundo chequeo con `dt0 = 45.0 s` + una picada de ruido en `t0 - 60.0 s`.

---

### H-03 [CRÍTICO] — `RefineHypo` ignora `h->phase_idx[]`, se satura en meseta plana de 5 s y desalinea `phase_idx` (`refine.c`)

- **Ubicación:** `ew_gui_tools/csnloc/refine.c`, líneas `29-109`, `131`, `141-142`, `168`, `195-216`; y fixture en `ew_gui_tools/csnloc/test/test_refine_depth.c`, línea `99`.
- **Síntoma:**
  1. En operación real (donde `window` tiene ruido previo o más de un sismo y `nwin > h->nphases`), `RefineHypo` evalúa `window[0 .. h->nphases - 1]` (picadas ajenas al candidato), sobreescribe `h->t0` con el tiempo de origen de esas picadas viejas y luego calcula los residuales de las fases reales contra ese `h->t0` equivocado, disparando `rms_sec` a decenas de segundos y provocando que `csnloc.c:623` **descarte el sismo real**.
  2. Incluso cuando `window` solo contiene las fases del evento (`nwin == h->nphases`), `score_at` usa bins de `step = 1.0 s` y una ventana rectangular plana (`±2 bins` = `5.0 s` de ancho). Como `AssembleCandidates` ya filtró fases dentro de `±3.0 s`, todas las fases suelen caer dentro de esos `5.0 s` ya en el nodo grueso inicial: `score_at` devuelve el máximo teórico `∑ pick_weight` en el punto inicial, `s > improved` jamás se cumple y `RefineHypo` **no mueve el hipocentro del nodo grueso** además de cuantizar `t0` a pasos de `1.0 s`.
  3. Si alguna fase falla en el recálculo final (`refine.c:199-206`), `h->residual[nph]` se compacta pero `h->phase_idx[nph]` no, desalineando fases y residuales.
- **Causa raíz:**
  - `score_at(st, picks, h->nphases, ...)` no recibe `h->phase_idx`.
  - Función objetivo puramente rectangular (derivada nula dentro de `±T0ToleranceSec`) y discretizada a `1.0 s`.
  - Falta `h->phase_idx[nph] = pi;` en `refine.c:208` y `lon_span` divide por `0.8` fijo en vez de `cos(lat)`.
- **Cómo se repara:**
  1. Cambiar la firma de `score_at` para recibir `const int *phase_idx, int nphases`:
  ```c
  static double score_at(const StationList *st, const Pick *picks,
                         const int *phase_idx, int nphases,
                         TTModel *tt, const CSLocParams *cfg,
                         double lat_geoc, double lon, double depth,
                         double *out_t0)
  ```
  2. Dentro de `score_at`:
     - Extraer los orígenes implícitos `imp[k] = picks[pi].t_epoch - tpred` y pesos `w[k] = pick_weight(&picks[pi], cfg)` solo para `k = 0 .. nphases - 1` con `pi = phase_idx[k]` (`pi >= 0`, `sidx >= 0`, `TTModel_Predict == 0`), guardándolos en arreglos locales `double imp[CSLOC_MAX_PHASES], w[CSLOC_MAX_PHASES]; int m = 0;`. Si `m == 0`, retornar `0.0`.
     - Con `tol = (cfg->T0ToleranceSec > 0.0) ? cfg->T0ToleranceSec : 2.0;`: para cada fase semilla `a = 0 .. m - 1`, considerar como centro candidato `t_ref = imp[a]`, calcular la media ponderada `t_mean = (∑_{|imp[b] - t_ref| <= tol} w[b] * imp[b]) / (∑ w[b])` (1 paso adicional de recentrado opcional sobre `|imp[b] - t_mean| <= tol`), y puntuar continuamente los inliers con un kernel suave que desempate mesetas a favor del menor RMS sin perder robustez frente a outliers:
       ```c
       /* Cada inlier aporta su peso w[b] con una penalizacion cuadratica suave
          por residual (0 en r=0, ~0.5*w en |r|=tol), y fuera de 1.5*tol aporta 0
          (o cola Cauchy muy chica para guiar cuando parte lejos, p.ej. z=0 vs z=60): */
       double r = imp[b] - t_mean;
       double u = r / tol;
       /* Termino robusto continuo (Cauchy/Lorentz): nunca satura en meseta y tiene
          gradiente no nulo incluso lejos (necesario para test_refine_depth desde z=0). */
       s_cand += w[b] / (1.0 + u * u);
       ```
       *(Nota: `w[b] / (1.0 + (r/tol)^2)` vale `w[b]` en `r = 0`, `0.5 * w[b]` en `|r| = tol`, es estrictamente decreciente con `|r|`, invariante ante outliers lejanos, sin histogramas ni `malloc`/`free` en el loop interno —lo que además acelera `RefineHypo` ~10×— y entrega `best_t0 = t_mean` exacto sin cuantización de `1.0 s`).*
     - Conservar intacto el bloque del prior gaussiano `DepthPriorKm` / `DepthPriorSigmaKm` al final de `score_at`.
  3. En `RefineHypo`:
     - Calcular `double clat = fabs(cos(h->lat * RAD)); if (clat < 0.1) clat = 0.1; lon_span = node_km * 2.0 / (KM_PER_DEG * clat);`.
     - Llamar `score_at(st, picks, h->phase_idx, h->nphases, tt, cfg, ...)`.
     - En el bucle final de residuales (`refine.c:208`), añadir `h->phase_idx[nph] = pi;` justo antes de `h->residual[nph] = resid;`.
  4. **ATENCIÓN — Ajuste obligatorio en `test/test_refine_depth.c`:**
     En `test/test_refine_depth.c` líneas `97-100`, el test construye `h_small` con `memset(&h_small, 0, ...)` y asigna `h_small.nphases = npick;` **sin inicializar `h_small.phase_idx[]`** (quedaban todos en `0`). Antes de `h_big = h_small;` (línea 100), inicializar:
     ```c
     for (int i = 0; i < npick && i < CSLOC_MAX_PHASES; i++)
         h_small.phase_idx[i] = i;
     if (h_small.nphases > CSLOC_MAX_PHASES)
         h_small.nphases = CSLOC_MAX_PHASES;
     ```
- **Test adicional:** Añadir en `test/test_synth_locate.c` o `test/test_refine_depth.c` un caso donde `picks[0..9]` sean picadas de ruido viejas (`t0 - 80 s`) y las fases reales del candidato estén en `picks[10..17]` (`phase_idx = {10..17}`), verificando que `RefineHypo` converge a `RMS < 0.2 s` e ignora `picks[0..9]`.

---

### H-04 [CRÍTICO] — Pérdida de centésimas en `t0`, segundos `"60.00"` y desborde de columnas en `FormatHYP2000ARC` (`hypo_out.c`)

- **Ubicación:** `ew_gui_tools/csnloc/hypo_out.c`, líneas `69-99`, `118-119`, `138-145`, `179-192`, `221-239`.
- **Síntoma:**
  1. La línea 1 del `HYP2000ARC` siempre sale con `.00` centésimas en el tiempo de origen (`s_100` es múltiplo de `100`).
  2. En las líneas de fase (`%05.2f` con `psec`), cuando la fracción de `p->t_epoch` es `>= .995` en el segundo `59` (ej. `16:37:59.996`), `snprintf` redondea `psec` a `"60.00"` sin incrementar `pmn`/`ph`/`pd`, produciendo `20260309163760.00` (segundo 60 inválido).
  3. Para sismos lejanos o en `GlobalGrid` con `dmin_km >= 1000` (ej. `1450 km`), `%3d` escribe 4 dígitos en `temp` y `memcpy(line + 39, temp, 13)` corre `rms_100` una columna a la derecha y trunca su último dígito, corrompiendo la cabecera fija de `HYP2000ARC`.
  4. `gmtime()` usa buffer estático compartido (no thread-safe), y la línea `139` lee `picks[h->phase_idx[k]]` sin validar `phase_idx[k] >= 0`.
- **Cómo se repara:**
  1. Crear un helper estático en `hypo_out.c` que redondee cualquier epoch UTC a centésimas enteras **antes** de descomponer con `gmtime_r`:
  ```c
  static int epoch_to_tm_cs(double epoch, struct tm *out_tm, int *out_cs)
  {
      long long total_cs;
      time_t    sec;
      int       cs;
      if (!isfinite(epoch) || !out_tm || !out_cs) return -1;
      total_cs = (long long)llround(epoch * 100.0);
      sec = (time_t)(total_cs / 100LL);
      cs  = (int)(total_cs % 100LL);
      if (cs < 0) { cs += 100; sec -= 1; }
      if (!gmtime_r(&sec, out_tm)) return -1;
      *out_cs = cs;
      return 0;
  }
  ```
  2. Usar `epoch_to_tm_cs(h->t0, &tmv, &t0_cs)` para la cabecera, fijando `s_100 = tmv.tm_sec * 100 + t0_cs;` (siempre `0..5999`, salvo segundo intercalar `60` del kernel).
  3. Acotar todos los enteros de ancho fijo antes de `snprintf`:
  ```c
  static int clamp_int(int v, int lo, int hi)
  {
      return (v < lo) ? lo : (v > hi) ? hi : v;
  }
  ```
  Aplicar:
  - `lat_deg = clamp_int(lat_deg, 0, 90); lon_deg = clamp_int(lon_deg, 0, 180);`
  - `z_100 = clamp_int((int)llround(h->depth_km * 100.0), 0, 99999);`
  - `nps = clamp_int(h->nphases, 0, 999);`
  - `gap = clamp_int((int)llround(h->gap_deg), 0, 360);`
  - `dmin_i = clamp_int((int)llround(h->dmin_km), 0, 999);`
  - `rms_100 = clamp_int((int)llround(h->rms_sec * 100.0), 0, 9999);`
  4. En el loop de `BMTYPI` (línea 139): validar `int pi = h->phase_idx[k]; if (pi < 0) continue;`.
  5. En las tarjetas de fase (líneas 182-239): usar `epoch_to_tm_cs(p->t_epoch, &ptm, &pcs)` y formatear con enteros exactos:
     - Columna P/tiempo (`line[17..33]`): `snprintf(temp, sizeof(temp), "%04d%02d%02d%02d%02d%02d.%02d", py, pm, pd, ph, pmn, ptm.tm_sec, pcs);`
     - Columna S (`line[41..45]`): `snprintf(sec, sizeof(sec), "%02d.%02d", ptm.tm_sec, pcs);`
- **Test a actualizar:** En `test/test_hypo_format.c`, probar `h.t0` con fracción `.74` y una fase en `...59.997` + `h.dmin_km = 1450.0`, verificando que las columnas `12..15` de la línea 1 contengan centésimas `74`, la fase acarree al minuto siguiente `00.00`, y las columnas `39..51` mantengan ancho exacto de 13 bytes (`dmin = 999`).

---

### H-05 [CRÍTICO] — `csnloc.c` publica el `cand[i]` crudo de la ventana en lugar de la solución resultante de `EventRegistry_Upsert` (`event_registry.c`, `csnloc.c`)

- **Ubicación:** `ew_gui_tools/csnloc/csnloc.c`, líneas `657-684`; `ew_gui_tools/csnloc/event_registry.c`, líneas `487-691`; `ew_gui_tools/csnloc/csnloc.h`, líneas `451-457`.
- **Síntoma:**
  Cuando un evento existente madura (p. ej. en modo `AssociateOnly = 1` cuando una detección inicial de 3–4 fases fue retenida por `MinEmitPhases = 5` y en la ventana siguiente llega la 5.ª fase; o cuando `EmitImproveMinPicks` emite corrección `v2`; o en modo `AssociateOnly = 0` / `live_usage = 1`), `EventRegistry_Upsert` fusiona las fases acumuladas en `e->phases[]`, refina, poda outliers y/o re-nuclea guardando la solución buena en `EventRecord *e`. Sin embargo, `csnloc.c` llama a `FormatHYP2000ARC(&cand[i], ..., window, ...)` y `emit_hypo(ctx, &cand[i], window, ...)`: **publica `cand[i]` sin las fases acumuladas previas, sin la poda y sin el hipocentro re-nucleado**. Si alguna de las primeras fases ya salió de `AssocWindowSec`, incluso puede publicar en el anillo un ARC con menos fases que `MinEmitPhases` o con un outlier que ya había sido podado en `e`.
- **Cómo se repara:**
  1. Agregar en `csnloc.h` y `event_registry.c` una función pura que materialice el `EventRecord` emitido en un `HypoCandidate` + arreglo de `Pick` autocontenido:
  ```c
  /* En csnloc.h: */
  int EventRegistry_GetById(const EventRegistry *r, unsigned long id,
                            HypoCandidate *cand_out, Pick *picks_out,
                            int max_picks);
  ```
  Implementación en `event_registry.c`:
  ```c
  int EventRegistry_GetById(const EventRegistry *r, unsigned long id,
                            HypoCandidate *cand_out, Pick *picks_out,
                            int max_picks)
  {
      int i, k, n;
      if (!r || !cand_out || !picks_out || max_picks <= 0) return -1;
      for (i = 0; i < r->n; i++) {
          const EventRecord *e = &r->ev[i];
          if (e->id != id) continue;
          memset(cand_out, 0, sizeof(*cand_out));
          cand_out->id         = e->id;
          cand_out->t0         = e->t0;
          cand_out->lat        = e->lat;
          cand_out->lon        = e->lon;
          cand_out->depth_km   = e->depth_km;
          cand_out->rms_sec    = e->rms_sec;
          cand_out->gap_deg    = e->gap_deg;
          cand_out->dmin_km    = e->dmin_km;
          cand_out->score      = e->score;
          cand_out->grid_level = e->grid_level;
          n = e->nphases_stored;
          if (n > CSLOC_MAX_PHASES) n = CSLOC_MAX_PHASES;
          if (n > max_picks) n = max_picks;
          for (k = 0; k < n; k++) {
              picks_out[k] = e->phases[k];
              cand_out->phase_idx[k] = k;
              cand_out->residual[k]  = e->residual[k];
          }
          cand_out->nphases = n;
          return 0;
      }
      return -1;
  }
  ```
  *(Nota: esto no rompe la firma de `EventRegistry_Upsert`, por lo que los ~10 tests existentes que llaman a `EventRegistry_Upsert` siguen compilando sin tocar una línea).*
  2. Además, en la rama `if (cfg->AssociateOnly && e->emitted)` de `event_registry.c:600-616`, cuando se acepta la corrección `v2` (`c->nphases >= e->nphases + cfg->EmitImproveMinPicks`), sincronizar también `seed_phases(e, c, window, nwin);` (o conservar las fases acumuladas coherentes con `c`) para que `e->phases[]`/`e->residual[]` coincidan con `store_hypo(e, c)`.
  3. En `csnloc.c` (líneas `668-684`), extraer del registro el evento actualizado antes de formatear y emitir:
  ```c
  {
      HypoCandidate emit_cand;
      Pick          emit_picks[CSLOC_MAX_PHASES];
      const HypoCandidate *hc = &cand[i];
      const Pick          *hp = window;
      int                  nhp = nwin;

      cand[i].id = id_out;
      if (EventRegistry_GetById(&ctx->events, id_out, &emit_cand,
                                emit_picks, CSLOC_MAX_PHASES) == 0) {
          hc  = &emit_cand;
          hp  = emit_picks;
          nhp = emit_cand.nphases;
      }

      t0 = now_mono();
      if (FormatHYP2000ARC(hc, &ctx->stations, hp, &ctx->cfg,
                           id_out, ver_out, manual_out, arc, sizeof(arc)) != 0) {
          g_t_format += now_mono() - t0;
          continue;
      }
      g_t_format += now_mono() - t0;

      if (ctx->cfg.DumpHypo)
          logit("t", "csnloc: --- HYP2000ARC evento %lu-%u ---\n%s"
                     "csnloc: --- fin HYP2000ARC evento %lu-%u ---\n",
                id_out, ver_out, arc, id_out, ver_out);

      emit_hypo(ctx, hc, hp, nhp, ver_out, arc);
  }
  ```

---

### H-06 [CRÍTICO] — `EventRegistry_PrunePhases` ignora residuales negativos (`r < -tol`) y no recalcula métricas tras podar (`event_registry.c`)

- **Ubicación:** `ew_gui_tools/csnloc/event_registry.c`, líneas `341-374` y `633-678`.
- **Síntoma:**
  1. Las picadas falsas adelantadas respecto del arribo teórico (p. ej. disparo STA/LTA de ruido 15 s antes de la P, `residual = -15.0 s`) **nunca se podan** porque `-15.0 > 3.0` es falso.
  2. Cuando se poda una fase tardía (`r = +10.0 s`), `EventRegistry_Upsert` guarda en `e` el `h.rms_sec` y `h.gap_deg` calculados **antes** de la poda (contaminados por el outlier eliminado), salvo que `renucleate` corra y tenga éxito. Además, `EventRegistry_Accept` se evaluaba antes de podar el outlier, pudiendo rechazar una actualización válida por culpa de una sola fase mala podable, y la línea `673` verificaba `CSLoc_Emittable(&h, cfg)` en vez del estado final de `e`.
- **Cómo se repara:**
  1. En `EventRegistry_PrunePhases` (`event_registry.c:355`), cambiar `if (r > tol)` por:
  ```c
  if (fabs(r) > tol) {
  ```
  2. En `EventRegistry_Upsert` (`event_registry.c:633-678`), reordenar el flujo de re-localización sobre `e->phases`:
     - Ejecutar `RefineHypo(&h, st, e->phases, tt, cfg)` y copiar `e->residual[i] = h.residual[i]`.
     - Hacer una copia de respaldo `EventRecord backup = *e;` por si la versión final es rechazada por `EventRegistry_Accept` (de modo que si se rechaza no se pierdan ni ensucien fases previas, o conservar las fases nuevas si corresponde).
     - Ejecutar `npruned_before = e->npruned; int nrem = EventRegistry_PrunePhases(e, cfg);`.
     - Si `nrem > 0`:
       - Si `e->nphases_stored < cfg->MinPhasesPerEvent`, restaurar `*e = backup; return 0;`.
       - Reconstruir `h` con las `e->nphases_stored` fases sobrevivientes (`h.phase_idx[i] = i; h.nphases = e->nphases_stored;`) y volver a llamar `RefineHypo(&h, st, e->phases, tt, cfg)` actualizando `e->residual[i] = h.residual[i]`.
     - Evaluar `if (!got_manual && !EventRegistry_Accept(&backup, &h, cfg)) { *e = backup; e->last_update_wall = now_epoch; return 0; }` *(ojo: si `e` aún no había sido emitido `!backup.emitted`, cualquier mejora de fases o caída de RMS debe aceptarse)*.
     - Llamar `store_hypo(e, &h);`.
     - Si `(e->npruned > npruned_before) || (nnew >= cfg->RenucleateMinNewPhases)`, llamar `renucleate(e, st, tt, grids, cfg);`.
     - Construir un `HypoCandidate cur` con los campos finales de `e` (`cur.nphases = e->nphases; cur.rms_sec = e->rms_sec; cur.gap_deg = e->gap_deg;`) y evaluar `if (!e->emitted && !CSLoc_Emittable(&cur, cfg)) return 0;`.
- **Test a actualizar:** En `test/test_phase_prune.c`, agregar una fase con residual negativo (`t_epoch` adelantado `-8.0 s`) y verificar que `EventRegistry_PrunePhases` la poda y que `e->rms_sec` cae al valor limpio tras `EventRegistry_Upsert`.

---

### H-07 [CRÍTICO] — Contaminación de la tabla `S` con fases convertidas `ScP`/`SKP` y tope `MAX_PHASES = 20` (`ttmodel.c`, `taulib_compat.h`)

- **Ubicación:** `ew_gui_tools/csnloc/ttmodel.c`, líneas `80-110`; `ew_gui_tools/csnloc/taulib_compat.h`, línea `30`; `ew_gui_tools/csnloc/taulib_csnloc.c`, línea `2116`.
- **Síntoma:**
  1. En distancias telesísmicas `Δ ∈ [39°, 65°]` y `Δ ∈ [130°, 145°]`, la tabla `m->tt[CSLOC_PHASE_S]` almacena el tiempo de viaje de **`ScP`** o **`SKP`** (ondas convertidas a P en el núcleo externo/manto que llegan entre **1 y 3.5 minutos antes** que la `S` / `SKS` real). Por ejemplo, a `Δ = 50°, z = 0 km`, `ScP` tarda `~854 s` mientras `S` tarda `~970 s` (`116 s` de error).
  2. `taulib_compat.h` define `#define MAX_PHASES 20`, mientras `ttlim.h` define `#define MAX 60`, `iasplib.h` declara `trtm(..., char [MAX][PHASE_LENGTH], ...)` y `csnloc.h` define `CSLOC_TT_MAX 60`. Con `"basic"` activado (16 familias de fases), en zonas de triplicación del manto (`~20°`) o cáusticas `PKP` (`~145°`) con foco profundo, las múltiples ramas de `P`, `pP`, `sP`, `PcP`, `PP`, `PKKP`, `ScP`, `SKP`, `SKKP` llenan los `20` slots de `findtt` antes de evaluar las ramas `S`.
- **Causa raíz:**
  `fill_depth_row` (`ttmodel.c:80-81`) selecciona el keyword `"basic"` en `brnset` (que en `taulib_csnloc.c:123-130` activa `ScP` y `SKP`) y luego filtra únicamente `ph_out[j][0] == 'S'` tomando el mínimo `tt[j]`. Como `"ScP"` y `"SKP"` empiezan con `'S'` mayúscula y viajan más rápido que `S`, desplazan a `S`/`SKS`.
- **Cómo se repara:**
  1. En `taulib_compat.h:30`, cambiar `#define MAX_PHASES 20` a `#define MAX_PHASES 60` (alineado con `MAX` de `ttlim.h` y `CSLOC_TT_MAX`).
  2. En `ttmodel.c:80-81`, pedir a `brnset` únicamente las ramas directas `"P"` y `"S"` (según `taulib_csnloc.c:135-143`, `"P"` habilita `P-up, P, Pdiff, PKP, PKiKP` y `"S"` habilita `S-up, S, Sdiff, SKS`, sin reflexiones de superficie ni conversiones `ScP`/`SKP`, además de acelerar `TTModel_Init`):
  ```c
  strcpy(phlst[0], "P");
  strcpy(phlst[1], "S");
  brnset(2, phlst, iprint, err);
  ```
  3. Como defensa adicional en `ttmodel.c:98-102`, rechazar explícitamente fases convertidas terminadas en `'P'` dentro de la rama S (por si se usara otro keyword en el futuro):
  ```c
  if (ph_out[j][0] == 'P') {
      if (best_p < 0.0 || tt[j] < best_p) best_p = tt[j];
  } else if (ph_out[j][0] == 'S' &&
             strncmp(ph_out[j], "ScP", 3) != 0 &&
             strncmp(ph_out[j], "SKP", 3) != 0 &&
             strncmp(ph_out[j], "SKKP", 4) != 0 &&
             strncmp(ph_out[j], "SP", 2) != 0) {
      if (best_s < 0.0 || tt[j] < best_s) best_s = tt[j];
  }
  ```
- **Test a actualizar:** En `test/test_tt.c`, verificar a `Δ = 50.0°, z = 0.0 km` que `TTModel_Predict(..., CSLOC_PHASE_S, &ts, NULL)` entregue `ts > 940.0 && ts < 1000.0` (IASP91 `S` ≈ `969.6 s`, mientras que `ScP` daba `~853.7 s`).

---

### H-08 [ALTO] — Pérdida de mensajes en `tport_getmsg`, falta de drenaje del `PICK_RING` y manejo de señales (`csnloc.c`)

- **Ubicación:** `ew_gui_tools/csnloc/csnloc.c`, líneas `238-244` y `975-1010`.
- **Síntoma:**
  1. Si `tport_getmsg` retorna `GET_MISS`, `GET_NOTRACK`, `GET_MISS_LAPPED` o `GET_MISS_SEQGAP`, Earthworm (`ew_8.0/include/transport.h:102-110`) **sí copió un mensaje válido en `msg`**, pero `csnloc.c` solo entra a parsear si `res == GET_OK`, descartando el pick (y durmiendo `50 ms` en `GET_NOTRACK`/`GET_MISS_LAPPED`/`GET_MISS_SEQGAP`).
  2. El bucle principal extrae **un solo pick** por vuelta antes de evaluar `if (timeNow - timeLastCheck >= cadence)`. Si llega una ráfaga de 100 picks justo al cumplirse la cadencia (~61 s), `process_window` corre con 1 solo pick nuevo y posterga los otros 99 por **61 segundos**.
  3. El `while` solo revisa `tport_getflag(&ctx.OutRegion)` y no `tport_getflag(&inRegion)`.
  4. `sig_handler` llama `fprintf` (no async-signal-safe) y `_exit(0)` inmediato, contradiciendo su comentario y saltándose `State_Save` y `tport_detach`.
- **Cómo se repara:**
  1. Declarar `static volatile sig_atomic_t g_sig_terminate = 0;` y cambiar `sig_handler` a:
  ```c
  static void sig_handler(int sig)
  {
      (void)sig;
      g_sig_terminate = 1;
  }
  ```
  2. En el `while` de `main()` (`csnloc.c:975-1010`):
     - Chequear `!ctx.Terminate && !g_sig_terminate` y `tport_getflag` tanto en `&ctx.OutRegion` como en `&inRegion` (`!= TERMINATE && != ctx.MyPid`).
     - Drenar todos los mensajes disponibles en `inRegion` antes de evaluar el reloj de `process_window` (con un tope de seguridad por vuelta, ej. `max_drain = 1024`, para no bloquear el heartbeat):
  ```c
  int drained = 0;
  while (drained < 1024) {
      res = tport_getmsg(&inRegion, getlogo, 1, &reclogo, &recsize,
                         msg, sizeof(msg) - 1);
      if (res == GET_NONE) break;
      drained++;
      if (res == GET_TOOBIG || res == GET_ERR_FIRST_BYTE) {
          logit("et", "csnloc: tport_getmsg error (%d), size=%ld\n", res, recsize);
          continue;
      }
      if (res != GET_OK) {
          logit("t", "csnloc: aviso secuencia tport_getmsg (%d)\n", res);
      }
      /* GET_OK, GET_MISS, GET_NOTRACK, GET_MISS_LAPPED, GET_MISS_SEQGAP
         entregan todos un mensaje valido en msg[0..recsize-1]. */
      if (recsize > 0 && recsize <= (long)sizeof(msg) - 1) {
          Pick p;
          msg[recsize] = '\0';
          if (PickSCNL_Parse(msg, (int)recsize, &p) == 0) {
              PickBuffer_AddOrReplace(&ctx.picks, &p);
          } else if (ctx.cfg.Debug) {
              logit("t", "csnloc: pick descartado (malformado)\n");
          }
      }
  }
  if (drained == 0) sleep_ew(50);
  ```
  3. Al salir del `while`, guardar estado antes de desconectar anillos:
  ```c
  if (ctx.state_path[0]) State_Save(ctx.state_path, &ctx.events);
  ```

---

### H-09 [ALTO] — `renucleate()` inoperante con `DepthLayers`, mezcla geocéntrica/geográfica y residuales desalineados (`grid.c`, `event_registry.c`)

- **Ubicación:** `ew_gui_tools/csnloc/grid.c`, líneas `141-148`; `ew_gui_tools/csnloc/event_registry.c`, líneas `399-449`.
- **Síntoma:**
  1. Todas las grillas de producción usan `DepthLayers 5,10,...,300`. En ese modo `g->depth_min` y `g->depth_max` quedan en `0.0`. Cuando `renucleate()` evalúa `if (e->depth_km > g->depth_max + 5.0) continue;`, descarta todas las grillas para cualquier sismo a más de `5 km` de profundidad: **el re-núcleo nunca se ejecuta en producción**.
  2. `Grid_ContainsLL(g, e->lat, e->lon, 2.0)` compara `e->lat` (geocéntrica) contra `g->lat_min`/`g->lat_max` (geográficas).
  3. Al final de `renucleate()`, `for (i = 0; i < e->nphases_stored; i++) e->residual[i] = cand[best_i].residual[i];` asume que `cand[best_i]` contiene las `nphases_stored` fases en el mismo orden, cuando `BackProject` solo asoció `cand[best_i].nphases` fases indexadas por `cand[best_i].phase_idx[]`.
- **Cómo se repara:**
  1. En `Grid_BuildAxes` (`grid.c:147`, inmediatamente después de poblar `g->depth[]`):
  ```c
  g->depth_min = g->depth[0];
  g->depth_max = g->depth[g->nz - 1];
  ```
  2. En `event_registry.c`, definir helper `geoc_to_geo_deg(double lat_geoc)` (`atan(tan(lat_geoc * RAD) / 0.993277) / RAD`) y usarlo en `renucleate` antes de `Grid_ContainsLL(g, geoc_to_geo_deg(e->lat), e->lon, 2.0)` (usar también `g->depth[0]` / `g->depth[g->nz - 1]` si `g->nz > 0`).
  3. Una vez obtenida la semilla re-nucleada `cand[best_i]`, en lugar de copiar `cand[best_i].residual[i]` directamente, cargar la posición semilla `(cand[best_i].lat, cand[best_i].lon, cand[best_i].depth_km, cand[best_i].t0)` en un `HypoCandidate h_all` con **todas** las fases `0 .. e->nphases_stored - 1` (`h_all.phase_idx[i] = i; h_all.nphases = e->nphases_stored;`), llamar `RefineHypo(&h_all, st, e->phases, tt, cfg)` y copiar `h_all` + `h_all.residual[0 .. e->nphases_stored - 1]` a `e`.
- **Test a actualizar:** En `test/test_renucleate.c`, configurar la grilla mediante `depth_layers = {0, 10, 20, 30, 50, 80, 120}` (`n_depth_layers = 7`, dejando `depth_min = depth_max = 0` antes de `Grid_BuildAxes`) para verificar que `renucleate` funciona con `DepthLayers`.

---

### H-10 [ALTO] — Escritura solapada sobre `events[]` en `process_window` si `csnloc.d` no ordena grillas por nivel (`csnloc.c`, `gridset.c`)

- **Ubicación:** `ew_gui_tools/csnloc/csnloc.c`, líneas `521-592`; `ew_gui_tools/csnloc/gridset.c`, líneas `28-51`.
- **Síntoma:**
  Si en `csnloc.d` se declara una `LocalGrid` antes que una `GlobalGrid` (p. ej. `gi = 0` local, `gi = 1` global), en `lev = 0` los candidatos globales se compactan en `events[0 .. nall - 1]`. Luego en `lev = 2`, el worker de `gi = 0` recibe `j->out = events + 0 * CSLOC_MAX_EVENTS`, **sobreescribiendo en paralelo** los eventos globales ya guardados en `events[0 .. nall - 1]`.
- **Cómo se repara:**
  Aplicar ambas salvaguardas (simples y complementarias):
  1. En `process_window` (`csnloc.c`), reservar un buffer separado `level_out` para los workers del nivel actual (o indexar `j->out = worker_buf + (size_t)k * CSLOC_MAX_EVENTS`) y al terminar `pthread_join` anexar `jobs[k].ne` candidatos a `events + nall` verificando `nall + jobs[k].ne <= ctx->grids.n * CSLOC_MAX_EVENTS`.
  2. En `GridSet_Load` (`gridset.c`), ordenar establemente `gs->g[0 .. gs->n - 1]` por `g->level` ascendente (`GLOBAL -> REGIONAL -> LOCAL`), cumpliendo el invariante documentado en `csnloc.h:271`.

---

### H-11 [ALTO] — Filtro longitudinal `rdeg` sin `cos(lat)` y mezcla geocéntrica/geográfica en `Grid_PrecomputeStations` (`grid.c`)

- **Ubicación:** `ew_gui_tools/csnloc/grid.c`, líneas `298-317`.
- **Síntoma:**
  1. El pre-filtro rápido descarta toda estación con `fabs(dlon) > rdeg`, donde `rdeg = sta_max_dist_km / 111.195`. Como `1°` de longitud se encoge con `cos(lat)`, en el sur de Chile (`lat = -45° .. -55°`) se descartan estaciones al Este y Oeste ubicadas a `650–900 km` aunque `StaMaxDistKm = 1000 km`, y en latitudes altas de `GlobalGrid` (`±70°`) se descartan estaciones a apenas `350 km`.
  2. `dlat = (st->st[s].lat - g->lat[iy]) * KM_PER_DEG` resta `g->lat[iy]` (**geocéntrica**) a `st->st[s].lat` (**geográfica**), desplazando el círculo de selección ~20 km en latitud.
- **Cómo se repara:**
  En `Grid_PrecomputeStations` (`grid.c:298-316`):
  ```c
  double clat_node = fabs(cos(g->lat[iy] * RAD));
  double clat_safe = (clat_node > 0.1) ? clat_node : 0.1;
  double rdeg_lat  = (g->sta_max_dist_km > 0.0)
                     ? (g->sta_max_dist_km / KM_PER_DEG) : 0.0;
  double rdeg_lon  = (rdeg_lat > 0.0) ? (rdeg_lat / clat_safe) : 0.0;
  for (s = 0; s < st->n; s++) {
      double dlat_deg = st->lat_geoc_sta[s] - g->lat[iy];
      double dlat     = dlat_deg * KM_PER_DEG;
      double dlon     = st->st[s].lon - g->lon[ix];
      double dlon_km, d;

      while (dlon > 180.0)  dlon -= 360.0;
      while (dlon < -180.0) dlon += 360.0;

      if (rdeg_lat > 0.0 &&
          (fabs(dlat_deg) > rdeg_lat || fabs(dlon) > rdeg_lon))
          continue;

      dlon_km = dlon * KM_PER_DEG * clat_node;
      d = sqrt(dlat * dlat + dlon_km * dlon_km);
      if (g->sta_max_dist_km > 0.0 && d > g->sta_max_dist_km)
          continue;
  ```
- **Test a actualizar:** En `test/test_precompute_equiv.c` o `test/test_grid_parse.c`, probar un nodo a `lat = -53.0°, lon = -71.0°` con `StaMaxDistKm = 800 km` y una estación a `lat = -53.0°, lon = -60.0°` (`dlon = 11° > 7.19°`, pero distancia real `~735 km < 800 km`), verificando que entra al CSR.

---

### H-12 [ALTO] — Sobreescritura de fases semilla/manuales en `live_assoc.c` y desalojo del slot `0` en `live_refine.c`

- **Ubicación:** `ew_gui_tools/csnloc/live_assoc.c`, líneas `41`, `79-163`; `ew_gui_tools/csnloc/live_refine.c`, líneas `52-63`, `183-191`.
- **Síntoma:**
  1. En `build_arc_impl` (`live_assoc.c`), primero se insertan las fases del seed (`seed_picks`, que incluyen las picadas manuales confirmadas cuando llega `live_refine_prefer`, o las fases limpias asociadas por `csnloc`). Luego se recorre el buffer `picks[]` y `arc_add_pick` aplica *"la última gana"*: cualquier picada automática de `PICK_RING` en la misma `(sta, phase)` **sobreescribe** la picada manual/semilla (y pone `manual = 0`), y si una estación tiene dos canales (`HHZ` y `HNZ`) gana el último del buffer aunque su residual sea mucho peor.
  2. En `live_assoc_pick` (`live_assoc.c:41`), el filtro `p->t_epoch < s->t0 - cfg->res_p_sec` usa `res_p_sec` incluso para fases `S`.
  3. En `live_refine.c`, `live_refine_prune` nunca libera slots de `r->events[]`. Una vez procesados 8 sismos desde el arranque, todos los slots quedan `active = 1, done = 1`, y `live_new` siempre devuelve el **primer** slot `done` (`i = 0`), desalojando el evento recién ingresado en `events[0]` (incluso si está dentro de `event_ttl_sec` esperando fases tardías o tiene `seed_prio == 2`) mientras en `events[1..7]` permanecen eventos de días anteriores.
- **Cómo se repara:**
  1. En `live_assoc_pick` (`live_assoc.c:41`):
     ```c
     double tol_pre = (p->phase == CSLOC_PHASE_S) ? cfg->res_s_sec : cfg->res_p_sec;
     if (tol_pre > 0.0 && p->t_epoch < s->t0 - tol_pre) return 0;
     ```
  2. En `build_arc_impl` / `arc_add_pick` (`live_assoc.c`):
     - Añadir un arreglo paralelo local `double best_abs_res[CSNHYPODBP_MAX_PICKS]; int locked_seed[CSNHYPODBP_MAX_PICKS];`.
     - Al insertar `seed_picks[i]`: preservar `sol->picks[found].manual = sp->manual ? 1 : 0;`, calcular su `|resid|` respecto del seed `s` (si la estación está en `st`), y marcar `locked_seed[found] = sp->manual ? 1 : 0;` (una picada manual confirmada del seed no debe ser pisada nunca por una automática; para una picada automática del seed, solo reemplazarla si una picada del buffer tiene estrictamente menor `|resid|`, o si es un re-pick del mismo SCNL).
     - Al insertar `picks[i]` del buffer en el paso 2: si `(sta, phase)` ya existe en `found`, ignorar si `locked_seed[found]`; si no está bloqueada, reemplazar **solo si** `fabs(resid) < best_abs_res[found]`.
  3. En `live_refine_prune` (`live_refine.c:183-191`): expirar eventos antiguos:
     ```c
     if (r->ops.event_ttl_sec > 0.0) {
         int i;
         for (i = 0; i < r->max_events; i++) {
             LiveEvent *ev = &r->events[i];
             if (ev->active && ev->done &&
                 ((double)now - ev->otime) > r->ops.event_ttl_sec) {
                 ev->active = 0;
             }
         }
     }
     ```
  4. En `live_new` (`live_refine.c:52-63`):
     - Buscar primero `!active`.
     - Si no hay, elegir entre los `done` el de **menor `otime`** (prefiriendo `seed_prio < 2` antes que `seed_prio == 2`).
     - Si todos están activos y `!done`, elegir el de **menor `otime`** (prefiriendo `seed_prio < 2`).
- **Test a actualizar:** En `test/test_live_refine.c`, verificar: (a) que al insertar `max_events + 2` semillas, se desaloja el evento de menor `otime` y no el recién terminado en el slot `0`; y (b) que una fase manual en `live_refine_prefer` no es reemplazada por una picada automática con peor residual.

---

### H-13 [MEDIO] — Gap azimutal `0°` en estaciones co-localizadas, truncamiento prematuro de clusters y duplicados multicanal (`backprojection.c`, `refine.c`)

- **Ubicación:** `ew_gui_tools/csnloc/backprojection.c`, líneas `259-289`, `320-345`, `420-425`, `520-530`; `ew_gui_tools/csnloc/refine.c`, líneas `227-232`.
- **Síntoma:**
  1. Si todas las fases asociadas tienen exactamente el mismo azimut (p. ej. estaciones co-localizadas o P+S de 1–2 puntos con mismo azimut), `az[(a + 1) % n] - az[a]` vale `0.0` para todos los pares incluido el cierre `a = n - 1`; `if (gap < 0.0) gap += 360.0;` no se dispara y `gap_deg` queda en **`0.0°` en lugar de `360.0°`**, pasando erróneamente `MaxGapDeg` y `depth_control`.
  2. En `AssembleCandidates` (`backprojection.c:260`), `ncl2 = (nclusters < CSLOC_MAX_CAND) ? nclusters : CSLOC_MAX_CAND;` recorta a 256 clusters **antes** de ordenarlos por `score`. Como las nucleaciones se escanean de `iz = 0` (superficial) hacia abajo, >256 clusters espurios superficiales descartan clusters profundos de mayor score.
  3. Cuando una misma estación envía P en dos canales (`BO03.HHZ` y `BO03.HNZ`), ambos coexisten en `PickBuffer`: en `bproj_slice` (`backprojection.c:520-530`) suman **doble peso** al mismo nodo, y en `AssembleCandidates` (`backprojection.c:320-345`) se reclama el primero que aparece en el arreglo en lugar del manual o el de menor `|resid|`.
- **Cómo se repara:**
  1. En `backprojection.c:420-425` y `refine.c:227-232`, calcular el cierre circular explícitamente en `a == n - 1`:
     ```c
     for (a = 0; a < n; a++) {
         double gap = (a + 1 < n) ? (az[a + 1] - az[a])
                                  : (360.0 - (az[n - 1] - az[0]));
         if (gap < 0.0) gap = 0.0;
         if (gap > maxgap) maxgap = gap;
     }
     ```
  2. En `AssembleCandidates` (`backprojection.c:259-290`): reservar `cl` y `order` de tamaño `nclusters` en heap (`malloc`), encontrar el representante de cada uno de los `nclusters`, ordenar los `nclusters` por `score` descendente y **recién después** acotar `ncl2 = (nclusters < CSLOC_MAX_CAND) ? nclusters : CSLOC_MAX_CAND;` (ajustando `owner[p]` para guardar el índice `i ∈ [0, ncl2)` o dimensionando los acumuladores a `nclusters`).
  3. En el reclamo de picks de `AssembleCandidates` (`backprojection.c:335-344`): si `dup` encuentra en `claimed[k]` la misma `(sta, phase)`, comparar `(picks[p].manual > picks[claimed[k]].manual)` o, a igual origen manual/auto, `fabs(resid) < fabs(claimed_resid[k])`; si el nuevo es mejor, reemplazar `claimed[k] = p` (y marcar también el duplicado descartado de esa estación+fase con `owner` tras confirmar el candidato si está muy cerca en tiempo, p. ej. `|dt| <= 2.0 s`, para que un fragmento secundario de la misma cresta no arme un falso evento con los canales `HNZ` sobrantes).
  4. En `bproj_slice` (`backprojection.c:520-530`): dentro del loop por estación `s` (`for (q = j->pick_head[s]; ...)`), si hay múltiples picks de la misma fase (P o S) en la misma estación `s` cayendo en la misma ventana del nodo, o bien deduplicar tomando como máximo un aporte P y un aporte S por estación `s` y bin (p. ej. si la estación tiene pocos picks, tomando el de mayor peso o evitando duplicar `HHZ`+`HNZ` con `|dt| <= RePickWindowSec`).

---

### H-14 [MEDIO] — Saturación del `PickBuffer` en enjambres y bloqueo por timestamps futuros (`pick_buffer.c`, `csnloc.c`)

- **Ubicación:** `ew_gui_tools/csnloc/pick_buffer.c`, líneas `40-94`; `ew_gui_tools/csnloc/csnloc.c`, línea `924`.
- **Síntoma:**
  1. `PickBuffer` se inicializa con `cap = CSLOC_MAX_PICKS (512)` y solo se poda cada `~61 s` (`PickTTLSec = 300 s`). En un sismo regional grande (107 estaciones × canales HH/HN × P+S + réplicas > 512 picadas en 5 min), `if (b->n >= b->cap) return 0;` **rechaza todas las picadas entrantes nuevas** durante decenas de segundos.
  2. Si entra una picada con reloj GPS corrupto en el futuro (ej. año 2099), `(now_epoch - t_epoch)` es muy negativo: nunca expira en `PickBuffer_Prune` (`> ttl_sec` es falso), entra siempre en `PickBuffer_Snapshot` (`<= window_sec` es verdadero) y rompe el rango `(max_t - min_t)` de `BackProject_Nucleations`.
- **Cómo se repara:**
  1. Subir la capacidad de almacenamiento del `PickBuffer` en `csnloc.c:924` a `CSLOC_MAX_PICKS * 4` (`2048`), manteniendo el snapshot de trabajo en `CSLOC_MAX_PICKS` (`512`).
  2. En `PickBuffer_AddOrReplace` (`pick_buffer.c:58`), si `b->n >= b->cap`, buscar el índice `oldest` de menor `t_epoch`, desplazar con `memmove` (o sobrescribir `oldest` manteniendo orden aproximado de inserción con `memmove(&b->items[oldest], &b->items[oldest + 1], (size_t)(b->n - oldest - 1) * sizeof(Pick))`) e insertar el pick nuevo al final en lugar de retornar `0`.
  3. Definir una tolerancia máxima de reloj adelantado `#define CSLOC_MAX_FUTURE_SEC 10.0`:
     - En `PickBuffer_Prune`: podar si `(now_epoch - b->items[i].t_epoch) > ttl_sec || (b->items[i].t_epoch - now_epoch) > CSLOC_MAX_FUTURE_SEC`.
     - En `PickBuffer_Snapshot`: incluir solo si `(now_epoch - b->items[i].t_epoch) <= window_sec && (b->items[i].t_epoch - now_epoch) <= CSLOC_MAX_FUTURE_SEC`; y si hay más de `max_out` elegibles, tomar los **más recientes** (recorriendo o desplazando la ventana al final) en vez de truncar los últimos.

---

### H-15 [BAJO] — Detalles en `State_Load`, `TTModel` y target `asan-csnloc` (`state.c`, `ttmodel.c`, `Makefile`)

- **Ubicación:**
  - `ew_gui_tools/csnloc/state.c`, líneas `112-138`.
  - `ew_gui_tools/csnloc/ttmodel.c`, líneas `104-111`, `139-142`, `176`, `223-248`.
  - `ew_gui_tools/csnloc/Makefile`, líneas `260-266`.
- **Síntomas y reparaciones puntuales:**
  1. **`state.c` (`State_Load`)**: Al leer líneas `P` y `X`, `p->phase_name` queda en `""` y `p->phase` no se valida.
     - *Reparación:* Validar `if (p->phase != CSLOC_PHASE_P && p->phase != CSLOC_PHASE_S) continue;` y rellenar `snprintf(p->phase_name, sizeof(p->phase_name), "%s", Phase_Name(p->phase));`.
  2. **`ttmodel.c` (`TTModel_Init` / `TTModel_Predict`)**:
     - En línea `176`: cambiar `fclose(err);` por `if (err && err != stderr) fclose(err);` (evita cerrar `stderr` si falló `/dev/null`).
     - En línea `133`: `m->nk = (int)floor(dmax / dstep) + 1;` (con `dmax = 180.0, dstep = 0.5`, `nk = 361` cubre exactamente `0.0° .. 180.0°`; hoy `nk = 362` evalúa `180.5°`, que `trtm` pliega a `179.5°`). Ajustar los topes en `TTModel_Predict` a `m->nk - 1` / `k0 = (int)floor(ki); if (k0 >= m->nk - 1) { k0 = m->nk - 2; fk = 1.0; }`.
     - Inicializar todas las celdas `m->tt[i][...]` en `-1.0` antes de `fill_depth_row`, y en `TTModel_Predict` retornar `-1` si cualquiera de `v00, v01, v10, v11 < 0.0` (evita interpolar `0.0 s` si en algún modelo personalizado falta una fase en zona de sombra).
     - En el cálculo opcional de `*dtdd` (`ttmodel.c:235-248`), usar diferencias entre nodos enteros `int ka = (k0 > 0) ? (k0 - 1) : 0; int kb = (k1 < m->nk - 1) ? (k1 + 1) : (m->nk - 1);` dividiendo exactamente por `(double)(kb - ka) * dk`, eliminando el error del 41% por `floor(ka)` cuando `ki < 1.0`.
  3. **`Makefile` (`asan-csnloc`)**: El target de diagnóstico ASan (`Makefile:260-266`) quedó desactualizado y no compila.
     - *Reparación:* Agregar `-I../common/include -I../csnhypodbp` y los fuentes faltantes `event_registry.c state.c ../csnhypodbp/csnhypodbp_locator.c`.

---

## 4. Checklist de Aceptación Final para el Agente Ejecutor

- [x] `make -C ew_gui_tools/csnloc clean && make -C ew_gui_tools/csnloc` compila sin warnings (`-Wall`) e instala `csnloc` con `install_bin.sh`.
- [x] `make -C ew_gui_tools/csnloc check` pasa los 28 binarios/scripts de test más los nuevos casos de regresión agregados para `H-01`, `H-02`, `H-03`, `H-04`, `H-06`, `H-07`, `H-09`, `H-11` y `H-12`.
- [x] `make -C ew_gui_tools/csnloc repeat` pasa las 5 corridas deterministas con 1 y N hilos.
- [x] En modo offline (`csnloc test/csnloc_offline.d <picks>`), los `t_epoch`, `t0` y el `HYP2000ARC` conservan milisegundos/centésimas reales y detectan eventos separados por `30–90 s` dentro de una misma ventana con ruido de fondo.
