# Auditoría y Plan de Reparación: Refinadores `nlloc_ring` y `hyp2000_ring`

Este documento detalla los hallazgos de la auditoría de código sobre los dos módulos refinadores de localización hipocentral (`ew_gui_tools/nlloc_ring` y `ew_gui_tools/hyp2000_ring`) y los objetos compartidos que ambos enlazan directamente en sus `Makefile` (`csnloc/live_refine.{h,c}`, `csnloc/live_assoc.{h,c}`, `csnloc/live_check.c`, `csnhypodbp/csnhypodbp_group.{h,c}` y `common/include/ewgui/arc_layout.h`).

Cada hallazgo incluye **ubicación exacta**, **causa raíz demostrada**, **síntoma en operación (vivo y GUI/offline)**, **receta de reparación con código exacto** y **criterio de verificación**, pensado para que cualquier agente ejecutor pueda implementarlo paso a paso sin ambigüedades.

---

## 1. Resumen Ejecutivo y Matriz de Prioridades

La arquitectura general de ambos módulos (ejecución del motor en proceso hijo con `fork()` para aislar `exit()`/`STOP`, normalización del ARC Y2000 con layout `$1` de 197/114 bytes, motor vivo unificado `live_refine` con poda iterativa y asociación por tiempo de viaje) es sólida. Sin embargo, **existen 3 bugs críticos de corrupción/pérdida de datos sismológicos**, **4 defectos altos de operación en tiempo real/GUI** y **4 mejoras medias/optimizaciones** en la frontera entre los motores (`NLLoc` / `HYPOINVERSE`) y el formato `TYPE_HYP2000ARC`.

| ID | Severidad | Módulo(s) | Archivos principales | Resumen del problema |
|---|---|---|---|---|
| **H-01** | **CRÍTICA** | `nlloc_ring` | `nlloc_ring.c`, `nlloc/NLLocLib.c` | **Pérdida total del 100 % de las fases S (y sus residuales)** en el ARC de salida de `nlloc_ring` por cómo `WriteHypoInverseArchive` empaqueta/omite las S y cómo `arc_rewrite_id` / `csnhypodbp_parse_solution` leen 1 fase por línea. |
| **H-02** | **CRÍTICA** | `hyp2000_ring`, `nlloc_ring` | `hyp2000_ring.c`, `nlloc_ring.c` | **Corrupción de ~95 s en el timestamp de picadas** cuando `t_pick` supera `100.00 s` desde el inicio del minuto de `otime` (`KP(K) >= 10000` o `< 0`): `"105.34"` se trunca a `"105.3"` y `ymdhms_to_epoch` lee `10.05 s`. |
| **H-03** | **CRÍTICA** | `nlloc_ring`, compartido | `nlloc_ring.c`, `csnhypodbp_group.c` | **Corrupción/truncamiento de segundos del `origin_time` (`< 10.00 s`)** en `nlloc_ring` (pierde centésimas entre `1..9.99 s` y suma hasta `+6.9 s` entre `0.01..0.99 s`) + falta redondeo previo de `sol->otime` en `csnhypodbp_arc_build` cuando `frac >= 0.995`. |
| **H-04** | **ALTA** | Compartido (`live_assoc`) | `live_assoc.c`, `live_refine.c` | **Las picadas manuales de una solución confirmada (`HYPO_RING_REF2`) NO quedan protegidas**: `csnhypodbp_parse_solution` deja `pk->manual = 0` siempre, por lo que `locked_manual` nunca se activa y picks automáticos de `PICK_RING` pisan las fases del analista. |
| **H-05** | **ALTA** | `nlloc_ring`, `hyp2000_ring` | `nlloc_ring.c`, `hyp2000_ring.c` | **Cuello de botella de 5 picks/s en `PICK_RING` y pérdida de mensajes `GET_MISS*`**: el bucle vivo lee 1 solo mensaje por vuelta antes de `sleep_ew(200)` y descarta mensajes válidos devueltos con `GET_MISS`/`GET_NOTRACK`; además, corridas 3D largas (> 30 s) bloquean el `Heartbeat`. |
| **H-06** | **ALTA** | `nlloc_ring` | `nlloc_ring.c` | **Filtro `MaxRMS`/`MinPhases` aplicado al header de ENTRADA** en `locate_arc()`: impide localizar desde la GUI (`locate`) eventos cuya solución semilla previa tenía `rms > MaxRMS` o `nhead` desactualizado. |
| **H-07** | **ALTA** | `hyp2000_ring` | `hyp2000_ring.c` | **Gestión defectuosa de `ConfRing` / `PickRegion` y `max_events = 8`**: falta `k_its("ConfRing")` en `read_config()`, `PickKey`/`ConfKey` inician en `0` en vez de `-1`, fugas de `tport_attach` al degradar `LiveUsage=0`, y tope de solo 8 eventos vivos (vs 64 en `nlloc_ring`). |
| **H-08** | **MEDIA** | `nlloc_ring`, `hyp2000_ring` | `nlloc_ring.c`, `hyp2000_ring.c` | **Colisión de archivos en `WorkDir`** al correr modo offline por CLI mientras el demonio vivo está activo + **acumulación infinita de archivos `ev.<fecha>.grid0.loc.*`** en `WorkDir/loc/` de `nlloc_ring`. |
| **H-09** | **MEDIA** | `hyp2000_ring` | `hyp2000_ring.c`, `hypoinv_wrapper.f90` | **Truncamiento silencioso a 80 chars** de `@CommandFile` en Fortran (`STRLEN = 80` / `INST*80`) cuando se pasan rutas absolutas largas, y descarte silencioso del código de error `ret` de `LOC` (`-12..-95`). |
| **H-10** | **MEDIA / OPT** | `nlloc_ring`, `hyp2000_ring` | `nlloc_ring.c`, `hyp2000_ring.c` | **Detalles de modelado y rendimiento**: (a) bloque de recentrado Z en `build_control` es álgebra muerta (`z0 = z0`), (b) `LocGridKm` / `LocSearch` inconsistentes con `g_use_global_grid`, (c) `write_obs` ignora pesos `LPWT`/`LSWT` y usa `GAU 0.1` fijo para P y S, (d) `band_covers` repite ~180 `access()` en `/mnt/d` por evento, `MAX_STA=128` < 137 estaciones, y `dt_ms` siempre loguea `0`. |

---

## 2. Detalle de Hallazgos y Recetas de Reparación

---

### H-01 [CRÍTICA] — `nlloc_ring`: Pérdida total de las fases S y sus residuales en el ARC de salida

#### Archivos y líneas
- `ew_gui_tools/nlloc_ring/nlloc/NLLocLib.c:13126-13269` (`WriteHypoInverseArchive`)
- `ew_gui_tools/nlloc_ring/nlloc_ring.c:370-473` (`arc_rewrite_id`) y `842-898` (`locate_arc`)
- Consumidor afectado: `ew_gui_tools/csnhypodbp/csnhypodbp_group.c:178-219` (`csnhypodbp_parse_solution`) y `ew_gui_tools/csnloc/live_assoc.c:268-311` (`live_prune_arc`)

#### Causa raíz
`nlloc_ring` obtiene la solución de NLLoc leyendo `<OutRoot>.sum.grid0.loc.arc`, generado por `WriteHypoInverseArchive()` en `NLLocLib.c:13126-13269`. Ese escritor tiene tres incompatibilidades graves con el contrato ARC del proyecto:

1. **Descarta toda estación que solo tenga fase S (sin P)**:
   En `NLLocLib.c:13130`:
   ```c
   if (!IsPhaseID(parr->phase, "P"))
       continue;
   ```
   Si una estación solo aporta una picada `S`, NLLoc la usa en el octree (`phypo->nreadings` la cuenta), pero **jamás la escribe en el `.arc`**.
