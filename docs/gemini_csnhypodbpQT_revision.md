# Auditoría Técnica y Plan de Reparación — `csnhypodbpQT`

Módulo auditado: `ew_gui_tools/csnhypodbpQT/`  
Alcance: núcleo C (`c/*.c`, `c/*.h`), frontera `c/bpq_capi.h`, interfaz Qt6 (`ui/*.cxx`, `ui/*.h`), concurrencia de workers, integración con anillos EarthWorm, PostgreSQL (`ewguidb`), `wstore`/SDS, `csnloc`/refinadores, `csnmags`, `csnwphase` y renderizado Cairo.

---

## 0. Reglas e Invariantes de Arquitectura (Lectura Obligatoria para el Agente Implementador)

Antes de tocar cualquier línea de código, **todo cambio debe respetar estrictamente estos invariantes** (validados por `make -C ew_gui_tools/csnhypodbpQT check`, que corre 25 binarios/scripts y >1500 aserciones):

1. **Frontera C / C++ (`c/bpq_capi.h`)**:
   - Los archivos en `ui/` **sólo** pueden incluir `<Qt...>`, cabeceras estándar de C++, `ewguiqt/*` y `c/bpq_capi.h`.
   - **Prohibido** incluir cabeceras de GTK, GLib, Cairo, PostgreSQL, `libmseed` o EarthWorm en `ui/` (`tests/test_no_gtk_link.sh` verifica además que el binario no enlace símbolos GTK/GDK/GSK).
   - En `c/bpq_capi.h`, respetar `extern "C"` y no usar identificadores reservados por macros de Qt (`slots`, `signals`, `emit`) en nombres de campos o parámetros.
2. **Aislamiento respecto al módulo GTK (`../csnhypodbp/`)**:
   - `csnhypodbpQT` enlaza objetos puros de `../csnhypodbp/` (`csnhypodbp_group.c`, `csnhypodbp_locate.c`, `csnhypodbp_magsta.c`, `csnhypodbp_view.c`, etc.).
   - **Preferir resolver todo dentro de `ew_gui_tools/csnhypodbpQT/c/` y `ui/`**. Si en algún punto se toca un archivo compartido en `../csnhypodbp/`, es obligatorio compilar y pasar también `make -C ew_gui_tools/csnhypodbp test`. En este plan, **todas** las reparaciones están diseñadas para implementarse sin romper firmas de `../csnhypodbp/`.
3. **Paridad exacta de `--print-config`**:
   - `tests/test_printconfig_parity.sh` exige que `csnhypodbpQT --print-config` produzca **exactamente las mismas 66 líneas** que `csnhypodbp --print-config`. No agregar, quitar ni reordenar líneas impresas en `bpq_config_print()`.
4. **Tests y Makefile**:
   - En scripts `.sh` de `tests/`, usar siempre `/usr/bin/timeout` con ruta absoluta y `QT_QPA_PLATFORM=offscreen`.
   - Mantener `-MMD -MP` en las reglas de compilación del `Makefile` para no dejar `.o` obsoletos al editar `.h`.
   - En `ui/main.cxx`, mantener intacto `QImageReader::setAllocationLimit(1024)` (`tests/test_map_background.sh`).

---

## 1. Resumen Ejecutivo de Hallazgos

| ID | Severidad | Categoría | Resumen del problema | Archivos principales |
|---|---|---|---|---|
| **C1** | Crítica | Correctitud / BD | Truncamiento de fracciones de segundo en `iso_epoch` (desplaza picks hasta `-0.999 s`) y pérdida de `NET`/`LOC`/`CHAN` al leer picks de PostgreSQL. | `c/bpq_db.c` |
| **C2** | Crítica | Correctitud / Confirm | `Confirm` parsea el snapshot local con `mod=0`, descarta 3 de 4 magnitudes, **nunca llama a `bpq_emit_mag`** hacia el anillo y colisiona `version` al re-confirmar. | `ui/bpq_mainwindow.cxx`, `c/bpq_rings.c` |
| **C3** | Crítica | Correctitud / Mags | Pulsar `calculate` (una sola magnitud) sobrescribe `m_candMag` completo y **borra las otras 3 magnitudes** ya calculadas. | `ui/bpq_mainwindow.cxx` |
| **C4** | Crítica | Correctitud / Mags | El override de puerta de distancia (`dist[deg]`) es único en vez de por magnitud, corrompe límites de profundidad y **jamás se pasa a `csnmags`** (ni `MagConfigFile`). | `c/bpq_magpanel.c`, `c/bpq_mag.c`, `c/bpq_locate.c` |
| **C5** | Crítica | Correctitud / Picks | Los picks manuales en componentes `N`/`E` o `HNZ` se graban/emiten con el canal primario del catálogo (`HHZ`), y `.picks` se corrompe si `chan` es vacío o contamina eventos vía fallback `v1`. | `ui/bpq_mainwindow.cxx`, `c/bpq_manual.c` |
| **C6** | Alta | Correctitud / Mapa | Condición booleana invertida en `OverlayColor` (ignora colores válidos y usa basura de stack en inválidos) + posible null-deref de `c->map`. | `c/bpq_map.c` |
| **C7** | Alta | Correctitud / EW | `bpq_rings_heartbeat()` calcula si toca latir pero **nunca escribe `TYPE_HEARTBEAT`** en el anillo (`startstop`/`statmgr` ven el módulo muerto). | `c/bpq_rings.c`, `ui/bpq_ring_worker.cxx` |
| **B1** | Alta | Consistencia / Vivo | `TYPE_MAGNITUDE` en vivo no refresca las tablas *Eventos* ni *Origins* ni `BpqPreviewPanel`, e ignora mensajes `CSNMan` con `nvals == 0`. | `ui/bpq_ring_worker.cxx`, `ui/bpq_mainwindow.cxx` |
| **B2** | Alta | Consistencia / Mags | `bpq_db.c` mezcla magnitudes entre orígenes del mismo `mod`, el store vivo pierde proyección a nivel de evento en soluciones nuevas y `Mww` está cableado a `""` en `BpqPreviewPanel`. | `c/bpq_db.c`, `c/bpq_events.c`, `ui/bpq_mainwindow.cxx` |
| **B3** | Media-Alta | Consistencia / Mapa | La solución candidata del `locate` (`kind = 2`, marcador naranja) **nunca se agrega** a `buildPoints()`, incumpliendo `AGENTS.md` en planta y perfil. | `ui/bpq_mainwindow.cxx` |
| **B4** | Media-Alta | Fluidez / UX | Cada mensaje de anillo de *otro* sismo resetea zoom/paneo de mapa y perfil y, sin Pin, cambia el origen elegido y **destruye la candidata activa**. | `ui/bpq_mainwindow.cxx` |
| **B5** | Media | Consistencia / Keys | `bpq_origin_key` (`<qid>:<mod>:<ver>`) colisiona entre iteración (`:I`, `confirmed=0`) y confirmación (`confirmed=1`) de la misma versión. | `c/bpq_pin.h`, `c/bpq_pin.c`, `ui/bpq_events_model.cxx` |
| **B6** | Media | Consistencia / UI | `BpqPreviewPanel::render` no desmarca los `QRadioButton` exclusivos cuando `prefMag == -1`, dejando seleccionada una magnitud vacía `"-"`. | `ui/bpq_preview_panel.cxx` |
| **B7** | Alta | Capacidad / Memoria | Techos fijos silenciosos: `BPQ_MAX_GROUPS=128` congela ingesta viva, `BPQ_SOL_CAP_MAX=16` ignora `GroupMaxSolutions=100`, `m_pts[64]` trunca mapa y `MAGSTA_RING=4` desaloja magnitudes por estación. | `c/bpq_events.c`, `ui/bpq_mainwindow.h` |
| **B8** | Media-Alta | Correctitud / Estaciones | Estaciones multibanda (`HHZ`+`HNZ`) duplican filas y picks en `locate`, usan `net`/`loc` de la banda equivocada, y estaciones picadas fuera de `StaFile` desaparecen. | `c/bpq_stations.c`, `ui/bpq_stations_model.cxx` |
| **B9** | Media | Config / Paridad | Claves declaradas y parseadas pero sin efecto real: `ModuleLabel`, `HideStationsWithoutData`, `LogFile` (`logit`), `InRingPick`/`PickCaptureWindowSec`. | `c/bpq_config.c`, `c/bpq_events.c`, `c/bpq_rings.c`, `ui/bpq_mainwindow.cxx` |
| **F1** | Alta | Fluidez / Hilo GUI | Bloqueo total del hilo GUI por `1 + 2·N_origins` consultas SQL síncronas por evento (~1.800 queries al arrancar; decenas de miles en `Search events…`). | `c/bpq_db.c`, `ui/bpq_mainwindow.cxx` |
| **F2** | Alta | Fluidez / Render | Lag severo al arrastrar ventanas `t0..t1` en *magnitudes*: recalcula DSP IIR/Wood-Anderson en cada `mouseMove` y traza >200.000 segmentos Cairo sin diezmado min/max. | `c/bpq_draw_mag.c` |
| **F3** | Media | Render / HiDPI | El handle de la ventana de magnitud se dibuja encima del título (`y=0..16`), falla hit-test en pantallas HiDPI (`dpr != 1`) e invierte el cursor entre borde y barra. | `c/bpq_draw_mag.c`, `ui/bpq_mainwindow.cxx` |
| **F4** | Media-Alta | Concurrencia / Ondas | Condición de carrera al lanzar `locate` y `calculate` a la vez sobre `m_locWorker`, `setlocale`/`gmtime` no thread-safe, tope fijo `200 Hz` en SDS y redondeo negativo en `bpq_trace2_decode`. | `ui/bpq_mainwindow.cxx`, `ui/bpq_locate_worker.cxx`, `c/bpq_magmsg.c`, `c/bpq_emit.c`, `c/bpq_wave.c` |

---

## 2. Catálogo Detallado de Hallazgos y Reparaciones

---

