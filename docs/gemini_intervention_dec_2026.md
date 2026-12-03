# Auditoría y Plan de Mejora de Módulos GUI Qt6 (`commonqt` y `*QT`)

**Fecha:** 2026-12-02  
**Ámbito:** Capa de interfaz gráfica y front-end Qt6 (`ew_gui_tools/commonqt`, `csnhypodbpQT`, `ew_controllerQT`, `csntvpQT`, `csnrvQT`, `csnstaevdispQT`), frontera `*_capi.h`, renderizado cairo→`QImage`, Makefiles y tests de UI.  
**Fuera de ámbito:** Matemática sismológica, algoritmos de localización, magnitudes y procesamiento de señales.

---

## Checklist de seguimiento por fases

### Fase 1 — Correcciones críticas de interacción y seguridad operativa
- [x] **H1.** Restringir `handlePickingKey()` a la pestaña *Procesar* y devolver navegación por teclado a las tablas en `csnhypodbpQT`
- [x] **H2.** Corregir `selectedPid()` (selección fantasma), confirmaciones faltantes y etiquetas de selector en `ew_controllerQT`
- [x] **H3.** Reemplazar `QComboBox` por `ewguiqt::ListSelectDialog` en la barra de *picking* de `csnhypodbpQT` (WSLg #1299)
- [x] **H4.** Deshabilitar casillas en fases inexistentes (`BpqStationsModel`) y corregir `column_min_widths()` en `commonqt`
- [x] **H5.** Conectar clic en marcadores del perfil (`m_mapProf`), sincronizar acción STA/LTA y bloquear `calculate all` durante `m_magBusy` en `csnhypodbpQT`

### Fase 2 — Robustez, memoria, cierre limpio y paridad funcional
- [x] **H6.** Completar `BpqSearchDialog`, agregar aviso/botón persistente `Clear search` y menús faltantes en `csnhypodbpQT`
- [x] **H7.** Pulir UX de `csntvpQT` (`STALE DATA`, filtros, foco de scrollbar, export), `LogView`, `ListSelectDialog` y rueda sin datos en `csnrvQT`
- [ ] **H10.** Corregir fugas de memoria (`bpq_mww_free`, `bpq_magpanel_free`, modelos huérfanos) y concurrencia de workers en `csnhypodbpQT`
- [x] **H11.** Atender `TERMINATE` en `ew_controllerQT`, `SIGINT`/`SIGTERM` en `ewguiqt::boot()`, refresco no bloqueante en `csnstaevdispQT` y cotas mínimas WSLg (`Error 71`)

### Fase 3 — `commonqt`, HiDPI (`devicePixelRatio`) y Modo Oscuro transversal
- [x] **H8.** Corregir `CanvasWidget` en `commonqt` (DPR fraccional, `WA_OpaquePaintEvent`, coordenadas `QPointF` sub-píxel y delta de rueda)
- [x] **H9.** Unificar `dpr` en mapas cairo (`csnrvQT`, `csnstaevdispQT`, `csnhypodbpQT`), envolventes (`csntvpQT`) y exportación SVG/PDF
- [x] **H12.** Aplicar estilo `Fusion`, completar roles `Disabled` y corregir contrastes de modo oscuro en los 5 módulos
- [x] **H13.** Consolidar `OverlayDialog`, diálogo de exportación, `setAllocationLimit` en `commonqt` y `ColumnFitter` en `ew_controllerQT`

### Fase 4 — Makefiles y blindaje total de tests GUI
- [x] **H14.** Arreglar dependencias incrementales (`libewguiqt.a`, `moc --output-dep-file`), aislar includes de `ui/` y mover `test_*` a `build/`
- [x] **H15.** Corregir `--dump` de `ew_controllerQT`, `--shot` de `csnrvQT`, unificar `test_ui_invariants.sh` y agregar matriz offscreen HiDPI (`QT_SCALE_FACTOR=1.5` / `2`)

---

## Detalle de hallazgos

### Bloque A — Bugs funcionales y de interacción en las GUIs

#### 1. Secuestro global de teclado en la pestaña *Eventos* y tablas de `csnhypodbpQT`
- **Evidencia:** `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:262` instala `qApp->installEventFilter(this)` y `handlePickingKey()` (`:1776-1780`) verifica `m_subtabs->currentIndex() != 0`, pero no comprueba `m_tabs->currentIndex() == 1` (*Procesar*). Además, `m_staView->setFocusPolicy(Qt::NoFocus)` (`:5365`) impide recorrer estaciones con flechas.
- **Qué se implementaría:** Exigir `m_tabs && m_tabs->currentIndex() == 1` al inicio de `handlePickingKey()`, y enrutar `Up`/`Down`/`PgUp`/`PgDn`/`Home`/`End` a las tablas cuando tengan el foco (manteniendo el scroll de canales para `m_waves`).
- **Qué soluciona:** Devuelve la navegación por teclado en *Eventos*, *Origins* y tabla de estaciones, y evita disparar atajos de *picking* (`f`, `p`, `s`, `1..4`) mientras el operador trabaja en *Eventos*.

#### 2. Selección fantasma de PID tras reinicio y acciones sin confirmación en `ew_controllerQT`
- **Evidencia:**
  - `EcqMainWindow::selectedPid()` (`ew_gui_tools/ew_controllerQT/ui/ecq_mainwindow.cxx:475-483`) lee `selectionModel()->currentIndex()` en lugar de `selectedRows(1)`. Tras un reinicio con cambio de PID, `selectPid()` (`:502-509`) llama a `clearSelection()`, lo que en Qt **no** limpia `currentIndex()`: la tabla queda sin selección visual pero `Stop`/`Restart`/`Start` permanecen habilitados apuntando a la fila anterior.
  - `onReconfig()` (`:560-568`), `onPickCfg()` (`:628-632`) y `onCfgReload()` (`:731-738`) omiten `ewguiqt::confirm()`, pudiendo descartar cambios sin guardar en `.d`.
  - `onPickLog()` (`:777-782`) nunca actualiza el texto de `m_logPick` (queda fijo en `"Choose module..."`), y `onPickCfg()` (`:635`) muestra `r->name` en lugar de `labels.at(chosen)` (perdiendo el desambiguador `csnmags (csnmags_raw.d)`).
  - `rebuildCfgGrid()` (`:662-664`) usa `Qt::RichText` sin escapar HTML.
- **Qué se implementaría:** Leer `selectedRows(1)` en `selectedPid()` y limpiar `setCurrentIndex(QModelIndex())` cuando no haya fila; pedir `ewguiqt::confirm()` en `Reconfig` y al reemplazar un `.d` sucio; asignar `labels.at(chosen)` a `m_logPick` y `m_cfgPick`; usar `Qt::PlainText` con fuente en negrita en `rebuildCfgGrid()`.
- **Qué soluciona:** Evita operar sobre el módulo equivocado tras un cambio de PID, protege ediciones `.d` y mantiene la identificación unívoca de instancias duplicadas.

#### 3. Violación de regla WSLg #1299 por uso de `QComboBox` en `csnhypodbpQT`
- **Evidencia:** `ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:2355-2365` instancia `new QComboBox(bar)` para `m_locCombo`, contraviniendo `AGENTS.md` §7 (`:796-798`) y `docs/QT-COMMON.md` (`:35`).
- **Qué se implementaría:** Sustituir `m_locCombo` por una caja/etiqueta de solo lectura con el localizador activo y un botón `locators` que abra `ewguiqt::ListSelectDialog::pick()`.
- **Qué soluciona:** Elimina popups `xdg_popup` que quedan detrás de la ventana bajo WSLg/Wayland y alinea la barra inferior con el diseño GTK.

#### 4. Casillas activas en fases inexistentes (`BpqStationsModel`) y `column_min_widths()` en `commonqt`
- **Evidencia:** `BpqStationsModel::data()` (`ew_gui_tools/csnhypodbpQT/ui/bpq_stations_model.cxx:106-107`) y `flags()` (`:154-161`) devuelven `Qt::Checked` e `ItemIsUserCheckable` incluso cuando `!pk.present`. Además, `ewguiqt::column_min_widths()` (`ew_gui_tools/commonqt/src/table.cxx:193-195`) solo consulta la fila `0` para decidir si suma el ancho del indicador de casilla.
- **Qué se implementaría:** En `BpqStationsModel`, devolver `QVariant()` para `CheckStateRole` y omitir `Qt::ItemIsUserCheckable` si `!pk.present`; en `column_min_widths()`, verificar si alguna fila visible de la columna tiene `CheckStateRole` válido.
- **Qué soluciona:** Deja la casilla vacía y no sensible cuando la fase no existe (paridad `AGENTS.md` §1) y evita que los nombres de estación se elidan si la fila 0 carece de pick.

#### 5. Falta de clic en marcadores del perfil (`m_mapProf`) y desincronización menor en `csnhypodbpQT`
- **Evidencia:** `m_mapPlan` conecta `clicked` (`ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:734-752`), pero `m_mapProf` (`:753-768`) solo conecta `dragged` y `zoomed`. Asimismo, pulsar `t` (`:2212-2222`) no actualiza la `QAction` checkable `STA/LTA (vista)` (`:5725-5737`), y durante `m_magBusy` (`:3226`) se deshabilita `calculate` pero no `calculate all` (`:5569-5585`).
- **Qué se implementaría:** Conectar `BpqCanvasWidget::clicked` en `m_mapProf` al hit-test del perfil para seleccionar/fijar origen; sincronizar `m_staltaAction` y `m_magCalcAll`.
- **Qué soluciona:** Selección bidireccional completa entre planta, perfil y *Origins*, y consistencia visual en menús y botones.

#### 6. Brechas funcionales y de seguridad operativa en menús y búsqueda de `csnhypodbpQT`
- **Evidencia:**
  - `BpqSearchDialog` (`ew_gui_tools/csnhypodbpQT/ui/bpq_search_dialog.cxx:64-141`) solo expone fechas UTC y `Max events`, omitiendo rangos de latitud, longitud, profundidad y magnitud.
  - En `m_searchMode` se bloquea el anillo (`ew_gui_tools/csnhypodbpQT/ui/bpq_ring_worker.cxx:113`), pero la pestaña *Eventos* (`ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:5317-5334`) no muestra un banner ni el botón `Clear search` junto al título.
  - `buildMenuBar()` (`:5657-5748`) omite `View → Dark mode`, `Overlay → Layers.../Reload`, `Colours` y `Help → Commands...`.
- **Qué se implementaría:** Añadir filtros opcionales espaciales/magnitud en `BpqSearchDialog`, una barra visible con `Clear search` activa mientras `m_searchMode == true`, y los menús faltantes.
- **Qué soluciona:** Evita que el operador confunda una vista congelada de búsqueda con datos en vivo y completa la paridad de menús con GTK4 y los demás visores Qt.

#### 7. Detalles de UX en `csntvpQT`, `ew_controllerQT`, `csnrvQT` y `commonqt`
- **Evidencia:**
  - `csntvpQT`: `"STALE DATA"` (`ew_gui_tools/csntvpQT/c/tvq_axis.c:64-79`) se dibuja en `(10, 14)` solapándose con `"UTC TIME"`; `Filter options...` (`ew_gui_tools/csntvpQT/ui/tvq_mainwindow.cxx:542-580`) no deshabilita `F1`/`F2` según tipo ni valida `F1 < F2`; `m_scroll` roba `Up`/`Down` si recibe clic; `Export view...` (`:608-618`) solo guarda captura PNG de ventana.
  - `ewguiqt::LogView::loadPath()` (`ew_gui_tools/commonqt/src/log_view.cxx:18-44`) recarga todo el texto y salta al final en cada poll de `ew_controllerQT` aunque el archivo no haya cambiado, borrando la selección de texto.
  - `ewguiqt::ListSelectDialog::acceptCurrent()` (`ew_gui_tools/commonqt/src/list_select.cxx:43-50`) retorna sin cerrar si `row < 0`.
  - `csnrvQT`: girar la rueda con `has_data == 0` (`ew_gui_tools/csnrvQT/ui/crv_mainwindow.cxx:198-204`, `c/crv_map.c:239-245`) desplaza el mapa lateralmente sin cambiar el zoom.
- **Qué se implementaría:** Reposicionar `"STALE DATA"`, habilitar dinámicamente `F1`/`F2` y fijar `m_scroll->setFocusPolicy(Qt::NoFocus)` en `csntvpQT`; cachear `(path, size, mtime)` en `LogView` y conservar scroll si el usuario no está al fondo; llamar `reject()` cuando `row < 0` en `ListSelectDialog`; ignorar `zoomed` en `csnrvQT` si `!m_snap.has_data`.
- **Qué soluciona:** Elimina fricciones operativas diarias en los 4 módulos afectados.

---

### Bloque B — Escalado HiDPI (`devicePixelRatio`), precisión de picado y `CanvasWidget`

#### 8. Defectos de `CanvasWidget` en pantallas HiDPI / escalado fraccional y touchpads
- **Evidencia:** En `ew_gui_tools/commonqt/src/canvas.cxx:56-185`:
  1. `m_img` omite `setDevicePixelRatio(dpr)` y trunca `int(width() * dpr)` en lugar de `qRound()`.
  2. `WA_OpaquePaintEvent = true` (`:22`) se combina con `m_img.fill(Qt::transparent)` (`:102`) y `CompositionMode_SourceOver`: píxeles transparentes fuera del mapa (ej. `crv_map.c:298`) dejan ver basura del frame anterior.
  3. `mousePressEvent`/`mouseMoveEvent`/`mouseReleaseEvent` (`:116-162`) truncan `ev->position()` a `QPoint` entero antes de emitir señales `double` (y `tvq_mainwindow.cxx:454` trunca `(int)x`).
  4. `wheelEvent` (`:175-185`) emite `1.2` fijo para cualquier `dy != 0`, provocando sobre-zoom en ratones de media muesca o touchpads Wayland.
- **Qué se implementaría:** Usar `qRound()`, `m_img.setDevicePixelRatio(dpr)`, relleno opaco / `CompositionMode_Source`, coordenadas `QPointF` (`double`) sin truncar y factor `std::pow(1.2, dy / 120.0)`.
- **Qué soluciona:** Nitidez nativa en escalas 125%–200%, sin artefactos de borde, zoom suave y máxima precisión de picado.

#### 9. Inconsistencia de `dpr` en mapas cairo, envolventes y exportación SVG/PDF
- **Evidencia:**
  - `crv_map_paint_bgra` (`ew_gui_tools/csnrvQT/c/crv_map.c:384-406`) y `sev_map_paint_bgra` (`ew_gui_tools/csnstaevdispQT/c/sev_map.c:536-558`) no reciben `dpr` (en 2× la leyenda y textos se reducen a la mitad).
  - `bpq_mainwindow.cxx:953-969` calcula `bpq_map_fit` con `width()` lógico mientras el dibujo/zoom usa físico.
  - `tvq_paint_traces` (`ew_gui_tools/csntvpQT/c/tvq_paint.c:128`) calcula `tvq_env_update` con `area_w` lógico.
  - `onExport()` en `csnrvQT` (`crv_mainwindow.cxx:368-385`), `csnstaevdispQT` (`sev_mainwindow.cxx:213-230`) y `csnhypodbpQT` (`bpq_mainwindow.cxx:5664-5686`) no pasa `&selectedFilter` a `QFileDialog::getSaveFileName` (si el usuario no escribe `.svg`/`.pdf` se escribe PNG en silencio) y pasa píxeles físicos como puntos SVG/PDF.
- **Qué se implementaría:** Unificar el parámetro `dpr` en `crv_map` / `sev_map` y en `bpq_map_fit` / `tvq_env_update`; usar `selectedFilter` y dimensiones lógicas para SVG/PDF; permitir elegir qué lienzo exportar en `csnhypodbpQT`.
- **Qué soluciona:** Paridad visual y de exportación vectorial independiente del DPI.

---

### Bloque C — Robustez, concurrencia, memoria y ciclo de vida (EarthWorm / WSLg)

#### 10. Fugas de memoria, carreras de datos y bloqueo al cerrar en `csnhypodbpQT`
- **Evidencia:**
  - `~BpqMainWindow()` (`ew_gui_tools/csnhypodbpQT/ui/bpq_mainwindow.cxx:267-317`) no llama a `bpq_mww_free(m_mww)` ni `bpq_magpanel_free(m_magPanel)`. `make_table()` (`:232-239`) crea un `QStandardItemModel` huérfano antes de `setModel(proxy)`.
  - `m_mwwThread->wait()` (`:301-307`) bloquea el cierre si `csnwphase` está corriendo; además `m_ball` (`bpq_mww_panel.cxx:404`) lee `m_mww` desde el hilo GUI mientras el worker escribe.
  - `BpqLocateWorker` (`bpq_locate_worker.cxx:35-39`) y `BpqWaveWorker` (`bpq_wave_worker.cxx:57-59`) comparten `BpqWave *m_wave` sin sincronización, y `BpqLocateWorker` no usa `m_waveCache`.
- **Qué se implementaría:** Liberar `m_mww` y `m_magPanel`, usar `make_view()` sin modelo descartable, aislar el dibujo de `m_ball` a una copia del tensor, añadir cancelación por grupo de procesos para `csnwphase`, y proteger `BpqWave`/`BpqWaveCache` con mutex.
- **Qué soluciona:** Evita fugas, carreras de hilos y cierres colgados durante inversiones Mww.

#### 11. `TERMINATE` en `ew_controllerQT`, `SIGINT`/`SIGTERM`, refresco síncrono y cotas WSLg `Error 71`
- **Evidencia:**
  - `ew_controllerQT` (`ew_gui_tools/ew_controllerQT/ui/ecq_mainwindow.cxx:443-469`) no consulta `ewgui_ring_should_quit()`.
  - Ningún módulo Qt maneja `SIGINT`/`SIGTERM` en `ewguiqt::boot()` (`ew_gui_tools/commonqt/src/boot.cxx:11-41`).
  - `SevMainWindow::onTickData()` (`ew_gui_tools/csnstaevdispQT/ui/sev_mainwindow.cxx:188-198`) consulta PostgreSQL síncronamente en el hilo GUI cada 2 s y repinta todo cairo aunque no haya cambios; `*_map_set_background` duplica temporalmente 233 MB de mapa.
  - Alturas mínimas ajustadas al límite 768p (`Error 71`): `CrvMainWindow` (~785 px por `m_mags->setFixedHeight(160)` + `m_canvas->setMinimumSize(320,320)`), `BpqMwwPanel` (`2 × BPQ_MWW_ROW_H`), y leyenda de `sev_map.c:412` recortada si `height < 370`.
- **Qué se implementaría:** Soportar `TERMINATE` en `ew_controllerQT` (saltando el diálogo modal al cerrar por señal), `socketpair` + `QSocketNotifier` en `boot()`, repintado condicional y consulta no bloqueante en `csnstaevdispQT`, y relajar mínimos rígidos / escalar leyenda en alturas bajas.
- **Qué soluciona:** Cierre limpio garantizado con EarthWorm, menor carga de CPU/RAM y supervivencia al maximizar en WSLg.

---

### Bloque D — Modo oscuro (`Dark mode`) y consistencia visual

#### 12. Estilo `Fusion` no aplicado y contrastes rotos en modo oscuro
- **Evidencia:** `ewguiqt::set_dark_mode()` (`ew_gui_tools/commonqt/src/theme.cxx:20-50`) no fuerza estilo `Fusion` (pese a `docs/QT-COMMON.md:20`) ni define `QPalette::Disabled` para `WindowText`. `CrvMainWindow` (`crv_mainwindow.cxx:98-100,256-258,334-337`) no inicializa `m_dark->setChecked(...)` y usa `color:blue` / `#0055a4` ilegibles en oscuro; `tvq_axis.c:37-60` y `tvq_paint.c:115` dejan blanco fijo; `bpq_stations_model.cxx:130-137`, `bpq_preview_panel.cxx:54` y `bpq_mww_panel.cxx:185-186` usan colores fijos de tema claro.
- **Qué se implementaría:** Aplicar `Fusion` y guardar la paleta inicial en `boot()`/`theme.cxx`, completar roles `Disabled`, adaptar colores HTML/modelos según `ewguiqt::dark_mode(*qApp)` y propagar modo oscuro a ejes/paneles cairo.
- **Qué soluciona:** Legibilidad y estética uniforme en modo oscuro en los 5 módulos.

---

### Bloque E — Diseño y consolidación en `commonqt`

#### 13. Extracción de componentes repetidos hacia `commonqt` y `common`
- **Evidencia:** `CrvOverlayDialog` y `SevOverlayDialog` son clones (y falta en `csnhypodbpQT`); `CrvCanvasWidget` y `SevCanvasWidget` duplican `CanvasWidget` innecesariamente; `QImageReader::setAllocationLimit(1024)` se repite en 3 módulos; el export cairo se duplica por dependencia GTK de `common/include/ewgui/export.h`; `ew_controllerQT` (`ecq_mainwindow.cxx:55-85`) no usa `ColumnFitter` ni evita `dataChanged` redundantes en `set_cell()`.
- **Qué se implementaría:** Centralizar `ewguiqt::OverlayDialog` (con `QScrollArea`), `ewguiqt::pickExportPath()`, `setAllocationLimit` en `boot()`, `ewgui_export_cairo` puro en `common/`, y activar `ColumnFitter` + guarda de cambio en `ew_controllerQT`.
- **Qué soluciona:** Reduce duplicación, unifica comportamiento entre módulos y baja el uso de CPU en `ew_controllerQT`.

---

### Bloque F — Build, higiene de frontera C/C++ y suite de validación/tests GUI

#### 14. Dependencias incrementales de `libewguiqt.a` / `moc` y limpieza de Makefiles
- **Evidencia:** Los Makefiles de los 5 módulos declaran `../commonqt/build/libewguiqt.a:` sin prerrequisitos y llaman a `moc` sin `--output-dep-file`. `csnhypodbpQT/Makefile:107-110` expone `-I../csnhypodbp -I../common/include` a `ui/*.cxx` y compila 20 `test_*` + `mk_test_arc` en la raíz del módulo.
- **Qué se implementaría:** Añadir prerrequisitos de fuentes/headers a `libewguiqt.a`, habilitar `--output-dep-file` en `moc`, mover los `test_*` de `csnhypodbpQT` a `$(BUILDDIR)/` y restringir los `-I` de `ui/` a `commonqt` y `c/`.
- **Qué soluciona:** Compilaciones incrementales seguras sin desfase ABI y árbol de trabajo limpio.

#### 15. Refuerzo de tests offscreen e invariantes para re-validar el port Qt6
- **Evidencia:**
  - `EcqMainWindow::dumpTree()` (`ew_gui_tools/ew_controllerQT/ui/ecq_mainwindow.cxx:848-859`) lee de `ecq_table(m_core)` en lugar de `m_modProxy` / `m_ringProxy`, creando un falso positivo en `test_parity.sh`.
  - `ew_gui_tools/csnrvQT/tests/test_ui.sh:58-59` corre `--shot` fuera de `$PARAMS` (no carga `world_map.jpg`).
  - Faltan invariantes homogéneos (`! QComboBox`, `! QSettings`, frontera `*_capi.h`, símbolos GTK/GDK/GObject) en `csnhypodbpQT`, `csnrvQT` y `csnstaevdispQT`, y no existen pruebas offscreen con `QT_SCALE_FACTOR=1.5` / `2`.
- **Qué se implementaría:** Leer desde los proxies Qt en `ecq_mainwindow.cxx:dumpTree()` y añadir `ECQ_MODE=--interact`; corregir `cd "$PARAMS"` en `csnrvQT/tests/test_ui.sh`; unificar `test_ui_invariants.sh` y `test_no_gtk_link.sh` en los 5 módulos; ejecutar los tests offscreen bajo `QT_SCALE_FACTOR=1.5` y `2`.
- **Qué soluciona:** Validación automatizada real y determinista de toda la capa GUI Qt6.