2. **Descarta la S si `qsort` por distancia ordena `S` antes que `P` en la misma estación**:
   `NLLocLib.c:668` ordena `Arrival[]` con `SortArrivalsDist` (`qsort` por distancia epicentral). Como `P` y `S` de la misma estación tienen idéntica distancia, el desempate de `qsort` no está garantizado: si `S` queda en `narr` y `P` en `narr + 1`, `S` salta por el `continue` y `P` mira `narr + 2` (otra estación) ⇒ `psarr = NULL` y la `S` también se pierde.
3. **Cuando `psarr != NULL`, empaqueta P y S en una sola tarjeta `P` (`p[14] == 'P'`) y con minuto erróneo**:
   - Escribe la P en cols. 30–38 (0-based `29..37`) y la S en cols. 42–54 (0-based `41..53`) de **esa misma línea**, e imprime `100.0 * psarr->sec` (`NLLocLib.c:13238`) sin sumar `60.0 * (psarr->min - parr->min)` respecto al minuto `parr->min` de la línea.
   - A continuación, `arc_rewrite_id()` en `nlloc_ring.c:417-458` emite **una sola línea** con `line[14] == 'P'` y rescata solo el SCNL de `'P'` (`HHZ`), perdiendo el canal horizontal (`HHE`/`HHN`) de la `S`.
   - Finalmente, `csnhypodbp_parse_solution()` (`csnhypodbp_group.c:179`) lee **una fase por línea** según `family(p[14])`. Como todas las líneas del ARC de `nlloc_ring` tienen `p[14] == 'P'`, **el parser extrae 0 fases S**.

#### Síntoma
- En la GUI (`csnhypodbp` / `csnhypodbpQT`), tras ejecutar `locate` con `nlloc_ring`, **todos los residuales de fases S quedan vacíos** en la tabla de *Ondas/picking*.
- En `hypodb_ingest` y al pulsar `Confirm`, los orígenes de `nlloc_ring` se guardan en PostgreSQL **sin ninguna picada S** en la tabla `pick`.
- En modo vivo (`live_usage=1`), si la 1.ª iteración falla `live_check_arc`, `live_prune_arc()` (`live_assoc.c:288-298`) busca cada fase de entrada en `so.picks`; al no existir ninguna `S` en `so.picks`, **poda el 100 % de las fases S en la primera iteración**. Y si la solución es válida, `ev->seed = refined` (`live_refine.c:385`) borra todas las `S` del seed para los siguientes ticks.

#### Cómo se repara
No dependas de `WriteHypoInverseArchive()` de NLLoc. `NLLoc()` ya soporta devolver la estructura `LocNode` en memoria (`return_locations = 1`, `NLLoc1.c:91-96` y `NLLocLib.c:801-808`) con `HypoDesc *phypo` y el arreglo completo `ArrivalDesc *parrivals` (`narrivals` elementos, cada uno con fecha/hora exacta, fase `"P"`/`"S"`, `residual` y `weight`).

1. **Crear un puente aislado `ew_gui_tools/nlloc_ring/nlloc_bridge.h` y `nlloc_bridge.c`** (compilado con `-Inlloc/include -I../csnhypodbp -I../common/include`, **sin** incluir `earthworm.h` para evitar colisiones de macros como `PI`, `RAD`, `MAXLINE` entre EarthWorm y `GridLib.h`):
   - `nlloc_bridge.h`:
     ```c
     #ifndef NLLOC_BRIDGE_H
     #define NLLOC_BRIDGE_H
     #include <stddef.h>

     /* Ejecuta NLLoc(ctl) con return_locations=1 y construye un ARC Y2000
      * canonico (1 linea por fase P y 1 linea por fase S, con residuales y
      * SCNL rescatados de arc_in) en `out_arc_path`.
      * Devuelve 0 en exito, <0 si NLLoc fallo o aborto/rechazo la solucion. */
     int nlloc_run_and_write_arc(const char *ctl_path,
                                 const char *arc_in, int in_len,
                                 const char *out_arc_path);
     #endif
     ```
   - En `nlloc_bridge.c`:
     - Incluir `"GridLib.h"`, `"phaseloclist.h"`, `"../csnhypodbp/csnhypodbp_group.h"`.
     - Declarar `extern int NLLoc(...);`.
     - Llamar `LocNode *head = NULL; int rc = NLLoc("nlloc_ring", (char *)ctl_path, NULL, -1, NULL, -1, 1, 0, 0, &head);`.
     - Comprobar `rc == 0 && head != NULL && head->plocation != NULL && head->plocation->phypo != NULL`.
     - Sea `HypoDesc *h = head->plocation->phypo;`:
       - Rechazar explícitamente soluciones abortadas/rechazadas por NLLoc:
         ```c
         if (strncmp(h->locStat, "ABORTED", 7) == 0 ||
             strncmp(h->locStat, "REJECTED", 8) == 0) {
             freeLocList(head, 1);
             return -2;
         }
         ```
       - Convertir `(h->year, h->month, h->day, h->hour, h->min, h->sec)` a `sol.otime` usando `timegm(&tm) + h->sec` (descomponiendo `int isec = (int)floor(h->sec); double frac = h->sec - isec; tm.tm_sec = isec;`).
       - Asignar `sol.lat = h->dlat; sol.lon = h->dlong; sol.depth = h->depth; sol.rms = h->rms; sol.gap = (int)floor(h->gap + 0.5); sol.nph = h->nreadings;`.
       - Recorrer `i = 0 .. head->plocation->narrivals - 1`:
         - `ArrivalDesc *a = &head->plocation->parrivals[i];`
         - Ignorar si `a->flag_ignore` o si `a->phase[0]` no es `'P'`/`'p'` ni `'S'`/`'s'`.
         - Llenar `CsnhypodbpPick *pk = &sol.picks[sol.npicks++]`:
           - `pk->phase = (a->phase[0] == 'S' || a->phase[0] == 's') ? 'S' : 'P';`
           - `snprintf(pk->sta, sizeof(pk->sta), "%.5s", a->label);` (recortando espacios finales).
           - Rescatar `net`, `chan`, `loc` del `arc_in` buscando `(pk->sta, pk->phase)` (de modo que la `P` conserve `HHZ` y la `S` conserve `HHE`/`HHN`).
           - Calcular `pk->t_pick` desde `(a->year, a->month, a->day, a->hour, a->min, a->sec)` con `timegm`.
           - `pk->residual = (isfinite(a->residual) && fabs(a->residual) < 99.9) ? a->residual : NAN;`
           - `pk->weight = a->weight;`
       - Serializar con `csnhypodbp_arc_build(&sol, 0, buf, sizeof(buf))` y escribir `buf` en `out_arc_path`; llamar `freeLocList(head, 1)`.
2. **En `nlloc_ring.c:856`**: en el hijo `if (pid == 0)`, llamar `int rc = nlloc_run_and_write_arc(ctl, arc_in, in_len, arcname); _exit(rc == 0 ? 0 : 2);`. `arc_rewrite_id()` seguirá copiando `qid`, `version`, `manual` y `g_sel_model` sin cambios en el contrato externo.
3. **Añadir `nlloc_bridge.o` al `Makefile` de `nlloc_ring`**.

#### Verificación
- Crear un test unitario/offline con un ARC que tenga 4 fases `P` (`HHZ`), 3 fases `S` en las mismas estaciones (`HHE`/`HHN`) y 1 fase `S` en una estación **sin P**: verificar con `csnhypodbp_parse_solution()` sobre el ARC de salida de `nlloc_ring` que `sol.npicks == 8`, que las 4 `S` están presentes con `chan` horizontal (`HHE`/`HHN`) y `!isnan(pk->residual)`.

---

### H-02 [CRÍTICA] — `hyp2000_ring` y `nlloc_ring`: Corrupción de ~95 s en el timestamp de picadas cuando `KP(K) >= 10000` o `< 0`

