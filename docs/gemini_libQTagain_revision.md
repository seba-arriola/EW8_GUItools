# Revisión y Plan de Mejora Post-Intervención — Módulos GUI Qt6 (`commonqt` y `*QT`)

**Fecha:** 2026-12-15  
**Ámbito:** Capa de interfaz gráfica y front-end Qt6 (`ew_gui_tools/commonqt`, `csnhypodbpQT`, `ew_controllerQT`, `csntvpQT`, `csnrvQT`, `csnstaevdispQT`), frontera `*_capi.h`, capa C de UI/Cairo/workers, Makefiles y suites de tests GUI.  
**Fuera de ámbito (NO tocar):** Matemática sismológica, algoritmos de localización (`csnloc`, `hyp2000_ring`, `nlloc_ring`), cálculo de magnitudes (`csnmags`), motor W-phase (`csnwphase`) y física de tiempos de viaje.

> **Nota para cualquier agente implementador (incl. modelos livianos como Hydrogen):**  
> Cada hallazgo (`R1`–`R21`) es autocontenido e incluye archivos, líneas, símbolos exactos, causa raíz, pasos concretos de reparación y método de verificación.  
> **Reglas duras del repositorio (`AGENTS.md` y `docs/QT-COMMON.md`):**
> 1. `ui/` nunca incluye `<gtk/...>`, `<cairo...>`, `earthworm.h`, `kom.h` ni `libpq`; todo cruza por `*_capi.h`.
> 2. Nunca usar `QComboBox` (WSLg #1299 deja popups detrás de la ventana) ni `QSettings`.
> 3. Mantener alturas mínimas compatibles con 768p bajo WSLg (evitar `Error 71`).
> 4. Validar siempre con `source ./ew8_unix.sh` (desde la raíz del repo, **antes** de hacer `cd`) y `./ew8_compile.sh <módulo> --check` más pruebas offscreen con `QT_QPA_PLATFORM=offscreen` y `QT_SCALE_FACTOR=1.5` / `2`.

---

## Checklist de seguimiento por fases

### Fase 1 — Seguridad de memoria, concurrencia y ciclo de vida (Crítico / Alto)
- [x] **R1.** Corregir orden de destrucción (Use-After-Free al cerrar) en los 5 `main.cxx` y fuga de `QThread` en `csnstaevdispQT`
- [x] **R2.** Corregir heap over-read en `m_stalta` y desincronización de índice de canal en `fetchTraces()` (`csnhypodbpQT`)
- [x] **R3.** Corregir carrera de cancelación/datos C11 en `BpqMww`, `BpqMwwPanel::applyParamEdit()`, `BpqLocateWorker::m_cCancel` y cierre bloqueado en `m_waveThread` (`csnhypodbpQT`)
- [x] **R4.** Endurecer `SIGINT`/`SIGTERM` en `ewguiqt::boot()` (`errno`, `sig_atomic_t`, orden de `sigNotifier` vs `close`, re-habilitación) y evitar cuelgue en diálogos modales de `ew_controllerQT`
- [x] **R5.** Acotar bucles de drenaje de anillos en `csntvpQT` y `csnrvQT`, agregar guarda `shmget` en `tvq_ring.c` y corregir adjunción parcial en `crv_core.c`
- [x] **R6.** Eliminar re-entrada insegura de `onRead()` durante diálogos modales en `ew_controllerQT`

### Fase 2 — Bugs funcionales y de estado operativo (Alto)
- [x] **R7.** Arreglar botón `reset default` (no-op) y cachear consultas PostgreSQL en `renderMagnitudes()` (`csnhypodbpQT`)
- [x] **R8.** Corregir corrupción de estado de candidata/Mww al cambiar de evento durante corridas en vuelo y limpiar eventos fantasma tras búsqueda vacía (`csnhypodbpQT`)
- [x] **R9.** Corregir `confirmCandidate()` en `m_searchMode`, errores de anillo ignorados, fugas de estado entre eventos (`m_off`, `m_prefMagUser`, `e->pending`) y selección inicial de fila en `csnhypodbpQT`
- [x] **R10.** Formatear `TYPE_HEARTBEAT` (`"<epoch> <pid>"`) y corregir búsqueda de logs `*QT` en `ew_controllerQT`
- [x] **R11.** Repintar `"STALE DATA"` en `csntvpQT`, corregir timestamps `:60.000` en `tvq_pick_msg_format()` y conteo/eco en `tvq_pick.c`
- [x] **R12.** Corregir `ewguiqt::pickExportPath()` en rutas con punto en directorios padres, `vectorFormats=false` y filtro inicial en `csnstaevdispQT`
- [x] **R13.** Corregir siembra de BD en `csnrvQT` (`depth`, `lon > 180`, `strcasecmp`, retorno) y validaciones de config en `sev_config.c`/`crv_config.c`

### Fase 3 — Renderizado Cairo, HiDPI, Modo Oscuro y UX (Medio)
- [x] **R14.** Escalar grosor de borde de marcadores en `bpq_map_draw()`, añadir `dpr` a `BpqMwwBallCtx`, recortar franja en `bpq_draw_mag.c` y eliminar truncamientos `int(... * d)` en `csnhypodbpQT`
- [x] **R15.** Completar modo oscuro en `theme.cxx`, `boot.cxx`, `SevCanvasWidget`/`CrvCanvasWidget`, `BpqPreviewPanel`/`BpqMwwPanel` y `csntvpQT`
- [x] **R16.** Añadir guardas defensivas de renderizado y entrada (`crv_map_draw`, `sev_map_draw`, `CanvasWidget`, recorte izquierdo en `csntvpQT`, `bpq_axis.c`)
- [x] **R17.** Pulir UX y rendimiento operativo en `ew_controllerQT`, `csntvpQT`, `csnrvQT`/`csnstaevdispQT` y `csnhypodbpQT`

### Fase 4 — Caché, higiene arquitectónica, Makefiles y suite de tests (Medio / Bajo)
- [x] **R18.** Corregir reemplazo/clave en `bpq_wavecache.c`, `EW_PARAMS` relativo en `bpq_mag_prepare_params()` y falso error con 0 eventos en `bpq_db_load_recent()` (`csnhypodbpQT`)
- [x] **R19.** Limpieza arquitectónica, frontera `bpq_capi.h`, archivos huérfanos, defensas en `commonqt` y actualización de `docs/QT-COMMON.md`
- [x] **R20.** Reparar `test_traces_invariants.sh`, higiene/dependencias de Makefiles (`EWLIBS_C`, `.a` externas, `CAIRO_CFLAGS`) y aislamiento de `test_layout.sh`/`test_parity.sh` en `ew_controllerQT`
- [x] **R21.** Automatizar matriz HiDPI (`QT_SCALE_FACTOR=1 / 1.5 / 2`) y completar cobertura de tests en `commonqt` y los 5 módulos `*QT`

---

## Detalle de hallazgos

---

### Fase 1 — Seguridad de memoria, concurrencia y ciclo de vida

#### R1. [Crítico] Orden de destrucción invertido (Use-After-Free al cerrar) en los 5 `main.cxx` y fuga de `QThread` en `csnstaevdispQT`
- **Módulos:** `csnhypodbpQT`, `csnstaevdispQT`, `csntvpQT`, `csnrvQT`, `ew_controllerQT`
- **Evidencia:**
  - `ew_gui_tools/csnhypodbpQT/ui/main.cxx:110, 200-203` (`run_gui`, `BpqMainWindow win(cfg)`, `bpq_config_free(cfg)`)
  - `ew_gui_tools/csnstaevdispQT/ui/main.cxx:153, 202-206` (`SevMainWindow win(cfg, core)`, `sev_core_free(core)`, `sev_config_free(cfg)`) y `ew_gui_tools/csnstaevdispQT/ui/sev_mainwindow.cxx:82-96, 208-224` (`~SevMainWindow`, `onTickData`)
  - `ew_gui_tools/csntvpQT/ui/main.cxx:108, 149-153` (`TvqMainWindow win(cfg, core)`, `tvq_core_free(core)`, `tvq_config_free(cfg)`)
  - `ew_gui_tools/csnrvQT/ui/main.cxx:134, 181-185` (`CrvMainWindow win(cfg, core)`, `crv_core_free(core)`, `crv_config_free(cfg)`)
  - `ew_gui_tools/ew_controllerQT/ui/main.cxx:63, 107-110` (`EcqMainWindow win(cfg)`, `ecq_config_free(cfg)`)
- **Detalle del síntoma y causa raíz:**
  En los cinco `main.cxx`, la ventana principal `win` se declara en el stack dentro de `run_gui()` y, tras `app.exec()`, se llaman `*_core_free(core)` y `*_config_free(cfg)` **antes** de que `run_gui()` retorne y ejecute el destructor `~*MainWindow()`.
  - En `csnhypodbpQT`, `bpq_config_free(cfg)` libera `cfg` mientras `m_dbThread`, `m_waveThread` y `m_locThread` siguen activos leyendo `m_cfg` (se detienen recién en `~BpqMainWindow()`).
  - En `csnstaevdispQT`, `sev_core_free(core)` llama a `PQfinish(db->conn)` y libera `core` y `cfg` mientras `m_refreshThread` puede estar ejecutando `sev_core_refresh(core)` (`PQexecParams`/`PQreset`) en paralelo; además, `m_refreshThread` (creado con `QThread::create` sin padre) usa `th->deleteLater()` en `finished`, que nunca corre si `app.exec()` ya terminó, fugando el `QThread` en `~SevMainWindow()` (donde tampoco se detiene `m_bgTimer`).
  - En `csntvpQT`, `csnrvQT` y `ew_controllerQT`, `win`, sus timers y los lambdas de pintado conservan punteros colgantes a `core`/`cfg` durante la destrucción de los widgets hijos.
- **Cómo se repara:**
  1. En los 5 `main.cxx`, encerrar la creación de `win`, la configuración de modos instrumentados y `apprc = app.exec()` dentro de un bloque `{ ... }` **antes** de llamar a `*_core_free(core)` y `*_config_free(cfg)` (alternativamente usar `std::unique_ptr` con deleter personalizado declarado antes de `win`).
  2. En `SevMainWindow::~SevMainWindow()` (`sev_mainwindow.cxx:82-96`): detener `m_dataTimer` **y** `m_bgTimer`; si `m_refreshThread != nullptr`, desconectar señales (`m_refreshThread->disconnect(this)`), hacer `m_refreshThread->wait()` y `delete m_refreshThread; m_refreshThread = nullptr;`.
  3. Actualizar el comentario en `ew_gui_tools/csnstaevdispQT/c/sev_capi.h:13` para documentar la invariante de campos disjuntos entre `sev_core_refresh()` (hilo worker) y `sev_core_background()` (hilo GUI).
  4. En `TvqMainWindow::~TvqMainWindow()` (`tvq_mainwindow.cxx:98-106`), detener explícitamente `m_timer` y `m_bg`.
- **Qué soluciona:** Elimina Use-After-Free determinista en el cierre de los 5 binarios Qt6, evita carreras fatales con `libpq` al cerrar `csnstaevdispQT` y elimina fugas de `QThread`.
- **Cómo verificarlo:** Compilar con `-fsanitize=address` (o ejecutar bajo `valgrind`/ASan) y cerrar cada módulo durante actividad (fetch/locate/search en `csnhypodbpQT`, refresh DB en `csnstaevdispQT`, modos `--dump`/`--interact` en los 5); 0 errores de memoria y `make check` verde en los 5 módulos.

---

#### R2. [Crítico] Heap buffer over-read en `m_stalta` y desincronización de índice de canal en `fetchTraces()` (`csnhypodbpQT`)
- **Módulo:** `csnhypodbpQT`
- **Evidencia:**
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:1197-1282` (`BpqMainWindow::fetchTraces`), `:465-509` (`traceReady`/`jobFinished`), `:2360-2384` (`rebuildStalta`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_traces.c:410-415` (`bpq_traces_draw`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_wave_worker.h:20-26` (`BpqFetchReq`), `ui/bpq_wave_worker.cxx:70-75` (`BpqWaveWorker::runJob`)
- **Detalle del síntoma y causa raíz:**
  1. **Heap over-read en `m_stalta`:** Con STA/LTA activado (`t`), `m_tracesCtx.show_stalta = 1` y `m_tracesCtx.stalta = m_stalta.constData()`. Al cambiar de estación o evento, `fetchTraces()` libera `m_traces` y reconstruye `m_traceRows` (`:1211-1216, 1263`), pero **no limpia `m_stalta` ni `m_tracesCtx.stalta`**. `rebuildStalta()` recién corre al terminar todo el lote en `jobFinished` (`:492`). Si la estación nueva tiene más canales (p. ej. 6 canales `HH*+HN*` tras una de 3 canales `HH*`), al llegar cada traza en `traceReady`, `bpq_traces.c:412` lee `c->stalta[first + i]` **fuera de límites** del vector `m_stalta`. Con el mismo número de canales dibuja la curva STA/LTA de la estación anterior sobre la nueva.
  2. **Desincronización de canal en `fetchTraces()`:** En el bucle `:1266-1279`, `m_traces.append(nullptr)` corre para todo `i`, pero si `ch.isEmpty()` o `bpq_stations_scnl()` falla se hace `continue` sin añadir a `req`. Luego `BpqWaveWorker::runJob()` emite `traceReady(jobId, i, t)` usando el índice en `req` y no el índice en `m_traces`/`m_traceRows`, desplazando todas las trazas posteriores al canal equivocado.
- **Cómo se repara:**
  1. En `fetchTraces()` inmediatamente junto a `:1211-1216`: liberar todos los elementos de `m_stalta` con `bpq_stalta_free(...)`, llamar `m_stalta.clear()`, y resetear `m_tracesCtx.stalta = nullptr; m_tracesCtx.show_stalta = 0;`.
  2. Añadir `int row = 0;` a `struct BpqFetchReq` (`ui/bpq_wave_worker.h`), asignar `i` al hacer `req.append(...)` en `fetchTraces()`, y emitir `emit traceReady(jobId, req.at(i).row, t);` en `BpqWaveWorker::runJob()`.
- **Qué soluciona:** Elimina lectura fuera de límites de heap al conmutar estaciones con STA/LTA activo y garantiza que cada traza recibida se dibuje exactamente en su fila/canal correspondiente.
- **Cómo verificarlo:** Activar STA/LTA, cambiar de una estación de 3 canales a una de 6 canales bajo ASan; agregar un test unitario con un canal saltado verificando correspondencia exacta `m_traces[row]`.

---

#### R3. [Alto] Cancelación perdida y carrera de datos C11 en `BpqMww`, `BpqMwwPanel::applyParamEdit()`, `BpqLocateWorker::m_cCancel` y cierre bloqueado en `m_waveThread` (`csnhypodbpQT`)
- **Módulo:** `csnhypodbpQT`
- **Evidencia:**
  - `ew_gui_tools/csnhypodbpQT/c/bpq_mww.c:56, 99-109, 419, 500, 544-547, 559, 578` (`struct BpqMww`, `bpq_mww_cancel`, `run_mww_script`, `bpq_mww_run`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mww_panel.cxx:196-212, 443-471` (`setBusy`, `applyParamEdit`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_locate_worker.h:61-62, 79-80` (`resetCancel`, `requestCancel`, `m_cCancel`) y `ew_gui_tools/csnhypodbp/csnhypodbp_locate.c:144`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:276-282, 300-307, 1301-1306, 1362-1394, 3720-3745` (`~BpqMainWindow`, `startPrefetch`, `startMww`, `cancelMww`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_wave_worker.{h,cxx}` (`runJob`, `runPrefetch`)
- **Detalle del síntoma y causa raíz:**
  1. **Cancelación temprana tragada en `bpq_mww_run()`:** `startMww()` encola `w->runJob(...)` por `Qt::QueuedConnection`. Si `cancelMww()` o `~BpqMainWindow()` llama `bpq_mww_cancel(m_mww)` antes de que `m_mwwThread` ejecute `bpq_mww_run()`, la línea `545` ejecuta `m->cancel = 0;`, borrando la cancelación y lanzando igualmente una inversión `csnwphase` de varios minutos (que cuelga `m_mwwThread->wait()` al cerrar). Además `m->cancel` es `volatile int` escrito bajo `proc_mu` pero leído sin lock en `:419, :500, :559, :578` (data race C11).
  2. **Carrera al deshabilitar campo con foco en `BpqMwwPanel`:** `setBusy(true)` llama `m_paramsBody->setEnabled(false)`; si un `QLineEdit` tenía foco, `FocusOut` dispara `editingFinished` → `applyParamEdit()`, que no tiene guarda `if (m_busy) return;` y llama `bpq_mww_edit(m_mww, ...)` mutando `m_mww` durante la corrida.
  3. **Carrera no atómica en `BpqLocateWorker::m_cCancel`:** Es un `volatile int` sin operaciones atómicas compartido entre el hilo GUI y `m_locThread`.
  4. **Cierre bloqueado en `m_waveThread`:** `~BpqMainWindow()` (`:276-282`) llama `m_waveThread->quit(); m_waveThread->wait();` sin detener `m_prefetchTimer` ni incrementar `m_waveGen`, y `BpqWaveWorker::runJob()` no verifica `m_waveGen` entre canales. Por tanto, todos los `runPrefetch`/`runJob` ya encolados terminan haciendo I/O síncrono contra store/SDS antes de permitir cerrar la ventana.
- **Cómo se repara:**
  1. En `bpq_mww.c`: cambiar `m->cancel` a `_Atomic int` (`<stdatomic.h>`), añadir `void bpq_mww_reset_cancel(BpqMww *m);` en `bpq_capi.h` (invocado síncronamente en el hilo GUI dentro de `startMww()` **antes** de `QMetaObject::invokeMethod`), eliminar `m->cancel = 0;` de `bpq_mww_run()` y retornar `"cancelado"` de inmediato si `atomic_load(&m->cancel)` ya está activo al entrar.
  2. En `BpqMwwPanel::applyParamEdit()` (`bpq_mww_panel.cxx:450`): agregar `if (m_busy || !m_mww || ...) return;`.
  3. En `BpqLocateWorker`: usar `__atomic_store_n(&m_cCancel, ..., __ATOMIC_RELEASE)` en `resetCancel()`/`requestCancel()` (y en `BpqLocateWorker::runJob` / `fetch_traces` usar `std::atomic<bool>` / `__atomic_load_n`).
  4. En `~BpqMainWindow()`: detener `m_prefetchTimer`, ejecutar `m_waveGen.fetch_add(1)` antes de `m_waveThread->quit(); m_waveThread->wait();`; pasar `const std::atomic<quint64> *gen` a `BpqWaveWorker::runJob()` para abortar entre canales si `gen && gen->load() != jobId`.
- **Qué soluciona:** Garantiza cancelación determinista e inmediata de `csnwphase` y del worker de ondas al cambiar estación o cerrar, sin data races.
- **Cómo verificarlo:** En `tests/test_mww.c`, añadir test de `bpq_mww_cancel` previo a `bpq_mww_run` (aborta al instante con `"cancelado"`) y cancelación desde segundo hilo contra subproceso vivo (< 1 s); ejecutar `make -C ew_gui_tools/csnhypodbpQT check`.

---

#### R4. [Alto] `SIGINT`/`SIGTERM` inseguro en `ewguiqt::boot()` y cierre bloqueado en diálogos modales de `ew_controllerQT`
- **Módulos:** `commonqt`, `ew_controllerQT`
- **Evidencia:**
  - `ew_gui_tools/commonqt/src/boot.cxx:21-30, 83-123` (`g_sigFd`, `unixSignalHandler`, `ewguiqt::boot`, `sigNotifier`)
  - `ew_gui_tools/ew_controllerQT/ui/ecq_mainwindow.cxx:458-462, 838-848` (`onTick`, `closeEvent`)
- **Detalle del síntoma y causa raíz:**
  1. `unixSignalHandler()` llama `::write(g_sigFd[0], ...)` sin guardar y restaurar `errno` (puede corromper `errno` de llamadas libc/libpq/Qt interrumpidas), y `g_sigFd` es `int[2]` en vez de `volatile sig_atomic_t[2]`.
  2. `sigNotifier` tiene padre `&app`, por lo que su destructor desregistra `g_sigFd[1]` al salir de `boot()` (`:124`) **después** de que `:119-121` ya cerraron el descriptor `g_sigFd[1]`.
  3. Al recibir la primera señal, `sigNotifier->setEnabled(false)` deshabilita permanentemente el notificador. Si `closeEvent()` o un diálogo modal bloquea el cierre, un segundo `SIGINT`/`SIGTERM` queda ignorado.
  4. Si `sigaction(SIGINT)` tiene éxito y `sigaction(SIGTERM)` falla, `oldInt` nunca se restaura.
  5. En `ew_controllerQT`, `m_quitting` solo se activa con `TERMINATE` del anillo (`onTick:459`), no con `SIGINT`/`SIGTERM` de `boot.cxx`. Si hay cambios sin guardar en `.d`, `QApplication::closeAllWindows()` abre el diálogo modal bloqueante `"Discard them?"` y cuelga el apagado hasta `SIGKILL`. Tampoco cierra un diálogo modal ya abierto (`ListSelectDialog` / `confirm`) cuando llega `TERMINATE`.
- **Cómo se repara:**
  1. En `commonqt/src/boot.cxx`:
     - Guardar/restaurar `const int saved = errno;` en `unixSignalHandler` y declarar `volatile sig_atomic_t g_sigFd[2] = { -1, -1 };`.
     - Rastrear `intInstalled` y `termInstalled` por separado para restaurar siempre lo instalado.
     - En el slot de `sigNotifier`: drenar `g_sigFd[1]`, fijar `app.setProperty("ewguiqt_signal_quit", true)`, cerrar/rechazar cualquier `QApplication::activeModalWidget()` (en bucle mientras exista), llamar `QApplication::closeAllWindows(); app.quit();` y **mantener** `sigNotifier` habilitado (o re-habilitarlo tras drenar).
     - Ejecutar `delete sigNotifier; sigNotifier = nullptr;` **antes** de `::close(g_sigFd[1])`.
  2. En `ew_controllerQT/ui/ecq_mainwindow.cxx`:
     - En `closeEvent()` (`:838-848`): omitir la confirmación si `m_quitting || (qApp && qApp->property("ewguiqt_signal_quit").toBool())`.
     - En `onTick()` al detectar `ecq_should_quit(m_core)`: cerrar `QApplication::activeModalWidget()` antes de `close()`.
- **Qué soluciona:** Apagado limpio, inmediato y POSIX-seguro ante `SIGINT`, `SIGTERM` y `TERMINATE` incluso con ediciones `.d` sin guardar o diálogos abiertos.
- **Cómo verificarlo:** Añadir test en `commonqt/tests/test_boot.cxx` enviando `SIGTERM` con un diálogo modal abierto; verificar en `ew_controllerQT` que `SIGTERM` con `.d` sucio cierra sin bloquearse.

---

#### R5. [Alto] Bucles de drenaje de anillo no acotados en `csntvpQT`/`csnrvQT`, `tport_attach` sin `shmget` y adjunción parcial
- **Módulos:** `csntvpQT`, `csnrvQT`
- **Evidencia:**
  - `ew_gui_tools/csntvpQT/c/tvq_core.c:184-223` (`drain_waves`, `drain_picks`), `ew_gui_tools/csntvpQT/c/tvq_ring.c:29-95` (`tvq_core_open_rings`)
  - `ew_gui_tools/csnrvQT/c/crv_core.c:140-151, 240-252` (`crv_core_attach_ring`, `crv_core_tick`)
- **Detalle del síntoma y causa raíz:**
  1. En `tvq_core.c:202, 222`, `drain_waves()` y `drain_picks()` iteran `while (res != GET_NONE);`. Ante un error irrecuperable de transporte (`GET_ERR_FIRST_BYTE`, `TPORT_FATAL`), `tport_getmsg()` nunca devuelve `GET_NONE` y el hilo GUI queda colgado en bucle infinito. Además no hay tope de mensajes por tick (150 ms), pudiendo congelar la UI bajo ráfagas en `SLINK_RING`.
  2. En `tvq_ring.c:88-89`, `tvq_core_open_rings()` llama a `ewgui_ring_attach()` sin comprobar `shmget(key, 0, 0) < 0` antes (a diferencia de `ecq_core.c:178`). Si `SLINK_RING` o `PICK_RING` no existe, `tport_attach()` ejecuta `exit(-1)` abrupto sin mensaje útil en `err` y dejando el primer anillo colgado si falla el segundo.
  3. En `crv_core.c:140-151`, `crv_core_attach_ring()` adjunta el anillo y fija `c->ring_ok = 1` **antes** de resolver `GetType(...)`; si falla algún tipo, retorna `-1` dejando `c->ring_ok = 1` con logos en cero. Además `crv_core_tick()` (`:244`) usa `recsize >= (long)sizeof(msg) - 1` en lugar de `>`, descartando mensajes válidos de 65535 bytes, y tampoco acota iteraciones por tick.
- **Cómo se repara:**
  1. En `tvq_core.c`: continuar el bucle solo mientras `(res == GET_OK || res == GET_MISS || res == GET_NOTRACK || res == GET_TOOBIG)` con límite por tick (p. ej. 2000 ondas / 500 picks) y registrar/salir ante códigos negativos inesperados.
  2. En `tvq_ring.c`: validar `shmget(wave_key, 0, 0) < 0` y `shmget(pick_key, 0, 0) < 0` antes de adjuntar ninguno de los dos anillos, devolviendo `-1` con error descriptivo.
  3. En `crv_core.c`: resolver los 4 `GetType()` antes de `ewgui_ring_attach()`, activar `c->ring_ok = 1` al final, cambiar `recsize >=` por `recsize >` y acotar el drenaje (p. ej. 512 mensajes por tick).
- **Qué soluciona:** Evita congelamientos del hilo GUI ante errores o ráfagas en anillos EarthWorm y evita abortos bruscos sin diagnóstico al arrancar sin anillos creados.
- **Cómo verificarlo:** Tests unitarios en `csntvpQT/tests/test_core.c` y `csnrvQT/tests/test_state.c`, más `./ew8_compile.sh csntvpQT --check` y `./ew8_compile.sh csnrvQT --check`.

---

#### R6. [Alto] Re-entrada de `onRead()` durante diálogos modales en `ew_controllerQT` (índices fuera de rango y punteros colgantes)
- **Módulo:** `ew_controllerQT`
- **Evidencia:**
  - `ew_gui_tools/ew_controllerQT/ui/ecq_mainwindow.cxx:423-434, 620-660, 732-755` (`onRead`, `onPickCfg`, `onCfgReconfig`)
  - `ew_gui_tools/ew_controllerQT/c/ecq_capi.h:84`
- **Detalle del síntoma y causa raíz:**
  `m_readTimer` (500 ms) sigue ejecutando `onRead()` → `ecq_read(m_core, 0)` durante el bucle anidado de `ListSelectDialog::pick()` y `ewguiqt::confirm()`, sobrescribiendo `core->rows[]` y `t->nmods` incluso cuando `m_frozen == true`.
  - En `onPickCfg()` (`:628-652`), `QVector<int> index` guarda índices crudos de `t->mods[]` antes de abrir los dos diálogos y al volver indexa `&t->mods[index.at(chosen)]` sin re-verificar límites ni identidad del módulo.
  - En `onCfgReconfig()` (`:732-749`), `const EcqRow *r = rowOfPid(m_cfgPid)` se guarda antes de `ewguiqt::confirm()` y se desreferencia (`r->name`) después, violando el contrato de `ecq_capi.h:84`.
- **Cómo se repara:**
  1. En `onPickCfg()`: capturar valores por copia (`QVector<int> pids`, `QStringList cfgfiles`, `QStringList modnames`, `QStringList labels`) antes de abrir `ListSelectDialog::pick()` y `ewguiqt::confirm()`, eliminando el acceso posterior a `t->mods[index]`.
  2. En `onCfgReconfig()`: extraer `const bool isStartstop` y `const QString modName` por valor antes de llamar a `ewguiqt::confirm()`.
- **Qué soluciona:** Evita lecturas fuera de rango o apertura/reinicio del módulo incorrecto si `startstop` publica un nuevo status mientras el operador decide en un diálogo.
- **Cómo verificarlo:** Revisión estática de ausencia de `const EcqRow *` vivos cruzando `exec()`/`confirm()`/`pick()`, más `make -C ew_gui_tools/ew_controllerQT check` y `tests/test_parity.sh`.

---

### Fase 2 — Bugs funcionales y de estado operativo

#### R7. [Alto] Botón `"reset default"` es un no-op y `renderMagnitudes()` ejecuta consultas PostgreSQL síncronas en cada píxel de arrastre (`csnhypodbpQT`)
- **Módulo:** `csnhypodbpQT`
- **Evidencia:**
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:6011-6015` (`mag_reset` lambda), `:3276-3291` (`applyMagGate`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:3080-3135` (`renderMagnitudes`), `:486` (`traceReady`), `:2674 -> 2862` (`tickLocate`), `:3548` (`magDragMove`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_db.c:464-509` (`bpq_db_mag_stations`)
- **Detalle del síntoma y causa raíz:**
  1. **`reset default` anulado:** El clic en `rst` llama `bpq_magpanel_gate_reset(m_magPanel);` y acto seguido `applyMagGate();`. `applyMagGate()` lee el texto **viejo** todavía presente en `m_magGateLo`/`m_magGateHi` y llama `bpq_magpanel_gate_set()`, restaurando el override personalizado y dejando el botón sin efecto alguno.
  2. **Tormenta de SQL en hilo GUI:** Para eventos históricos de BD (que no llegaron por `TYPE_MAGNITUDE` en vivo), `bpq_magsta_get()` siempre retorna `0`, por lo que `renderMagnitudes()` (`:3110-3118`) llama `bpq_db_mag_stations(m_db, meta->origin_id, m_magKind, ...)` (2 consultas PostgreSQL síncronas) sin caché positivo ni negativo. Al arrastrar una franja de magnitud (`magDragMove` → `renderMagnitudes`) o en cada `tickLocate` (1 Hz) o llegada de canal (`traceReady`), el hilo GUI se bloquea repetidamente contra PostgreSQL.
- **Cómo se repara:**
  1. En el slot de `mag_reset` (`bpq_mainwindow.cxx:6011-6015`): reemplazar `applyMagGate();` por la recarga de los textos por defecto vía `bpq_magpanel_gate_texts(m_magPanel, m_magKind, lo, sizeof(lo), hi, sizeof(hi))`, actualizar `m_magGateLo`/`m_magGateHi` y llamar `renderMagnitudes();`.
  2. Añadir un pequeño caché por `(origin_id, m_magKind)` (almacenando el arreglo de `CsnhypodbpMagIn` + `nval`, incluyendo el caso negativo `nval == 0`) en `BpqMainWindow`, invalidándolo al cambiar de origen/evento o recibir magnitudes nuevas; omitir por completo la consulta SQL mientras `m_magDragGrab != 0`.
- **Qué soluciona:** Hace funcional el botón `reset default` de la puerta de distancia y elimina los tirones/bloqueos del hilo GUI al arrastrar ventanas en eventos de BD.
- **Cómo verificarlo:** Probar override + `reset default` sobre `Ms` en test offscreen (`--input` o `--magdrag`) verificando retorno al rango `.d` y `on == 0`; instrumentar contador de llamadas a `bpq_db_mag_stations` durante un arrastre verificando ≤ 1 consulta por `(origin_id, kind)`.

---

#### R8. [Alto] Corrupción de candidata/Mww al cambiar evento durante corridas en vuelo y datos fantasma tras búsqueda vacía (`csnhypodbpQT`)
- **Módulo:** `csnhypodbpQT`
- **Evidencia:**
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:3692-3693, 3747-3792` (`seedMww`, `mwwFinished`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:1135-1139, 2523-2553, 2682-2771, 3034-3056, 3295-3315, 3426-3488` (`refreshStations`, `locateNow`, `locateFinished`, `discardCandidate`, `calculateMagnitudes`, `magFinished`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:5370-5425` (`refreshFromStore`)
- **Detalle del síntoma y causa raíz:**
  1. **`mwwFinished()` escribe en el evento equivocado:** Si el operador lanza `csnwphase` en Evento A y luego selecciona Evento B, `mwwFinished()` (`:3758-3766`) no comprueba `m_mwwFor` contra la solución actual y graba el Mww del Evento A dentro de `m_curEv` (Evento B) y en `m_candMww`.
  2. **`locateFinished()` / `calculate` / `Discard` cruzados:** Cambiar de evento mientras `m_locBusy == true` no invalida `m_locJob`; al llegar `locateFinished()`, proyecta los residuales de Evento A sobre la tabla de estaciones de Evento B (`:2733`), y `calculateMagnitudes()` (`:3311`) solo chequea `m_candValid` (no que `m_candKey` corresponda a la solución actual). Además, `discardCandidate()` no bloquea ni cancela `m_magJob` si `m_magBusy == true`, permitiendo que `magFinished()` resucite `m_candMag` de una candidata descartada.
  3. **Eventos fantasma tras búsqueda de 0 resultados:** En `refreshFromStore()` (`:5394-5418`), cuando `rowCount() == 0` o `src < 0`, la función retorna temprano sin llamar a `buildPoints(nullptr)`, `refreshPanels()` ni `refreshStations(nullptr)`, y sin limpiar `m_candValid`/`m_candKey`/`m_candMww`. El mapa, perfil, trazas y un botón `Confirm` habilitado del evento previo quedan visibles sobre una tabla vacía.
- **Cómo se repara:**
  1. En `mwwFinished()`: comparar `m_mwwFor` con la clave de la solución activa (`qid/mod/version/otime`); si el usuario cambió de evento, buscar el evento/origen destino real en `m_events` (o descartar la escritura en `m_curEv` y re-sembrar `seedMww()` para el evento actual).
  2. Crear helper único `bool activeCandidateValid() const` que exija `m_candValid && !m_candKey.isEmpty() && m_candKey == solKey(currentSolution())` y usarlo en `locateFinished()`, `calculateMagnitudes()`, `confirmCandidate()` y `renderPreview()`. En `locateFinished()`, si el usuario cambió de evento/origen, no sobrescribir `m_staRows`/`m_pts` del evento nuevo. En `discardCandidate()`, si `m_magBusy`, cancelar `m_locWorker`, incrementar `m_magJob` y desactivar `Confirm`/`Discard` mientras `m_magBusy` esté activo.
  3. En las dos ramas tempranas de `refreshFromStore()` (`rowCount() == 0` y `src < 0`), limpiar `m_candValid`, `m_candKey`, `m_candErr`, `m_candMww` y llamar `buildPoints(nullptr); refreshPanels(); refreshStations(nullptr);`.
- **Qué soluciona:** Impide cruzar hipocentros, residuales o magnitudes Mww entre eventos distintos y evita confirmar una candidata fantasma tras búsquedas vacías.
- **Cómo verificarlo:** Añadir tests de estado/integración en `csnhypodbpQT/tests/` (búsqueda con 0 resultados limpiando mapa/estaciones/preview; `mwwFinished` con cambio de evento; `Discard` durante `m_magBusy`).

---

#### R9. [Alto] `confirmCandidate()` en `m_searchMode`, errores de anillo ignorados, fugas de estado entre eventos y selección inicial de fila (`csnhypodbpQT`)
- **Módulo:** `csnhypodbpQT`
- **Evidencia:**
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:2869-3030` (`confirmCandidate`), `:5263-5357` (`clearSearch`, `onDbSearchFinished`, `onDbRecentFinished`), `:5405-5421` (`refreshFromStore`), `:1064-1068, 2848-2857, 6065-6068` (`refreshStations`, `renderPreview`, `prefMagChanged`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mag_model.{h,cxx}` (`m_off`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_events.c:299-312` (`bpq_events_clear`)
- **Detalle del síntoma y causa raíz:**
  1. **`confirmCandidate()`:** (a) Con `m_searchMode == true`, `refreshFromStore()` (`:3020`) retorna inmediatamente sin repintar mapa/perfil/estaciones, dejando el punto naranja de candidata y los residuales viejos en pantalla; (b) solo aborta si `rc == -4`, ignorando `rc == -1` (ARC inválido) o `rc == -3` (error de publicación en anillo) y borrando igual los picks manuales del operador; (c) nunca reinicia `m_mwwSaved = 0` al inicio, arrastrando `mww=1` a confirmaciones posteriores sin Mww.
  2. **`clearSearch()` / `onDbSearchFinished()`:** (a) Si falla la búsqueda asíncrona, `onDbSearchFinished()` muestra el error en la barra de estado y de inmediato llama `clearSearch()`, sobrescribiendo el mensaje de error con `"cargando historial…"`; (b) `clearSearch()` reactiva `m_worker->setSearchMode(false)` **antes** de que termine `runRecent()`, por lo que los eventos en vivo drenados durante la consulta SQL se pierden al ejecutar `bpq_events_swap(m_events, store)`.
  3. **Estado arrastrado entre eventos:** `BpqMagModel::m_off` (estaciones excluidas de magnitudes) y `m_prefMagUser` (radio de magnitud preferida) nunca se limpian al cambiar de evento (excluyendo silenciosamente estaciones en eventos posteriores o dejando sin radio marcado si el nuevo evento no tiene ese tipo de magnitud). Asimismo, `bpq_events_clear()` no reinicia `e->pending` (`csnhypodbp_mag_store_init(&e->pending)`).
  4. **Selección inicial incorrecta:** `refreshFromStore()` (`:5408`) elige índice fuente `0` (`m_eventsModel->index(0, 0)`) en lugar de la fila visual `0` del proxy ordenado por fecha descendente, seleccionando el evento más antiguo en lugar del más reciente.
- **Cómo se repara:**
  1. En `confirmCandidate()`: iniciar con `m_mwwSaved = 0;`; abortar restaurando `m_cand.version` ante `rc == -1 || rc == -3 || rc == -4` (solo proseguir con `0` o `-2`); si `m_searchMode`, invocar explícitamente `buildPoints(m_curEv); refreshPanels(); refreshStations(m_curEv);`.
  2. Mantener `m_worker->setSearchMode(true)` hasta el `bpq_events_swap` dentro de `onDbRecentFinished()`, y añadir parámetro `bool preserveStatus = false` a `clearSearch()` para no borrar errores de búsqueda.
  3. Añadir `BpqMagModel::clearExcluded()` e invocarlo en `evChanged` (`refreshStations`); resetear `m_prefMagUser = false; m_prefMag = -1;` al cambiar de evento/origen (y hacer fallback a `csnhypodbp_mag_pref_default()` si el slot elegido vale `"-"`); llamar `csnhypodbp_mag_store_init(&e->pending);` en `bpq_events_clear()`.
  4. En `refreshFromStore()`: cuando `keep.isEmpty()` y `m_eventsProxy->rowCount() > 0`, seleccionar directamente `m_eventsView->selectRow(0)`.
- **Qué soluciona:** Mantiene consistencia estricta entre la tabla, el mapa, los anillos y la vista en vivo/búsqueda.
- **Cómo verificarlo:** Tests en `tests/test_events.c` (`bpq_events_clear` limpia `pending`), `tests/test_search_lock.sh`, y verificación manual/scripted de selección de fila 0 visual y `Confirm` en modo búsqueda.

---

#### R10. [Alto] `TYPE_HEARTBEAT` vacío (`"\n"`) y búsqueda de logs rota para módulos `*QT` en `ew_controllerQT`
- **Módulo:** `ew_controllerQT`
- **Evidencia:**
  - `ew_gui_tools/ew_controllerQT/c/ecq_core.c:217-223, 237-238` (`send_msg`, `ecq_tick`)
  - `ew_gui_tools/ew_controllerQT/c/ecq_log.c:28-42, 72-93` (`base_prefix`, `ecq_log_path`)
  - `run_working_v8/params/startstop_unix.d:147-160` (`ew_controllerQT ew_controller.d`, `csnrvQT csnrv.d`, `csnstaevdispQT csnstaevdisp.d`)
- **Detalle del síntoma y causa raíz:**
  1. `ecq_tick()` (`:238`) llama `send_msg(core, core->type_hb, "");`, publicando solo `"\n"` sin epoch ni PID; `statmgr` espera `"%ld %d\n"`.
  2. En `startstop_unix.d`, `ew_controllerQT`, `csnrvQT` y `csnstaevdispQT` usan `.d` sin sufijo `QT` pero escriben logs con su nombre de proceso (`ew_controllerQT_YYYYMMDD.log`, `csnrvQT_YYYYMMDD.log`, `csnstaevdispQT_YYYYMMDD.log`). `base_prefix()` en `ecq_log.c:30` prioriza siempre `config` sobre `name`, así que al seleccionar cualquiera de esos 3 módulos en la pestaña *Logs* muestra `(no log file)` o un log obsoleto del viejo módulo GTK. Además `char path[600]` puede truncar `logdir[512] + "/" + d_name[255]`, y `strstr(..., ".log")` coincide con `.log.gz`/`.log.bak`.
- **Cómo se repara:**
  1. En `ecq_tick()` (`ecq_core.c:237-238`): formatear `char hb[64]; snprintf(hb, sizeof(hb), "%ld %d", (long)now, (int)getpid()); send_msg(core, core->type_hb, hb);` (`ewgui_ctrl_send` añade `"\n"`).
  2. En `ecq_log.c`: usar `char path[1024]` y `char best[1024]`; validar sufijo exacto `.log` (`len >= 4 && strcasecmp(e->d_name + len - 4, ".log") == 0`); cuando `name` difiera de `config` (p. ej. `name` termina en `QT` y empieza con `config`), buscar preferentemente `<name>_*.log` y, si no existe, caer a `<config>_*.log` (manteniendo `<config>_` para instancias multi-config como `csnmags_raw.d`).
- **Qué soluciona:** Cumple el protocolo EarthWorm de heartbeats con `statmgr` y permite visualizar en vivo los logs de `ew_controllerQT`, `csnrvQT` y `csnstaevdispQT`.
- **Cómo verificarlo:** Añadir casos de regresión en `ew_controllerQT/tests/test_log.c` para `("ew_controllerQT", "ew_controller")`, `("csnrvQT", "csnrv")`, `("csnmags", "csnmags_raw")` y `.log.gz`; verificar payload de heartbeat en `tests/test_core.c`.

---

#### R11. [Alto] `"STALE DATA"` nunca se repinta, timestamps `:60.000` inválidos y bugs de conteo/eco de picks en `csntvpQT`
- **Módulo:** `csntvpQT`
- **Evidencia:**
  - `ew_gui_tools/csntvpQT/c/tvq_core.c:225-240` (`update_clock`), `ui/tvq_mainwindow.cxx:222-232` (`onTick`)
  - `ew_gui_tools/csntvpQT/c/tvq_emit.c:15-38` (`tvq_pick_msg_format`)
  - `ew_gui_tools/csntvpQT/c/tvq_pick.c:24-43, 82-109` (`tvq_pick_add`, `tvq_core_ingest_pick`)
- **Detalle del síntoma y causa raíz:**
  1. **Aviso `"STALE DATA"` invisible:** Cuando `now - c->last_data_wall > TVQ_STALE_SECS`, `update_clock()` (`tvq_core.c:235-236`) hace `c->stale = 1; return;` sin activar `c->changed |= TVQ_CH_TIME`. `tvq_core_tick()` retorna `0` y `onTick()` nunca repinta `m_axis` (y tampoco al volver de `stale = 1` a `0`).
  2. **Segundos `:60.000` en `TYPE_PICK_SCNL`:** `tvq_pick_msg_format()` usa `gmtime()` (no reentrante) y `%06.3f` sobre `(double)tm_sec + frac`; si `tm_sec == 59` y `frac >= 0.9995`, emite `:60.000`.
  3. **Corrupción de `n_picks` y duplicado de eco:** `tvq_pick_add()` incrementa `s->n_picks` sin comprobar si la ranura sobrescrita ya tenía `in_use > 0`; y `tvq_core_ingest_pick()` detiene la búsqueda de eco en la primera fila que coincide en estación, duplicando picadas cuando `StaFile` lista dos canales de la misma estación.
- **Cómo se repara:**
  1. En `update_clock()`: guardar `const int prev_stale = c->stale;` y al cambiar `c->stale != prev_stale`, marcar `c->changed |= TVQ_CH_TIME;`.
  2. En `tvq_pick_msg_format()`: redondear primero a milisegundos enteros (`long long ms = llround(t * 1000.0); time_t sec = (time_t)(ms / 1000); int msec = (int)(ms % 1000);` cuidando restos negativos), usar `gmtime_r(&sec, &tmv)` y formatear `%02d.%03d`.
  3. En `tvq_pick.c`: incrementar `s->n_picks` solo si `s->picks[slot].in_use <= 0` antes de escribir; para ecos propios (`pm.mod == c->modid && pm.inst == c->instid`), buscar `(sta, seq)` en todas las filas de esa estación antes de insertar.
- **Qué soluciona:** Hace visible la alerta de pérdida de datos en tiempo real y evita picadas malformadas o duplicadas en `PICK_RING`.
- **Cómo verificarlo:** Añadir tests unitarios en `csntvpQT/tests/test_core.c` (transición a `stale` activa `TVQ_CH_TIME`) y `tests/test_pick.c` (`1700000039.9996` → `20231114221400.000`, wraparound de `n_picks` y estación multi-canal).

---

#### R12. [Alto] `ewguiqt::pickExportPath()` falla con directorios que contienen punto, ignora `vectorFormats=false` y desajusta filtro en `csnstaevdispQT`
- **Módulos:** `commonqt`, `csnstaevdispQT`
- **Evidencia:**
  - `ew_gui_tools/commonqt/src/export_dialog.cxx:7-42` (`ewguiqt::pickExportPath`)
  - `ew_gui_tools/csnstaevdispQT/ui/sev_mainwindow.cxx:240-241` (`SevMainWindow::onExport`)
- **Detalle del síntoma y causa raíz:**
  1. `if (!path.contains(QLatin1Char('.'))) path += ".png";` inspecciona la **ruta absoluta completa**: cualquier directorio padre con punto (p. ej. `/home/seba/Dev/ew8/ew_8.0/captura` o `Ubuntu-24.04/`) impide añadir `.png` automáticamente.
  2. Las ramas `.svg`/`.pdf` (`:22-25`) no verifican `vectorFormats`, por lo que un llamador solo-PNG (`vectorFormats = false`, como `csntvpQT`) recibe `ExportFormat::Svg`/`Pdf` si el usuario escribe esa extensión.
  3. `csnstaevdispQT` pasa `defaultName = "csn_view.svg"`, pero `selectedFilter` arranca vacío con `PNG (*.png)` primero, abriendo el diálogo con filtro PNG pero nombre `.svg`.
- **Cómo se repara:**
  1. Extraer función pura `ExportChoice resolveExportChoice(const QString &path, const QString &selectedFilter, bool vectorFormats)` (declarada en header o interna testeable):
     - Revisar extensión solo en el nombre de archivo (`QFileInfo(path).fileName()`).
     - Aceptar `.svg`/`.pdf` solo cuando `vectorFormats == true`.
     - Si `vectorFormats == false`, forzar `ExportFormat::Png` y añadir `.png` si el nombre de archivo no termina en `.png`.
  2. En `pickExportPath()`: preseleccionar `selectedFilter` según la extensión de `defaultName` (`.svg` → `SVG (*.svg)`, `.pdf` → `PDF (*.pdf)`, por defecto `PNG (*.png)`).
- **Qué soluciona:** Exportación predecible y sin archivos sin extensión en cualquier ruta de sistema.
- **Cómo verificarlo:** Añadir tests unitarios de `resolveExportChoice()` en `commonqt/tests/test_widgets.cxx` cubriendo rutas con punto (`/tmp/ew_8.0/out`), `vectorFormats=false` con `.svg`/`.pdf`, y los tres filtros.

---

#### R13. [Medio/Alto] Bugs de siembra de BD en `csnrvQT` y validaciones faltantes en `sev_config.c`/`crv_config.c`
- **Módulos:** `csnrvQT`, `csnstaevdispQT`
- **Evidencia:**
  - `ew_gui_tools/csnrvQT/c/crv_db.c:4-7, 63-97` (`crv_db_seed`) y referencia `ew_gui_tools/common/src/ewgui_db.c:751, 779`
  - `ew_gui_tools/csnstaevdispQT/c/sev_config.c:80-156`, `c/sev_capi.h:49`
  - `ew_gui_tools/csnrvQT/c/crv_config.c:119-130`, `c/crv_capi.h:45`
- **Detalle del síntoma y causa raíz:**
  1. `crv_db_seed()` (`:64`) no normaliza `lon > 180.0` (lo proyecta fuera del mapa), compara `magnitude_type` con `strcmp` sensible a mayúsculas (perdiendo `"MB"`/`"MS"`/`"Ml"`), retorna `1` aunque `crv_iso_epoch()` devuelva `0.0` dejando `snap` a medio llenar, e ignora `evs[0].depth` dejando Depth en blanco tras reiniciar hasta que llegue un ARC vivo.
  2. `sev_config_load()` no valida `heart_beat_int <= 0` (envía heartbeat cada 1 s), `db_hours <= 0` ni `station_size <= 0.0` (triángulos invertidos/degenerados).
  3. Tanto `crv_capi.h:45` como `sev_capi.h:49` declaran `char hex[8]` para `OverlayColor`, truncando silenciosamente cadenas inválidas como `#11223344` a `#112233` sin emitir advertencia.
- **Cómo se repara:**
  1. En `crv_db_seed()`: normalizar `lon` (`while (lon > 180.0) lon -= 360.0;`), abortar retornando `0` sin modificar `snap` si `origin_epoch <= 0.0`, usar `strcasecmp` para tipos de magnitud, y copiar `snap->depth_km = evs[0].depth; snap->has_depth = isfinite(evs[0].depth) ? 1 : 0;`.
  2. En `sev_config_load()`: aplicar clamps por defecto (`heart_beat_int <= 0 -> 30`, `db_hours <= 0 -> 24`, `station_size <= 0.0 -> 5.0`).
  3. Ampliar `char hex[16]` en `crv_capi.h` y `sev_capi.h`.
- **Qué soluciona:** Muestra profundidad y magnitudes completas desde BD al arrancar `csnrvQT` y endurece el parseo de `.d` en ambos visores de mapa.
- **Cómo verificarlo:** Añadir tests de mapeo puro en `csnrvQT/tests/test_state.c` y casos de límites/hex largo en `csnrvQT/tests/test_config.c` y `csnstaevdispQT/tests/test_config.c`.

---

### Fase 3 — Renderizado Cairo, HiDPI, Modo Oscuro y UX

#### R14. [Alto] Marcadores ennegrecidos en `bpq_map_draw()`, `BpqMwwBallCtx` sin `dpr`, franja de magnitudes sin recorte y truncamientos `int(... * d)` (`csnhypodbpQT`)
- **Módulo:** `csnhypodbpQT`
- **Evidencia:**
  - `ew_gui_tools/csnhypodbpQT/c/bpq_map.c:49-60, 446, 495, 503` (`draw_marker`, `bpq_map_draw`) y `c/bpq_profile.c:123`
  - `ew_gui_tools/csnhypodbpQT/c/bpq_capi.h:960-964`, `c/bpq_draw_ball.c:29-40, 96`, `ui/bpq_mww_panel.cxx:406-419`
  - `ew_gui_tools/csnhypodbpQT/c/bpq_draw_mag.c:319-357` (`draw_strip`)
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:410, 426, 781-797, 812, 830, 1725, 1822, 1916, 2107, 2197, 3502, 3537, 3580, 4290, 6513`
- **Detalle del síntoma y causa raíz:**
  1. `bpq_map_draw()` aplica `cairo_scale(cr, zoom, zoom)` en `:446`. Mientras los radios se dividen por `zoom`, `draw_marker()` fija `cairo_set_line_width(cr, 0.8);` sin escalar: a zoom regional (`10..20`), el borde negro mide `8..16 px` y **tapa completamente el relleno rojo/verde/naranja** de los marcadores de soluciones; a zoom global (`~0.05`) el borde desaparece. En `bpq_profile.c:123`, `0.8` tampoco multiplica por `dpr`.
  2. `BpqMwwBallCtx` no lleva `double dpr`; a `2×`, textos y líneas de la beachball salen a mitad de tamaño.
  3. En `bpq_draw_mag.c:draw_strip()`, la manija ámbar, líneas verticales, ancla P punteada y etiquetas `t0`/`t1` no se recortan al área de datos `[g->l, g->r]`, invadiendo el margen izquierdo `"HHZ"` al hacer zoom.
  4. Quince sitios en `bpq_mainwindow.cxx` siguen truncando `int(w * d)` en lugar de `qRound(w * d)`, desfasando 1 px el hit-test respecto al buffer de `CanvasWidget` en escalas fraccionales (`1.25×`, `1.5×`).
- **Cómo se repara:**
  1. Pasar `double line_w` a `draw_marker()` (`0.8 * dpr / zoom` en `bpq_map.c`, `0.8 * dpr` en `bpq_profile.c`).
  2. Añadir `double dpr;` a `BpqMwwBallCtx`, poblarlo desde `m_ball->devicePixelRatioF()` en `BpqMwwPanel::refresh()` y escalar fuente/grosor/márgenes por `dpr` en `bpq_draw_ball.c`.
  3. Envolver el dibujo de manija/bordes/ancla/etiquetas de `draw_strip()` en `cairo_save`/`cairo_rectangle(cr, g->l, hy, g->r - g->l, g->b - hy)`/`cairo_clip`/`cairo_restore`.
  4. Reemplazar todos los `int(... * d)` de dimensiones/coordenadas de canvas en `bpq_mainwindow.cxx` por `qRound(... * d)`.
- **Qué soluciona:** Restaura el color real de los marcadores en planta a cualquier nivel de zoom, limpia el margen de magnitudes y garantiza precisión sub-píxel en HiDPI 1.5×/2×.
- **Cómo verificarlo:** En `tests/test_draw_map.c`, renderizar un marcador rojo/verde a `zoom = 15.0` y verificar > 20 píxeles de color interior visible; correr `test_ui_input.sh` y `test_magdrag.sh` bajo `QT_SCALE_FACTOR=1.5` y `2`.

---

#### R15. [Medio] Brechas de Modo Oscuro en `theme.cxx`, `boot.cxx`, `SevCanvasWidget`, `BpqPreviewPanel`/`BpqMwwPanel` y `csntvpQT`
- **Módulos:** `commonqt`, `csnstaevdispQT`, `csnrvQT`, `csnhypodbpQT`, `csntvpQT`
- **Evidencia:**
  - `ew_gui_tools/commonqt/src/theme.cxx:46-65`, `commonqt/src/boot.cxx:74-76`
  - `ew_gui_tools/csnstaevdispQT/ui/sev_canvas_widget.h:24-34`, `csnrvQT/ui/crv_canvas_widget.h:29-31`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_preview_panel.cxx:120-124, 196-213, 272-275`, `ui/bpq_mww_panel.cxx:183-194, 460-461`, `ui/bpq_mainwindow.cxx:6248-6259`
  - `ew_gui_tools/csntvpQT/c/tvq_paint.c:110-122, 273, 283`, `ui/tvq_mainwindow.cxx:116-118, 412-431, 623-627`
- **Detalle del síntoma y causa raíz:**
  1. `theme.cxx:46` crea `QPalette p;` sin inicializar roles 3D (`Light`, `Midlight`, `Dark`, `Mid`, `Shadow`), dejando líneas/biseles blancos en Fusion oscuro; y `boot.cxx:76` captura la paleta del escritorio anfitrión como `ewguiqt_light_palette` (si WSLg arranca en oscuro, apagar Dark mode no vuelve a claro).
  2. `SevCanvasWidget` hace `std::memset(bgra, 0xdd, ...)` en cada pintado, borrando el fondo `QPalette::Window` oscuro **y** escribiendo alpha `0xdd` (semi-transparente) sobre un widget con `WA_OpaquePaintEvent` (mismo `0xdd` en la rama fallback de `CrvCanvasWidget`).
  3. Al alternar *Dark mode* en vivo en `csnhypodbpQT`, `BpqPreviewPanel::m_err` mantiene `#a02020` fijo del constructor (y `dump()` no reconoce `#ff6b6b`/`#ffb74d`), y `BpqMwwPanel` nunca recibe notificación para actualizar el color de `m_status`, el borde de error `#b00020` ni repintar `m_ball`.
  4. En `csntvpQT`: el fondo de trazas queda blanco `#FFFFFF` en modo oscuro (solo se oscurecen el eje y el panel izquierdo), `m_dark` no se inicializa con `ewguiqt::dark_mode(*qApp)`, `applyColour()` no refresca el cursor armado y `updatePickCursor()` crea un `QPixmap` fijo 26×26 a DPR 1.0 (borroso en 2×).
- **Cómo se repara:**
  1. En `theme.cxx`, construir `QPalette p(QColor(0x3a, 0x3a, 0x3a), QColor(0x2b, 0x2b, 0x2b));`; en `boot.cxx`, aplicar `app.setPalette(fusion->standardPalette())` antes de guardar `ewguiqt_light_palette`.
  2. Eliminar el `memset(..., 0xdd, ...)` de `sev_canvas_widget.h:28` y `crv_canvas_widget.h:30` (el relleno opaco de `CanvasWidget::paintEvent` ya prepara el fondo del tema).
  3. En `BpqPreviewPanel::render()`, actualizar el color `WindowText` de `m_err` según `dark` (`#ff6b6b` / `#a02020`) y reconocer ambos en `dump()`. Añadir `BpqMwwPanel::applyTheme()` (recordando `m_statusError`) y llamarlo desde el toggle `Dark mode` de `bpq_mainwindow.cxx`.
  4. En `csntvpQT`: inicializar `m_dark->setChecked(ewguiqt::dark_mode(*qApp))`, adaptar fondo/divisor por defecto cuando `c->dark_mode` esté activo si el usuario no personalizó el color, llamar `updatePickCursor()` desde `applyColour()` (y también en `pickColour()` de `bpq_mainwindow.cxx:6349-6360`), y construir el `QPixmap` del cursor escalado a `qRound(26 * dpr)` con `setDevicePixelRatio(dpr)`.
- **Qué soluciona:** Consistencia visual y contraste legible en los 5 módulos al activar o desactivar modo oscuro en caliente, más cursores nítidos en HiDPI.
- **Cómo verificarlo:** Asertar luminosidad de `Light`/`Midlight` en `commonqt/tests/test_widgets.cxx` y validar capturas `--shot` en modo oscuro en `csnstaevdispQT`, `csntvpQT` y `csnhypodbpQT`.

---

#### R16. [Medio] Guardas defensivas de renderizado y entrada (`crv_map`, `sev_map`, `CanvasWidget`, `csntvpQT`, `bpq_axis`)
- **Módulos:** `commonqt`, `csnrvQT`, `csnstaevdispQT`, `csntvpQT`, `csnhypodbpQT`
- **Evidencia:**
  - `ew_gui_tools/csnrvQT/c/crv_map.c:238-244, 273-379` (`effective_zoom`, `crv_map_draw`)
  - `ew_gui_tools/csnstaevdispQT/c/sev_map.c:347-356` (`sev_map_draw`)
  - `ew_gui_tools/commonqt/src/canvas.cxx:67-79, 100-115, 135-151` (`grabImage`, `paintEvent`, `mouseMoveEvent`)
  - `ew_gui_tools/csntvpQT/c/tvq_paint.c:55, 164-182, 270`, `ui/tvq_mainwindow.cxx:345-346`
  - `ew_gui_tools/csnhypodbpQT/c/bpq_axis.c:20-50` (`bpq_axis_step`, `axis_hhmmss`)
- **Detalle del síntoma y causa raíz:**
  1. `crv_map_draw()` y `effective_zoom()` desreferencian `v` sin comprobar `v == NULL`.
  2. `sev_map_draw()` divide por `s->elev_max - s->elev_min`; si es `0.0`, genera `NaN` que sortea los clamps `< 0.0` / `> 1.0`.
  3. `CanvasWidget::mouseMoveEvent()` no limpia `m_pressed` cuando se perdió el `MouseButtonRelease` (Alt-Tab/popup), dejando un arrastre pegado sin botón pulsado; y `paintEvent()`/`grabImage()` no guardan `if (m_img.isNull()) return;` antes de `m_img.bits()`.
  4. En `tvq_paint_traces()`, el texto del panel izquierdo (`STA CHAN NET`) no usa `cairo_clip` y desborda sobre la forma de onda; además `onHovered()`/`tvq_paint_traces()` truncan `(int)x > TVQ_PANEL_WIDTH` mientras `tvq_core_hit()` usa `double`.
  5. En `bpq_axis.c`, `bpq_axis_step()` entra en bucle infinito con `span == +INFINITY`, no subdivide por debajo de `0.1 s` (cuando el zoom llega a `0.1 s`), y `axis_hhmmss()` imprime `"HH:MM:SS"` repetido cuando `step < 1.0`.
- **Cómo se repara:**
  1. Guardar `v == NULL` en `crv_map_draw()`/`effective_zoom()` usando valores por defecto (`zoom=1.0, pan=0`).
  2. En `sev_map_draw()`: `double span = s->elev_max - s->elev_min; ratio = (span > 0.0) ? (st->elev_m - s->elev_min) / span : 0.0;`.
  3. En `CanvasWidget`: en `mouseMoveEvent()`, si `m_pressed && !(ev->buttons() & Qt::LeftButton)` resetear `m_pressed = false; m_moved = false;`; guardar `if (m_img.isNull()) return;` en `paintEvent()` y `grabImage()`.
  4. En `tvq_paint.c`: recortar el panel izquierdo a `[0, TVQ_PANEL_WIDTH - 2]` y unificar el umbral de guía a `x > (double)TVQ_PANEL_WIDTH`.
  5. En `bpq_axis.c`: validar `isfinite(span)`, usar `while (base > want) base /= 10.0;` y formatear `HH:MM:SS.d` cuando `step < 1.0`.
- **Qué soluciona:** Elimina crashes por puntero nulo/NaN/bucle infinito, evita arrastres fantasma y mejora la legibilidad en zoom extremo.
- **Cómo verificarlo:** Tests unitarios en `commonqt/tests/test_canvas.cxx`, `csnrvQT/tests/test_map.c`, `csnstaevdispQT/tests/test_map.c`, `csntvpQT/tests/test_guide.c` y `csnhypodbpQT/tests/test_axis.c`.

---

#### R17. [Medio] Correcciones de UX y rendimiento en `ew_controllerQT`, `csntvpQT`, `csnrvQT`/`csnstaevdispQT` y `csnhypodbpQT`
- **Módulos:** `ew_controllerQT`, `csntvpQT`, `csnrvQT`, `csnstaevdispQT`, `csnhypodbpQT`
- **Evidencia:**
  - `ew_gui_tools/ew_controllerQT/ui/ecq_mainwindow.cxx:340-374, 392-398, 598-618, 657-700, 732-749, 811-823` y `c/ecq_core.c:260-268, 322, 420-437`
  - `ew_gui_tools/csntvpQT/ui/tvq_mainwindow.cxx:340-368, 510-517` (`onHovered`, `onLeft`, `onReloadStations`)
  - `ew_gui_tools/csnrvQT/ui/crv_mainwindow.cxx:157-172, 411-444` y `csnstaevdispQT/ui/sev_mainwindow.cxx:281-314`
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:1777-1779, 1839-1854, 2104-2122` y `ui/bpq_search_dialog.cxx:44, 86`
- **Detalle del síntoma y causa raíz:**
  1. **`ew_controllerQT`:**
     - Confirmar `"Discard them?"` al cambiar de pestaña (`onTabChanged:601-608`) no recarga ni libera `m_cfgFile`, dejando los cambios "descartados" todavía sucios.
     - Deseleccionar fila en *Modules* (`applySelection:395`) no llama `ecq_select_pid(m_core, 0)`, dejando el `target:` viejo en la barra de estado.
     - `rebuildCfgGrid()` (`:699`) no limpia los `rowStretch` de `.d` anteriores, dejando huecos verticales en blanco al cambiar de un `.d` corto a uno largo.
     - Tras *Restart*/*Reconfigure*, `startstop` asigna nuevo PID y tanto *Configuration* (`m_cfgPid`) como *Logs* (`m_logPid`) quedan muertos en silencio porque `rowOfPid()` devuelve `nullptr`.
     - `applyTable()` llama `fit()` en cada poll de 5 s, borrando cualquier ajuste manual de ancho de columnas del operador.
     - Detalles menores: `ecq_logf("startstop vuelve a responder")` (`ecq_core.c:266`) es código muerto; el prompt de `Reconfigure` en `startstop` dice `"Restart 'startstop'..."`; `ecq_action_message` no guarda `snprintf(payload, ...)` cuando `payload == NULL`.
  2. **`csntvpQT`:** `onHovered()`/`onLeft()` disparan repintados completos de Cairo a 60–120 Hz al mover el ratón incluso cuando el picado está desarmado (`pick_phase == '\0'`); y `onReloadStations()` ignora silenciosamente errores (`-1`).
  3. **`csnrvQT` / `csnstaevdispQT`:** `m_mags` fija `setMaximumHeight(160)` con `ScrollBarAlwaysOff`, recortando la fila `Ms` en fuentes de 11–12 pt; y `Overlay -> Layers...` retorna en silencio si hay 0 capas en vez de mostrar `"(sin capas .lines)"` o deshabilitar la acción.
  4. **`csnhypodbpQT`:** `zoomClickAt()` arma un ancla invisible al hacer clic en el margen izquierdo de etiquetas; `eventFilter()` en `m_staView` se traga atajos `Ctrl+`/`Alt+` (como `Alt+F`/`Alt+V`); perder foco (`WindowDeactivate`/`Hide`) no cancela `m_axisDragging`/`rubber_active`; `BpqSearchDialog::pick_date()` no hace `.trimmed()` antes de `.left(10)` y permite hasta `100000` en `m_max` (sobre `BPQ_EVENTS_MAX_GROUPS = 4096`).
- **Cómo se repara:**
  1. `ew_controllerQT`: recargar/limpiar `m_cfgFile` al confirmar descarte en `onTabChanged()`; llamar siempre `ecq_select_pid(m_core, pid)` en `applySelection()`; limpiar `rowStretch` previos (o usar `QSpacerItem`) en `rebuildCfgGrid()`; guardar `(name, cfgfile)` junto a `m_cfgPid`/`m_logPid` para re-resolver el nuevo PID tras reinicios; ejecutar `fit()` solo en la primera carga o si cambia el número de filas; mover el log de recuperación a `ecq_apply_status()`, corregir texto del diálogo de `startstop` y guardar `payload` en `ecq_action_message()`.
  2. `csntvpQT`: condicionar `m_traces->requestRepaint()` en `onHovered()`/`onLeft()` a `tvq_core_pick_phase(m_core) != '\0'`, y mostrar `QMessageBox::warning` si falla `tvq_core_reload_stations()`.
  3. `csnrvQT` / `csnstaevdispQT`: calcular altura de `m_mags` a partir de `horizontalHeader()->sizeHint().height()` + filas reales (con `ScrollBarAsNeeded`), y permitir abrir `OverlayDialog` vacío (o deshabilitar la acción `Layers...` cuando `nlayers == 0`).
  4. `csnhypodbpQT`: rechazar clics fuera de `[left, right]` en `zoomClickAt()`; exigir `(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier)) == 0` en `eventFilter()` (`:1849`); limpiar `m_axisDragging`/`rubber_active` al desactivar/ocultar; usar `cur.trimmed().left(10)` en `BpqSearchDialog`.
- **Qué soluciona:** Reduce uso de CPU en reposo y elimina fricciones operativas recurrentes en los 5 módulos.
- **Cómo verificarlo:** Verificar `CanvasWidget::paintCount()` moviendo ratón desarmado en `csntvpQT`, probar cambio de pestaña/reinicio de módulo en `ew_controllerQT`, y probar atajos `Alt+F`/clic en margen en `csnhypodbpQT`.

---

### Fase 4 — Caché, higiene arquitectónica, Makefiles y suite de tests

#### R18. [Medio] Caché de ondas (`bpq_wavecache.c`), `EW_PARAMS` relativo (`bpq_mag.c`) y falso error con 0 eventos (`bpq_db.c`) (`csnhypodbpQT`)
- **Módulo:** `csnhypodbpQT`
- **Evidencia:**
  - `ew_gui_tools/csnhypodbpQT/c/bpq_wavecache.c:27, 78-88, 201-250` (`BPQ_WAVECACHE_KEY_MAX`, `bpq_wavecache_key`, `wavecache_put_locked`) y `ui/bpq_{wave,locate}_worker.cxx` (`key[128]`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_mag.c:68-81` (`bpq_mag_prepare_params`)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_db.c:346-350` (`bpq_db_load_recent`)
- **Detalle del síntoma y causa raíz:**
  1. En `wavecache_put_locked()`, reemplazar una clave existente suma el nuevo `sz` sin comprobar `sz > c->max_bytes` ni llamar `ensure_room()`, permitiendo exceder el presupuesto `WaveCacheMB`; además `BPQ_WAVECACHE_KEY_MAX` es `96` mientras los llamadores arman `key[128]`, provocando truncamiento silencioso y entradas duplicadas.
  2. `bpq_mag_prepare_params()` crea enlaces simbólicos en `/tmp/bpq_ewp_XXXXXX` apuntando a `"%s/%s", ewp, name`; si `EW_PARAMS` es relativo (p. ej. `.` o `run_working_v8/params`), todos los symlinks quedan rotos.
  3. `bpq_db_load_recent()` escribe `"historial: ..."` en `err` también cuando la consulta SQL tuvo éxito pero devolvió `0` eventos, mostrando falso error en la barra de estado tras `clearSearch()`.
- **Cómo se repara:**
  1. En `bpq_wavecache.c`: al reemplazar misma clave, si `sz > c->max_bytes`, llamar `entry_clear(c, i)`, incrementar `toobig` y retornar `0`; si cabe, liberar la entrada vieja y pasar por `ensure_room(c, sz)`. Exportar `#define BPQ_WAVECACHE_KEY_MAX 128` en `bpq_capi.h` y retornar `0` en `bpq_wavecache_key()` si `w >= n`.
  2. En `bpq_mag_prepare_params()`: resolver `realpath(ewp, abs_ewp)` antes de crear symlinks y verificar truncamiento de `snprintf`.
  3. En `bpq_db_load_recent()`: separar `rc < 0` (error real en `err`) de `!ev || n <= 0` (éxito sin eventos, `err[0] = '\0'`).
- **Qué soluciona:** Mantiene estricto el límite de RAM del caché, permite ejecutar `csnmags` con `EW_PARAMS` relativo y evita falsas alarmas de BD vacía.
- **Cómo verificarlo:** Añadir casos de reemplazo > `max_bytes` en `tests/test_wavecache.c` y `EW_PARAMS` relativo en `tests/test_locate.c`.

---

#### R19. [Bajo/Medio] Higiene arquitectónica, frontera `bpq_capi.h`, archivos huérfanos y `docs/QT-COMMON.md`
- **Módulos:** `commonqt`, `csnhypodbpQT`, `csnrvQT`, `csnstaevdispQT`, `csntvpQT`
- **Evidencia:**
  - `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.{h,cxx}` (6,773 líneas; ~1,800 líneas de hooks de test mezcladas, 11 duplicaciones del lookup de solución activa, `#include` y forward declarations duplicados)
  - `ew_gui_tools/csnhypodbpQT/c/bpq_capi.h:32-56, 862` (`#define slots Q_SLOTS` incondicional, `bpq_trace_ew` exponiendo `EwGuiTrace *`), `c/bpq_locate.c:152-155` (`extern` manuales), `c/bpq_draw_mag.c:48-123` (`g_mv_cache` indexado por puntero `cfg`), `c/bpq_mww.c:313` (`read_all` sin NUL tras fallo de `realloc`), `c/bpq_traces.c:277, 464-468` (decimación STA/LTA global y código muerto), `ui/bpq_mainwindow.cxx:273` (`m_eventsModel->setStore(nullptr)` omitido)
  - Archivos huérfanos pre-H13: `csnrvQT/ui/crv_overlay_dialog.{h,cxx}`, `csnstaevdispQT/ui/sev_overlay_dialog.{h,cxx}` (y sus `README.md`)
  - `ew_gui_tools/commonqt/include/ewguiqt/table.h:136` (`ColumnFitter::m_view` puntero crudo), `commonqt/src/log_view.cxx:40-41` (`setTailBytes(<=0)`), `csnstaevdispQT/ui/sev_mainwindow.cxx:189-190` (`memcmp` con padding en `SevEvent`), `csnrvQT`/`csnstaevdispQT` `loadMapImage()` (doble reserva ~233 MB sin `QImageReader::errorString()`), `csntvpQT/c/tvq_core.c:362, 377` (cast que quita `const` a `c->cfg`)
  - `docs/QT-COMMON.md` (no documenta `OverlayDialog`, `pickExportPath`, `setAllocationLimit`, `SIGINT`/`SIGTERM` ni el prerrequisito de `libewguiqt.a`)
- **Cómo se repara:**
  1. En `csnhypodbpQT`: extraer helpers `activeOriginIndex()` / `currentSolution()` / `activeCandidateValid()` en `BpqMainWindow`; mover los ~1,800 líneas de hooks `BPQ_MODE`/`BPQ_TEST_*` a `ui/bpq_mainwindow_testhooks.cxx`; limpiar includes duplicados y llamar `m_eventsModel->setStore(nullptr)` antes de `bpq_events_free(m_events)`.
  2. En `csnhypodbpQT/c/`: proteger `#undef slots`/`#define slots Q_SLOTS` con `#ifdef slots`; mover `bpq_trace_ew`, `bpq_mag_prepare_params` y `bpq_mag_cleanup_params` a `c/bpq_internal.h`; comparar `CsnhypodbpMagCfg` por valor en `g_mv_cache`; asegurar `(*buf)[n] = '\0'` en `read_all`; decimar `draw_stalta` por muestras visibles y borrar el bloque muerto `:464-468`.
  3. Eliminar los 4 archivos huérfanos `*_overlay_dialog.{h,cxx}` y actualizar ambos `README.md`.
  4. En `commonqt`: usar `QPointer<QTableView>` en `ColumnFitter` y clamp `std::max<qint64>(1, bytes)` en `LogView::setTailBytes()`. En `csnrvQT`/`csnstaevdispQT`: usar `QImageReader` (loggeando `errorString()`) + `img.convertTo(QImage::Format_ARGB32)` in-place; comparar campos de `SevEvent` explícitamente en vez de `memcmp`. En `tvq_core.c`: mover `stations_per_screen`/`time_window_min` mutables a `TvqCore`.
  5. Actualizar `docs/QT-COMMON.md` para reflejar el estado real de `commonqt`.
- **Qué soluciona:** Reduce drásticamente el acoplamiento y riesgo de regresiones en `bpq_mainwindow.cxx`, ahorra ~233 MB pico al cargar `world_map.jpg` y limpia deuda técnica heredada.
- **Cómo verificarlo:** `make clean && make check` en los 6 directorios, verificando `test_no_sci_deps.sh` y `test_ui_invariants.sh`.

---

#### R20. [Alto/Medio] Reparar `test_traces_invariants.sh`, higiene de Makefiles y aislamiento de tests de `ew_controllerQT`
- **Módulos:** `csnhypodbpQT`, `ew_controllerQT`, `csntvpQT`, `csnrvQT`, `csnstaevdispQT`
- **Evidencia:**
  - `ew_gui_tools/csnhypodbpQT/tests/test_traces_invariants.sh:151-161` (`grep -q 'fmod(sol->otime, 60.0)'` roto tras el redondeo a centésimas en `c/bpq_mww.c:171-184`)
  - `ew_gui_tools/csnhypodbpQT/Makefile:116-119, 179-184, 238-242, 429-433, 478, 501` (`test_canvas`/`test_draw_map` sin prerrequisito `$(EWLIBS)`, tests C puros enlazando `libewguiqt.a`, `.a` externas sin prerrequisitos de fuentes, `test_mww` omitido silenciosamente sin `cd $(PARAMS_DIR)`)
  - `ew_gui_tools/{csnhypodbpQT,csntvpQT,csnrvQT,csnstaevdispQT}/Makefile` (`CAIRO` mezclando `--libs` dentro de `CFLAGS`, `-Itests` expuesto en `CXXFLAGS` de producción)
  - `ew_gui_tools/ew_controllerQT/tests/test_layout.sh:21-23` (se conecta a `CONTROL_RING` real de `run_working_v8/params/ew_controllerqt.d`) y `tests/test_parity.sh:41-66` (sin `trap` de limpieza de `/tmp` y SHM `TEST_CTRL_RING`)
  - `ew_gui_tools/csnhypodbpQT/tests/test_wavecache.c:78` (fuga del `BpqTrace *` temporal)
- **Cómo se repara:**
  1. Actualizar `csnhypodbpQT/tests/test_traces_invariants.sh:157` para validar el redondeo con acarreo (`grep -q 'ot_cs - ot_fl'`).
  2. En `csnhypodbpQT/Makefile`: separar `EWLIBS_C` (sin `libewguiqt.a`) para todos los tests C puros (incluidos prerrequisitos de `test_canvas` y `test_draw_map`), añadir prerrequisitos `$(wildcard ...)` a `libcsnloc_tt.a`, `libwavestore.a` y `libcsnwphase.a`, y ejecutar `test_mww` con `cd $(PARAMS_DIR) && ...`.
  3. En todos los Makefiles afectados: separar `CAIRO_CFLAGS` (`--cflags`) y `CAIRO_LIBS` (`--libs`), y quitar `-Itests` de `CXXFLAGS` de producción.
  4. En `ew_controllerQT/tests/test_layout.sh`: generar `.d` temporal apuntando a `TEST_CTRL_RING` con `trap 'rm -rf "$tmp"' EXIT`; añadir `trap` de limpieza (SHM y `/tmp`) en `tests/test_parity.sh`.
  5. Liberar el `BpqTrace *` temporal en `tests/test_wavecache.c:78`.
- **Qué soluciona:** Repara `make clean && env -u EW_PARAMS make check-c`, impide que los tests toquen anillos de trabajo reales y asegura reconstrucción incremental correcta si cambia `csnwphase`/`wavestore`/`csnloc`.
- **Cómo verificarlo:** Ejecutar `make -C ew_gui_tools/csnhypodbpQT clean && env -u EW_PARAMS make -C ew_gui_tools/csnhypodbpQT check-c`, `sh ew_gui_tools/csnhypodbpQT/tests/test_traces_invariants.sh` y `sh ew_gui_tools/ew_controllerQT/tests/test_layout.sh`.

---

#### R21. [Medio] Automatización real de la matriz HiDPI (`QT_SCALE_FACTOR`) y cobertura de tests faltantes en `commonqt` y `*QT`
- **Módulos:** `commonqt`, `csnrvQT`, `csnstaevdispQT`, `csntvpQT`, `ew_controllerQT`, `csnhypodbpQT`
- **Evidencia:**
  - 0 ocurrencias de `QT_SCALE_FACTOR` en `ew_gui_tools/*/tests/*.sh` y `ew_gui_tools/commonqt/Makefile` (las pruebas 1.5× / 2× se habían corrido manualmente pero no quedaron fijadas en los scripts).
  - `commonqt/src/export_dialog.cxx` y `commonqt/src/overlay_dialog.cxx` carecen de tests unitarios en `commonqt/tests/`.
  - `commonqt/tests/test_boot.cxx` no prueba `SIGINT`/`SIGTERM`, estilo `Fusion` ni `QImageReader::allocationLimit() == 1024`.
- **Cómo se repara:**
  1. En `commonqt/tests/`: añadir tests unitarios para `OverlayDialog` (lista vacía y con capas/toggles), `resolveExportChoice()` (R12), y en `test_boot.cxx` asertar estilo `Fusion`, límite 1024 MB y cierre limpio por `SIGTERM`.
  2. En `commonqt/Makefile` (`check`): correr `test_canvas` bajo `QT_SCALE_FACTOR=1`, `1.5` y `2`.
  3. En `csnrvQT/tests/test_ui.sh`, `csnstaevdispQT/tests/test_ui.sh`, `csntvpQT/tests/test_ui.sh`, `ew_controllerQT/tests/test_layout.sh` y `csnhypodbpQT/Makefile` (`check-scripts`): integrar un paso automatizado `for scale in 1 1.5 2; do QT_SCALE_FACTOR=$scale ...` sobre `--layout`/`--interact`/`test_ui_input.sh`/`test_magdrag.sh`.
- **Qué soluciona:** Evita regresiones silenciosas en HiDPI fraccional, diálogos compartidos de `commonqt` y cierre por señales.
- **Cómo verificarlo:** Ejecutar `./ew8_compile.sh <módulo> --check` en los 6 directorios (`commonqt`, `csnrvQT`, `csnstaevdispQT`, `csntvpQT`, `ew_controllerQT`, `csnhypodbpQT`) comprobando ejecución real de `QT_SCALE_FACTOR=1.5` y `2` con 0 fallas.