### [C1] Truncamiento de sub-segundos en PostgreSQL y pérdida de SCNL en picks de BD

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_db.c:35-53` (`iso_epoch`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_db.c:77-92` (`nslco_sta`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_db.c:161, 179-186, 216` (`load_event_ids`)
- **Síntoma**:
  1. Al abrir cualquier sismo del historial inicial o de `Search events…`, todas las marcas de picada P y S (`A` y `M`) aparecen desplazadas hacia la izquierda hasta **0.999 s** respecto al arribo real en la traza (en muestreo de 100 Hz son hasta 99 muestras; ~6 km de error hipocentral a $V_p = 6\text{ km/s}$).
  2. Si el analista pulsa `locate` sobre un evento histórico sin re-picar todas las estaciones, `csnloc` y `hyp2000_ring`/`nlloc_ring` reciben tiempos de arribo truncados al segundo entero, degradando el RMS y desplazando el hipocentro.
  3. La agrupación vivo-vs-historial por firma de picadas (`GroupPickTolSec = 0.1 s` en `c/bpq_config.c:147`) falla ~90 % de las veces cuando no coincide `qid`, duplicando el evento en la tabla *Eventos*.
  4. Además, los picks cargados de PostgreSQL pierden su red, locación y canal real (`HNZ`, `HHE`, `HHN`), quedando con `net=""`, `loc=""`, `chan=""`.
- **Causa raíz**:
  - `iso_epoch(const char *iso)` parsea el timestamp ISO-8601 con `sscanf(iso, "%d-%d-%d%*[T ]%d:%d:%d", &Y, &M, &D, &h, &m, &s)` donde `s` es `int`, descartando `.ffffff` tanto en `origin_time` como en `pick_time` y `creation_time`.
  - `nslco_sta(pk[k].channel, p->sta, sizeof(p->sta))` extrae únicamente el segundo token (`STA`) de `"NET.STA.LOC.CHAN"` e ignora `p->net`, `p->loc` y `p->chan` de `CsnhypodbpPick`.
- **Cómo se repara**:
  1. En `c/bpq_db.c`, reescribir `iso_epoch` usando `double sec` y `floor(sec)`:
     ```c
     static double iso_epoch(const char *iso)
     {
         int Y = 0, M = 0, D = 0, h = 0, m = 0;
         double sec = 0.0;
         int isec;
         struct tm tmv;
         time_t t;
         if (!iso || !iso[0]) return 0.0;
         if (sscanf(iso, "%d-%d-%d%*[T ]%d:%d:%lf", &Y, &M, &D, &h, &m, &sec) != 6)
             return 0.0;
         if (sec < 0.0 || sec >= 61.0) return 0.0;
         isec = (int)floor(sec);
         memset(&tmv, 0, sizeof(tmv));
         tmv.tm_year = Y - 1900;
         tmv.tm_mon  = M - 1;
         tmv.tm_mday = D;
         tmv.tm_hour = h;
         tmv.tm_min  = m;
         tmv.tm_sec  = isec;
         t = timegm(&tmv);
         if (t == (time_t)-1 && Y < 1970) return 0.0;
         return (double)t + (sec - (double)isec);
     }
     ```
  2. Reemplazar `nslco_sta` por `nslco_parse`:
     ```c
     static void nslco_parse(const char *nslco, CsnhypodbpPick *p)
     {
         /* Formato ewguidb: "NET.STA.LOC.CHAN" (LOC puede ser vacio o "--"). */
         const char *d1, *d2, *d3;
         if (!nslco || !p) return;
         d1 = strchr(nslco, '.');
         if (!d1) {
             snprintf(p->sta, sizeof(p->sta), "%s", nslco);
             return;
         }
         snprintf(p->net, sizeof(p->net), "%.*s", (int)(d1 - nslco), nslco);
         d2 = strchr(d1 + 1, '.');
         if (!d2) {
             snprintf(p->sta, sizeof(p->sta), "%s", d1 + 1);
             return;
         }
         snprintf(p->sta, sizeof(p->sta), "%.*s", (int)(d2 - (d1 + 1)), d1 + 1);
         d3 = strchr(d2 + 1, '.');
         if (!d3) return;
         snprintf(p->loc, sizeof(p->loc), "%.*s", (int)(d3 - (d2 + 1)), d2 + 1);
         if (strcmp(p->loc, "--") == 0) p->loc[0] = '\0';
         snprintf(p->chan, sizeof(p->chan), "%s", d3 + 1);
     }
     ```
     Nota: si `d3 + 1` contiene sufijo de orientación extra separado por punto, truncar en el siguiente `.` si existiera.
- **Verificación / Test**:
  - En `tests/test_db.c`, asegurar que los fixtures SQL inserten timestamps con microsegundos (`'2026-03-10 12:00:05.432100+00'`) y canales `"C1.MT01.--.HNZ"`, verificando `fabs(sol.otime - expected) < 1e-4`, `fabs(sol.picks[0].t - expected_pick) < 1e-4`, `strcmp(p.net, "C1") == 0`, `strcmp(p.chan, "HNZ") == 0` y `p.loc[0] == '\0'`.

---

### [C2] Flujo de `Confirm` roto: `mod = 0` local, `bpq_emit_mag` nunca invocado, pérdida de 3 magnitudes y colisión de `version`

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:2743-2884` (`BpqMainWindow::confirmCandidate`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_rings.c:263-281` (`bpq_emit_mag`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_capi.h:1042-1043`
- **Síntoma**:
  1. Al pulsar `Confirm`, la nueva fila agregada localmente a *Origins* aparece con `Mod = "mod 0"` en vez de `csnloc`/`hyp2000`/`NLLoc`.
  2. Inmediatamente después, la magnitud aplicada localmente apunta a `mm.mod = m_cand.mod` (162/163/164), que **no coincide** con `conf.mod == 0`, por lo que la fila confirmada queda **sin magnitudes (`"-"`)**; y cuando el mensaje ARC vuelve por `ConfRing`/`InRing` con `logo.mod = 163`, se crea una **segunda fila duplicada**.
  3. **Las magnitudes recalculadas (`ML`, `Mwp`, `Mb`, `Ms`, incluyendo ajustes manuales de ventana o exclusión de estaciones) jamás salen al anillo EarthWorm**: `bpq_emit_mag()` está declarado e implementado pero tiene **cero llamadores** en todo el módulo. Ni `hypodb_ingest` (PostgreSQL) ni `csnrvQT` reciben las magnitudes confirmadas (`CSNMan`).
  4. Localmente sólo se intenta inyectar `m_prefMag` (1 de 4 magnitudes), perdiendo las otras 3 calculadas en `m_candMag`.
  5. Si el analista confirma dos veces sobre el mismo evento y localizador, `m_cand.version` conserva `base->version` sin incrementar: emite el mismo `origin_id = <event>:<mod>:<version>`, que `hypodb_ingest` ignora por ser inmutable (`upsert_origin_if_absent`) y que en memoria pisa el origen confirmado anterior en vez de dejar historial de confirmaciones manuales (`AGENTS.md`).
- **Causa raíz**:
  - Línea 2806: `csnhypodbp_parse_solution(arc, std::strlen(arc), 0, &conf)` pasa literal `0` en el parámetro `unsigned char mod`.
  - Líneas 2815-2837: sólo procesa `m_prefMag` en `m_events` y nunca invoca `bpq_emit_mag(m_rings, ...)`.
  - Líneas 2765-2777: `csnhypodbp_arc_build_confirmed(arcSrc, sizeof(arc), &m_cand, ...)` serializa `m_cand.version` tal cual vino de `base->version` (`csnhypodbp_locate.c:1038, 1205`).
- **Cómo se repara**:
  1. **Incremento monótono de `version` al confirmar**: agregar un helper C en `c/bpq_events.c` (exportado en `c/bpq_capi.h`):
     ```c
     unsigned bpq_events_next_version(const BpqEvents *e, const BpqGroup *g,
                                      int qid, int mod, unsigned min_ver);
     ```
     Que escanee `g->sols[0..g->nsols-1]` para el mismo `mod` (o todo el grupo `g`) y devuelva `max_seen + 1` (acotado a `1..9999`, al menos `min_ver > 0 ? min_ver : 1`, asegurando que si ya existe una solución con esa `version` y `confirmed` o `:I` del mismo `mod`, suba a `max_seen + 1`). Asignar `m_cand.version = bpq_events_next_version(m_events, m_curEv, m_cand.qid, m_cand.mod, m_cand.version);` **antes** de `csnhypodbp_arc_build_confirmed(...)` (tanto con `arcSrc` como con el fallback `bpq_arc_synth_confirmed`). Verificar que `bpq_arc_synth_confirmed` también escriba el dígito/campo de versión en la columna estándar del encabezado HYPO71/ARC (igual que `csnhypodbp_arc_build_confirmed`).
  2. **Pasar `m_cand.mod` al parsear `conf`**:
     ```cpp
     if (csnhypodbp_parse_solution(arc, std::strlen(arc),
                                   (unsigned char)m_cand.mod, &conf) == 0) {
         conf.confirmed = 1;
         conf.is_manual = 1;
         bpq_events_feed_arc(m_events, &conf);
     }
     ```
  3. **Inyectar localmente y emitir al anillo las magnitudes válidas**:
     Recorrer los 4 tipos `k = 0..3` (`ML`, `Mwp`, `Mb`, `Ms`), emitiendo primero las no preferidas y **al final `m_prefMag`** (para que el último `TYPE_MAGNITUDE` manual recibido por consumidores que marcan la última como preferida sea `m_prefMag`, o emitir todas las válidas con `CSNMan`):
     ```cpp
     static const char *const kMagNames[4] = {"ML", "Mwp", "Mb", "Ms"};
     int order[4] = {0, 1, 2, 3};
     if (m_prefMag >= 0 && m_prefMag < 4) {
         /* Dejar m_prefMag al final para que quede como ultima magnitud manual emitida */
         int idx = 0;
         for (int k = 0; k < 4; ++k) if (k != m_prefMag) order[idx++] = k;
         order[3] = m_prefMag;
     }
     for (int oi = 0; oi < 4; ++oi) {
         int k = order[oi];
         const char *s = (k == 0 ? m_candMag.ml :
                          k == 1 ? m_candMag.mwp :
                          k == 2 ? m_candMag.mb : m_candMag.ms);
         if (!s || !s[0]) continue;
         double val = 0.0;
         int nsta = 0;
         if (std::sscanf(s, "%lf-%d", &val, &nsta) < 1) continue;

         BpqMagMsg mm;
         std::memset(&mm, 0, sizeof(mm));
         mm.qid = m_cand.qid;
         mm.mod = m_cand.mod;
         mm.version = (int)m_cand.version; /* ver hallazgo B2 para match exacto */
         mm.has_version = 1;
         std::snprintf(mm.magtype, sizeof(mm.magtype), "%s", kMagNames[k]);
         std::snprintf(mm.method, sizeof(mm.method), "CSNMan");
         mm.mag = val;
         mm.nstations = nsta;
         bpq_events_feed_mag(m_events, &mm);

         if (m_rings) {
             char origin_id[64];
             /* Construir "<qid>:<mod>:<version>" con ewgui_origin_id_build en C
                o formato equivalente si qid > 0 */
             std::snprintf(origin_id, sizeof(origin_id), "%d:%d:%u",
                           m_cand.qid, m_cand.mod, m_cand.version);
             if (bpq_emit_mag(m_rings, origin_id, kMagNames[k], val, nsta) == 0)
                 m_nmagEmit++;
         }
     }
     ```
     > **Nota importante sobre `origin_id` en `bpq_emit_mag`**: verificar cómo `csnhypodbp` GTK formatea la línea 1 de `TYPE_MAGNITUDE` (`CSNMan`) para `hypodb_ingest` (en `bpq_rings.c:267` `bpq_mag_msg_format` escribe `"%s MAG %d %s %.2f CSNMan ..."` usando `ewgui_origin_id_build` o `<qid>:<mod>:<version>`). Confirmar con `c/bpq_emit.c:48-68` y `c/bpq_magmsg.c:44-80` que el primer token sea `<qid>:<mod>:<version>` para que tanto `bpq_magmsg_parse` (que extrae `atoi(line)` como `qid` y busca `:mod:ver` si se amplía) como `hypodb_ingest` lo asocien al origen confirmado exacto.
- **Verificación / Test**:
  - Ampliar `tests/test_confirm_mod.sh` (o `tests/test_emit.c`):
    1. Tras `Confirm` con `hyp2000_ring` (`mod=163`), verificar en `--dump` que el nuevo origen tiene `mod=163` (nunca `mod=0`), `confirmed=1`, y conserva las 4 magnitudes calculadas.
    2. Confirmar una segunda vez sobre el mismo evento y verificar que existen **dos** orígenes confirmados en `Origins` con `version` distinta (`v` y `v+1`).
    3. Con anillo de prueba, verificar que `Confirm` emite `TYPE_HYP2000ARC` en `ConfRing`, picks `M` en `OutRing` **y** mensajes `TYPE_MAGNITUDE` (`CSNMan`) en `InRing`.

---

### [C3] `calculate` de una sola magnitud borra las otras 3 magnitudes de la candidata

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:3149-3251` (`calculateMagnitudes`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:3284-3310` (`magFinished`)
- **Síntoma**:
  - El analista ejecuta `locate` y obtiene `ML = 4.2-8`, `Mwp = 4.1-5`, `Mb = 4.0-4`, `Ms = -`. Luego entra a `Procesar -> magnitudes`, ajusta una ventana de `Mwp` y pulsa `calculate` (no `calculate all`). `Mwp` se actualiza, pero **`ML` y `Mb` desaparecen (`"-"`)** del panel superior.
- **Causa raíz**:
  - `calculateMagnitudes(false)` fija `m_magMask = (1u << m_magKind)` y `buildMagReqs(..., m_magKind)` descarga únicamente los canales requeridos por esa magnitud (p. ej. sólo `Z` para `Mwp`, sin `N`/`E` para `ML`). `csnmags` devuelve vacío en las magnitudes sin trazas.
  - En `magFinished` (línea 3304): `std::memcpy(&m_candMag, out, sizeof(m_candMag));` sobrescribe los 4 campos de `m_candMag` en lugar de fusionar únicamente los bits solicitados en `m_magMask`.
- **Cómo se repara**:
  - En `BpqMainWindow::magFinished` (`ui/bpq_mainwindow.cxx:3301-3306`), copiar selectivamente según `m_magMask`:
    ```cpp
    if (!m_candValid && m_curSol) {
        m_cand = *m_curSol;
        /* Sembrar m_candMag con las magnitudes actuales de la solucion elegida
           para no perder las otras 3 al recalcular una sola sin locate previo. */
        std::memset(&m_candMag, 0, sizeof(m_candMag));
        if (m_curEv && m_curSolIdx >= 0) {
            bpq_event_sol_cell(m_curEv, m_curSolIdx, BPQ_ECOL_ML,  m_candMag.ml,  sizeof(m_candMag.ml));
            bpq_event_sol_cell(m_curEv, m_curSolIdx, BPQ_ECOL_MWP, m_candMag.mwp, sizeof(m_candMag.mwp));
            bpq_event_sol_cell(m_curEv, m_curSolIdx, BPQ_ECOL_MB,  m_candMag.mb,  sizeof(m_candMag.mb));
            bpq_event_sol_cell(m_curEv, m_curSolIdx, BPQ_ECOL_MS,  m_candMag.ms,  sizeof(m_candMag.ms));
            if (std::strcmp(m_candMag.ml,  "-") == 0) m_candMag.ml[0]  = '\0';
            if (std::strcmp(m_candMag.mwp, "-") == 0) m_candMag.mwp[0] = '\0';
            if (std::strcmp(m_candMag.mb,  "-") == 0) m_candMag.mb[0]  = '\0';
            if (std::strcmp(m_candMag.ms,  "-") == 0) m_candMag.ms[0]  = '\0';
        }
        m_candArc[0] = '\0';
        m_candValid = true;
    }
    if (m_magMask == 0u) {
        std::memcpy(&m_candMag, out, sizeof(m_candMag));
    } else {
        if (m_magMask & (1u << 0)) std::memcpy(m_candMag.ml,  out->ml,  sizeof(m_candMag.ml));
        if (m_magMask & (1u << 1)) std::memcpy(m_candMag.mwp, out->mwp, sizeof(m_candMag.mwp));
        if (m_magMask & (1u << 2)) std::memcpy(m_candMag.mb,  out->mb,  sizeof(m_candMag.mb));
        if (m_magMask & (1u << 3)) std::memcpy(m_candMag.ms,  out->ms,  sizeof(m_candMag.ms));
    }
    ```
    Además, en `bpq_mag_station_mags()` / caché `m_magSta`, invalidar/reemplazar sólo los slots presentes en `m_magMask` (no borrar las magnitudes por estación de las otras 3 magnitudes).
- **Verificación / Test**:
  - Test UI/unitario: sembrar candidata con `ML="4.2-5"` y `Mwp="4.0-4"`, ejecutar `calculate` sólo en `Mwp` (`m_magMask = 1u << 1`) y verificar que `ML` permanece `"4.2-5"` mientras `Mwp` toma el nuevo valor.

---

### [C4] El override de puerta de distancia (`dist[deg]`) se comparte entre las 4 magnitudes, corrompe profundidades y nunca se pasa a `csnmags`

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_magpanel.c:16-52, 181-220, 333-390`
  - `ew_gui_tools/csnhypodbpQT/c/bpq_mag.c:15-47`
  - `ew_gui_tools/csnhypodbpQT/c/bpq_locate.c:233-238`
  - Referencia de contrato en `AGENTS.md`: *"con red regional Ms/Mb quedan vacías por la puerta estándar (20–160° / 5–105°) y se bajan a mano con el override"*.
- **Síntoma**:
  1. **El override no funciona en absoluto al calcular**: el analista selecciona `Ms`, baja `dist[deg]` de `20..160` a `1..20`, la tabla de estaciones ahora muestra las estaciones regionales `"en uso"` y descarga trazas de 700 s, pulsa `calculate` y **`Ms` sigue dando vacío (`"-"`)** porque `csnmags` se ejecuta contra `$EW_PARAMS/csnmags.d` sin el override de distancia (y además ignora `cfg->mag_config_file` si es distinto de `$EW_PARAMS/csnmags.d`).
  2. **Contaminación cruzada entre magnitudes**: `BpqMagPanel` guarda un único `CsnhypodbpMagGateOv gate` en vez de uno por magnitud (`gate[4]`). Si el analista baja la puerta de `Ms` a `1..20°` y cambia el selector a `ML` o pulsa `calculate all`, `ML` (`0..600 km`), `Mwp` y `Mb` quedan filtradas con la puerta `1..20°` de `Ms`.
  3. **Corrupción de puerta de profundidad**: `bpq_magpanel_create` y `bpq_magpanel_gate_reset` inicializan `p->gate.min_depth = p->cfg.ml_min_depth` y `p->gate.max_depth = p->cfg.ml_max_depth`. Cuando `gate.on = 1`, `csnhypodbp_mag_gate_check_ov` aplica la profundidad de `ML` a `Mwp`, `Mb` y `Ms`.
- **Causa raíz**:
  - En `struct BpqMagPanel` (`c/bpq_magpanel.c:18`), `CsnhypodbpMagGateOv gate;` es escalar en lugar de `CsnhypodbpMagGateOv gate[BPQ_MAG_KINDS];`.
  - `bpq_mag_run` (`c/bpq_mag.c:15`) y `bpq_locate_run` (`c/bpq_locate.c:196`) no reciben las puertas activas ni pasan `cfg->mag_config_file`: delegan directo a `csnhypodbp_mag_run` / `csnhypodbp_locate_run` (`../csnhypodbp/csnhypodbp_locate.c:761, 1283`), que lee literal `$EW_PARAMS/csnmags.d` y sólo le adjunta `WindowOverridesFile`.
- **Cómo se repara** (100 % dentro de `csnhypodbpQT`, sin romper `../csnhypodbp/`):
  1. En `c/bpq_magpanel.c`:
     - Cambiar `CsnhypodbpMagGateOv gate;` por `CsnhypodbpMagGateOv gate[BPQ_MAG_KINDS];`.
     - Crear un helper `gate_defaults_for_kind(const CsnhypodbpMagCfg *c, int kind, CsnhypodbpMagGateOv *g)` que copie `min_delta`, `max_delta`, `min_depth` y `max_depth` **del `kind` correspondiente** (`ml_*`, `mwp_*`, `mb_*`, `ms_*`) con `g->on = 0`.
     - En `bpq_magpanel_set_kind`, `bpq_magpanel_gate_set`, `bpq_magpanel_gate_reset`, `bpq_magpanel_gate_get`, `bpq_magpanel_rebuild` y `bpq_magpanel_build_overrides`, indexar siempre `p->gate[kind]` (y exportar `bpq_magpanel_gate_get_kind(const BpqMagPanel *p, int kind, double *min_d, double *max_d, int *is_override)` en `c/bpq_capi.h`).
  2. Para que `csnmags` reciba tanto `cfg->mag_config_file` como los overrides de puerta de las 4 magnitudes:
     - Definir en `c/bpq_capi.h`:
       ```c
       typedef struct {
           int    on;
           double min_deg;
           double max_deg;
       } BpqMagGate;
       ```
     - Añadir un helper en `c/bpq_mag.c` que genere un directorio temporal `ew_params_ov` con un `csnmags.d` derivado de `cfg->mag_config_file` (resuelto igual que `load_mag_cfg`: ruta absoluta, o `$EW_PARAMS/<mag_config_file>`, o `<mag_config_file>`):
       - Copiar el archivo base filtrando las claves overrideadas y anexando al final, para cada `k` con `gates[k].on != 0`:
         - `k == 0` (`ML`): `Ml_DistType epicentral` (o conservar si es grados, pero si `Ml_DistType` usa km convertir `max_deg * 111.1949` a `Ml_MaxDist` **y** escribir `Ml_MinDelta` / `Ml_MaxDelta` según lo que `csnmags` evalúe: revisar en `bpq_magpanel` que `csnhypodbp_mag_gate_check_ov` compara `dist_deg` contra `ov->min_delta..max_delta` y si `!ov->on` usa `ml_max_dist` km; en `csnmags`, `Ml_MaxDist` está en km y `Ml_MinDelta`/`Ml_MaxDelta` en grados, así que con `gates[0].on` escribir `Ml_MinDelta <min_deg>`, `Ml_MaxDelta <max_deg>` y `Ml_MaxDist <max_deg * 111.195>` para que ambas puertas de `csnmags` acepten el rango).
         - `k == 1` (`Mwp`): `Mwp_MinDelta <min_deg>` y `Mwp_MaxDelta <max_deg>`.
         - `k == 2` (`Mb`): `Mb_MinDelta <min_deg>` y `Mb_MaxDelta <max_deg>`.
         - `k == 3` (`Ms`): `Ms_MinDelta <min_deg>` y `Ms_MaxDelta <max_deg>`.
       - Copiar/enlazar en ese directorio temporal los archivos auxiliares referenciados de `$EW_PARAMS` o pasar `ew_params_dir` apuntando a un subdirectorio temporal que contenga ese `csnmags.d` y symlinks a las entradas de `ew_params_dir` (en Linux/WSL `symlink()` de cada entrada de `ew_params_dir` excepto `csnmags.d` toma < 1 ms y permite que `csnhypodbp_mag_run` y `csnhypodbp_locate_run` encuentren tanto `csnmags.d` modificado como `StaFile`/modelos `.crh`/`.hyp` sin tocar ni una línea de `../csnhypodbp/csnhypodbp_locate.c`!). Limpiar el directorio temporal al terminar la corrida.
     - Pasar `const BpqMagGate gates[BPQ_MAG_KINDS]` desde `BpqMainWindow` a `BpqLocateJob` / `BpqMagJob` -> `bpq_locate_run` / `bpq_mag_run`.
- **Verificación / Test**:
  - En `tests/test_magpanel.c`:
    1. Verificar que fijar `bpq_magpanel_gate_set(p, 1.0, 20.0)` con `kind = BPQ_MAG_MS` **no modifica** la puerta al cambiar a `BPQ_MAG_ML` o `BPQ_MAG_MWP`, y que volver a `BPQ_MAG_MS` conserva `1.0..20.0`.
    2. Verificar que `min_depth`/`max_depth` de `Ms`/`Mb`/`Mwp` conservan sus valores propios cuando `gate[kind].on == 1`.
    3. Añadir un test con un mock/script de `csnmags` que inspeccione el `csnmags.d` recibido y compruebe que `Ms_MinDelta 1` y `Ms_MaxDelta 20` llegan efectivamente al proceso hijo.

---

### [C5] Picks manuales registran/emiten el canal equivocado (`HHZ` en vez del canal clicado) y corrupción/contaminación en `.picks`

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:1886-1906` (`emitManualPick`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:1994-2004` (`onTraceRightClicked`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:2781-2797` (`confirmCandidate`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_manual.c:121-134, 174-241`
- **Síntoma**:
  1. En la vista de 3 canales (`HHZ`, `HHN`, `HHE`) o multibanda (`HHZ` + `HNZ`), el sismólogo pica una fase **S** sobre la componente horizontal `HHE` (fila 2). El pick manual se guarda en `BpqManual` y se emite a `OutRing` (`TYPE_PICK_SCNL`) como **`HHZ`** (el canal primario del catálogo `StaFile`), violando `AGENTS.md` (*"`locate` manda exactamente las picadas de la tabla (con su canal)"*).
  2. Al pulsar `Confirm`, `confirmCandidate()` vuelve a sobrescribir `chan` con el `chan` del catálogo (`bpq_stations_scnl`) porque la guarda está invertida (`if (!chan || !chan[0]) chan = mp[i].chan;`).
  3. Si una estación tiene `chan` vacío (`""`), `bpq_manual_save` escribe `%s %s %c %.6f\n` con sólo **3 tokens** (`STA P 1700000000.123456`). Al recargar con `bpq_manual_load`, `sscanf(line, "%31s %31s %c %lf", sta, chan, &phase, &t)` lee `"P"` dentro de `chan` y `'1'` dentro de `phase`, descartando silenciosamente el pick (`phase != 'P' && phase != 'S'`).
  4. Si existe en disco un archivo legado `.picks` v1 (sin cabecera `v2 <key>`), `file_matches_key` devuelve `1` para **cualquier** evento que aún no tenga archivo propio, inyectando picadas manuales viejas en sismos que no tienen ninguna relación.
- **Cómo se repara**:
  1. En `BpqMainWindow::emitManualPick(int row, double t)` (`ui/bpq_mainwindow.cxx:1886`):
     - Tomar el canal real de la traza clicada desde `m_chanLabels.value(row)` (que `rebuildTraceScene` llena con `m_chanRows[i].chan`).
     - Usar `m_chanRows.value(row).idx` (corregido en `[B8]` para apuntar a la entrada exacta de `StaFile` de esa banda) al consultar `net` y `loc` con `bpq_stations_scnl`, prefiriendo el `chan` de la fila clicada sobre el del catálogo:
       ```cpp
       QByteArray clickedChan = (row >= 0 && row < m_chanLabels.size())
                                ? m_chanLabels[row].toUtf8() : QByteArray();
       int catIdx = (row >= 0 && row < m_chanRows.size()) ? m_chanRows[row].idx : r.idx;
       const char *catChan = "", *net = "", *loc = "";
       if (m_staCat && catIdx >= 0)
           bpq_stations_scnl(m_staCat, catIdx, nullptr, &catChan, &net, &loc);
       const char *useChan = !clickedChan.isEmpty() ? clickedChan.constData()
                             : (catChan && catChan[0] ? catChan : "HHZ");
       bpq_manual_set(m_manual, r.sta, useChan, phase, t);
       ```
  2. En `confirmCandidate()` (`ui/bpq_mainwindow.cxx:2787-2795`), invertir la prioridad de `chan` y buscar `(sta, mp[i].chan)` en `bpq_stations_scnl_for_chan` (nuevo helper C que busca la banda exacta para obtener `net` y `loc` correctos):
     ```cpp
     const char *catChan = "", *net = "", *loc = "";
     if (m_staCat)
         bpq_stations_scnl_for_chan(m_staCat, mp[i].sta, mp[i].chan, &catChan, &net, &loc);
     const char *chan = mp[i].chan[0] ? mp[i].chan : catChan;
     ```
  3. En `c/bpq_manual.c`:
     - En `bpq_manual_save` (línea 176): si `all[i].chan[0] == '\0'`, escribir `"-"`:
       ```c
       fprintf(fp, "%s %s %c %.6f\n",
               all[i].sta, all[i].chan[0] ? all[i].chan : "-",
               all[i].phase, all[i].t);
       ```
     - En `bpq_manual_load` (línea 232): si `strcmp(chan, "-") == 0`, convertir a `chan[0] = '\0'`.
     - En `bpq_manual_load` / `file_matches_key`: cuando `m->event_key[0] != '\0'`, el fallback al archivo legado `m->path` (sin sufijo `.<event_key>`) **sólo** debe aceptarse si tiene cabecera `v2 <key>` que coincida exactamente con `m->event_key` (o prefijo `<qid>_` cuando `qid > 0`), **nunca** cuando carece de cabecera `v2`.
- **Verificación / Test**:
  - En `tests/test_manual.c`:
    1. Guardar un pick con `chan = ""` -> `bpq_manual_save` -> `bpq_manual_load` y comprobar que el pick se recupera intacto con `chan = ""`, `phase = 'P'`, `t` exacto.
    2. Crear un archivo legado `state.picks` formato v1 sin cabecera `v2`, configurar `bpq_manual_set_event(m, "999_1700000000")` y comprobar que `bpq_manual_load` **no** carga esos picks ajenos (`bpq_manual_count(m) == 0`).
  - En `tests/test_emit.c` / UI: picar `S` en la fila `HHE` y comprobar que `bpq_manual_get` y el mensaje `TYPE_PICK_SCNL` llevan `HHE`, no `HHZ`.

---

### [C6] Condición invertida en `OverlayColor` y desreferencia nula de `BpqMap`

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_map.c:122-126` (`load_overlays`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_map.c:457-485` (`bpq_map_draw`)
- **Síntoma**:
  1. Todas las directivas válidas `OverlayColor <layer> #RRGGBB` en `csnhypodbpqt.d` son **ignoradas al 100 %** (las capas `.lines` se dibujan siempre con su color por defecto).
  2. Si alguien escribe un color inválido en `OverlayColor`, `csnhypodbp_view_parse_color` devuelve `-1` (distinto de cero = verdadero en C) y se llama a `ewgui_overlay_set_color` con `double rgb[3]` **sin inicializar de la pila** (comportamiento indefinido).
  3. Si `bpq_map_draw(c, nullptr)` se invoca sin `BpqMap` (`c->map` se documenta como anulable en `c/bpq_capi.h:300`), las líneas 460 (`m->prof.n`) y 479 (`m->ov`) provocan `SIGSEGV`.
- **Causa raíz**:
  - `csnhypodbp_view_parse_color` devuelve **`0` en éxito** y **`-1` en error** (`../csnhypodbp/csnhypodbp_view.h:151`; ver uso correcto en `c/bpq_config.c:115`). En `c/bpq_map.c:124` se escribió `if (csnhypodbp_view_parse_color(cfg->overlay_color_hex[i], rgb))` sin `== 0`.
- **Cómo se repara**:
  1. En `c/bpq_map.c:122-126`:
     ```c
     for (i = 0; i < cfg->noverlay_color; i++) {
         double rgb[3] = {0.0, 0.0, 0.0};
         if (csnhypodbp_view_parse_color(cfg->overlay_color_hex[i], rgb) == 0)
             ewgui_overlay_set_color(&m->ov, cfg->overlay_color_name[i],
                                     rgb[0], rgb[1], rgb[2]);
     }
     ```
  2. En `c/bpq_map.c:457-485` (`bpq_map_draw`), envolver los accesos a `m->prof` y `m->ov` en `if (m) { ... }`.
- **Verificación / Test**:
  - En `tests/test_map.c`, cargar un `.lines` de prueba con `OverlayColor test_layer #ff0000`, renderizar sobre un `cairo_image_surface_t` y verificar que los píxeles de la línea son rojos (`R > 200, G < 30, B < 30`), y llamar `bpq_map_draw(&scene, NULL)` verificando que no crashea.

---

### [C7] `TYPE_HEARTBEAT` nunca se envía a los anillos de EarthWorm

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_rings.c:227-231` (`bpq_rings_heartbeat`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_ring_worker.cxx:60-66, 93-100`
- **Síntoma**:
  - En ejecución bajo `startstop` (`MOD_CSNHYPODBPQT` 172), `status` y `statmgr` nunca reciben latidos del módulo: `bpq_rings_heartbeat` devuelve `1` cada `HeartBeatInterval` segundos pero **no publica ningún mensaje en ningún anillo**.
- **Causa raíz**:
  - `bpq_rings_heartbeat` contiene únicamente:
    ```c
    if (!r) return -1;
    return ewgui_heartbeat_due(&r->hb, now_epoch, r->cfg.heartbeat_s);
    ```
    Faltó formatear `"%ld %d\n"` y llamar a `ewgui_ring_put`. Además, `m_hbTimer` en `BpqRingWorker::start()` espera `1000 ms` antes del primer tick en lugar de emitir el latido inicial al arrancar.
- **Cómo se repara**:
  1. En `c/bpq_rings.c:227`:
     ```c
     int bpq_rings_heartbeat(BpqRings *r, double now_epoch)
     {
         char msg[64];
         int n;
         EwguiLogo logo;
         EwguiRing *dst;
         if (!r) return -1;
         if (!ewgui_heartbeat_due(&r->hb, now_epoch, r->cfg.heartbeat_s))
             return 0;
         n = snprintf(msg, sizeof(msg), "%ld %d\n", (long)now_epoch, r->pid);
         if (n <= 0 || (size_t)n >= sizeof(msg)) return -1;
         logo.instid = r->instid;
         logo.mod    = r->modid;
         logo.type   = r->type_hb;
         /* Latir en OutRing si esta adjunto (como csntvpQT/csnhypodbp), si no en InRing */
         dst = ewgui_ring_is_attached(&r->out) ? &r->out :
               (ewgui_ring_is_attached(&r->in) ? &r->in : NULL);
         if (!dst) return -1;
         return ewgui_ring_put(dst, logo, msg, (size_t)n) == 0 ? 1 : -1;
     }
     ```
  2. En `BpqRingWorker::start()` (`ui/bpq_ring_worker.cxx:65`), invocar `heartbeatNow();` inmediatamente después de adjuntar los anillos para registrar el módulo al instante ante `statmgr`.
- **Verificación / Test**:
  - En `tests/test_rings.c`, llamar `bpq_rings_heartbeat(r, 1700000000.0)` sobre el anillo de prueba, leer del anillo con `ewgui_ring_get` y comprobar que llega un mensaje con `logo.type == TYPE_HEARTBEAT`, `logo.mod == MOD_CSNHYPODBPQT` y cuerpo `"1700000000 <pid>\n"`.

---

### [B1] Los mensajes `TYPE_MAGNITUDE` en vivo no refrescan las tablas *Eventos*, *Origins* ni `BpqPreviewPanel`

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_ring_worker.cxx:72-85, 125-132`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:815-821, 2910-2921`
- **Síntoma**:
  - En operación en tiempo real, el ARC (`TYPE_HYP2000ARC`) llega primero y el evento aparece en *Eventos* con `ML = "-"`, `Mwp = "-"`. Segundos después `csnmags` publica `TYPE_MAGNITUDE` en `InRing`/`InRingRaw`. `bpq_events_feed_mag` actualiza la estructura C en segundo plano, pero **la tabla *Eventos*, la tabla *Origins* y el panel superior `Selected solution` siguen mostrando `"-"` indefinidamente** hasta que por casualidad llegue otro ARC nuevo.
  - Además, si llega un `TYPE_MAGNITUDE` con método `CSNMan` (cuyo `nvals == 0` porque no lista canales individuales), `onMagReceived` hace `if (m.nvals <= 0) return;` antes de refrescar la vista.
- **Causa raíz**:
  - `BpqRingWorker::drainNow()` sólo emite `eventsChanged()` cuando `m_narc != before`. La llegada de magnitudes incrementa `m_nmag`, no `m_narc`.
  - `BpqMainWindow::onMagReceived` sólo almacena `csnhypodbp_magsta_store` si `m.nvals > 0` y llama a `renderMagnitudes()`, sin notificar a `m_eventsModel`, `m_originsModel` ni `renderPreview()`.
  - Nota adicional: en `bpq_mainwindow.cxx:818`, `connect(m_ringWorker, &BpqRingWorker::magReceived, this, &BpqMainWindow::onMagReceived, Qt::DirectConnection)` fuerza innecesariamente `DirectConnection` (aunque hoy `m_ringWorker` vive en el hilo GUI, si en el futuro se mueve a un `QThread` sería una carrera directa sobre widgets Qt). Usar `Qt::AutoConnection` (el default).
- **Cómo se repara**:
  1. Añadir en `BpqEventsModel` y `BpqOriginsModel` un método ligero `notifyMagnitudesChanged()` que emita `dataChanged(index(0, firstMagCol), index(rowCount()-1, lastMagCol))` **sin hacer `beginResetModel()`** (así no parpadea la tabla ni se pierde el scroll/selección).
  2. En `BpqMainWindow::onMagReceived(const BpqMagMsg &m)`:
     ```cpp
     void BpqMainWindow::onMagReceived(const BpqMagMsg &m)
     {
         int slot = csnhypodbp_mag_type_slot(m.magtype);
         if (slot >= 0 && m.qid > 0 && m.nvals > 0)
             csnhypodbp_magsta_store(&m_magSta, m.qid, m.mod, slot, m.vals, m.nvals);

         if (m_eventsModel)  m_eventsModel->notifyMagnitudesChanged();
         if (m_originsModel) m_originsModel->notifyMagnitudesChanged();
         renderPreview();
         if (m_magPanel) renderMagnitudes();
     }
     ```
  3. Cambiar `Qt::DirectConnection` en `bpq_mainwindow.cxx:818` al default (`Qt::AutoConnection`).
- **Verificación / Test**:
  - En `tests/test_ui.cxx` (o `test_rings`), alimentar primero un ARC sin magnitudes, verificar `ML == "-"`, alimentar luego `TYPE_MAGNITUDE` (`ML 4.3`) sin ningún ARC adicional y verificar que `m_eventsModel`, `m_originsModel` y `BpqPreviewPanel` muestran `4.3-...` inmediatamente.

---

### [B2] Mezcla de magnitudes entre orígenes del mismo módulo en BD, falta de proyección a nivel de evento en vivo y `Mww` desconectado del panel superior

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_db.c:218-245`
  - `ew_gui_tools/csnhypodbpQT/c/bpq_events.c:36-96, 289-369, 391-458`
  - `ew_gui_tools/csnhypodbpQT/c/bpq_magmsg.c:44-80`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:2687-2725, 3574-3607`
- **Síntoma**:
  1. **Sobrescritura entre orígenes en BD**: cuando un evento tiene varias iteraciones o confirmaciones del mismo localizador (p. ej. 4 orígenes `hyp2000_ring`, `mod=163`, versiones `1:I`, `2:I`, `3:I` y `4` confirmada), `bpq_db.c` carga las magnitudes de cada origen llamando `bpq_events_feed_mag_event`, que busca coincidencia **sólo por `(qid, mod)`** e ignora `version`/`origin_id`. Resultado: la última fila procesada del loop pisa las magnitudes de **todas** las versiones de ese `mod` (y si `qid=0, mod=0` en IDs externos, todos los orígenes del evento se pisan entre sí). Además, si un origen tiene una magnitud automática y una `CSNMan` del mismo tipo, gana la última que devuelva SQL en lugar de priorizar `CSNMan`.
  2. **Pérdida de magnitud en fila maestra en vivo**: si `TYPE_MAGNITUDE` llega para la solución 1 (se consume de `e->pending`) y segundos después llega una iteración 2 del localizador que pasa a ser la solución preferida, `g->mag[sol2]` nace vacío. Como `bpq_event_cell` lee únicamente `g->mag[g->pref]`, la fila maestra de *Eventos* **pierde sus magnitudes y vuelve a `"-"`** hasta que `csnmags` recalcule, contradiciendo `AGENTS.md` (*"Las magnitudes se guardan a nivel de evento y se proyectan a todas las soluciones, así la maestra las muestra siempre"*).
  3. **`Mww` siempre `"-"` en el panel superior (`BpqPreviewPanel`)**:
     - `mag_slot_of` en `c/bpq_events.c:68` sólo acepta `ML`, `Mwp`, `Mb`, `Ms` (4 slots) y descarta `Mww` de PostgreSQL y de `TYPE_MAGNITUDE`.
     - `renderPreview()` (`ui/bpq_mainwindow.cxx:2699, 2715`) pasa literal `""` en el argumento `mww` tanto de `csnhypodbp_preview_from_candidate` como de `csnhypodbp_preview_from_selected`.
     - `mwwFinished()` (`ui/bpq_mainwindow.cxx:3574`) nunca guarda el valor formateado de `Mww` para el preview ni llama a `renderPreview()`.
- **Cómo se repara**:
  1. **Ampliar slots de magnitud en `BpqGroup` a 5 (`ML`, `Mwp`, `Mb`, `Ms`, `Mww`)**:
     - En `c/bpq_events.c`, definir `#define BPQ_GROUP_MAG_SLOTS 5` (`0=ML, 1=Mwp, 2=Mb, 3=Ms, 4=Mww`) y reconocer `"Mww"`/`"MWW"` en `mag_slot_of`.
     - Añadir en `BpqGroup` un arreglo a nivel de evento `char ev_mag[BPQ_GROUP_MAG_SLOTS][24]; int ev_mag_manual[BPQ_GROUP_MAG_SLOTS];` además del arreglo por solución `g->mag[sol][slot]`.
     - Regla de lectura clara:
       - `bpq_event_cell` (tabla maestra *Eventos*): lee `g->mag[g->pref][slot]`, y si está vacío cae a `g->ev_mag[slot]` (proyección a nivel de evento: la maestra nunca queda en `"-"` si el evento ya tiene magnitud).
       - `bpq_origin_cell` y `bpq_event_sol_cell` (tabla *Origins*, Pin y solución seleccionada): leen `g->mag[sol][slot]` (magnitud exacta de ese origen, con fallback opcional a `g->ev_mag[slot]` sólo para `Mww` que es a nivel de evento, o según `BPQ_ECOL_*` + nuevo getter `bpq_event_mww(g, sol_idx, buf, cap)`).
  2. **Match exacto por `(qid, mod, version)` y prioridad `CSNMan`**:
     - En `BpqMagMsg` (`c/bpq_capi.h`), agregar `int version; int has_version;`.
     - En `bpq_magmsg_parse` (`c/bpq_magmsg.c:55`), si el primer token de línea 1 tiene formato `<qid>:<mod>:<ver>` (como emite `CSNMan`), poblar `out->qid`, `out->mod`, `out->version` y `out->has_version = 1`.
     - En `c/bpq_db.c:231-244`, al cargar magnitudes del origen `o[j]` (que acaba de insertarse en un índice exacto de solución o cuyo `(qid, mod, version, confirmed)` se conoce), asignar las magnitudes **directamente a esa solución** (por ejemplo mediante `bpq_events_set_origin_mag(e, o[j].event_id, &s, mag_type, method, val, nsta)`), respetando prioridad: una magnitud con `strcmp(method, "CSNMan") == 0` sobrescribe a una automática del mismo slot, pero una automática **no** sobrescribe a una `CSNMan` ya cargada en ese mismo origen.
  3. **Conectar `Mww` a `BpqPreviewPanel`**:
     - Guardar `char m_candMww[24]` en `BpqMainWindow` (limpiado al cambiar de evento y poblado desde el evento/origen actual o cuando `mwwFinished` termina con `r->ok`: `snprintf(m_candMww, sizeof(m_candMww), "%.2f-%d", r->mww, r->nused)` y también persistido en `BpqGroup` del evento actual para que sobreviva cambios de pestaña).
     - En `renderPreview()`, pasar `mwwStr` real (en lugar de `""`) a `csnhypodbp_preview_from_candidate` y `csnhypodbp_preview_from_selected`, y llamar `renderPreview()` al final de `mwwFinished()`.
- **Verificación / Test**:
  - En `tests/test_db.c`: insertar en SQL un evento con dos orígenes `1000:163:1:I` (`ML=4.0`) y `1000:163:2` (`ML=4.4`, `CSNMan`) más `Mww=4.5`; comprobar que en `Origins` la fila `v=1` muestra `4.0` y la fila `v=2` muestra `4.4` (sin pisarse), y que `bpq_event_mww` devuelve `"4.5-..."`.
  - En `tests/test_events.c`: alimentar ARC v1 + `TYPE_MAGNITUDE ML 4.2`, luego alimentar ARC v2 (que pasa a preferida) sin nuevo `TYPE_MAGNITUDE`, y verificar que `bpq_event_cell(..., BPQ_ECOL_ML, ...)` sigue mostrando `"4.2-..."`.

---

### [B3] La solución candidata del `locate` (`kind = 2`) nunca se dibuja en el mapa en planta ni en el perfil

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:868-905` (`buildPoints`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:2595-2652` (`locateFinished`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:2888-2904` (`discardCandidate`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_map.c:37, 471`, `c/bpq_profile.c:108, 178`
- **Síntoma**:
  - `AGENTS.md` especifica: *"Ambos [planta y perfil] dibujan la solución preferida (destacada), todas las soluciones del evento en Origins y la candidata del `locate`"*.
  - Aunque `bpq_map.c` y `bpq_profile.c` ya tienen implementado el estilo naranja `kind == 2` para la candidata, al ejecutar `locate` **no aparece ningún marcador de la candidata** ni en el mapa ni en el perfil de subducción.
- **Causa raíz**:
  - En `BpqMainWindow::buildPoints` (`ui/bpq_mainwindow.cxx:888`) quedó un comentario pendiente: `/* La candidata del locate sera kind 2 en la fase 5; aqui van las soluciones existentes del evento. */`. Ni `locateFinished` ni `discardCandidate` reconstruyen los puntos de mapa/perfil.
- **Cómo se repara**:
  1. Separar en `BpqMainWindow` la actualización de puntos `rebuildMapProfilePoints(bool resetAutoFrame)` de `buildPoints(const BpqGroup *ev)`:
     - Cuando `resetAutoFrame == true` (sólo al cambiar a un **evento distinto**), resetear `m_mapUserView = false; m_profUserView = false;` y re-elegir el perfil más cercano a la preferida.
     - Cuando `resetAutoFrame == false` (al terminar `locate`, al pulsar `Discard`, al confirmar o al cambiar selección en `Origins`), mantener intacto el zoom/paneo del usuario y actualizar únicamente la lista de marcadores `m_pts`.
  2. Al final de la lista `m_pts`, si `m_candValid` es verdadero (y corresponde al evento actual), agregar un punto con:
     ```cpp
     BpqMapPoint cp;
     cp.lat      = m_cand.lat;
     cp.lon      = m_cand.lon;
     cp.depth_km = m_cand.depth;
     cp.mag      = 0.0;
     cp.kind     = 2; /* candidata naranja */
     cp.selected = 0;
     m_pts.push_back(cp);
     m_ptSol.push_back(-1); /* no seleccionable en tabla Origins */
     ```
  3. En `selectOriginByPt(int idx)` (`ui/bpq_mainwindow.cxx:1545`), verificar `if (idx < 0 || idx >= m_ptSol.size() || m_ptSol[idx] < 0) return;` para que un clic sobre la candidata naranja no intente seleccionar la fila `-1` en `Origins`.
  4. Llamar `rebuildMapProfilePoints(false)` en `locateFinished()`, `discardCandidate()` y `confirmCandidate()`.
- **Verificación / Test**:
  - En `tests/test_ui.cxx` / `--dump`: tras un `locate` válido (`m_candValid == true`), verificar que `m_npts == nsols + 1` y que el último punto de `m_mapScene.pts` / `m_profScene.pts` tiene `kind == 2` con `(lat, lon, depth)` de `m_cand`; tras `Discard`, verificar que `m_npts == nsols`.

---

### [B4] Mensajes en vivo de otros sismos resetean zoom/paneo de mapa/perfil y destruyen la candidata si no hay Pin

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:5097-5129` (`refreshFromStore`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:625-669` (lambda `currentRowChanged` de `m_eventsView`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:870-876` (`buildPoints`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:1656-1671` (`refreshStations`)
- **Síntoma**:
  1. El analista hace zoom sobre una zona en el mapa o en el perfil de subducción. Llega por el anillo cualquier mensaje ARC (incluso de **otro sismo distinto**). `refreshFromStore()` hace `m_eventsModel->refresh()` (`beginResetModel`/`endResetModel`) y `selectRow(keepRow)`, lo cual dispara `currentRowChanged` -> `buildPoints()`, que ejecuta `m_mapUserView = false; m_profUserView = false;` y **borra el zoom y el paneo del analista**.
  2. Si el analista seleccionó otra fila en *Origins* (sin activar `Pin`) o acaba de correr `locate` y está evaluando la candidata (`Confirm`/`Discard`), la llegada de cualquier ARC de fondo re-ejecuta `m_originsView->selectRow(m_originsModel->rowForPreferred())`. Al cambiar `solKey(sol)` en `refreshStations()`, se ejecuta `m_candValid = false;` y **la solución candidata recién calculada se pierde frente a los ojos del analista**.
- **Causa raíz**:
  - `currentRowChanged` de `m_eventsView` trata toda re-selección post-`beginResetModel` exactamente igual que si el usuario hubiera hecho clic en un evento nuevo.
- **Cómo se repara**:
  1. En `refreshFromStore()` (`ui/bpq_mainwindow.cxx:5097`), antes de `m_eventsModel->refresh()`, capturar:
     - `QString prevEventKey = m_selEventKey;`
     - `QString prevOriginKey;` (la clave `m_originsModel->keyAt(curOrigRow)` de la fila actualmente seleccionada en `m_originsView`, y un booleano `wasFollowingPref` que indique si antes del refresh el usuario tenía seleccionada la preferida o una fila específica / tenía `m_candValid`).
  2. En el handler `currentRowChanged` de `m_eventsView` (o bloqueando señales de `selectionModel()` durante la restauración cuando `sameEvent == true`):
     - Calcular `bool sameEvent = (!prevEventKey.isEmpty() && prevEventKey == newEventKey);`.
     - Si `sameEvent` es `true`:
       - **No** resetear `m_mapUserView` ni `m_profUserView` (`rebuildMapProfilePoints(/*resetAutoFrame=*/false)`).
       - Actualizar `m_curEv = ev` y `m_originsModel->setEvent(ev)` preservando la fila de origen por `prevOriginKey` si `bpq_pin_active(&m_pin) || m_candValid || !wasFollowingPref` (sólo saltar a `rowForPreferred()` cuando el usuario estaba en la preferida, no tenía Pin y no tenía `m_candValid` pendiente).
       - Si el `solKey(sol)` efectivo no cambió, **no** reiniciar `m_candValid`, ni `m_waveT0`/`m_waveSpan`, ni disparar un refetch innecesario de ondas.
- **Verificación / Test**:
  - Test en `test_ui`: seleccionar evento A, hacer zoom en mapa (`zoom != auto`), seleccionar un origen no preferido o activar candidata `m_candValid`, inyectar un evento B más reciente en `BpqEvents` + `refreshFromStore()`, y verificar que:
    1. El evento A sigue seleccionado en *Eventos*.
    2. El zoom/centro del mapa de A **no se movió**.
    3. El origen elegido y `m_candValid` de A **siguen intactos**.

---

### [B5] Colisión de `bpq_origin_key` entre iteración (`:I`) y confirmación manual de la misma versión

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_pin.h:26-27`, `c/bpq_pin.c:9-19`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_events_model.cxx:197-207` (`BpqOriginsModel::keyAt`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:89-96` (`solKey`)
- **Síntoma**:
  - En *Origins* pueden coexistir una iteración automática `<event>:163:2:I` (`confirmed = 0`) y una confirmación `<event>:163:2` (`confirmed = 1`) si provienen de BD o antes del incremento de versión. Ambas producen exactamente la misma clave `"163:2"` (o `"<qid>:163:2"`), por lo que `rowForKey` selecciona siempre la primera fila y `Pin` fija la fila equivocada.
- **Cómo se repara**:
  - Extender la generación de clave con el flag `confirmed` (p. ej. `bpq_origin_key_sol(const CsnhypodbpEventSol *s, char *buf, size_t cap)` que formatee `"%d:%d:%u%s", s->qid, s->mod, s->version, s->confirmed ? ":C" : ""`).
  - Usar `bpq_origin_key_sol` de forma uniforme en `BpqOriginsModel::keyAt`, `solKey()` y `pinOrigin()`.
  - En `BpqOriginsModel::rowForKey(const QString &key)`, si no hay match exacto y `key` no termina en `":C"` (compatibilidad con scripts de test `--pin qid:mod:ver` / `--click`), hacer un segundo pase comparando el prefijo `<qid>:<mod>:<ver>`.
- **Verificación / Test**:
  - En `tests/test_pin.c`, crear un evento con dos soluciones `(qid=10, mod=163, ver=1, confirmed=0)` y `(qid=10, mod=163, ver=1, confirmed=1)` y comprobar que sus claves son distintas y cada una resuelve a su índice exacto.

---

### [B6] `BpqPreviewPanel::render` deja marcado un `QRadioButton` deshabilitado cuando `prefMag == -1`

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_preview_panel.cxx:73-74, 179-191`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_preview_panel.h:35-48`
- **Síntoma**:
  - El analista mira un evento con `ML = 4.1-6` (radio `ML` marcado) y luego selecciona un evento recién detectado que aún no tiene ninguna magnitud (`ML/Mwp/Mb/Ms/Mww` todas en `"-"`, `prefMag == -1`). Aunque los 5 radios se deshabilitan, **el radio `ML` queda visualmente marcado** y `m_preview->prefMag()` sigue devolviendo `0` en vez de `-1`.
- **Causa raíz**:
  - `QButtonGroup` tiene `exclusive == true` por defecto: Qt ignora `setChecked(false)` sobre el botón actualmente marcado si ningún otro botón del grupo pasa a `true`.
- **Cómo se repara**:
  - Guardar `QButtonGroup *m_grp = nullptr;` como miembro de `BpqPreviewPanel`.
  - Al actualizar los radios en `BpqPreviewPanel::render`:
    ```cpp
    m_grp->setExclusive(false);
    for (int k = 0; k < 5; ++k) {
        const bool has = (mag[k][0] != '\0' && std::strcmp(mag[k], "-") != 0);
        m_radio[k]->blockSignals(true);
        m_radio[k]->setEnabled(has);
        m_radio[k]->setChecked(has && vm.pref_mag == k);
        m_radio[k]->blockSignals(false);
    }
    m_grp->setExclusive(true);
    ```
- **Verificación / Test**:
  - En `tests/test_ui.cxx`, renderizar `BpqPreviewPanel` con `ML="4.0-5"` (`pref_mag=0`), verificar `panel.prefMag() == 0`, renderizar luego un evento sin magnitudes (`pref_mag=-1`) y verificar `panel.prefMag() == -1`.

---

### [B7] Techos fijos silenciosos de capacidad (`BPQ_MAX_GROUPS=128`, `BPQ_SOL_CAP_MAX=16`, `m_pts[64]`, `MAGSTA_RING=4`)

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_events.c:29-30, 191-192, 295, 323`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.h:224-225`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:868-905, 1522`
- **Síntoma**:
  1. **Congelamiento silencioso del visor tras 128 eventos**: `BPQ_MAX_GROUPS` es `128`. Al arrancar con `HistoryDays=7` se cargan `60` eventos; tras llegar `68` eventos nuevos por los anillos (pocas horas en sismicidad activa o una búsqueda con `SearchMaxEvents = 200`), `e->ngroups == 128` y `bpq_events_feed_arc` devuelve `-2` para siempre: **ningún sismo nuevo vuelve a entrar al programa**.
  2. **Descarte de iteraciones y confirmaciones tras 16 orígenes**: `BPQ_SOL_CAP_MAX` es `16`, pisando `GroupMaxSolutions` (cuyo default en `bpq_config.c:146` es `100`!). Eventos reales en la BD ya tienen ~15 orígenes; al llegar a 16, tanto nuevas pasadas de `hyp2000_ring`/`nlloc_ring` como el `Confirm` manual del analista son descartados silenciosamente (`fed = 0`).
  3. **Truncamiento de marcadores y fallo de Pin a >64 orígenes**: `m_pts[64]` y `m_ptSol[64]` truncan el mapa y hacen fallar `pinOrigin` (`bpq_mainwindow.cxx:1522`) si la solución fijada tiene índice `>= 64`.
  4. **Desalojo inmediato de magnitudes por estación**: `CSNHYPODBP_MAGSTA_RING` es `4` slots globales (apenas 1 evento con `ML+Mwp+Mb+Ms`); en cuanto llega un `TYPE_MAGNITUDE` de otro evento en vivo, se desalojan los valores por estación del evento que el analista está inspeccionando en *magnitudes*.
- **Cuidado crítico con punteros a `BpqGroup`**:
  - `BpqMainWindow` (`m_curEv`, `m_pinEvent`) y `BpqOriginsModel` (`m_ev`) guardan punteros `const BpqGroup *` devueltos por `bpq_events_at()`. Si `e->groups` fuera un arreglo contiguo redimensionado con `realloc`, todos esos punteros quedarían colgando (**use-after-free**).
- **Cómo se repara**:
  1. **Almacenar `BpqGroup **groups` (arreglo dinámico de punteros a `BpqGroup` alojados individualmente con `calloc`)**:
     - Así `realloc` del vector de punteros `e->groups` **jamás invalida** un `BpqGroup *` existente apuntado por `m_curEv`, `m_pinEvent` o `m_originsModel`.
     - Subir el tope de grupos en memoria a `max(4096, cfg->search_max_events + 256)`. Si algún día se alcanza ese techo en vivo, desalojar el grupo más antiguo que no coincida con un grupo protegido (o mantener una lista `retired` liberada al cerrar/limpiar si `Pin` lo retiene).
  2. **Respetar `cfg->group_max_solutions` con `sols` dinámico en `BpqGroup`**:
     - En `BpqGroup`, alojar `CsnhypodbpEventSol *sols` y arrays paralelos `mag`/`mag_manual` con capacidad `e->sol_cap` (respetando `cfg->group_max_solutions`, default `100`, tope razonable `512`).
     - Si un grupo llega a `e->sol_cap` lleno y entra una solución nueva (especialmente una confirmación manual!), **no descartarla**: desalojar la iteración automática más antigua (`!confirmed && !is_manual` y distinta de `g->pref`) para abrir hueco.
  3. **Reemplazar `m_pts[64]` y `m_ptSol[64]` en `BpqMainWindow` por `std::vector<BpqMapPoint> m_pts` y `std::vector<int> m_ptSol`**.
  4. **Ampliar la caché de magnitudes por estación en `csnhypodbpQT`**:
     - Implementar en `c/` un `BpqMagStaCache` propio de 128 entradas (o envolver `CsnhypodbpMagStaEntry entries[128]` con la misma lógica LRU de `csnhypodbp_magsta.c` de 40 líneas) para no tocar `../csnhypodbp/csnhypodbp_magsta.h` y evitar que el tráfico de anillo desaloje el evento activo.
- **Verificación / Test**:
  - En `tests/test_events.c`:
    1. Insertar 300 eventos distintos en `BpqEvents` y comprobar que `bpq_events_count(e) == 300`, que el evento más reciente está en `idx 0`, y que un `const BpqGroup *g0` tomado al principio sigue siendo un puntero válido sin corrupción de memoria (correr bajo ASan o `valgrind` si está disponible).
    2. Con `group_max_solutions = 100`, insertar 50 soluciones del mismo `qid` y verificar `bpq_event_sol_count(g) == 50`; con `group_max_solutions = 8`, insertar 8 iteraciones automáticas y luego 1 solución `confirmed = 1` y verificar que la confirmada entra desalojando una automática antigua.

---

### [B8] Estaciones multibanda en `StaFile` duplican filas/picks y estaciones fuera de `StaFile` desaparecen

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_stations.c:143-203` (`bpq_stations_build_resid`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_stations.c:255-304` (`bpq_stations_chan_rows`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_stations_model.cxx:245-275` (`BpqStationsModel::setRows`)
- **Síntoma**:
  1. En redes con velocímetro + acelerómetro en el mismo sitio (`C1.MT01.--.HHZ` y `C1.MT01.--.HNZ` en `StaFile`), `bpq_stations_build_resid` genera **4 filas** para `MT01` (`MT01 P`, `MT01 S`, `MT01 P`, `MT01 S`) en la tabla de *picking*, y `locate` envía **picks P y S duplicados** al localizador.
  2. `bpq_stations_chan_rows` asigna `out[n].idx = base_idx` (la primera línea de `StaFile` para esa estación) a todas las bandas `HH*`/`HN*`. Si la banda `HN*` tiene distinto `loc` (`00` vs `--`) o `net`, `bpq_stations_scnl(cat, idx, ...)` pide a `wstore`/SDS la red/locación de la primera banda y **no encuentra la forma de onda**.
  3. Si una solución (en vivo o histórica de BD) trae picks de una estación que ya no está o aún no fue agregada a `StaFile`, la estación **no aparece en la tabla** y al pulsar `locate` sus picks se pierden silenciosamente.
  4. `BpqStationsModel::setRows` preserva el estado de las casillas `[☑]` buscando por `idx` entero en vez de por nombre de estación `(sta, phase)`.
- **Cómo se repara**:
  1. En `bpq_stations_build_resid` (`c/bpq_stations.c:143`):
     - Deduplicar por nombre de estación `cat->s[i].sta` (quedándose con la primera aparición como índice canónico del sitio, p. ej. prefiriendo banda `HH`/`BH` sobre `HN`/`EN` si existen ambas).
     - Después de recorrer `cat`, recorrer `sol->picks` y `man` (manual overlay): para cualquier `sta` que no haya aparecido aún, agregar una entrada `CsnhypodbpStaRow` con `idx = -1`, `dist_km = 99999.0` (o mostrar `"?"` en la columna `dist[km]` cuando `idx < 0`) y poblar sus picks `A`/`M` para que el analista los vea, pueda desmarcarlos y `locate` conserve su SCNL original (`sol->picks[k].net/chan/loc`).
  2. En `bpq_stations_chan_rows` (`c/bpq_stations.c:285`):
     - Cuando se encuentra una banda coincidente en `cat->s[i]`, guardar **`out[n].idx = i`** (el índice real de esa banda en `cat`, no `base_idx`!). Si no hubo match en `cat` y es canal sintético derivado, usar `base_idx`.
  3. En `BpqStationsModel::setRows` (`ui/bpq_stations_model.cxx:262`):
     - Buscar el estado previo de `checkedP` / `checkedS` comparando **`std::strcmp(old.sta, nr.sta) == 0`** en lugar de `old.idx == nr.idx`.
- **Verificación / Test**:
  - En `tests/test_stations.c`:
    1. Cargar un `StaFile` con `MT01 HHZ C1 --` (loc `--`) y `MT01 HNZ C1 10` (loc `10`). Verificar que `bpq_stations_build_resid` produce **1 sola** `CsnhypodbpStaRow` para `MT01` (2 filas P/S en el modelo Qt), y que `bpq_stations_chan_rows` devuelve 6 canales (`HHZ, HHN, HHE, HNZ, HNN, HNE`) donde los 3 primeros tienen `idx = 0` (`loc="--"`) y los 3 últimos tienen `idx = 1` (`loc="10"`).
    2. Pasar una `CsnhypodbpEventSol` con un pick en estación `"XNEW"` ausente del `StaFile` y verificar que `"XNEW"` aparece al final de las filas construidas con su pick intacto.

---

### [B9] Claves de configuración parseadas pero ignoradas en tiempo de ejecución

- **Archivos y líneas**:
  - `ModuleLabel`: `c/bpq_config.c:76`, `c/bpq_capi.h:122-128`, `c/bpq_events.c:48-61`, `ui/bpq_preview_panel.cxx:126`
  - `HideStationsWithoutData`: `c/bpq_config.c:133, 211`, `ui/bpq_mainwindow.cxx`
  - `LogFile`: `c/bpq_config.c:131, 179`, `ui/main.cxx`
  - `InRingPick` / `PickCaptureWindowSec`: `c/bpq_rings.c:186-219`, `ui/bpq_ring_worker.cxx:40-44`
- **Síntoma y reparación por clave** (recordar: **no alterar `bpq_config_print()`** para mantener las 66 líneas de `--print-config`):
  1. **`ModuleLabel <mod_id> <etiqueta>`**:
     - Hoy `kKeys[]` incluye `"ModuleLabel"` y `BpqConfig` tiene `BpqModLabel modlabels[BPQ_MAX_MODLABELS]`, pero `bpq_config_load` no tiene rama `else if (strcmp(key, "ModuleLabel") == 0)` y `mod_label(int mod)` en `c/bpq_events.c:48` y `ui/bpq_preview_panel.cxx:126` tiene IDs `162/163/164` cableados.
     - **Reparación**: parsear `ModuleLabel <id> <label>` en `bpq_config_load` (guardando en `c->modlabels[c->nmodlabels++]`), pasar `cfg->modlabels` a `BpqEvents` al crear `bpq_events_create(cfg)` y exponer `bpq_events_mod_label(const BpqEvents *e, int mod)` (con fallback a `162->csnloc`, `163->hyp2000`, `164->NLLoc`, `mod %d`) para usarlo también en `BpqPreviewPanel`.
  2. **`LogFile <0|1|2>`**:
     - Hoy `c->logfile` se parsea pero nunca inicializa `logit` de EarthWorm (a diferencia de `csnrvQT` y `csnstaevdispQT` documentados en `AGENTS.md`: *"escribe su log propio `$EW_LOG/<proc>_<fecha>.log` con la clave `LogFile`; sin `EW_LOG` escribible baja a consola en vez de morir"*).
     - **Reparación**: añadir `c/bpq_logit.c` siguiendo el mismo patrón de `csnrvQT/c/crv_logit.c` (`logit_init("csnhypodbpQT", 0, 1024, cfg->logfile)` verificando antes que `$EW_LOG` exista y sea escribible con `access(ew_log, W_OK) == 0`, o pasando `logflag = 0` para caer a `stderr` sin abortar en entornos de test offscreen).
  3. **`HideStationsWithoutData <0|1>`**:
     - Cuando `m_cfg->hide_no_data != 0`, en la tabla de estaciones de *picking* ocultar aquellas estaciones que no tienen ningún pick (`M`/`A`) y para las cuales un fetch previo del evento actual ya confirmó ausencia total de muestras en `BpqWaveCache` (registrar un marcador negativo ligero o conjunto `m_noDataStations` por evento cuando `onWaveDone` recibe 0 muestras en todos los canales de la estación, limpiándolo al cambiar de evento). Así no dispara descargas masivas de toda la red al abrir un evento, pero oculta limpiamente estaciones muertas a medida que se visitan o pre-cargan.
  4. **`InRingPick` / `PickCaptureWindowSec`**:
     - Hoy `bpq_rings_drain` lee todos los `TYPE_PICK_SCNL` de `InRingPick` cada 500 ms y `BpqRingWorker::deliverPick` hace `(void)p; self->m_npick++;` tirándolos a la basura.
     - **Reparación**: mantener en `BpqRingWorker` (o en una estructura C `BpqPickBuf` de anillo circular acotado, p. ej. últimos 2048 picks `TYPE_PICK_SCNL`) los picks recientes recibidos por `InRingPick`, y al construir la tabla de estaciones en `refreshStations` poblar `si.caps` / `si.ncaps` (`CsnhypodbpCapPick` en `c/bpq_stations.c:171`, que **ya está preparado en `csnhypodbp_statable_build_with_resid`** pero hoy se inicializa a `0`!) filtrando los picks del buffer dentro de `[sol->otime - 5.0, sol->otime + cfg->pick_cap_win_s]`. Así `InRingPick` y `PickCaptureWindowSec` cumplen exactamente la función para la que `si.caps` fue diseñado: mostrar picks automáticos capturados del anillo que el asociador aún no incluyó en el ARC.
- **Verificación / Test**:
  - Verificar primero que `tests/test_printconfig_parity.sh` sigue pasando 100 % verde.
  - En `tests/test_config.c` + `tests/test_events.c`: declarar `ModuleLabel 165 MyLoc` y verificar que `bpq_origin_cell(..., BPQ_OCOL_MOD, ...)` devuelve `"MyLoc"`.
  - En `tests/test_stations.c`: pasar un `CsnhypodbpCapPick` dentro de `PickCaptureWindowSec` y verificar que la estación muestra el pick automático capturado.

---

### [F1] Congelamiento del hilo GUI por miles de consultas SQL síncronas (`N+1` queries en `bpq_db.c`)

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_db.c:149-285` (`load_event_ids`), `291-319` (`bpq_db_load_history`), `324-353` (`bpq_db_search`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:836-853, 5035, 5079`
- **Síntoma**:
  - `load_event_ids` ejecuta por cada evento `ewguidb_query_origins`, y dentro del ciclo `for (j = 0; j < no; j++)` ejecuta **`ewguidb_query_picks` + `ewguidb_query_magnitudes` por cada origen**.
  - Con 60 eventos iniciales × 15 orígenes = **~1.860 consultas SQL síncronas en serie sobre el hilo GUI** al abrir la ventana y al pulsar `Clear search`.
  - En `Search events…` (`SearchMaxEvents = 200` o hasta `4096`), ejecuta entre **6.000 y 60.000+ consultas SQL en el hilo principal**, dejando la ventana completamente congelada ("Application Not Responding", sin repintado ni posibilidad de cancelar) durante varios segundos o decenas de segundos.
- **Cómo se repara** (combinación de dos mejoras complementarias y seguras):
  1. **Carga perezosa (*lazy-load*) de `picks` para orígenes secundarios**:
     - Al cargar la lista de eventos (`bpq_db_load_history` / `bpq_db_search`), consultar `ewguidb_query_picks` **sólo para el origen preferido** (`o[j].origin_id == preferred_origin_id`, o el más reciente si `preferred_origin_id` está vacío) —necesario para mostrar `Nph` real de la preferida y para la firma de agrupación vivo-vs-BD—, mientras que para los otros ~14 orígenes históricos de cada evento se usa `o[j].nassoc_phases` / `o[j].nused_phases` sin bajar sus cientos de picks individuales todavía (agregando un flag `uint8_t picks_deferred` o cargándolos bajo demanda cuando el usuario selecciona ese evento en *Eventos*).
     - Sólo este cambio reduce las consultas de `Search events…` e `HistoryDays` entre **5× y 8×** de inmediato, manteniendo todos los tests síncronos (`--dump`) instantáneos.
  2. **Ejecutar `Search events…` (y `Clear search`) en un worker asíncrono `BpqDbWorker` cuando la ventana ya es interactiva**:
     - `PGconn` de `libpq` no debe compartirse concurrentemente entre dos hilos: el `BpqDbWorker` abre su propia conexión `bpq_db_open(conninfo)` para la búsqueda, puebla un `BpqEvents *tmp` independiente fuera del hilo GUI, y al terminar emite `searchReady(BpqEvents *tmp, int count)` al hilo GUI, donde `BpqMainWindow` intercambia/copia hacia `m_events` en < 1 ms mientras muestra estado `"buscando eventos…"` en la barra/botón y permite seguir moviendo la interfaz.
     - Nota para modos CLI headless (`--dump`, `--shot`, `--interact`, `--layout`): mantener la carga inicial en `BpqMainWindow` síncrona antes de `processEvents()` para no romper ningún script de test que asuma que los eventos iniciales ya están cargados al terminar el constructor.
- **Verificación / Test**:
  - En `tests/test_db.c`: verificar que al seleccionar un origen secundario (`Origins` fila `k != pref`), sus picks y residuales están presentes (cargados al seleccionar el evento o presentes en `sol->picks`).
  - Medir tiempo de carga sobre fixture con 50 eventos × 10 orígenes.

---

### [F2] Lag severo al arrastrar ventanas `t0..t1` en *magnitudes*: recálculo DSP completo y >200.000 segmentos Cairo sin diezmado por frame

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_draw_mag.c:107-158` (`draw_waveform`), `281-331` (`bpq_mag_draw`)
- **Síntoma**:
  - En `Procesar -> magnitudes`, especialmente en `Ms` o `Mb` (`MagFetchSeconds = 700 s`, a 100 Hz = **70.000 muestras × 3 canales = 210.000 muestras**), arrastrar con el mouse el borde `t0`, `t1` o la barra superior de la ventana se siente pesado y entrecortado: **cada píxel de movimiento del mouse** dispara un `update()` que:
    1. Re-ejecuta `csnhypodbp_magview_build` (deconvolución Wood-Anderson / integración Mwp / filtro Butterworth IIR de Mb/Ms) sobre las 210.000 muestras, aunque **durante el arrastre de la ventana ni la traza cruda, ni el tipo de magnitud, ni `view_t0`/`view_span` cambian en absoluto**.
    2. Dibuja las 210.000 muestras una por una con `cairo_line_to` dentro de un ancho de ~900 px (~230 muestras apiladas por columna de píxel!) sin envolvente `min/max` por columna, a diferencia de `c/bpq_traces.c:77-115` que sí diezma cuando `spp >= 2`.
- **Cómo se repara**:
  1. **Diezmado min/max por columna de píxeles en `draw_waveform` (`c/bpq_draw_mag.c:107`)**:
     - Aplicar exactamente el mismo criterio de `c/bpq_traces.c`:
       ```c
       int ncol = (int)g->w;
       if (ncol < 2) ncol = 2;
       if (csnhypodbp_view_use_polyline(g->span, ncol, v->rate)) {
           /* Polyline punto a punto (zoom cercano, spp < 2) */
           ...
       } else {
           /* Envolvente vertical min/max por columna de pixel (spp >= 2):
              reduce 70.000 segmentos Cairo a ~900 segmentos sin perder picos! */
           for (int col = 0; col < ncol; col++) {
               double ct0 = g->t0 + ((double)col / (double)ncol) * g->span;
               double ct1 = g->t0 + ((double)(col + 1) / (double)ncol) * g->span;
               /* calcular indices [i0..i1] en v->y[0..v->n-1], hallar ymin, ymax
                  y trazar segmento vertical en x = g->l + col + 0.5 */
           }
       }
       ```
  2. **Cachear `CsnhypodbpMagView` procesado entre frames de arrastre**:
     - Añadir un pequeño caché de 3 canales (`BpqMagViewCache`, opaco o estático por `BpqMagScene` / instancia en `BpqMainWindow`, liberado en destructor) cuya clave por canal sea `(tr->nsamp, tr->t0, tr->samprate, first_last_hash_or_gen, kind, view_t0, view_span)`.
     - Mientras el usuario mueve el mouse arrastrando `win_t0`/`win_t1` o moviendo la guía del cursor, el caché acierta al 100 % (**0 ms de DSP**) y el repintado dibuja <= 2.700 segmentos Cairo en total (< 0.5 ms por frame a 60+ FPS).
- **Verificación / Test**:
  - En `tests/test_draw_mag.c`: renderizar una traza sintética de `700 s` a `100 Hz` (`70.000` muestras) con un pulso estrecho de amplitud conocida; verificar que la envolvente diezmada conserva el píxel del pico (no lo pierde por submuestreo ingenuo) y que 50 llamadas consecutivas cambiando `win_t0`/`win_t1` terminan en pocos milisegundos.

---

### [F3] Geometría solapada título/handle, fallo HiDPI (`dpr`) y cursor invertido en la franja de *magnitudes*

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/c/bpq_draw_mag.c:21-24, 54-65, 160-216, 256-264, 362-402`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:4113, 4154` (`runMagDragForTest`)
- **Síntoma**:
  1. **Solapamiento visual**: `mag_geo` reserva arriba `g->t = (MAG_TITLE + MAG_HANDLE) * dpr` (`20 + 16 = 36 px`). El título de estación (`"C1.MT01 — ML (Wood-Anderson)"`) se dibuja en `y = 13 * dpr`, y `draw_strip` dibuja la barra verde `handle` en **`y = 0 .. 16 * dpr` encima del texto del título**, dejando la franja `y = 16 .. 36 * dpr` vacía.
  2. **Bug HiDPI (`dpr > 1`, ej. 125 %, 150 %, 200 %)**: `bpq_mag_hit` (línea 378) y `bpq_mag_hover` (línea 398) pasan `my` en **píxeles físicos** (`y_logical * dpr`) a `csnhypodbp_magmarks_handle_hit(my, 0.0)`, pero esa función compara contra `CSNHYPODBP_MAG_HANDLE_H = 16.0` **sin escalar por `dpr`**. A `dpr = 2.0`, la mitad inferior del handle no responde al clic.
  3. **Cursor engañoso en las esquinas superiores de la ventana**: `bpq_mag_hover` evalúa `handle_hit` **antes** que `gr == T0 || gr == T1`, mostrando cursor de mover toda la ventana (`SizeAllCursor`, `↔↕`), pero al hacer clic `bpq_mag_hit` evalúa `T0`/`T1` primero y redimensiona un solo borde (`SizeHorCursor`).
- **Cómo se repara**:
  1. En `draw_strip` (`c/bpq_draw_mag.c:167, 179`), ubicar la barra del handle justo debajo del título, en `[MAG_TITLE * dpr, (MAG_TITLE + MAG_HANDLE) * dpr]` (es decir `hy = MAG_TITLE * dpr`, `hh = MAG_HANDLE * dpr`), y la franja sombreada del cuerpo desde `hy + hh` hasta `g->b` (o desde `hy` hasta `g->b`).
  2. En `bpq_mag_hit` y `bpq_mag_hover`, convertir `my` a coordenadas lógicas antes de llamar a `csnhypodbp_magmarks_handle_hit`:
     ```c
     double my_logical = my / g.dpr;
     /* Permitir agarrar el handle en [MAG_TITLE, MAG_TITLE + MAG_HANDLE]: */
     csnhypodbp_magmarks_handle_hit(my_logical, MAG_TITLE)
     ```
  3. En `bpq_mag_hover` (`c/bpq_draw_mag.c:395-402`), evaluar **primero** `gr == CSNHYPODBP_MAG_GRAB_T0 || gr == CSNHYPODBP_MAG_GRAB_T1` -> `BPQ_MAG_HOVER_EDGE`, y **después** `handle_hit` -> `BPQ_MAG_HOVER_HANDLE`, coincidiendo 1:1 con `bpq_mag_hit`.
  4. **Atención con `runMagDragForTest` (`ui/bpq_mainwindow.cxx:4113, 4154`)**:
     - Hoy ese arnés de test sondea el handle en `const double y = 8.0;` (porque antes el handle estaba mal puesto en `0..16`). Al mover el handle a `[MAG_TITLE, MAG_TITLE + MAG_HANDLE]` (`20..36`), actualizar `const double y = 28.0;` (`MAG_TITLE + MAG_HANDLE * 0.5`) en `bpq_mainwindow.cxx:4113` y verificar `tests/test_magdrag.sh`!
- **Verificación / Test**:
  - Ejecutar `tests/test_magdrag.sh` y añadir en `tests/test_draw_mag.c` pruebas de `bpq_mag_hit` y `bpq_mag_hover` con `dpr = 1.0` y `dpr = 2.0` tanto en el centro del handle como exactamente sobre el borde `x = x_t0` dentro de la altura del handle (debe devolver `BPQ_MAG_HOVER_EDGE` y `GRAB_T0` en ambos).

---

### [F4] Carreras de concurrencia (`locate` vs `calculate`, `setlocale`, `gmtime`) y bugs de decodificación de ondas (`200 Hz` SDS y offset negativo)

- **Archivos y líneas**:
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:2433, 2566, 3151, 3238`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_locate_worker.h:59`, `ui/bpq_locate_worker.cxx:29, 77`
  - `ew_gui_tools/csnhypodbpQT/c/bpq_magmsg.c:41`
  - `ew_gui_tools/csnhypodbpQT/c/bpq_emit.c:37, 44`
  - `ew_gui_tools/csnhypodbpQT/c/bpq_wave.c:55-96, 174-184`
- **Síntoma**:
  1. **`locate` y `calculate` comparten `m_locWorker` (`m_locThread`) y `m_cancel` sin exclusión mutua en la UI**:
     - `locateNow()` sólo chequea `if (m_locBusy) return;` y `calculateMagnitudes()` sólo chequea `if (m_magBusy) return;`. Si el analista lanza `locate` (que tarda varios segundos), cambia a la sub-pestaña `magnitudes` y pulsa `calculate`, se encola un `runMagJob` detrás de `runJob` compartiendo la misma bandera no atómica `volatile int m_cancel = 0`, que el segundo job resetea o pisa. Además `runMagJob` no verifica `m_cancel` antes de `bpq_mag_run` ni habilita cancelación.
  2. **Data race de `setlocale` y `gmtime`**:
     - `bpq_magmsg_parse` (`c/bpq_magmsg.c:41`) llama `setlocale(LC_NUMERIC, "C")` en **cada mensaje recibido**. `setlocale()` muta estado global de libc sin locks y es data-race indefinido contra `strtod`/`snprintf`/`sscanf` que estén corriendo simultáneamente en `BpqWaveWorker`, `BpqLocateWorker` o `BpqMwwWorker` (`ewguiqt::boot` en `ui/main.cxx:48` ya fija `LC_NUMERIC=C` una sola vez al arrancar).
     - `bpq_pick_msg_format` (`c/bpq_emit.c:37, 44`) usa `gmtime(&sec)` (buffer estático compartido en libc) en vez de `gmtime_r(&sec, &tmbuf)`.
  3. **Truncamiento de canales `> 200 Hz` en SDS y colisión en muestra `k = 0` en `bpq_trace2_decode`**:
     - En `bpq_wave_fetch` (`c/bpq_wave.c:177`), el tope de muestras al decodificar desde SDS está cableado a `(size_t)((t1 - t0 + 2.0) * 200.0) + 64`. En estaciones acelerográficas o de pozo a **250 Hz o 500 Hz**, trunca la mitad o el 60 % final de la ventana de onda, a pesar de que el buffer `raw` (`TRACE2_HEADER`) ya está en memoria con el `samprate` real!
     - En `bpq_trace2_decode` (`c/bpq_wave.c:73-78`):
       - `(long)((ts - t0) * rate + 0.5)` trunca hacia cero para valores negativos: cuando `(ts - t0) * rate == -1.0` (la muestra inmediatamente anterior a `t0`), `-1.0 + 0.5 = -0.5` y `(long)(-0.5) == 0`, escribiendo la muestra `-1` en `buf[0]` y luego pisándola con la muestra `0` (o desfasando 1 muestra el inicio del paquete que cruza `t0`).
       - Además calcula `ts = trh->starttime + (double)i / rate` usando `rate` del primer paquete en vez de `trh->samprate` del paquete actual.
- **Cómo se repara**:
  1. **Unificar estado ocupado/cancelación de `m_locWorker`**:
     - En `locateNow()` y `calculateMagnitudes()`, bloquear ambos si **`m_locBusy || m_magBusy`**, deshabilitando `m_locBtn`, `m_magCalcBtn` y `m_magCalcAllBtn` mientras cualquiera de los dos corra.
     - En `BpqLocateWorker`, cambiar `volatile int m_cancel` por `std::atomic<int> m_cancel{0}` (o pasar un `int cancel_flag` reseteado con `resetCancel()` **desde el hilo GUI antes de `QMetaObject::invokeMethod`**, nunca haciendo `m_cancel = 0` dentro del slot del worker porque pisa un `requestCancel()` emitido mientras el evento estaba en cola), y chequear `if (m_cancel.load())` antes de `bpq_mag_run` en `runMagJob` (pasando `cancel_flag` o retornando `rc = -2` cancelado).
  2. **Eliminar `setlocale` por llamada y usar `gmtime_r`**:
     - En `c/bpq_magmsg.c`, quitar `#include <locale.h>` y `setlocale(LC_NUMERIC, "C");` (en tests C puros sin Qt, si alguno dependiera de locale, `LC_ALL=C` es el default POSIX; o usar `strtod` estándar).
     - En `c/bpq_emit.c:37`, usar `struct tm tmbuf; if (!gmtime_r(&sec, &tmbuf)) return -1;` y leer `tmbuf.*`.
  3. **Arreglar `bpq_wave_fetch` y `bpq_trace2_decode` (`c/bpq_wave.c`)**:
     - Añadir un escaneo rápido de cabeceras `TRACE2_HEADER` sobre `(raw, raw_len)` para hallar `max_rate` real (fallback `200.0` si `max_rate <= 0` o `> 5000.0`) y dimensionar `cap = (size_t)((t1 - t0 + 2.0) * max_rate) + 64;`.
     - En `bpq_trace2_decode`:
       ```c
       double pkt_rate = trh->samprate;
       if (pkt_rate <= 0.0) continue;
       if (rate <= 0.0) rate = pkt_rate;
       for (i = 0; i < ns; i++) {
           double ts = trh->starttime + (double)i / pkt_rate;
           long k;
           if (ts < t0 || ts > t1) continue;
           k = (long)floor((ts - t0) * rate + 0.5);
           if (k < 0 || (size_t)k >= cap) continue;
           buf[k] = (float)v;
           if ((size_t)(k + 1) > max_idx) max_idx = (size_t)(k + 1);
       }
       ```
- **Verificación / Test**:
  - En `tests/test_wave.c`:
    1. Construir un stream `TRACE2_HEADER` a **500 Hz** de 10 s (`5000` muestras) y un paquete que arranca 5 muestras antes de `t0`; verificar que `bpq_trace2_decode` / ruta SDS entrega las 5000 muestras sin truncar a 2000 y que `buf[0]` contiene exactamente la muestra en `t == t0` (no la de `t0 - 1/rate`).

---

## 3. Plan de Ejecución Ordenado por Fases (Guía Paso a Paso)

Para minimizar regresiones y permitir validación incremental, ejecutar las reparaciones en **5 fases atómicas**, corriendo `make -C ew_gui_tools/csnhypodbpQT check` al cerrar cada fase:

### Fase 1 — Correctitud de Datos Base: PostgreSQL, Ondas, Anillos y Thread-Safety en C
1. **`[C1]`** `c/bpq_db.c`: reparar `iso_epoch` con `%lf` + fracción y reemplazar `nslco_sta` por `nslco_parse` (`net`, `sta`, `loc`, `chan`).
2. **`[F4-C]`** `c/bpq_wave.c`, `c/bpq_magmsg.c`, `c/bpq_emit.c`: `floor(... + 0.5)` + `pkt_rate` + `max_rate` dinámico para SDS; quitar `setlocale` en `bpq_magmsg_parse`; cambiar `gmtime` por `gmtime_r` en `bpq_pick_msg_format`.
3. **`[C6]`** `c/bpq_map.c`: corregir `== 0` en `csnhypodbp_view_parse_color` y guarda `if (m)` en `bpq_map_draw`.
4. **`[C7]`** `c/bpq_rings.c` + `ui/bpq_ring_worker.cxx`: emitir mensaje real `TYPE_HEARTBEAT` en `bpq_rings_heartbeat` y disparar `heartbeatNow()` al iniciar el worker.
5. **Validación Fase 1**: ampliar `tests/test_db.c`, `tests/test_wave.c`, `tests/test_map.c`, `tests/test_rings.c` y correr `make -C ew_gui_tools/csnhypodbpQT check`.

### Fase 2 — Escalabilidad del Store de Eventos, Agrupación de Magnitudes, Estaciones y Picks Manuales
1. **`[B7]`** `c/bpq_events.c`: migrar `BpqEvents` a `BpqGroup **` (punteros estables) con capacidad dinámica, respetar `cfg->group_max_solutions` con desalojo de iteraciones automáticas antiguas al llenarse, y crear caché amplio de magnitudes por estación (`128` slots).
2. **`[B2-C]` + `[B5]`** `c/bpq_events.c`, `c/bpq_db.c`, `c/bpq_pin.{h,c}`, `c/bpq_magmsg.c`: añadir 5.º slot `Mww` y proyección `ev_mag` en `BpqGroup`, asignación exacta de magnitudes por origen en `bpq_db.c` con prioridad `CSNMan`, y sufijo `:C` para `confirmed` en `bpq_origin_key_sol`.
3. **`[B8]` + `[C5-C]`** `c/bpq_stations.c`, `c/bpq_manual.c`: deduplicar estaciones multibanda en `bpq_stations_build_resid`, incluir estaciones picadas ausentes de `StaFile`, asignar `idx = matched_band` en `bpq_stations_chan_rows`, codificar `chan` vacío como `"-"` en `.picks` y restringir fallback v1 sin cabecera `v2`.
4. **`[B9-C]`** `c/bpq_config.c`, `c/bpq_logit.c`: parsear `ModuleLabel`, cablear `logit_init` seguro con fallback a consola.
5. **Validación Fase 2**: ampliar `tests/test_events.c`, `tests/test_pin.c`, `tests/test_stations.c`, `tests/test_manual.c`, `tests/test_printconfig_parity.sh` y correr `make -C ew_gui_tools/csnhypodbpQT check`.

### Fase 3 — Flujo de `Locate`, `Magnitudes` (`calculate` / Puertas / `Mww`) y `Confirm`
1. **`[C4]`** `c/bpq_magpanel.c`, `c/bpq_mag.c`, `c/bpq_locate.c`: separar `gate[BPQ_MAG_KINDS]` con `min_depth`/`max_depth` propios de cada magnitud y pasar `cfg->mag_config_file` + overrides de puertas al `csnmags.d` temporal.
2. **`[C3]`** `ui/bpq_mainwindow.cxx`: fusionar `m_candMag` por máscara `m_magMask` en `magFinished`.
3. **`[C2]` + `[C5-UI]`** `ui/bpq_mainwindow.cxx`, `ui/bpq_stations_model.cxx`: incrementar `m_cand.version` con `bpq_events_next_version`, pasar `m_cand.mod` a `csnhypodbp_parse_solution`, alimentar y emitir las 4 magnitudes con `bpq_emit_mag`, y usar el canal real clicado en `emitManualPick` / `confirmCandidate`.
4. **`[F4-UI]`** `ui/bpq_mainwindow.cxx`, `ui/bpq_locate_worker.{h,cxx}`: exclusión mutua `m_locBusy || m_magBusy` y `std::atomic<int> m_cancel` reseteado antes de encolar.
5. **Validación Fase 3**: ampliar `tests/test_magpanel.c`, `tests/test_confirm_mod.sh` y correr `make -C ew_gui_tools/csnhypodbpQT check`.

### Fase 4 — Sincronización Viva de UI, Mapa/Perfil y Panel Preview
1. **`[B1]` + `[B2-UI]` + `[B6]`** `ui/bpq_mainwindow.cxx`, `ui/bpq_events_model.{h,cxx}`, `ui/bpq_preview_panel.{h,cxx}`: `notifyMagnitudesChanged()` sin resetear modelos al recibir `TYPE_MAGNITUDE`, conectar `Mww` real a `renderPreview()` / `mwwFinished()`, y desactivar temporalmente `exclusive` en `BpqPreviewPanel::render` cuando `pref_mag == -1`.
2. **`[B3]` + `[B4]`** `ui/bpq_mainwindow.h`, `ui/bpq_mainwindow.cxx`: migrar `m_pts`/`m_ptSol` a `std::vector`, dibujar la candidata `kind = 2` en mapa y perfil, y preservar `m_mapUserView`, `m_profUserView`, origen elegido y `m_candValid` cuando `refreshFromStore()` refresca el mismo evento activo.
3. **`[B9-UI]`** `ui/bpq_ring_worker.{h,cxx}`, `ui/bpq_mainwindow.cxx`: buffer circular de picks `InRingPick` para `si.caps` dentro de `PickCaptureWindowSec` y filtro `HideStationsWithoutData` sobre estaciones confirmadas sin muestras.
4. **Validación Fase 4**: ampliar `tests/test_ui.cxx` y correr `make -C ew_gui_tools/csnhypodbpQT check`.

### Fase 5 — Fluidez de Renderizado en Magnitudes y Carga de Base de Datos
1. **`[F2]` + `[F3]`** `c/bpq_draw_mag.c`, `ui/bpq_mainwindow.cxx`: agregar envolvente `min/max` por columna de píxel cuando `spp >= 2`, caché de `CsnhypodbpMagView` durante arrastre de `t0..t1`, corregir posición `y` del handle debajo de `MAG_TITLE`, escalado HiDPI `my / g.dpr`, prioridad `EDGE` sobre `HANDLE` en `bpq_mag_hover` y actualizar coordenada `y = 28.0` en `runMagDragForTest`.
2. **`[F1]`** `c/bpq_db.c`, `ui/bpq_mainwindow.cxx` (+ `ui/bpq_db_worker.{h,cxx}`): lazy-load de picks para orígenes no preferidos y ejecución asíncrona de `Search events…` / `Clear search` con conexión `PGconn` dedicada del worker.
3. **Validación Final Completa**:
   ```bash
   make -C ew_gui_tools/csnhypodbpQT clean
   make -C ew_gui_tools/csnhypodbpQT check
   ```
   Confirmar 0 warnings de compilación (`-Wall -Wextra`), 0 símbolos GTK (`test_no_gtk_link.sh`), paridad exacta de 66 líneas (`test_printconfig_parity.sh`), fondo del mapa cargado (`test_map_background.sh`) y todos los tests unitarios y de integración UI en verde.