#### Archivos y líneas
- `ew_gui_tools/hyp2000_ring/hyp2000_ring.c:348-358` (`arc_rewrite_id`)
- `ew_gui_tools/nlloc_ring/nlloc_ring.c:421-430` (`arc_rewrite_id`)
- Interacción directa con `ew_gui_tools/csnhypodbp/csnhypodbp_group.c:77-83` (`ymdhms_to_epoch`)

#### Causa raíz
En el formato Y2000 Archive de HYPOINVERSE (`hylst.for:875-885`), **todas** las tarjetas de fase llevan en `cols 18..29` (0-based `17..28`) el minuto del **tiempo de origen** (`KYEAR2, KMONTH, KDAY, KHOUR, KMIN`), y en `cols 30..34` (0-based `29..33`, `I5`) llevan `KP(K)` = **centésimas de segundo relativas a `KMIN`** (y para S, `KS(K)` en `cols 42..46`, 0-based `41..45`).

Cuando una picada ocurre `>= 100.00 s` después del inicio de `KMIN` — p. ej. `otime = 12:00:55.00` y una fase S llega `50.34 s` después (`12:01:45.34`, apenas ~170 km de distancia epicentral; o cualquier S a `> 350 km` incluso con `sec(otime) = 00`) — HYPOINVERSE escribe `KP(K) = 10534` (`"20260101120010534"`).

Ambos `arc_rewrite_id()` ejecutan:
```c
char sec[6], buf[8];
memcpy(sec, line + 29, 5); sec[5] = '\0';
if (!strchr(sec, '.')) {
    int cs = atoi(sec);
    snprintf(buf, sizeof(buf), "%05.2f", cs / 100.0);
    memcpy(line + 29, buf, 5);
}
```
1. Para `cs = 10534`, `snprintf` escribe `"105.34"` (6 chars) y `memcpy(line + 29, buf, 5)` copia solo **`"105.3"`**, dejando `"202601011200105.3"`.
2. Cuando `ymdhms_to_epoch()` (`csnhypodbp_group.c:78-83`) parsea `"202601011200105.3"`:
   - Lee `s[12..13] = "10"` ⇒ `sec = 10.0`.
   - Como `s[14]` es `'5'` (no `'.'`), entra al `else if` y lee `s[14..15] = "5."` ⇒ `+0.05 s`.
   - Resultado: **`12:00:10.05` en vez de `12:01:45.34` (¡error de −95.29 s, anterior al propio `origin_time`!)**.
3. Si `cs < 0` (el origen refinado avanzó al minuto siguiente respecto de una estación cercana en `:59.8`, p. ej. `KP(K) = -20`), `snprintf` escribe `"-0.20"`, y `digits_at(ts, 17)` en `csnhypodbp_group.c:27` **rechaza y descarta la línea de fase completa** porque `'-'` no es dígito.
4. Además, en las tarjetas `S` de `hyp2000_ring`, `line + 41..45` (`KS(K)`) quedaba sin normalizar en formato entero `I5`.

#### Síntoma
- Picadas P/S válidas de estaciones a >150–350 km aparecen en la BD (`hypodb_ingest`) con tiempo de llegada anterior al tiempo de origen, o desaparecen (si `KP(K) < 0`), y en la GUI pierden el emparejamiento con la picada de la estación (`|t_arc - t_pick| ≈ 95 s > tol`), dejando sin residual la tabla de *Ondas* o impidiendo la agrupación por firma de picadas.

#### Cómo se repara
Reemplazar esos 7 renglones en `arc_rewrite_id()` (o en un helper común en `common/include/ewgui/arc_layout.h` / función estática en ambos módulos) por una normalización con acarreo real de calendario usando `timegm`/`gmtime_r`:

```c
/* Normaliza YYYYMMDDHHMM + centesimas I5 (en line+17..33, y S en line+41..45)
 * a fecha/hora UTC canonica con 00.00 <= SS.ss < 60.00. */
static void arc_normalize_phase_time(char *line)
{
    char sec[6], b[8], out[20];
    struct tm t, out_tm;
    time_t base_min, full_sec;
    long total_cs, rem_cs;

    memcpy(sec, line + 29, 5);
    sec[5] = '\0';
    if (strchr(sec, '.')) return; /* ya esta en SS.ss */

    memset(&t, 0, sizeof(t));
    memcpy(b, line + 17, 4); b[4] = '\0'; t.tm_year = atoi(b) - 1900;
    memcpy(b, line + 21, 2); b[2] = '\0'; t.tm_mon  = atoi(b) - 1;
    memcpy(b, line + 23, 2); b[2] = '\0'; t.tm_mday = atoi(b);
    memcpy(b, line + 25, 2); b[2] = '\0'; t.tm_hour = atoi(b);
    memcpy(b, line + 27, 2); b[2] = '\0'; t.tm_min  = atoi(b);
    if (t.tm_year < 0) return;

    base_min = timegm(&t);
    total_cs = (long)base_min * 100L + strtol(sec, NULL, 10);
    full_sec = (time_t)(total_cs / 100L);
    rem_cs   = total_cs % 100L;
    if (rem_cs < 0) { full_sec -= 1; rem_cs += 100L; }

    if (!gmtime_r(&full_sec, &out_tm)) return;
    snprintf(out, sizeof(out), "%04d%02d%02d%02d%02d%02d.%02ld",
             out_tm.tm_year + 1900, out_tm.tm_mon + 1, out_tm.tm_mday,
             out_tm.tm_hour, out_tm.tm_min, out_tm.tm_sec, rem_cs);
    memcpy(line + 17, out, 17);

    /* Si es una tarjeta S (line[14] == 'S'), mantener cols 41..45 coherentes
     * en formato SS.ss respecto del nuevo minuto de la tarjeta. */
    if (line[14] == 'S') {
        memcpy(line + 41, out + 12, 5);
    }
}
```

#### Verificación
- Añadir test unitario que pase líneas de fase con `20260101235910534` (`+105.34 s` cruzando medianoche) y `202601020000  -25` (`-0.25 s` cruzando medianoche hacia atrás) por `arc_rewrite_id` y verifique que `csnhypodbp_parse_solution` recupera exactamente `2026-01-02 00:00:45.34` y `2026-01-01 23:59:59.75`.

---

### H-03 [CRÍTICA] — `nlloc_ring` y `csnhypodbp_arc_build`: Corrupción de segundos en `origin_time` (`< 10.00 s` en NLLoc y `frac >= 0.995` en `csnhypodbp_arc_build`)

#### Archivos y líneas
- `ew_gui_tools/nlloc_ring/nlloc/NLLocLib.c:12960-12967`
- `ew_gui_tools/nlloc_ring/nlloc_ring.c:396-411` (`arc_rewrite_id`)
- `ew_gui_tools/csnhypodbp/csnhypodbp_group.c:77-91` (`ymdhms_to_epoch`) y `534-541` (`csnhypodbp_arc_build`)

#### Causa raíz
Hay dos defectos complementarios en la escritura/lectura de los segundos del header (línea 1, `cols 1..16`, 0-based `0..15`):

1. **Segundos `< 10.00 s` en cabeceras generadas por NLLoc (`NLLocLib.c:12960`)**:
   NLLoc formatea `100.0 * phypo->sec` con `%4.0lf` (relleno con espacios a la izquierda):
   - Para `phypo->sec = 6.72 s` escribe `" 672"` en `s[12..15]`. En `ymdhms_to_epoch()` (`csnhypodbp_group.c:84-91`), como `s[12] == ' '`, entra al `else`, lee **únicamente el primer dígito** (`'6'`) y hace `break` ⇒ devuelve **`6.00 s`** (pierde `.72 s`).
   - Para `phypo->sec = 0.72 s` escribe `"  72"` (`s[14]='7', s[15]='2'`). El mismo bucle encuentra `'7'` y devuelve **`7.00 s` en vez de `0.72 s` (+6.28 s de error en `otime`)**.
   - Para `phypo->sec = 0.07 s` escribe `"   7"` ⇒ devuelve **`7.00 s` en vez de `0.07 s` (+6.93 s de error)**.
   - Además, `lat_min*100` (`19..22`) y `lon_min*100` (`27..30`) también usan `%4.0lf` y pueden redondear a `"6000"` cuando los minutos son `>= 59.995'`.
2. **Desborde `"100"` centésimas en `csnhypodbp_arc_build()` (`csnhypodbp_group.c:534-541`)**:
   En las fases (línea 581), `csnhypodbp_arc_build()` redondea el epoch al centésimo **antes** de `gmtime` para evitar `60.00`. Pero en el header (líneas 534–540) **no lo hace**:
   ```c
   sec = (time_t)sol->otime;
   frac = sol->otime - (double)sec;
   tm = gmtime(&sec);
   snprintf(t, sizeof(t), "%04d%02d%02d%02d%02d%02d%02d",
            ..., (int)tm->tm_sec, (int)(frac * 100.0 + 0.5));
   ```
   Cuando `frac >= 0.995` (1 de cada 200 soluciones, p. ej. `59.996 s`), `(int)(frac * 100.0 + 0.5)` produce **`100`** (3 dígitos), desplazando la cadena a 17 caracteres (`...59100`) y `memcpy(hdr, t, 16)` escribe `...5910` (**`59.10 s` en vez de `00.00 s` del minuto siguiente**, error de −0.90 s). El mismo patrón sin acarreo ocurre en `lat` (línea 545) y `lon` (línea 551) cuando `(a - d) * 6000.0 + 0.5 >= 6000`.

#### Síntoma
- El ~16.7 % de los eventos refinados por `nlloc_ring` (`sec(otime) < 10 s`) sufren saltos de hasta +6.9 s o pérdida de centésimas en su tiempo de origen.
- 1 de cada 200 ARCs construidos por `live_assoc` (`csnhypodbp_arc_build`) corrompe el segundo del `origin_time` en −0.90 s.

#### Cómo se repara
1. **En `csnhypodbp_group.c` (`csnhypodbp_arc_build`, líneas 534–553)**:
   - Redondear `otime` al centésimo antes de descomponer con `gmtime_r`:
     ```c
     double ot = floor(sol->otime * 100.0 + 0.5) / 100.0;
     sec = (time_t)floor(ot);
     frac = ot - (double)sec;
     ```
   - En latitud y longitud, convertir primero a centésimas de minuto enteras con acarreo al grado:
     ```c
     int total_cmin = (int)floor(fabs(sol->lat) * 6000.0 + 0.5);
     int d = total_cmin / 6000;
     int cm = total_cmin % 6000;
     snprintf(t, sizeof(t), "%02d%c%04d", d, sol->lat < 0 ? 'S' : 'N', cm);
     ```
     (y análogo con `%03d%c%04d` para `sol->lon`).
2. **En `csnhypodbp_group.c` (`ymdhms_to_epoch`, líneas 84–91)** (defensa al leer ARCs crudos de NLLoc):
   - Si `s[12] == ' '` y `s[14] != '.'`, interpretar el campo `s[12..15]` de 4 chars como centésimas enteras `atoi(b) / 100.0` cuando `s[15]` es dígito:
     ```c
     memcpy(b, s + 12, 4); b[4] = '\0';
     sec = atof(b) / 100.0;
     ```
3. **Al implementar H-01**, el header de `nlloc_ring` pasa a generarse con `csnhypodbp_arc_build()`, quedando siempre relleno con ceros `%04d%02d%02d%02d%02d%02d%02d`. Como defensa adicional en `arc_rewrite_id` de `nlloc_ring.c`, si `line[12] == ' '` normalizar `line[0..15]` con el mismo acarreo de `timegm` + centésimas.

#### Verificación
- Test en C que verifique ida y vuelta `csnhypodbp_arc_build` → `csnhypodbp_parse_solution` para `otime` con `.00`, `.07`, `.72`, `6.72`, `59.996`, `lat = -33.99999` y un header crudo NLLoc `"202605011200  72..."` ⇒ `fabs(parsed.otime - expected) < 1e-3`.

---

### H-04 [ALTA] — Motor vivo compartido (`live_assoc.c`): Las picadas de una solución confirmada (`HYPO_RING_REF2`) no quedan protegidas frente a `PICK_RING`

#### Archivos y líneas
- `ew_gui_tools/csnloc/live_assoc.c:106-138, 190-212`
- `ew_gui_tools/csnloc/live_refine.c:158-184, 225-242`
- `ew_gui_tools/csnhypodbp/csnhypodbp_group.c:185-217` (`csnhypodbp_parse_solution`)

#### Causa raíz
En `live_assoc.c:105-107` y `189`, el diseño declara:
> *"Una fase manual del seed (`locked_manual`) no es pisada nunca por una automatica... Las picadas manuales del seed quedan protegidas."*

Sin embargo, el formato `TYPE_HYP2000ARC` **no tiene columna manual/automática por fase** (solo el byte 174 de la línea 1 para toda la solución). Por ello, `csnhypodbp_parse_solution()` deja `pk->manual = 0` en **todas** las entradas de `sol.picks[]`.

Cuando el analista confirma una solución en la GUI, llega por `HYPO_RING_REF2` a `live_refine_prefer()` (`live_refine.c:158`), que guarda `ev->seed = sol` y `ev->seed_prio = 2`. En el siguiente `live_refine_tick()`, `build_arc_impl()` (`live_assoc.c:196-198`) pasa `sp->manual ? 1 : 0` ⇒ **`0` para todas las fases**. Acto seguido (`live_assoc.c:202-212`), recorre `r->picks` (`PICK_RING`) y compara residuales contra **IASP91 1D** (`TTModel_Predict`): si un pick automático de `PICK_RING` en la misma `(estación, fase)` tiene menor residual respecto de IASP91 que la picada manual del analista (localizada en Potin 3D), **`arc_add_pick` sobrescribe la picada confirmada por el analista**.

#### Síntoma
- Si llega una picada tardía a `PICK_RING` después de que el analista confirmó un evento (`Confirm`), la reapertura viva de `hyp2000_ring` / `nlloc_ring` puede reemplazar tiempos picados a mano en la solución confirmada por picks automáticos del buffer.

#### Cómo se repara
1. En `live_refine.c:225` (`live_build`), si `ev->seed_prio >= 2 || ev->seed.manual`, marcar las fases de la semilla como bloqueadas antes de construir el ARC (o añadir `int lock_seed_picks` a `LiveSeed`):
   ```c
   s.lock_seed = (ev->seed_prio >= 2 || ev->seed.manual) ? 1 : 0;
   ```
2. En `live_assoc.c:198` (`build_arc_impl`), pasar `(sp->manual || s->lock_seed) ? 1 : 0` a `arc_add_pick()`. Así, cuando la semilla proviene de `ConfRing` o lleva marca manual `'M'` en el byte 174, `PICK_RING` **solo puede añadir estaciones/fases nuevas** no presentes en la confirmación, sin pisar ninguna fase revisada.

#### Verificación
- Añadir un caso en `hyp2000_ring/test/test_live_assoc.c`: alimentar `live_refine_prefer` con un ARC confirmado (`byte 174 = 'M'`) cuya picada P en `STA1` difiere `0.8 s` de IASP91, inyectar un pick automático en `STA1` con residual `0.05 s` y otro en `STA2` nueva, correr `live_refine_tick` y verificar que el ARC enviado a `ops.locate` conserva el tiempo exacto del analista en `STA1` y agrega `STA2`.

---

### H-05 [ALTA] — `nlloc_ring` y `hyp2000_ring`: Drenado lento de `PICK_RING` (máx. 5 picks/s), descarte de `GET_MISS*` y bloqueo del `Heartbeat` en corridas largas

#### Archivos y líneas
- `ew_gui_tools/nlloc_ring/nlloc_ring.c:848-870, 1206-1256`
- `ew_gui_tools/hyp2000_ring/hyp2000_ring.c:488-508, 799-855`

#### Causa raíz
1. **Lectura de 1 mensaje por iteración + `sleep_ew(200)` fijo**:
   Ambos bucles principales hacen un único `if (tport_getmsg(&PickRegion, ...) == GET_OK)` seguido de `sleep_ew(200)`. Eso limita la lectura a **5 picadas/segundo**. En un sismo regional con >100 estaciones (más ruido de fondo), `pick_FP` + `pickS` emiten decenas de picadas por segundo; y tras una corrida de `NLLoc` (que puede tardar 10–30 s), el módulo tarda decenas de segundos adicionales en drenar la cola, ejecutando recálculos con picadas incompletas o sufriendo sobreescritura del anillo.
2. **Descarte de mensajes válidos cuando `tport_getmsg` devuelve `GET_MISS*` / `GET_NOTRACK`**:
   En `transport.h` de EarthWorm, `GET_MISS`, `GET_MISS_LAPPED`, `GET_MISS_SEQGAP` y `GET_NOTRACK` **sí copian un mensaje válido en `msg`** (solo informan que hubo hueco previo de secuencia). Comparar `== GET_OK` descarta ese mensaje válido.
3. **Bloqueo de `TypeHeartbeat` durante localizaciones pesadas**:
   En `nlloc_ring.d`, `HeartBeatInt = 30` y `LiveMaxIter = 3`. Como `waitpid(pid, &status, 0)` es bloqueante y una pasada 3D puede tardar 10–25 s, 2–3 iteraciones de poda o 2 eventos seguidos superan fácilmente los 30 s sin emitir heartbeat, provocando que `startstop`/`statmgr` considere colgado al módulo.

#### Cómo se repara
1. **Drenar los anillos en bucle `while` por lotes en cada vuelta** (en ambos módulos):
   ```c
   static int msg_ok(int rc, const char *mod, const char *ring)
   {
       if (rc == GET_OK) return 1;
       if (rc == GET_MISS || rc == GET_MISS_LAPPED ||
           rc == GET_MISS_SEQGAP || rc == GET_NOTRACK) {
           logit("t", "%s: aviso tport_getmsg rc=%d en %s\n", mod, rc, ring);
           return 1;
       }
       return 0; /* GET_NONE o GET_TOOBIG */
   }
   ```
   En el bucle principal, drenar hasta `512` picks de `PickRegion`, hasta `32` semillas de `InRegion` y hasta `32` confirmaciones de `ConfRegion` con `while (batch < LIMIT)` hasta `rc == GET_NONE`, y solo dormir `sleep_ew(200)` (o `sleep_ew(50)`) cuando los anillos ya quedaron vacíos.
2. **Mantener vivo el heartbeat y acotar cuelgues mientras corre el hijo (`waitpid(..., WNOHANG)`)**:
   - Añadir clave opcional `EngineTimeoutSec` (default `120` s; `0` = sin tope).
   - En el padre, esperar al hijo con `waitpid(pid, &status, WNOHANG)` en pasos de `50 ms`:
     - En modo anillo (`OutKey != 0` y `argc == 2`), si `time(NULL) - timeLastBeat >= HeartbeatInt`, emitir `status(TypeHeartbeat, 0)` y actualizar `timeLastBeat` (`timeLastBeat` pasa a variable estática global del módulo).
     - Si el tiempo transcurrido supera `EngineTimeoutSec`, enviar `kill(pid, SIGKILL)`, recoger con `waitpid`, loguear timeout y devolver `-1`.

#### Verificación
- Verificar que `make check` pasa en ambos módulos y comprobar con un test o revisión de log que el heartbeat se emite puntualmente cada `HeartBeatInt` aunque el hijo tarde > `HeartBeatInt`.

---

### H-06 [ALTA] — `nlloc_ring`: `MinPhases` y `MaxRMS` filtran el header del ARC de ENTRADA e impiden re-localizar semillas con RMS alto desde la GUI

#### Archivos y líneas
- `ew_gui_tools/nlloc_ring/nlloc_ring.c:805-812` (`locate_arc`)

#### Causa raíz
En `locate_arc()` (`nlloc_ring.c:805-812`):
```c
if (MinPhases > 0 && nhead < MinPhases) {
    ARC_WHY("MinPhases: %d fases en el header < %d", nhead, MinPhases);
    return -1;
}
if (MaxRMS > 0.0 && rms > MaxRMS) {
    ARC_WHY("MaxRMS: rms %.2f s > %.2f", rms, MaxRMS);
    return -1;
}
```
Mientras que en `hyp2000_ring` `MinPhases`, `MaxRMS` y `MaxGapDeg` se aplican **solo a la salida** (`live_check_arc`), `nlloc_ring` rechaza el ARC **de entrada** mirando el `rms` y el `nhead` viejos del header antes de llamar a `write_obs()` y a `NLLoc()`.
- Si un analista en `csnhypodbp` / `csnhypodbpQT` selecciona una solución automática mala (`rms = 2.6 s > MaxRMS = 2.0`), corrige las picadas erróneas a mano y pulsa `locate` con `nlloc_ring`, el header semilla del ARC enviado lleva el `rms` previo (o `nhead` previo): **`nlloc_ring` aborta inmediatamente sin correr NLLoc**, mostrando `MaxRMS: rms 2.60 s > 2.00`.

#### Cómo se repara
1. Eliminar los dos `if` sobre `nhead` y `rms` de entrada en `nlloc_ring.c:805-812`.
2. Después de `nph = write_obs(arc_in, in_len, obs);` (`nlloc_ring.c:828`), comprobar el número **real** de fases escritas en `obs.nll`:
   ```c
   if (nph <= 0 || (MinPhases > 0 && nph < MinPhases)) {
       ARC_WHY("fases utiles en el ARC (%d) < MinPhases (%d)", nph, MinPhases);
       return -1;
   }
   ```
3. La validación de calidad (`MinPhases`, `MaxRMS`, `MaxGapDeg`, centinela `99.99`) sigue aplicándose íntegra sobre la **salida** en `live_check_arc()` (tanto en offline líneas `1152-1161` como en vivo `live_refine.c:337`). Actualizar la tabla de `ew_gui_tools/nlloc_ring/README.md:55` para reflejar que `MaxRMS`/`MaxGapDeg` filtran la salida (igual que `hyp2000_ring/README.md:76`).

#### Verificación
- Pasar en modo offline a `nlloc_ring` un ARC válido de 6 fases cuyo header de entrada tenga escrito `rms = 5.50` (`0550` en `48..51`) y verificar que `nlloc_ring` sí ejecuta la localización y evalúa `MaxRMS` únicamente contra el RMS refinado de salida.

---

### H-07 [ALTA] — `hyp2000_ring`: Falta `ConfRing` en `read_config()`, fugas de `tport_attach` al degradar `LiveUsage` y `max_events = 8`

#### Archivos y líneas
- `ew_gui_tools/hyp2000_ring/hyp2000_ring.c:88, 135-166, 629, 759-781, 857-862`
- `run_working_v8/params/hyp2000_ring.d`

#### Causa raíz
1. **`ConfRing` no se lee del `.d`**: `hyp2000_ring.c:62` declara `ConfRingName = "HYPO_RING_REF2"`, pero `read_config()` (`135-166`) no tiene `else if (k_its("ConfRing"))` (a diferencia de `nlloc_ring.c:175`).
2. **Inicialización `PickKey = 0, ConfKey = 0` y fugas de memoria compartida**:
   - En `hyp2000_ring.c:88`, `PickKey` y `ConfKey` valen `0` en vez de `-1`.
   - En `760-771`: si `PickKey == -1`, `LiveUsage` pasa a `0`, pero igual ejecuta `ConfKey = GetKey(ConfRingName)` y `tport_attach(&ConfRegion, ConfKey)`. Si en cambio `PickKey != -1` pero falla `GetType("TYPE_PICK_SCNL")` (`768`) o `live_start()` (`778`), `LiveUsage` pasa a `0` dejando `PickRegion` y `ConfRegion` adjuntados; al salir (`857: if (LiveUsage)`), **nunca se ejecuta `tport_detach`**.
   - En `nlloc_ring.c:1024-1041` ocurre algo similar: si `PickKey != -1` se hace `tport_attach(&PickRegion, PickKey)`, y si luego falla `GetType` o `live_start()`, `PickKey` sigue `!= -1` (ahí sí se desadjunta al final en `1257`, pero queda adjuntado innecesariamente durante toda la vida del proceso con `LiveUsage = 0`).
3. **`ops.max_events = 8` (`hyp2000_ring.c:629`) vs `64` (`nlloc_ring.c:992`)**:
   Con `LiveEventTTLSec = 600` s (10 min), cualquier secuencia o enjambre con >8 triggers en 10 minutos fuerza a `live_new()` en `hyp2000_ring` a desalojar eventos recientes que aún podrían recibir picadas S lejanas o una confirmación de la GUI.

#### Cómo se repara
1. En `hyp2000_ring.c`:
   - Inicializar `InKey = -1, OutKey = -1, PickKey = -1, ConfKey = -1;` y añadir banderas explícitas `static int PickAttached = 0, ConfAttached = 0;` (hacer lo mismo en `nlloc_ring.c`).
   - En `read_config()`, agregar:
     ```c
     else if (k_its("ConfRing")) { str = k_str(); if (str) strncpy(ConfRingName, str, sizeof(ConfRingName)-1); }
     ```
   - Si cualquier paso de `live_setup` falla, desadjuntar de inmediato cualquier anillo vivo ya adjuntado (`if (PickAttached) { tport_detach(&PickRegion); PickAttached = 0; }`, igual para `ConfAttached`) antes de fijar `LiveUsage = 0`.
   - Cambiar `ops.max_events = 64;` en `hyp2000_ring.c:629`.
2. Declarar `ConfRing HYPO_RING_REF2` en `run_working_v8/params/hyp2000_ring.d` para simetría documental con `nlloc_ring.d`.

#### Verificación
- `make -C ew_gui_tools/hyp2000_ring check` debe pasar todos los invariantes (`test_live_invariants.sh`, `test_fixdepth_invariants.sh`, `test_live_assoc`).

---

### H-08 [MEDIA] — `nlloc_ring` y `hyp2000_ring`: Colisión de archivos temporales en `WorkDir` (offline vs demonio vivo) y acumulación ilimitada de archivos en `WorkDir/loc/` de `nlloc_ring`

#### Archivos y líneas
- `ew_gui_tools/nlloc_ring/nlloc_ring.c:827-843, 1107-1169`
- `ew_gui_tools/hyp2000_ring/hyp2000_ring.c:434-436, 452-484, 661-708`

#### Causa raíz
1. **Colisión CLI offline vs proceso vivo**:
   Ambos módulos hacen `chdir(WorkDir)` al arrancar, incluso cuando se invocan en **modo offline** (`argc == 3`: `<bin> <config.d> <arcfile>`). Aunque la GUI crea un `.d` temporal con su propio `WorkDir`, cualquier ejecución manual por CLI o script usando el `.d` real (`run_working_v8/params/nlloc_ring.d` o `hyp2000_ring.d`, tal como indican ambos `README.md`) escribe `obs.nll`, `nll_ring.in`, `loc/ev.sum.grid0.loc.arc` o `arcIn`/`arcOut` **en el mismo directorio que el demonio vivo**, provocando condición de carrera si el demonio localiza al mismo tiempo.
2. **Acumulación infinita de archivos por evento en `nlloc_ring` (`WorkDir/loc/`)**:
   En cada llamada a `NLLoc()`, `SetOutName()` (`NLLoc1.c:465`) escribe archivos con timestamp único por evento (`loc/ev.YYYYMMDD.HHMMSS.grid0.loc.hyp`, `.hdr` y `.scat` binario). `nlloc_ring.c:843` solo borra `loc/ev.sum.grid0.loc.arc`, por lo que en operación continua `live_usage=1` el directorio `WorkDir/loc/` acumula miles de archivos `.scat`/`.hyp`/`.hdr` sin poda alguna.

#### Cómo se repara
1. **Aislamiento automático del modo offline (`argc == 3`)**:
   - En `hyp2000_ring.c` y `nlloc_ring.c`, cuando `argc == 3`: después de hacer `chdir(WorkDir)` (para conservar la validez de rutas relativas como `CommandFile ../params/hyp2000_ring.hyp` — ajustando `../` si se baja un nivel, o mejor aún: en `hyp2000_ring` parametrizar los nombres `PHS '<arcIn>'` y `ARC '<arcOut>'` con el PID en `argc == 3`, p. ej. `arcIn.<pid>` y `arcOut.<pid>`, y hacer `remove()` al terminar!).
   - Fíjate qué limpio resulta usar nombres con PID en `argc == 3` sin cambiar `cwd` (así ninguna ruta relativa `../params/...` del `.d` ni del `.hyp` se rompe):
     - En `hyp2000_ring`: variables estáticas `ArcInFile` / `ArcOutFile` = `"arcIn"` / `"arcOut"` en modo anillo, y `"arcIn.<pid>"` / `"arcOut.<pid>"` cuando `argc == 3`, borrándolos con `remove()` antes del `return` de `argc == 3`.
     - En `nlloc_ring`: en `argc == 3`, usar `obs.<pid>.nll`, `nll_ring.<pid>.in` y `<OutRoot>.<pid>` como `outroot`, borrando los archivos temporales generados antes de salir.
2. **Evitar acumulación de `.scat`/`.hdr`/`.hyp` en `nlloc_ring`**:
   - Si se implementa **H-01** (`return_locations = 1` en memoria mediante `nlloc_bridge.c`), en `build_control()` se puede reemplazar cualquier línea `LOCHYPOUT ...` de la plantilla por `LOCHYPOUT NONE` (y omitir `PROB_DENSITY SAVE` o usar `LOCGRID ... PROB_DENSITY NO_SAVE` salvo diagnóstico): NLLoc (`iSaveNone = 1` en `NLLoc1.c:647, 707, 739`) **deja de escribir por completo `.scat`, `.hdr`, `.hyp`, `.stat` y `.stations` a disco**, eliminando a la vez el 100 % de la basura en disco y el overhead de I/O por corrida.
   - Si se desea conservar `last.hyp` cuando `Debug >= 2`, mantener `LOCHYPOUT` solo con `Debug >= 2` o barrer con `opendir()` en el directorio de `OutRoot` los archivos `ev.*.grid0.loc.*` tras cada corrida.

#### Verificación
- Ejecutar `nlloc_ring` 5 veces seguidas y comprobar con `ls WorkDir/loc/` que el número de archivos en `WorkDir` permanece constante (0 archivos huérfanos acumulados por corrida).

---

### H-09 [MEDIA] — `hyp2000_ring`: Truncamiento silencioso a 80 caracteres en `@CommandFile` y pérdida del código de diagnóstico `ret` de `LOC`

#### Archivos y líneas
- `ew_gui_tools/hyp2000_ring/hypoinverse/hypoinv_wrapper.f90:36, 58-64`
- `ew_gui_tools/hyp2000_ring/hypoinverse/hycmd.for:17`
- `ew_gui_tools/hyp2000_ring/hyp2000_ring.c:424-425, 488-518, 706`

#### Causa raíz
1. **Truncamiento a 80 caracteres de `@CommandFile`**:
   Tanto `hypoinv_wrapper.f90:36` (`STRLEN = 80`) como el propio intérprete interno de HYPOINVERSE (`hycmd.for:17`, `CHARACTER*80`) limitan cualquier línea de comando a **80 caracteres**. `hyp2000_ring.c:424` envía `@<CommandFile>` (`MAX_STR = 256`). Si `strlen(CommandFile) > 79` (frecuente cuando un caller offline o entorno de test en un path profundo pasa una ruta absoluta al `.hyp`), Fortran trunca la ruta en el byte 80 y falla con `ret = -66` (`COMMAND FILE DOES NOT EXIST`) sobre un archivo que sí existe.
   *(Nota importante: NO basta con subir `STRLEN` en `hypoinv_wrapper.f90`, porque `common.inc`/`hycmd.for` dentro de Fortran77 sigue teniendo buffers `CHARACTER*80`.)*
2. **Pérdida del código de error `ret` de `LOC`**:
   En `hyp2000_ring.c:497-498`, el proceso hijo ejecuta:
   ```c
   hypoinv_wrapper("LOC", &ret);
   _exit(0);
   ```
   Ignora `ret` (`iresr` en `hypoinv.for:18-78`, donde `-51` = pocas lecturas con peso, `-52` = < 3 picks, `-53` = evento empujado fuera de la red, `-16` = demasiadas estaciones desconocidas, `-13/-14` = tarjeta de fase inválida). Cuando `LOC` aborta el evento y deja `arcOut` vacío, el padre solo imprime `"hyp2000_ring: sin localizacion"` sin motivo, dificultando el diagnóstico en `ref.err` de la GUI y en los logs.

#### Cómo se repara
1. **Symlink corto automático cuando `strlen(CommandFile) > 70` en `hypo_startup()`**:
   Si `strlen(CommandFile) > 70`, crear en el `WorkDir` actual un symlink corto `.hyp_cmd_<pid>.hyp` (o `"cmd_link.hyp"` en modo demonio) apuntando a `CommandFile` (`unlink` + `symlink(CommandFile, linkname)`), y pasar `"@cmd_link.hyp"` (~13 chars) a `callHypo()`, limpiando el symlink tras `hypo_startup()`. Así soporta rutas de cualquier longitud sin modificar los 40 archivos Fortran77.
2. **Propagar `ret` desde el hijo si `arcOut` quedó vacío**:
   - En el hijo (`hyp2000_ring.c:497-498`): si `ret < 0`, revisar si `arcOut` tiene tamaño `0`; si está vacío, salir con `_exit(100 + ((-ret) < 120 ? (-ret) : 120))` (reservando `0` para éxito).
   - En el padre (`hypo_locate`), añadir parámetros `char *why, size_t whyn` (igual que `locate_arc` en `nlloc_ring.c`): si `WIFEXITED(status)` devuelve `code >= 100`, recuperar `iresr = -(code - 100)` y traducir los códigos principales de `hypoinv.for:21-78` (`-51`, `-52`, `-53`, `-16`, `-17`, `-18`, `-19`) a un texto claro que se imprime en `stderr` en modo offline y en `logit` con `Debug >= 1` en modo vivo.

#### Verificación
- Probar `hyp2000_ring` en modo offline con un `CommandFile` ubicado en un subdirectorio temporal cuya ruta absoluta supere 110 caracteres y verificar que inicializa sin error `ret=-66`.
- Probar con un ARC de solo 2 fases y verificar que `stderr` reporta explícitamente `"evento con menos de 3 fases (ret=-52)"` y sale con código `2`.

---

### H-10 [MEDIA / OPTIMIZACIÓN] — `nlloc_ring` y `hyp2000_ring`: Álgebra muerta en recentrado Z, flags `LocGridKm`/`LocSearch`, pesos en `write_obs`, caché de `band_covers` y medición real de `dt_ms`

#### Archivos y líneas
- `ew_gui_tools/nlloc_ring/nlloc_ring.c:122, 488-491, 506-530, 582-618, 655, 715-727, 836-839, 961, 1162`
- `ew_gui_tools/hyp2000_ring/hyp2000_ring.c:603, 702`

#### Causa raíz y reparaciones puntuales

1. **Bloque de recentrado en Z (`nlloc_ring.c:610-618`) es matemáticamente un no-op (`z0 = z0`)**:
   ```c
   if (nz > 1 && dz > 0.0) {
       double ztop = z0 + (nz - 1) * dz;
       double z0n = epi_z - (nz - 1) * dz / 2.0;

       if (z0n < z0) z0n = z0;
       if (z0n + (nz - 1) * dz > ztop)
           z0n = ztop - (nz - 1) * dz;
       z0 = z0n;
   }
   ```
   Como `ztop = z0_orig + (nz - 1) * dz` y `nz` **no** se redujo (a diferencia de `nx2`/`ny2`), la primera guarda exige `z0n >= z0_orig` y la segunda exige `z0n <= ztop - (nz - 1) * dz = z0_orig` ⇒ **`z0` jamás cambia para ningún valor de `epi_z`**.
   - **Reparación**: Mantener el rango Z completo de la plantilla de la banda 3D (eliminar esas 9 líneas engañosas y documentar que en Z se conserva todo el espesor del modelo `z0..ztop` para no recortar eventos profundos de subducción cuando el seed inicial de `csnloc` viene superficial, o añadir una clave opcional explícita `LocGridDepthKm` default `0` = rango completo si algún día se desea acotar `nz2`).

2. **Inconsistencia de `g_use_global_grid` en `LocGridKm` (`nlloc_ring.c:582`) y mensaje de error fijo en `build_control` (`836-839`)**:
   - El comentario en `539` indica que `LocGridKm` solo recentra cuando el modelo elegido **es una banda**, pero la línea `582` evalúa `else if (LocGridKm > 0.0 && have_trans)` sin `&& !g_use_global_grid`, afectando también a `ModelFallback` (1D `GRID2D`, cuyo `LOCGRID` no debe salirse de `IsGrid2DBigEnough`). Añadir `&& !g_use_global_grid` en la línea `582`.
   - En `build_control()` (`542`), pasar `char *why, size_t whyn` para reportar la causa real del fallo (`"no se pudo abrir plantilla <%s>"`, `"LocSearch invalido"`, `"plantilla sin LOCGRID para FixedDepthKm"`, `"plantilla sin LOCFILES"`) en lugar de imprimir siempre `"la plantilla <%s> no tiene LOCFILES"` en `837-838`.

3. **Pesos e incertidumbres en `write_obs()` (`nlloc_ring.c:506-528`)**:
   - Actualmente escribe `GAU 0.1` fijo para todas las fases P y S, e ignora el código de peso del ARC (`LPWT` en `p[16]` para P, `LSWT` en `p[49]` para S).
   - **Reparación**: Leer el código de peso efectivo `char wc = (phase[0] == 'S') ? p[49] : p[16];` (exactamente igual que `csnhypodbp_group.c:200` — **ojo**: nunca mirar `p[16]` para una `S`, porque `csnhypodbp_arc_build` pone `p[16] = '4'` en las `S` para inhibir la rama P de HYPOINVERSE y guarda el peso S real en `p[49]`).
     - Si `wc == '4'` o `wc == '9'` (fase explícitamente desactivada / peso 0 en el ARC), omitirla en `write_obs`.
     - Mapear `wc` (`'0'`/`' '` → `1.0x`, `'1'` → `1.5x`, `'2'` → `2.5x`, `'3'` → `4.0x`) sobre una incertidumbre base `0.10 s` para P y `0.20 s` para S (o configurable con `ObsSigmaP` / `ObsSigmaS`, defaults `0.10` / `0.20` para no cambiar comportamiento si se configuran iguales).

4. **Caché en memoria para `band_covers()` (`nlloc_ring.c:715-727`) y `MAX_STA` (`122`)**:
   - Subir `#define MAX_STA 256` (actualmente `128`, menor que las `137` estaciones ya documentadas en el proyecto y que `CSNHYPODBP_MAX_PICKS = 256`).
   - `band_covers()` ejecuta hasta 2 `access()` por estación y banda sobre `/mnt/d/...` en cada intento de localización (~100–200 syscalls a DrvFS/WSL2 por corrida). Dado que las grillas `.time.hdr` en disco son estáticas, cachear los pares `(band_idx, sta)` consultados en una pequeña tabla estática en RAM (`struct { char sta[6]; unsigned int mask_bands; } cache[512];`) reduce a **0** las llamadas `access()` a partir del primer evento.

5. **`dt_ms` siempre vale `0` en los logs `LOC` (`nlloc_ring.c:961, 1162` y `hyp2000_ring.c:603, 702`)**:
   - Ambos módulos formatean `dt_ms=%ld` en `log_result()`, pero todos los llamadores pasan `0`.
   - **Reparación**: Medir con `clock_gettime(CLOCK_MONOTONIC, &t0)` / `&t1` dentro de `locate_arc()` y `hypo_locate()`, guardar la duración de la última corrida en `static long g_last_dt_ms = 0;`, y pasar `g_last_dt_ms` a `log_result()` tanto en modo vivo como en modo offline.

---

## 3. Plan de Implementación Paso a Paso (Guía para el Agente Ejecutor)

Seguir estrictamente este orden minimiza riesgos y permite validar cada bloque de forma aislada con `make check`:

### Fase 1 — Integridad del formato ARC (H-02, H-03, H-01)
1. **`ew_gui_tools/csnhypodbp/csnhypodbp_group.c`**:
   - En `csnhypodbp_arc_build()` (líneas `534-553`), redondear `sol->otime` al centésimo antes de `gmtime` y aplicar acarreo entero `total_cmin / 6000` en latitud y longitud (**H-03**).
   - En `ymdhms_to_epoch()` (líneas `84-91`), parsear los 4 bytes `s[12..15]` como `atof(b) / 100.0` cuando `s[12] == ' '` (**H-03**).
2. **`ew_gui_tools/hyp2000_ring/hyp2000_ring.c` y `ew_gui_tools/nlloc_ring/nlloc_ring.c`**:
   - Implementar `arc_normalize_phase_time(line)` con `timegm`/`gmtime_r` dentro de `arc_rewrite_id()` para soportar `KP(K) >= 6000`, `KP(K) >= 10000` y `KP(K) < 0` sin truncar y manteniendo sincronizado el campo S `line + 41..45` (**H-02**).
3. **`ew_gui_tools/nlloc_ring/nlloc_bridge.{h,c}` + `Makefile` + `nlloc_ring.c`**:
   - Crear `nlloc_bridge.{h,c}` llamando a `NLLoc(..., return_locations=1, 0, 0, &head)`, rechazando `locStat` `"ABORTED"`/`"REJECTED"`, volcando todas las fases `P` y `S` con sus residuales y SCNL de entrada mediante `csnhypodbp_arc_build()`, y liberando con `freeLocList(head, 1)` (**H-01**).
   - Enlazar `nlloc_bridge.o` en `ew_gui_tools/nlloc_ring/Makefile`.

### Fase 2 — Lógica de asociación viva y filtros (H-04, H-06, H-07)
4. **`ew_gui_tools/csnloc/live_assoc.{h,c}` y `live_refine.c`**:
   - Añadir `int lock_seed;` a `LiveSeed`; activarlo en `live_build()` cuando `ev->seed_prio >= 2 || ev->seed.manual` para que `locked_manual` proteja todas las fases de una solución confirmada/manual (**H-04**).
5. **`ew_gui_tools/nlloc_ring/nlloc_ring.c`**:
   - Quitar el filtro prematuro de `nhead < MinPhases` y `rms > MaxRMS` sobre el header de entrada en `locate_arc()`, validando `nph` tras `write_obs()` y dejando `MaxRMS`/`MaxGapDeg`/`MinPhases` en `live_check_arc()` sobre la salida (**H-06**).
6. **`ew_gui_tools/hyp2000_ring/hyp2000_ring.c` y `run_working_v8/params/hyp2000_ring.d`**:
   - Inicializar `InKey`/`OutKey`/`PickKey`/`ConfKey` a `-1`, añadir `k_its("ConfRing")`, usar banderas `PickAttached`/`ConfAttached` para limpiar `tport_detach` si `LiveUsage` cae a `0`, y subir `ops.max_events = 64` (**H-07**).

### Fase 3 — Robustez runtime, I/O y diagnósticos (H-05, H-08, H-09, H-10)
7. **`nlloc_ring.c` y `hyp2000_ring.c` (bucle de anillos y `waitpid`)**:
   - Drenar `PickRegion`, `InRegion` y `ConfRegion` con bucle `while` por lotes aceptando `GET_OK`, `GET_MISS*` y `GET_NOTRACK`.
   - Cambiar `waitpid` a lazo no bloqueante `WNOHANG` cada `50 ms` que mantenga vivo `TypeHeartbeat` en modo anillo y aplique `EngineTimeoutSec` (default `120` s) (**H-05**).
8. **Aislamiento de archivos en `WorkDir` y limpieza**:
   - Usar nombres temporales con `<pid>` cuando `argc == 3` (modo offline) y borrarlos al salir; en `nlloc_ring`, forzar `LOCHYPOUT NONE` cuando `Debug < 2` (ya que `nlloc_bridge` extrae la solución en memoria) para no acumular `.scat`/`.hdr`/`.hyp` en `WorkDir/loc/` (**H-08**).
9. **Wrapper HYPOINVERSE y pulido final**:
   - En `hypo_startup()`, crear symlink corto en `WorkDir` cuando `strlen(CommandFile) > 70`, y propagar `ret` de `LOC` para reportar diagnósticos legibles en `stderr`/log (**H-09**).
   - Aplicar en `nlloc_ring.c`: limpieza del no-op Z, guarda `!g_use_global_grid` en `LocGridKm`, causas detalladas en `build_control`, respeto de `LPWT`/`LSWT` en `write_obs`, `MAX_STA = 256`, caché de `band_covers` y medición real de `dt_ms` con `CLOCK_MONOTONIC` en ambos módulos (**H-10**).

---

## 4. Checklist de Validación Final

Al terminar la implementación, todos estos comandos deben compilar sin warnings (`-Wall`) y terminar con código `0` (sin tocar ni debilitar las aserciones de `test_output_invariants.sh` ni `test_live_invariants.sh`):

```bash
source ./ew8_unix.sh
make -C ew_gui_tools/hyp2000_ring clean all check
make -C ew_gui_tools/nlloc_ring   clean all check
```

Tests unitarios nuevos recomendados dentro de `ew_gui_tools/hyp2000_ring/test/` y `ew_gui_tools/nlloc_ring/test/`:
1. **`test_arc_time_carry`**: valida `arc_normalize_phase_time` con `KP(K) = 10534`, `KP(K) = 18599` y `KP(K) = -25` cruzando cambio de minuto y de día, y `csnhypodbp_arc_build` con `otime` en `.996`, `.07` y `.72`.
2. **`test_nlloc_s_phases`**: valida que `nlloc_bridge` conserva fases `P+S` en la misma estación (con canales `HHZ` y `HHE` separados y sus respectivos residuales) y fases `S` huérfanas (sin `P` en esa estación).
3. **Caso adicional en `test_live_assoc.c`**: valida que tras `live_refine_prefer()` (`HYPO_RING_REF2`), ningún pick automático de `PICK_RING` sobrescribe las fases de la solución confirmada.
