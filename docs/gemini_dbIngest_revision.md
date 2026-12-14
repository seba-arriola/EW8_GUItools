# Auditoría Técnica y Plan de Reparación — `ew_gui_tools/hypodb`

**Módulo auditado:** `ew_gui_tools/hypodb` (y la capa compartida estrictamente enlazada en `libhypodb.a`: `common/src/ewgui_db.c`, `common/src/ewgui_db_ids.c`, `csnhypodbp/csnhypodbp_group.c`)  
**Alcance:** Demonio EarthWorm `hypodb_ingest` (`hypodb_ingest_main.c`), motor de agrupación e ingesta (`hypodb_ingest.{h,c}`), configuración `.d` (`hypodb_config.{h,c}`), fachada y generador de IDs (`hypodb_ids.{h,c}`, `ewgui_db_ids.{h,c}`), cliente PostgreSQL `libpq` (`ewgui_db.{h,c}`), esquema `db/schema.sql` y suite de tests (`test_*`, `test_source_invariants.sh`).

---

## 1. Resumen Ejecutivo

La arquitectura general de `hypodb` —núcleo headless sin dependencias de UI, separación limpia entre anillos en vivo (`HYPO_RING`, `HYPO_RING_REF`, `HYPO_RING_REF2`, `PICK_RING`), snapshots confirmados inmutables (`<event>:<mod>:<version>`), historial de iteraciones (`<event>:<mod>:<version>:I`), parseo seguro de canales de magnitud vía `csnhypodbp_magchan_parse` y consultas SQL 100 % parametrizadas (`PQexecParams`)— está bien concebida.

Sin embargo, la revisión exhaustiva línea por línea detectó **12 hallazgos técnicos** (**4 Críticos**, **4 Altos**, **3 Medios** y **1 Bajo**) que provocan pérdida silenciosa de confirmaciones y ARCs en vivo, desconexión permanente de PostgreSQL ante caídas en caliente, partición o contaminación de eventos cuando se reutiliza o cambia el `qid`, desfase horario de 3–4 h según el `TimeZone` de PostgreSQL, degradación de magnitudes/picadas manuales tras reinicio y bloqueos de varios segundos por exceso de round-trips SQL.

| ID | Severidad | Archivos principales | Resumen del hallazgo |
|---|---|---|---|
| **H1** | **CRÍTICO** | `hypodb_ingest_main.c:151-154, 190-228` | Los tres bucles `tport_getmsg` exigen `== GET_OK`, descartando silenciosamente mensajes **válidos ya consumidos** cuando EarthWorm devuelve `GET_MISS` o `GET_NOTRACK` (ocurre siempre en el 1.er mensaje tras reiniciar cualquier productor o la GUI) y abortando el drenado de `PICK_RING` y la purga inicial. |
| **H2** | **CRÍTICO** | `hypodb_ingest_main.c:162-174, 231-242`, `ewgui_db.c:180-197`, `hypodb_ingest.c:848-861, 1006-1091` | Si PostgreSQL cae o se reinicia **después** del arranque (`db != NULL`), `hypodb_ingest` **jamás intenta reconectar** (`if (!db ...)` es falso y no hay `PQreset`) y descarta el 100 % de los eventos para siempre. Además, `hypodb_load_from_db` no limpia ni deduplica `st->groups`, duplicando grupos al conectar en diferido. |
| **H3** | **CRÍTICO** | `hypodb_ingest.c:57-66, 250-256, 327-380, 763-775, 941-955, 1013-1088` | Tres fallos acoplados de agrupación/ID: (1) `hypodb_assign_event` solo evalúa `same_event_in_time` sobre `idx[0]` e ignora `idx[1..nm-1]`, partiendo el sismo nuevo en múltiples grupos/eventos cuando se reutiliza un `qid`; (2) `hypodb_load_from_db` carga `st->groups` al revés (`DESC`), haciendo que el FIFO expulse el **sismo más reciente**; (3) `HypodbGroup` guarda un solo `qid` y `find_group_by_qid` busca desde `0`, contaminando eventos viejos o perdiendo magnitudes cuando cambia el `qid`. |
| **H4** | **CRÍTICO** | `ewgui_db.c:125-156`, `hypodb_ingest.c:107-126` | `ewguidb_open` no ejecuta `SET TIME ZONE 'UTC'` e `iso_to_epoch` ignora el sufijo `±HH[:MM]` al llamar a `timegm()`: en un PostgreSQL con `TimeZone = 'America/Santiago'` (o variable `PGTZ`), todos los tiempos recargados se desplazan **3–4 horas**, rompiendo la agrupación y `preferred_origin_id`. |
| **H5** | **ALTO** | `hypodb_ingest_main.c:68-98, 181-245`, `hypodb_config.c:19, 24, 35` | `MyModuleId` (obligatoria) y `HeartBeatInt` se parsean pero **nunca se usan**: `logit_init` recibe `mid = 0` y el proceso jamás emite `TYPE_HEARTBEAT` a EarthWorm (`statmgr` lo dará por muerto o no podrá supervisarlo). |
| **H6** | **ALTO** | `hypodb_ingest.c:292-308, 532-619, 854, 874-910` | `update_preferred` elige `preferred_magnitude_id` solo desde `g->mags[]` en memoria y hace `break` en el primer `i`: queda clavada en el primer `mod` (`162`), degrada `Mwp`→`ML` tras reiniciar, pisa `Mww` al confirmar, e ignora `sol.pref_mag` (`BMTYPI`) en `hypodb_feed_confirmed`. |
| **H7** | **ALTO** | `hypodb_ingest.c:415-438, 682-750`, `ewgui_db.c:413-481` | Dos picadas de la misma `(sta, phase)` en distinto canal/sensor (p. ej. `HHZ`+`HNZ` o `HHE`+`HHN`) colisionan en `pick_pkey`, abortan `write_origin` tras haber insertado `event`+`origin` y dejan el evento con `preferred_origin_id = NULL` (**invisible** en mapas y búsquedas). Igual ocurre con canales repetidos en `station_magnitude_pkey`. |
| **H8** | **ALTO** | `hypodb_ingest.c:742-744, 959-1004, 1057-1082` | `hypodb_load_from_db` no restaura las picadas `"manual"` en `st->mpick[]` (tras reiniciar, futuras soluciones degradan picadas manuales a `"automatic"`), y `hypodb_feed_pick` no acota `msg` a `len` ni tolera amplitudes flotantes en `TYPE_PICK_SCNL`. |
| **H9** | **MEDIO** | `hypodb_ingest.c:436-438, 469-472, 763-808, 848-856, 904-910` | `store_pending_mag` (`pmag[256]`) no deduplica `(qid, mod, type)` ni desaloja entradas huérfanas (agotamiento permanente tras días de operación), y los fallos SQL en `hypodb_feed_arc`, `hypodb_feed_confirmed`, `flush_pending_mags` y `hypodb_write_station_magnitudes` no dejan ni una línea en `logit`. |
| **H10** | **MEDIO** | `hypodb_ingest.c:572-573, 637-649, 712-714`, `csnhypodbp_group.c:137-169` | `arc_vmodel` y `csnhypodbp_parse_solution` comprueban el `len` total del ARC en vez del largo de la Línea 1 (leyendo bytes de la Línea 2 si la cabecera es corta), y un `RMS = 0.00 s` exacto se guarda como `NULL` y luego se penaliza como `9999.0 s`. |
| **H11** | **MEDIO** | `ewgui_db.c:212-247, 413-481`, `hypodb_ingest.c:478-530, 922` | `apply_magnitude` + `ewguidb_replace_*` disparan miles de `PQexecParams` individuales por evento (hasta ~5.000 round-trips SQL y 60 parseos `rd_chan_mag` en un ciclo), y `ewgui_db.c` usa `snprintf("%.6f")` / `atof()` sensibles a `LC_NUMERIC` (fallo SQL o truncamiento decimal en procesos GUI con `es_CL.UTF-8`). |
| **H12** | **BAJO** | `hypodb_ingest.c:39, 96-97, 196-225, 421-424`, `hypodb_config.{h,c}`, `hypodb_ingest_main.c:100-160` | Código muerto `st->locators` en `hypodb_state_new` (acopla el demonio a `csnhypodbpqt.d` y emite errores falsos), `db_env_file[128]` corto, descarte sin aviso cuando `station_magnitude_id` alcanza 64 B, y fuga de PID en `SHM_FLAG` si falla el arranque tras el primer `tport_attach`. |

---

## 2. Invariantes del Módulo (Reglas Obligatorias para el Agente Implementador)

Antes de modificar cualquier archivo, el agente implementador **debe respetar estrictamente** estas invariantes verificadas por `Makefile`, `test_source_invariants.sh` y los tests de integración:

1. **Invariantes textuales de `test_source_invariants.sh` (NO romper estas expresiones ni comentarios):**
   `make -C ew_gui_tools/hypodb check` ejecuta `sh ./test_source_invariants.sh`, que hace `grep -qE` sobre cadenas exactas en `hypodb_ingest.c` y `hypodb_ingest_main.c`. Deben seguir presentes:
   - En `hypodb_ingest.c`:
     - `nchan = csnhypodbp_magchan_parse`
     - `csnhypodbp_group_matches(keys,`
     - `confirmed ? sol->version : 0`
     - El comentario `NO pasa por la guarda de version`
     - `if (!confirmed)`
     - `ewguidb_query_origins(st->db, g->event_id`
     - `ewguidb_set_preferred_origin`
     - `ewgui_origin_id_build_iter`
     - `if (!history)`
     - `sol->version == 0 || sol->version > 9999u`
     - `update_origin_meta(g, origin_id, mod, sol->manual, sol->version`
     - `omod != mod || oconf` (los snapshots confirmados son **inmutables** y `apply_magnitude` nunca debe proyectar magnitudes del pipeline sobre filas confirmadas)
     - Prohibido reintroducir `(const CsnhypodbpGroupKey *)st->groups`, `strrchr(ors[j].origin_id` o `colon ? atoi(colon + 1)`.
   - En `hypodb_ingest_main.c`:
     - `bufsz = 65536 + 1`
     - `buf, bufsz - 1`
     - `buf[size] = '\0'`
     - `terminate_requested(` y `terminate_requested(&r[0], mypid) &&`
     - `logit_init(` y `cfg.log_file)`
     - `hypodb_feed_confirmed(`
     - El comentario `PICK_RING PRIMERO`
     - `int history = (i == 1)`
     - `hypodb_feed_arc(st, buf, (size_t)size, (int)logo->mod, history)`

2. **Frontera de enlazado sin EarthWorm (`Makefile` y `common`):**
   - `test_ids` se enlaza **sin `$(EWLIB)`** (`libew_mt.a`): `hypodb_ids.c` y `ewgui_db_ids.c` **NO** pueden llamar a `logit()`, `GetModId()` ni ninguna función de EarthWorm.
   - `ewgui_db.c` también se compila en `ew_gui_tools/common` y en los visores GUI sin `libew_mt.a`: **NO** puede llamar a `logit()` (debe reportar errores exclusivamente en `db->err` vía `ewguidb_last_error`).

3. **Contratos funcionales verificados por `test_ingest_db.c` y `test_mag_lines.c`:**
   - Un `TYPE_MAGNITUDE` sin líneas de canales (`nchan == 0`, p. ej. un resumen `CSNMan`) **no debe borrar** las filas `station_magnitude` previas de ese `magnitude_id` (`test_ingest_db.c:267-299`).
   - Con `st->db == NULL`, `hypodb_write_station_magnitudes`, `hypodb_feed_arc`, `hypodb_feed_confirmed` y `hypodb_feed_mag` no deben desreferenciar `st->db` (`test_mag_lines.c`).
   - El buffer `msg` pasado a `hypodb_feed_mag` y `hypodb_write_station_magnitudes` debe permanecer **byte a byte intacto** (`rd_chan_mag` destruye su entrada, por eso siempre pasa por `csnhypodbp_magchan_parse`).

---

## 3. Detalle de Hallazgos, Síntomas y Reparación

---

### H1 [CRÍTICO] — Descarte silencioso de mensajes válidos cuando `tport_getmsg` devuelve `GET_MISS` / `GET_NOTRACK` y purga inicial incompleta

- **Archivos afectados:**
  - `ew_gui_tools/hypodb/hypodb_ingest_main.c:150-154, 189-229`

- **Causa raíz:**
  Los tres bucles de lectura de anillos comparan el retorno de `tport_getmsg` exclusivamente contra `GET_OK` (`1`):
  ```c
  while (n < MAX_PER_RING &&
         !terminate_requested(&r[0], mypid) &&
         tport_getmsg(&r[i], logos, 2, &logo, &size, buf, bufsz - 1)
             == GET_OK) { ... }
  ```
  En EarthWorm (`ew_8.0/include/transport.h:100-106`), los códigos negativos `GET_MISS` (`-1`, salto en el número de secuencia del productor o solape del anillo) y `GET_NOTRACK` (`-2`, tabla `NTRACK_GET` llena) **SÍ extraen y entregan un mensaje válido en `buf`, `size` y `logo`, avanzando el cursor `keyout` del consumidor**. Solo `GET_NONE` (`0`) significa anillo vacío, y `GET_TOOBIG` (`-3`) significa mensaje demasiado grande (saltado sin copiar payload válido).

- **Síntoma:**
  1. Cada vez que un módulo productor (`csnloc`, `csnmags`, `hyp2000_ring`, `nlloc_ring`, `putpick`) o la GUI (`csnhypodbp`/`csnhypodbpQT` al publicar una confirmación en `InRingConf`) se reinicia y vuelve a emitir con secuencia `0`, `tport_getmsg` consume ese primer mensaje y devuelve `GET_MISS` (`-1`). Al evaluar `GET_MISS == GET_OK` como falso, **`hypodb_ingest` tira a la basura ese mensaje válido (p. ej. la confirmación manual del analista o el primer ARC tras reinicio) sin procesarlo ni dejar log**.
  2. Además, al fallar la condición del `while`, el bucle **aborta inmediatamente el drenado del anillo**. En `PICK_RING` (alto tráfico), cualquier `GET_MISS` corta la lectura dejando las picadas manuales recién emitidas por la GUI sin leer en `r_pick`, y el proceso pasa de inmediato a leer `InRingConf`, guardando todas las picadas de la confirmación como `"automatic"`.
  3. En la purga inicial (`hypodb_ingest_main.c:151-154`), el primer `GET_MISS` o `GET_TOOBIG` detiene el `while`, dejando el resto de mensajes históricos del anillo sin purgar para ser reingeridos al arrancar.

- **Cómo se repara:**
  1. Añadir en `hypodb_ingest_main.c` un helper `ring_get_next` que encapsule los códigos de `transport.h` **manteniendo intacta** la llamada `tport_getmsg(..., buf, bufsz - 1)` y `terminate_requested(&r[0], mypid) &&` exigidas por `test_source_invariants.sh`:
     ```c
     /* Devuelve: 1 = mensaje valido en buf[0..size], 0 = anillo vacio,
      *          -1 = mensaje descartado (GET_TOOBIG), seguir drenando. */
     static int ring_pull(SHM_INFO *ring, const char *rname, MSG_LOGO *req,
                          short nreq, MSG_LOGO *logo, long *size,
                          char *buf, long bufsz, int debug)
     {
         int rc = tport_getmsg(ring, req, nreq, logo, size, buf, bufsz - 1);

         if (rc == GET_NONE)
             return 0;
         if (rc == GET_OK)
             return 1;
         if (rc == GET_MISS || rc == GET_NOTRACK) {
             if (debug)
                 logit("et", "hypodb_ingest: %s en %s (type=%u mod=%u)\n",
                       rc == GET_MISS ? "GET_MISS" : "GET_NOTRACK",
                       rname, (unsigned)logo->type, (unsigned)logo->mod);
             return 1; /* mensaje VALIDO en buf: hay que procesarlo */
         }
         if (rc == GET_TOOBIG) {
             logit("et", "hypodb_ingest: GET_TOOBIG en %s (size=%ld > %ld), descartado\n",
                   rname, *size, bufsz - 1);
             return -1;
         }
         logit("et", "hypodb_ingest: error tport_getmsg=%d en %s\n", rc, rname);
         return 0;
     }
     ```
  2. En la purga inicial (`hypodb_ingest_main.c:150-154`), drenar mientras `tport_getmsg(...) != GET_NONE` (tanto en `r[0..nring-1]` como, opcionalmente, no purgar `r_pick` pero drenarlo por completo antes del primer ciclo de `r[i]`).
  3. En los dos bucles del `while` principal (`PICK_RING` y `r[0..nring-1]`), mantener `while (n < MAX_PER_RING && !terminate_requested(&r[0], mypid))` llamando a `ring_pull(...)`:
     - Si devuelve `0` → `break`.
     - Si devuelve `-1` (`GET_TOOBIG`) → `any = 1; n++; continue;`.
     - Si devuelve `1` → `if (size < 0 || size >= bufsz) continue; buf[size] = '\0';` y procesar normalmente.
     - En `PICK_RING`, si tras leer `MAX_PER_RING` picadas el anillo sigue teniendo datos, usar un límite mayor (p. ej. `MAX_PICK_PER_CYCLE = 4096`) para que una ráfaga automática nunca deje picadas manuales rezagadas detrás de un ARC confirmado.

---

### H2 [CRÍTICO] — Caída de PostgreSQL en caliente deja a `hypodb_ingest` desconectado para siempre y `hypodb_load_from_db` duplica grupos

- **Archivos afectados:**
  - `ew_gui_tools/common/include/ewgui/db.h`
  - `ew_gui_tools/common/src/ewgui_db.c:158-204`
  - `ew_gui_tools/hypodb/hypodb_ingest_main.c:162-174, 231-242`
  - `ew_gui_tools/hypodb/hypodb_ingest.c:848-861, 1006-1091`

- **Causa raíz:**
  1. En `hypodb_ingest_main.c:231`:
     ```c
     if (!db && time(NULL) - last_retry >= 10) { ... }
     ```
     El chequeo solo mira si el puntero `db` es `NULL`. Cuando PostgreSQL se reinicia (`./ew8_db.sh down` + `up`, `docker restart ew8_hypodb`, timeout TCP) después de que `hypodb_ingest` ya conectó al arrancar, `db` sigue siendo distinto de `NULL`, pero `PQstatus(db->conn)` pasa a `CONNECTION_BAD`. Ni `ewgui_db.c` llama a `PQreset(db->conn)` ni `hypodb_ingest_main.c` cierra/reabre `db`.
  2. En `hypodb_load_from_db` (`hypodb_ingest.c:1017`), los eventos leídos de PostgreSQL se agregan directamente en `st->groups[st->ngroups++]` sin verificar si `event_id` ya existe en `st->groups` (por ejemplo, eventos recibidos por anillo mientras `db == NULL`, o al reconectar tras un corte de red).
  3. Además, en `hypodb_feed_arc` (`hypodb_ingest.c:856-861`), cuando `st->db == NULL`, `update_origin_meta` eleva `om->version` en memoria sin haber persistido nada en PostgreSQL; cuando la BD reconecta, cualquier reentrega o versión `<= om->version` es bloqueada por `if (om && sol.version <= om->version) return 0;` (`:844`).

- **Síntoma:**
  - Cualquier reinicio del contenedor PostgreSQL mientras EarthWorm está corriendo (caso explícito prometido en `docs/HYPODB.md:92-93`: *"hypodb_ingest se reconecta solo"*) deja a `hypodb_ingest` **permanentemente muerto frente a la BD**: el proceso sigue corriendo, consume todos los mensajes de los anillos y **no vuelve a escribir ni un solo evento en PostgreSQL hasta reiniciar EarthWorm**.
  - Si arrancó sin BD y conectó 10 s después, `st->groups` queda con grupos duplicados y versiones fantasma en memoria.

- **Cómo se repara:**
  1. En `ewgui/db.h` y `ewgui_db.c`, exponer salud y reconexión ligera de `libpq`:
     ```c
     /* 1 si la conexion esta viva (CONNECTION_OK), 0 si no. */
     int ewguidb_is_ok(const EwGuiDb *db)
     {
         return (db && db->conn && PQstatus(db->conn) == CONNECTION_OK) ? 1 : 0;
     }

     /* Intenta recuperar una conexion caida con PQreset + SET TIME ZONE 'UTC'.
      * Devuelve 0 si vuelve a CONNECTION_OK, -1 si sigue caida. */
     int ewguidb_ping_or_reset(EwGuiDb *db)
     {
         if (!db || !db->conn)
             return -1;
         if (PQstatus(db->conn) == CONNECTION_OK)
             return 0;
         PQreset(db->conn);
         if (PQstatus(db->conn) != CONNECTION_OK) {
             snprintf(db->err, sizeof(db->err), "%s", PQerrorMessage(db->conn));
             return -1;
         }
         return ewguidb_exec(db, "SET TIME ZONE 'UTC'");
     }
     ```
     Además, en `run_params` (`ewgui_db.c:180`), si `PQresultStatus(res)` falla y `PQstatus(db->conn) != CONNECTION_OK`, intentar **una vez** `PQreset(db->conn)` (+ `SET TIME ZONE 'UTC'`) y reejecutar `PQexecParams` antes de devolver `-1` (solo cuando no estemos en medio de una transacción `BEGIN` explícita, es decir `PQtransactionStatus(db->conn) == PQTRANS_IDLE`). Así un corte fugaz o reinicio rápido de PostgreSQL ni siquiera pierde el ARC en curso.
  2. En `hypodb_ingest_main.c:231`, detectar caída de `db` en el bucle principal:
     ```c
     if (db && !ewguidb_is_ok(db)) {
         logit("et", "hypodb_ingest: conexion a BD perdida (%s), se reintentara\n",
               ewguidb_last_error(db));
         hypodb_state_set_db(st, NULL);
         ewguidb_close(db);
         db = NULL;
         last_retry = 0; /* permitir primer reintento inmediato o en 10 s */
     }
     ```
  3. En `hypodb_feed_arc` (`hypodb_ingest.c:856-861`), **solo** actualizar `update_origin_meta` sin BD cuando `st` se usa en modo test puro sin reconexión posterior, o bien al conectar la BD en `hypodb_load_from_db`, fusionar sin duplicar: si `find_group_by_event(st, evs[i].event_id)` ya existe en `st->groups`, enriquecer ese `HypodbGroup` existente en lugar de añadir una copia duplicada, y resetear `om->version` de grupos que no tengan filas en la BD para no bloquear futuras escrituras.

---

### H3 [CRÍTICO] — Tres bugs acoplados en agrupación y asociación por `qid` (`EventMaxDtSec` solo mira `idx[0]`, inversión del FIFO en `hypodb_load_from_db` y pérdida/contaminación de magnitudes por `qid`)

- **Archivos afectados:**
  - `ew_gui_tools/hypodb/hypodb_ingest.c:57-66, 250-256, 320-380, 763-775, 941-955, 1013-1088`
  - `ew_gui_tools/hypodb/test_group_events.c`

- **Causa raíz:**
  1. **Filtro `same_event_in_time` truncado a `idx[0]` (`hypodb_ingest.c:346-358`):**
     ```c
     nm = csnhypodbp_group_matches(keys, st->ngroups, sol->qid, ...);
     if (nm > 0 && !same_event_in_time(&st->groups[idx[0]], sol->otime,
                                       st->cfg.event_max_dt_sec))
         nm = 0;
     ```
     Si `st->groups[0]` es un sismo viejo con `qid = 111` (`otime = T0`) y llega un sismo nuevo con `qid = 111` (`otime = T0 + 100000`), el 1.er ARC crea `st->groups[1]` (`qid = 111, otime = T0 + 100000`). Cuando llega el **2.º ARC de ese mismo sismo nuevo** (`qid = 111, otime = T0 + 100001`), `csnhypodbp_group_matches` devuelve `nm = 2` con `idx[0] = 0` e `idx[1] = 1`. El `if` solo comprueba `idx[0]`, falla `same_event_in_time`, pone `nm = 0` **descartando `idx[1]`**, y entra al `else` creando un **tercer grupo** `st->groups[2]`.
  2. **Orden invertido al recargar desde la BD (`hypodb_ingest.c:1017` vs `ewgui_db.c:528`):**
     `ewguidb_query_recent_events` ordena `ORDER BY creation_time DESC` (`evs[0]` es el sismo **más nuevo** y `evs[nev-1]` el **más viejo**). `hypodb_load_from_db` los inserta de `i = 0` en adelante, dejando el evento **más nuevo en `st->groups[0]`**. En cambio, `hypodb_assign_event` (`:360-364`) asume orden cronológico ascendente (`st->groups[0]` = más viejo) al reciclar con `memmove(&st->groups[0], &st->groups[1], ...)`.
  3. **Un único `qid` por grupo y búsqueda de magnitudes del más viejo al más nuevo (`hypodb_ingest.c:250-256, 767, 941`):**
     - `find_group_by_qid` recorre `i = 0 .. st->ngroups - 1`: ante `qid` reutilizado, devuelve el grupo **viejo** (`groups[0]`) y escribe ahí la magnitud del sismo nuevo.
     - Cuando una solución del mismo terremoto cambia de `qid` (p. ej. `qid = 111` → `qid = 222`, agrupadas por firma de picadas), `g->key.qid` conserva solo `111`. Cuando `csnmags` publica `TYPE_MAGNITUDE` con `mag.qid = "222"`, `find_group_by_qid(st, 222)` devuelve `NULL` y las magnitudes quedan huérfanas en `pmag[]` para siempre.

- **Síntoma:**
  - Tras reutilización de `qid` entre sesiones de `csnloc`, cada iteración del sismo nuevo con variación de `otime >= 1 s` **crea un `event_id` distinto en PostgreSQL** (duplicación masiva del mismo sismo en la tabla `event`) y sus magnitudes **sobreescriben las magnitudes del sismo antiguo**.
  - Tras reiniciar `hypodb_ingest` con ≥ 128 sismos en las últimas `EventLoadHours`, el primer sismo nuevo **expulsa de memoria al sismo más reciente/activo de la BD**.
  - Cuando un evento cambia de `qid` durante la asociación, **pierde todas las magnitudes** publicadas bajo el segundo `qid`.

- **Cómo se repara:**
  1. Añadir en `HypodbGroup` una pequeña lista de alias de `qid` vistos por el grupo:
     ```c
     #define HYPODB_MAX_GROUP_QIDS 8
     ```
     Dentro de `HypodbGroup`:
     ```c
     int qids[HYPODB_MAX_GROUP_QIDS];
     int nqids;
     ```
     Con dos helpers puros:
     ```c
     static void group_add_qid(HypodbGroup *g, int qid)
     {
         if (qid <= 0)
             return;
         for (int i = 0; i < g->nqids; i++)
             if (g->qids[i] == qid)
                 return;
         if (g->nqids < HYPODB_MAX_GROUP_QIDS)
             g->qids[g->nqids++] = qid;
         else
             g->qids[HYPODB_MAX_GROUP_QIDS - 1] = qid;
     }

     static int group_has_qid(const HypodbGroup *g, int qid)
     {
         if (g->key.qid == qid)
             return 1;
         for (int i = 0; i < g->nqids; i++)
             if (g->qids[i] == qid)
                 return 1;
         return 0;
     }
     ```
  2. En `hypodb_assign_event` (`hypodb_ingest.c:346-378`), filtrar **todos** los candidatos `idx[0..nm-1]` buscando del más reciente al más antiguo el que cumpla `same_event_in_time`, y registrar siempre `group_add_qid(g, sol->qid)`:
     ```c
     HypodbGroup *matched = NULL;
     for (int k = nm - 1; k >= 0; k--) {
         if (same_event_in_time(&st->groups[idx[k]], sol->otime,
                                st->cfg.event_max_dt_sec)) {
             matched = &st->groups[idx[k]];
             break;
         }
     }
     if (matched) {
         g = matched;
     } else {
         /* crear grupo nuevo como antes ... */
     }
     group_add_qid(g, sol->qid);
     ```
     *(Nota: conservar la llamada exacta `nm = csnhypodbp_group_matches(keys, ...)` para `test_source_invariants.sh`).*
  3. En `find_group_by_qid` (`:250`), recorrer **de más reciente a más antiguo** (`for (int i = st->ngroups - 1; i >= 0; i--)`) usando `group_has_qid(&st->groups[i], qid)`, y en `flush_pending_mags` (`:767`) cambiar `pm->qid != g->key.qid` por `!group_has_qid(g, pm->qid)`.
  4. En `hypodb_load_from_db` (`:1017`), tomar como máximo los `take = (nev < HYPODB_MAX_GROUPS) ? nev : HYPODB_MAX_GROUPS` eventos más recientes (`evs[0 .. take-1]`), pero recorrerlos **de `i = take - 1` bajando hasta `0`** para que `st->groups[0]` sea el más antiguo y `st->groups[take - 1]` el más reciente, preservando el invariante FIFO. Registrar también `group_add_qid(g, g->key.qid)`.
  5. **Test de regresión (`test_group_events.c`):**
     - Verificar que tras crear un segundo evento `e5` con `qid = 111` y `otime = T0 + 100000.0`, una **segunda solución `e5_v2`** del mismo evento (`qid = 111`, `otime = T0 + 100002.0`) devuelve **el mismo `event_id == e5`** (hoy falla y crea un tercer evento distinto).
     - Verificar que al fusionar `qid = 111` y `qid = 222` en un mismo grupo, `hypodb_feed_mag` con `qid = "222"` encuentra el grupo en vez de dejar la magnitud pendiente.

---

### H4 [CRÍTICO] — Desfase horario de 3–4 horas si PostgreSQL o `PGTZ` no están en UTC (`ewguidb_open` + `iso_to_epoch`)

- **Archivos afectados:**
  - `ew_gui_tools/common/src/ewgui_db.c:125-156`
  - `ew_gui_tools/hypodb/hypodb_ingest.c:107-126`

- **Causa raíz:**
  1. `ewgui/db.h:13-14` establece por contrato que todas las columnas `TIMESTAMPTZ` se leen como texto ISO-8601 en UTC (`"YYYY-MM-DD HH:MM:SS.sss+00"`). Sin embargo, `ewguidb_open` (`ewgui_db.c:141`) abre la sesión con `PQconnectdbParams` sin fijar `SET TIME ZONE 'UTC'`. Si `postgresql.conf` usa la zona local del host (p. ej. `America/Santiago`, `-03`/`-04`) o existe `PGTZ` en el entorno, PostgreSQL formatea los `TIMESTAMPTZ` en hora local (`"2026-10-10 09:00:00-03"`).
  2. `iso_to_epoch` (`hypodb_ingest.c:107-126`) parsea solo `YYYY-MM-DD HH:MM:SS.sss` e **ignora por completo el sufijo de huso horario** (`+00`, `-03`, `+02:30`), pasando la hora local directamente a `timegm()`.

- **Síntoma:**
  - En cualquier instancia PostgreSQL con `TimeZone != 'UTC'`, al recargar de la BD o ejecutar `update_preferred`, `g->otime`, `t_pick` y `creation_time` quedan desplazados 3 o 4 horas:
    - `hypodb_assign_event` no reconoce las picadas ni el `EventMaxDtSec` de los eventos previos al reinicio y crea eventos duplicados.
    - `csnhypodbp_preferred_index` compara `created` desfasados.
    - `test_ingest_db` (`check_utc`) aborta por `assert(0)`.

- **Cómo se repara:**
  1. En `ewguidb_open` (`ewgui_db.c:152`), inmediatamente después de verificar `PQstatus(db->conn) == CONNECTION_OK`, ejecutar:
     ```c
     if (ewguidb_exec(db, "SET TIME ZONE 'UTC'") != 0) {
         PQfinish(db->conn);
         db->conn = NULL;
         *out = db;
         return -1;
     }
     ```
  2. Endurecer además `iso_to_epoch` (`hypodb_ingest.c:107-126`) para que lea y descuente cualquier sufijo `Z` o `±HH[:MM]` si estuviera presente:
     ```c
     static double iso_to_epoch(const char *s)
     {
         int y, mo, d, h, mi, nread = 0;
         double sec;
         struct tm tm;
         time_t e;
         double epoch, tz_off = 0.0;

         if (!s || sscanf(s, "%4d-%2d-%2d%*1[ T]%2d:%2d:%lf%n",
                          &y, &mo, &d, &h, &mi, &sec, &nread) != 6)
             return -1.0;
         memset(&tm, 0, sizeof tm);
         tm.tm_year = y - 1900;
         tm.tm_mon = mo - 1;
         tm.tm_mday = d;
         tm.tm_hour = h;
         tm.tm_min = mi;
         tm.tm_sec = (int)sec;
         e = timegm(&tm);
         epoch = (double)e + (sec - (double)(int)sec);

         if (nread > 0 && (s[nread] == '+' || s[nread] == '-')) {
             int sign = (s[nread] == '-') ? -1 : 1;
             int tzh = 0, tzm = 0;
             if (sscanf(s + nread + 1, "%2d:%2d", &tzh, &tzm) >= 1 ||
                 sscanf(s + nread + 1, "%2d%2d", &tzh, &tzm) >= 1)
                 tz_off = (double)sign * (tzh * 3600.0 + tzm * 60.0);
             epoch -= tz_off;
         }
         return epoch;
     }
     ```

---

### H5 [ALTO] — `MyModuleId` y `HeartBeatInt` nunca se conectan a EarthWorm (`TYPE_HEARTBEAT` ausente y `logit_init` con `mid = 0`)

- **Archivos afectados:**
  - `ew_gui_tools/hypodb/hypodb_ingest_main.c:68-98, 181-245`

- **Causa raíz:**
  `hypodb_config_load` exige `MyModuleId` y carga `HeartBeatInt` (default `30` s), pero `hypodb_ingest_main.c` jamás resuelve `GetModId(cfg.my_module_id, &my_mod_id)`, `GetLocalInst(&inst_id)` ni `GetType("TYPE_HEARTBEAT", &t_hb)`, pasa `0` como ID de módulo a `logit_init(argv[1], 0, 1024, cfg.log_file)` y no envía latidos en el bucle principal.

- **Síntoma:**
  - Si `statmgr` monitorea `hypodb_ingest` (configuración estándar `.desc` de EarthWorm), declara al módulo muerto al expirar `HeartBeatInt` y lo reinicia continuamente o dispara falsas alarmas.
  - Si no se configura `.desc` para evitar ese bucle, EarthWorm pierde toda supervisión de salud (`status` no muestra latidos de `hypodb_ingest`).

- **Cómo se repara:**
  1. En `hypodb_ingest_main.c`, resolver `my_mod_id`, `inst_id` y `t_hb` al arrancar:
     ```c
     unsigned char my_mod_id = 0, inst_id = 0, t_hb = 0;

     if (GetModId(cfg.my_module_id, &my_mod_id) != 0) {
         fprintf(stderr, "hypodb_ingest: MyModuleId desconocido <%s>\n",
                 cfg.my_module_id);
         return 1;
     }
     logit_init(argv[1], (short)my_mod_id, 1024, cfg.log_file);
     if (GetLocalInst(&inst_id) != 0 ||
         GetType("TYPE_HEARTBEAT", &t_hb) != 0 || ...) { ... }
     ```
     *(Nota: mantener las subcadenas `logit_init(` y `cfg.log_file)` en esa llamada para `test_source_invariants.sh`).*
  2. Añadir un helper `send_heartbeat(&r[0], inst_id, my_mod_id, t_hb, mypid, &last_hb, cfg.heartbeat_int)`:
     ```c
     static void maybe_heartbeat(SHM_INFO *ring, unsigned char inst_id,
                                 unsigned char mod_id, unsigned char t_hb,
                                 long mypid, time_t *last_hb, int interval)
     {
         time_t now;
         if (interval <= 0)
             return;
         now = time(NULL);
         if (*last_hb != 0 && (now - *last_hb) < interval)
             return;
         *last_hb = now;
         {
             MSG_LOGO hblogo;
             char msg[64];
             int len = snprintf(msg, sizeof msg, "%ld %ld\n", (long)now, mypid);
             hblogo.instid = inst_id;
             hblogo.mod    = mod_id;
             hblogo.type   = t_hb;
             tport_putmsg(ring, &hblogo, (long)len, msg);
         }
     }
     ```
  3. Invocar `maybe_heartbeat(...)` antes de entrar al `while` principal (latido inmediato de arranque) y en cada iteración del bucle (incluyendo dentro de los sub-bucles de drenado cada ~100 mensajes, por si una ráfaga SQL tarda varios segundos).

---

### H6 [ALTO] — Selección defectuosa de `preferred_magnitude_id`: queda clavada al primer `mod`, degrada tras reinicio, pisa `Mww` e ignora `sol.pref_mag` en `Confirm`

- **Archivos afectados:**
  - `ew_gui_tools/hypodb/hypodb_ingest.c:292-308, 532-619, 854, 874-910`
  - `ew_gui_tools/hypodb/test_ingest_db.c`

- **Causa raíz:**
  1. **Clavada en `g->mags[0]` (`hypodb_ingest.c:292-308, 601-606`):** `update_mag_meta` compara por `magnitude_id` completo. Si `csnloc` (`162`) inserta `E1:162/mag/ML` (`g->mags[0]`) y luego `hyp2000_ring` (`163`) inserta `E1:163:1:I/mag/ML` (`g->mags[1]`, o una manual `CSNMan`), `update_preferred` busca el primer `i` con `type == "ML"` y hace `break` en `i = 0`.
  2. **Memoria volátil tras reinicio:** A diferencia de `origin` (que `update_preferred` sí consulta desde PostgreSQL en `:547`), las magnitudes candidatas solo se buscan en `g->mags[]` en RAM, y `hypodb_load_from_db` no carga `g->mags[]`. Tras reiniciar, un nuevo `ML` hace `g->nmags = 1` y reemplaza una `Mwp` o `Mww` ya persistida en la BD.
  3. **`Mww` ausente de la jerarquía:** `order[] = { "Mwp", "Ms", "Mb", "ML" }` no contempla `"Mww"` (escrita por la GUI con `csnwphase`). Al llegar la confirmación por `InRingConf`, `update_preferred` pisa `preferred_magnitude_id` cambiando `Mww` por `Mwp`/`ML`.
  4. **`BMTYPI` ignorado en `Confirm`:** `hypodb_feed_confirmed` (`:874-910`) no copia `if (sol.pref_mag) g->pref_mag = sol.pref_mag;` (a diferencia de `hypodb_feed_arc:854`).

- **Síntoma:**
  - Los visores de mapa (`csnrvQT`, `csnstaevdispQT`) y el buscador (`ewguidb_search_events`), que hacen `LEFT JOIN magnitude m ON m.magnitude_id = e.preferred_magnitude_id`, siguen mostrando la magnitud preliminar cruda de `csnloc` aunque el origen preferido ya sea `hyp2000_ring`/`nlloc_ring` o exista una magnitud manual `CSNMan` o `Mww`, o pierden `Mwp`/`Mww` tras reiniciar el demonio.

- **Cómo se repara:**
  1. En `hypodb_feed_confirmed` (`hypodb_ingest.c:906`), antes de `return update_preferred(st, g);`, añadir:
     ```c
     if (sol.pref_mag)
         g->pref_mag = sol.pref_mag;
     ```
  2. Calcular `pref_mag` en `update_preferred` **consultando las filas `magnitude` reales en PostgreSQL** de los orígenes `ors[0..nor-1]` ya leídos en `:547` (igual que se hace para `pref_origin`), respetando esta prioridad determinista:
     - Obtener `pref_mod` del `pref_origin` elegido mediante `ewgui_origin_id_parse(pref_origin, NULL, 0, &pref_mod, NULL, NULL)`.
     - Recopilar las filas `EwGuiMagRow` de los orígenes del evento (`ewguidb_query_magnitudes(st->db, ors[i].origin_id, ...)`).
     - Orden de tipo:
       1. Si `g->pref_mag` pide explícitamente un tipo (`L`→`ML`, `W`→`Mwp`, `B`→`Mb`, `S`→`Ms`, `M`→`Mww`), buscar primero ese tipo.
       2. Si no (o si ese tipo no existe aún), jerarquía estándar incluyendo `Mww` al tope: `{"Mww", "Mwp", "Ms", "Mb", "ML"}`.
     - Dentro del mismo `magnitude_type`, desempatar prefiriendo:
       1. `strcmp(origin_id, pref_origin) == 0` (magnitud colgada directamente del origen preferido, p. ej. si la GUI escribió `Mww` en el origen confirmado).
       2. `strcmp(calculation_method, "CSNMan") == 0` (ajustada manualmente por el analista sobre automática `CSNNet`).
       3. Mismo `mod` que `pref_origin` (`omod == pref_mod`), eligiendo el origen más reciente (`ors[]` ya viene ordenado `creation_time DESC`, así que la última iteración `:I` del `pref_mod` aparece primero).
       4. Cualquier otro `mod` del evento, el más reciente primero.
     - Si la BD aún no devuelve ninguna magnitud para ningún origen del evento (`pref_mag == NULL`), **conservar la rama `else`** actual (`ewguidb_set_preferred_origin`, exigida además por `test_source_invariants.sh:51`).
  3. **Test de regresión (`test_ingest_db.c`):**
     - Verificar que cuando `:162` tiene `ML = 4.4` y `:163:8:I` pasa a tener `ML = 4.8` (y `:163` o `:163:8` es preferida), `preferred_magnitude_id` apunta a la magnitud de `163` (o a `Mww` si se inserta una `Mww` en el origen confirmado y luego llega otro `Confirm` o ARC vivo).
     - Verificar que tras `hypodb_load_from_db` en un `HypodbState` nuevo con `Mwp` ya guardada en BD, alimentar un nuevo `ML` **no** degrada `preferred_magnitude_id` de `Mwp` a `ML`.

---

### H7 [ALTO] — Colisión de PK en `pick` y `station_magnitude` deja eventos huérfanos con `preferred_origin_id = NULL`

- **Archivos afectados:**
  - `ew_gui_tools/hypodb/hypodb_ingest.c:415-438, 721-750`
  - `ew_gui_tools/common/src/ewgui_db.c:413-481`

- **Causa raíz:**
  1. `hypodb_pick_id` construye `<origin_id>/pick/<STA>.<FASE>` (sin canal ni location). Si un ARC incluye dos fases de la misma estación y tipo en sensores/componentes distintos (p. ej. `C1.GO01..HHZ P` y `C1.GO01..HNZ P`, o `HHE S` y `HHN S`), `write_origin` genera dos entradas en `rows[]` con idéntico `pick_id`.
  2. `ewguidb_replace_picks` ejecuta `INSERT INTO pick ...` sin `ON CONFLICT`: PostgreSQL aborta la transacción con `duplicate key value violates unique constraint "pick_pkey"`, hace `ROLLBACK` de **todas** las picadas y devuelve `-1`.
  3. Como `write_origin` ya había ejecutado `ewguidb_upsert_event` y `ewguidb_upsert_origin` fuera de esa transacción, devuelve `-1` antes de llamar a `update_preferred`: el `event` queda creado en PostgreSQL con **`preferred_origin_id = NULL`** y 0 picadas.
  4. Exactamente el mismo problema ocurre en `hypodb_write_station_magnitudes` + `ewguidb_replace_station_magnitudes` si un `TYPE_MAGNITUDE` repite un canal `NSLCO`.

- **Síntoma:**
  - Un solo canal doble en una estación del ARC deja al evento **completamente invisible** en los visores de mapa y en la búsqueda hipocentral (ambos hacen `INNER JOIN origin o ON o.origin_id = e.preferred_origin_id`), sin ninguna línea de error en el log.

- **Cómo se repara:**
  1. En `write_origin` (`hypodb_ingest.c:725-745`), deduplicar `rows[0..nrows-1]` por `pick_id` antes de enviar a la BD: si ya existe una fila con el mismo `pick_id`, conservar la que sea `"manual"` (sobre `"automatic"`), o a igualdad de estado la de mayor `weight`:
     ```c
     int dup_idx = -1;
     for (int j = 0; j < nrows; j++) {
         if (strcmp(rows[j].pick_id, pid) == 0) {
             dup_idx = j;
             break;
         }
     }
     if (dup_idx >= 0) {
         int cur_man = strcmp(rows[dup_idx].pick_status, "manual") == 0;
         if ((is_man && !cur_man) || (is_man == cur_man && pk->weight > rows[dup_idx].weight))
             /* sobrescribir rows[dup_idx] */;
         continue;
     }
     ```
  2. De igual forma, en `hypodb_write_station_magnitudes` (`:415-434`), deduplicar `rows[0..n-1]` por `station_magnitude_id` (quedándose con la última entrada del mensaje) y **propagar el código de retorno** de `ewguidb_replace_station_magnitudes`.
  3. Como defensa adicional en `ewgui_db.c`, añadir `ON CONFLICT (pick_id) DO UPDATE SET ...` en `ewguidb_replace_picks` y `ON CONFLICT (station_magnitude_id) DO UPDATE SET ...` en `ewguidb_replace_station_magnitudes`.

---

### H8 [ALTO] — Degradación de `pick_status = "manual"` tras reinicio y lectura sin cota de `len` / sensible a floats en `hypodb_feed_pick`

- **Archivos afectados:**
  - `ew_gui_tools/hypodb/hypodb_ingest.c:742-744, 959-1004, 1057-1082`

- **Causa raíz:**
  1. `write_origin` etiqueta `pick_status = "manual"` únicamente si `(sta, phase, t_pick)` está en el buffer circular `st->mpick[]`. Al reiniciar `hypodb_ingest`, `hypodb_load_from_db` recorre todas las picadas de los eventos recientes (`ewguidb_query_picks`), pero **no inserta en `st->mpick[]` las filas que ya tenían `pick_status == "manual"` en PostgreSQL**.
  2. En `hypodb_feed_pick(HypodbState *st, const char *msg, size_t len)` (`:971-978`):
     - `sscanf(msg, ...)` ignora `len` (si un llamante de `libhypodb.a` pasa un buffer no terminado en NUL, lee fuera de límites).
     - El segundo `sscanf` usa `%*d %*d %*d` para saltar `amp1..amp3`: si un picker escribe amplitudes con decimales (`123.4`) o menos de 3 amplitudes, `sscanf` aborta antes de leer los tokens 11 (`ptok`) y 12 (`otok = M`), descartando la picada manual.

- **Síntoma:**
  - Si `hypodb_ingest` se reinicia y después llega una nueva iteración de un refinador o un `Confirm` sobre un evento con picadas manuales previas, todas esas picadas pierden su estado `"manual"` y pasan a `"automatic"` en la BD.
  - Picadas manuales con amplitudes decimales en `PICK_RING` nunca se reconocen como manuales.

- **Cómo se repara:**
  1. Extraer un helper `record_manual_pick(HypodbState *st, const char *sta, char phase, double t)` (con deduplicación si ya existe `(sta, phase)` dentro de `pick_match_tol_sec`, actualizando `t` para no gastar slots de `HYPODB_MAX_MANUAL_PICKS` en reentregas).
  2. En `hypodb_load_from_db` (`hypodb_ingest.c:1072-1077`), dentro del bucle de `pks[k]`, si `strcmp(pks[k].pick_status, "manual") == 0`, llamar a `record_manual_pick(st, sta, tmp[nt].phase, t)`.
  3. Reescribir `hypodb_feed_pick` copiando `len` acotado a un buffer local terminado en NUL (`char line[512]`) y tokenizando por espacios (`strtok_r` o punteros) en vez de doble `sscanf` con `%*d`:
     - Token 4 (0-based): `SCNL` (`STA.CHAN.NET.LOC`)
     - Token 6: `tstr` (`YYYYMMDDHHMMSS.sss`)
     - Token 10 (11.º): fase (`P`/`S`)
     - Token 11 (12.º): origen (`M`/`A`), independientemente de si los tokens 7..9 (`amp1..amp3`) son enteros o flotantes.

---

### H9 [MEDIO] — Agotamiento permanente de `HypodbPendingMag` (`pmag[256]`) y fallos SQL mudos

- **Archivos afectados:**
  - `ew_gui_tools/hypodb/hypodb_ingest.c:436-438, 469-472, 763-808, 848-856, 904-910`

- **Causa raíz:**
  1. `store_pending_mag` (`:777-808`) solo busca un slot con `pm->used == 0`:
     - Si llega una actualización de magnitud para el mismo `(qid, mod, type)` mientras espera su ARC, ocupa otro slot nuevo en vez de reemplazar el existente.
     - Si un ARC fue descartado (corrupto o de un `qid` que nunca produjo origen válido), su `HypodbPendingMag` jamás se libera. Tras acumular 256 entradas huérfanas a lo largo de días de operación, **todos los slots quedan llenos para siempre** y `store_pending_mag` descarta silenciosamente cualquier magnitud que llegue antes que su ARC.
  2. `hypodb_feed_arc`, `hypodb_feed_confirmed`, `flush_pending_mags` y `hypodb_write_station_magnitudes` no emiten `logit("e", ...)` cuando fallan las escrituras a PostgreSQL.

- **Síntoma:**
  - En operación continua de varios días, las magnitudes tempranas (que llegan al anillo milisegundos antes que su ARC) dejan de asociarse y desaparecen sin rastro en los logs.
  - Fallos de escritura de eventos, orígenes o picadas en PostgreSQL ocurren en silencio total.

- **Cómo se repara:**
  1. Añadir `uint64_t seq;` (contador monotónico `st->pmag_seq++`) en `HypodbPendingMag`. En `store_pending_mag`:
     - Primero buscar si ya existe un slot `pm->used && pm->qid == qid && pm->mod == mod && strcmp(pm->type, type) == 0`; si existe, reemplazarlo (`free(pm->msg)` y actualizar campos).
     - Si no existe, buscar un slot libre (`!pm->used`).
     - Si los 256 están ocupados, **reciclar el slot con menor `pm->seq`** (liberando su `pm->msg`), igual que ya hacen `st->groups` y `st->mpick`.
  2. Añadir `logit("e", "hypodb_ingest: ...: %s\n", ewguidb_last_error(st->db))` ante error (`!= 0`) de:
     - `write_origin` y `update_preferred` en `hypodb_feed_arc` y `hypodb_feed_confirmed`,
     - `apply_magnitude` dentro de `flush_pending_mags`,
     - `ewguidb_replace_station_magnitudes` dentro de `hypodb_write_station_magnitudes`.

---

### H10 [MEDIO] — Lectura fuera de la Línea 1 del ARC (`arc_vmodel` / `csnhypodbp_parse_solution`) y penalización de `RMS == 0.00` como `9999.0`

- **Archivos afectados:**
  - `ew_gui_tools/hypodb/hypodb_ingest.c:572-573, 636-649, 712-714, 1051-1052`
  - `ew_gui_tools/csnhypodbp/csnhypodbp_group.c:137-169`

- **Causa raíz:**
  1. En `arc_vmodel` (`hypodb_ingest.c:642`) y `csnhypodbp_parse_solution` (`csnhypodbp_group.c:153, 163, 167`), los offsets de la Línea 1 (`EWGUI_ARC_QVER_OFF = 178`, `EWGUI_ARC_MANUAL_OFF = 174`, `EWGUI_ARC_VMODEL_OFF = 182`, `EWGUI_ARC_BMTYPI_OFF = 122`) se validan contra `len` (**longitud total del mensaje ARC**, que incluye la Línea 2 `$1` y todas las fases) en lugar de la longitud de la **Línea 1** hasta el primer `'\n'`. Si un ARC trae una Línea 1 estándar de HYPOINVERSE sin extender a 197 columnas (p. ej. 164 o 179 bytes + `'\n'`), esos accesos leen bytes de la **Línea 2**. Además `arc_vmodel` no recorta espacios iniciales ni `'\r'`/`'\n'`, y su comentario dice `offsets 123..135` (obsoleto; son `182..194`).
  2. En `write_origin` (`hypodb_ingest.c:714`), `o.standard_error = (sol->rms > 0.0) ? sol->rms : NAN;` trata `RMS == 0.00 s` como ausente (`NULL` en PostgreSQL). Acto seguido, `update_preferred` (`:572`) lee `standard_error IS NULL` (`NAN`) y lo convierte en **`9999.0 s`**, penalizando un ajuste exacto de residuo cero como la peor solución posible.

- **Síntoma:**
  - ARCs con Línea 1 `< 195` bytes contaminan `origin.velocity_model`, `version` o `manual` con caracteres de la Línea 2 (`"$1"` o tiempos de picada).
  - Soluciones con `RMS = 0.00 s` muestran RMS vacío en la BD y pierden la preferencia frente a soluciones con `RMS` alto e igual número de fases.

- **Cómo se repara:**
  1. Calcular la longitud real de la primera línea `l1`:
     ```c
     const char *nl1 = memchr(msg, '\n', len);
     size_t l1 = nl1 ? (size_t)(nl1 - msg) : len;
     if (l1 > 0 && msg[l1 - 1] == '\r')
         l1--;
     ```
     Usar `l1` (no `len`) tanto en `arc_vmodel` (recortando espacios al inicio y al final, y rechazando caracteres de control) como en `csnhypodbp_parse_solution` para `QVER`, `QID_LEGACY`, `MANUAL` y `BMTYPI`. Actualizar el comentario de `arc_vmodel` a `offsets 182..194`.
  2. En `csnhypodbp_parse_solution` (`csnhypodbp_group.c:139-142`), distinguir campo en blanco vs `'0'` igual que ya hace `arc_field4`:
     - Si cols `48..51` contienen algún dígito → `out->rms = atof(b) / 100.0` (`>= 0.0`, incluyendo `0.0`); si están en blanco → `out->rms = NAN` (o `-1.0`).
     - Si cols `42..44` (`gap`) están en blanco → `out->gap = -1`; si tienen dígitos → `atoi(b)`.
     - En `write_origin` (`:712-714`):
       ```c
       o.azimuthal_gap = (sol->gap >= 0) ? (double)sol->gap : NAN;
       o.standard_error = (!isnan(sol->rms) && sol->rms >= 0.0) ? sol->rms : NAN;
       ```
       *(En `csnhypodbp_arc_build:563-564`, si `isnan(sol->rms)` escribir `0` o espacios, manteniendo compatibilidad total con los tests actuales).*

---

### H11 [MEDIO] — Explosión de round-trips SQL en `apply_magnitude` / `ewguidb_replace_*` y dependencia de `LC_NUMERIC` en `ewgui_db.c`

- **Archivos afectados:**
  - `ew_gui_tools/common/src/ewgui_db.c:212-247, 413-481`
  - `ew_gui_tools/hypodb/hypodb_ingest.c:390-530, 922`

- **Causa raíz:**
  1. `ewguidb_replace_picks` y `ewguidb_replace_station_magnitudes` ejecutan una sentencia `INSERT` individual por cada fila (`N` round-trips TCP a PostgreSQL). En `apply_magnitude` (`hypodb_ingest.c:493-510`), cada `TYPE_MAGNITUDE` se proyecta a las `K` iteraciones `:I` del refinador llamando en cada una a `csnhypodbp_magchan_parse` y a `ewguidb_replace_station_magnitudes`: con 15 iteraciones y 80 estaciones en las 4 magnitudes, un solo evento dispara **~5.040 round-trips SQL síncronos** y 60 parseos `rd_chan_mag`.
  2. `ewgui_db.c` convierte `double` ↔ texto SQL usando `snprintf("%.6f")` y `atof()`, ambos dependientes del `LC_NUMERIC` del proceso. Aunque `hypodb_ingest` arranca en locale `"C"`, `ewgui_db.c` también la usan las GUIs (Qt6/GTK4) donde el toolkit activa el locale del usuario (`es_CL.UTF-8`, separador decimal `','`), y dentro de `hypodb_ingest.c` `setlocale(LC_NUMERIC, "C")` solo se llama en `hypodb_feed_mag:922` (después de haber llamado a `pick_time_to_epoch` o `iso_to_epoch`).

- **Síntoma:**
  - Pausas de varios segundos al ingerir magnitudes de eventos con muchas estaciones/iteraciones (arriesgando `GET_MISS` en `PICK_RING` y acercándose al timeout de 5 s de `startstop` al detener el módulo).
  - En procesos con `LC_NUMERIC=es_CL.UTF-8`, PostgreSQL rechaza `"invalid input syntax for type double precision: '-33,450000'"` al escribir y `atof("-33.45")` trunca los decimales a `-33.0` al leer.

- **Cómo se repara:**
  1. **Batching multi-fila en `ewguidb_replace_picks` y `ewguidb_replace_station_magnitudes` (`ewgui_db.c`):**
     Dentro de `BEGIN ... COMMIT`, insertar en bloques de hasta **32 filas por `PQexecParams`** construyendo dinámicamente `VALUES ($1,...,$8),($9,...,$16),...` (`32 × 8 = 256` parámetros, muy por debajo del límite de 65.535 de PostgreSQL). Esto reduce 100 `INSERT` a **4 round-trips** manteniendo consultas 100 % parametrizadas.
  2. **Parsear canales una sola vez en `apply_magnitude` (`hypodb_ingest.c`):**
     - Mantener `nchan = csnhypodbp_magchan_parse(msg, len, &ch);` dentro de `hypodb_write_station_magnitudes` (obligatorio para `test_mag_lines.c` y `test_source_invariants.sh:20`), delegando la construcción+escritura de `EwGuiStaMagRow[]` a un helper interno `write_station_magnitudes_ch(st, magnitude_id, type, ch, nchan)`.
     - En `apply_magnitude`, parsear `csnhypodbp_magchan_parse(msg, len, &ch)` **una sola vez** fuera del bucle `for (int i = 0; i < nor; i++)` y reutilizar `ch`/`nchan` para todas las iteraciones del `mod`.
  3. **Independencia de `LC_NUMERIC`:**
     - Llamar `setlocale(LC_NUMERIC, "C");` una vez en `hypodb_state_new` (además de mantenerlo en `hypodb_feed_mag`).
     - En `ewgui_db.c` (`_GNU_SOURCE` / POSIX.1-2008 en Linux), usar `locale_t c_loc` inicializado con `newlocale(LC_NUMERIC_MASK, "C", (locale_t)0)` (o normalizar `','` → `'.'` en `dbl_fmt` y parsear con helper `strtod_l(..., c_loc)`) en `dbl_fmt`, `dbl_or_null` y `get_dbl`, garantizando punto decimal `'.'` incluso dentro de procesos Qt/GTK con locale en español.

---

### H12 [BAJO] — Limpieza de `st->locators` muerto, tamaño de `db_env_file`, validación de `HypodbConfig`, aviso de truncamiento de IDs y limpieza de `tport_attach`

- **Archivos afectados:**
  - `ew_gui_tools/hypodb/hypodb_ingest.c:39, 96-97, 196-225, 421-424, 729-731`
  - `ew_gui_tools/hypodb/hypodb_config.h:16`
  - `ew_gui_tools/hypodb/hypodb_config.c:14-41`
  - `ew_gui_tools/hypodb/hypodb_ingest_main.c:100-160`

- **Causa raíz y síntomas:**
  1. **Código muerto `st->locators` (`hypodb_ingest.c:96-97, 196-223`):** `hypodb_state_new` abre `$EW_PARAMS/csnhypodbpqt.d` y los `.d` de cada localizador para poblar `st->locators`, pero ningún código de `hypodb_ingest.c` lee `st->locators` ni `st->nlocators` (`location_algorithm` usa `csnhypodbp_mod_label` vía `GetModIdName`, y `history` sale del anillo `i == 1`). Si un entorno o test tiene un locator sin `MyModuleId`, imprime a `stderr` y escribe en `logit` un error falso afirmando que `location_algorithm` quedará vacío.
  2. **Ruta corta y falta de validación en `HypodbConfig` (`hypodb_config.h:16`):** `char db_env_file[128]` puede truncar rutas absolutas en worktrees profundos; `hypodb_config_load` no rechaza `group_min_match_picks < 1`, `group_pick_tol_sec < 0`, `pick_match_tol_sec < 0` ni `event_load_hours < 0`.
  3. **Descarte silencioso al rozar `VARCHAR(64)` en `station_magnitude_id` (`hypodb_ingest.c:421-424`):** Con `qid` de 10 dígitos y versión de 4 dígitos en iteraciones `:I` (`E8210600000-20261010120000:163:1234:I/mag/Mwp/C1.ESTAC1.00.HHZ` = 62–64 B), si supera 63 caracteres `hypodb_station_magnitude_id` devuelve `-1` y el `continue` descarta la estación sin dejar aviso en el log.
  4. **Fuga de slot en `SHM_FLAG` al fallar el arranque (`hypodb_ingest_main.c:102-160`):** Si `tport_attach(&r[0], ...)` se ejecuta y luego falla `GetKey(cfg.in_pick_ring)` o `malloc(buf)`, el proceso sale con `return 1` sin `tport_detach(&r[0])`, dejando su PID registrado en el array limitado `SHM_FLAG.pid[255]` de la memoria compartida.

- **Cómo se repara:**
  1. Eliminar `locators[]`, `nlocators` y `hypodb_getmodid_cb` de `hypodb_ingest.c` *(manteniendo `#include "csnhypodbp_locator.h"` y `csnhypodbp_locator.o` en `Makefile`, porque `write_origin:703` sigue usando `csnhypodbp_mod_label`)*.
  2. Ampliar `char db_env_file[512];` en `hypodb_config.h` y validar en `hypodb_config_load` que `group_min_match_picks >= 1`, `group_pick_tol_sec >= 0.0`, `pick_match_tol_sec >= 0.0` y `event_load_hours >= 0` (devolviendo `-1` si son inválidos).
  3. Loguear con `logit("e", ...)` si `hypodb_station_magnitude_id` o `hypodb_pick_id` devuelven `-1` por exceder 63 bytes.
  4. En `hypodb_ingest_main.c`, resolver y validar **todas** las claves `GetKey(...)`, reservar `buf` y crear `st` **antes** de ejecutar el primer `tport_attach(...)`.

---

## 4. Plan de Implementación Paso a Paso (Fases Atómicas)

Para que cualquier agente (incluido un modelo ligero) pueda implementar las mejoras sin romper compilación ni invariantes, ejecutar los cambios exactamente en estas **4 fases secuenciales**, corriendo `make -C ew_gui_tools/hypodb check` al terminar cada fase:

### Fase 1: Capa PostgreSQL `ewgui_db.c` — UTC, reconexión, `LC_NUMERIC`, deduplicación y batching (**H2 parcial, H4 parcial, H7 parcial, H11 parcial**)
1. En `ew_gui_tools/common/include/ewgui/db.h`:
   - Declarar `int ewguidb_is_ok(const EwGuiDb *db);` y `int ewguidb_ping_or_reset(EwGuiDb *db);`.
2. En `ew_gui_tools/common/src/ewgui_db.c`:
   - En `ewguidb_open`: ejecutar `SET TIME ZONE 'UTC'` tras conectar (**H4**).
   - Implementar `ewguidb_is_ok` y `ewguidb_ping_or_reset`, y añadir reconexión transparente de 1 intento en `run_params` cuando `PQstatus(db->conn) != CONNECTION_OK` y no haya transacción abierta (**H2**).
   - Blindar `dbl_fmt`, `dbl_or_null` y `get_dbl` con `locale_t` `"C"` (`newlocale` / `strtod_l`) para independencia total de `LC_NUMERIC` (**H11**).
   - En `ewguidb_replace_picks` y `ewguidb_replace_station_magnitudes`: agrupar `INSERT` multi-fila en lotes de hasta 32 filas con `ON CONFLICT (...) DO UPDATE` (**H7, H11**).
3. Verificar con `make -C ew_gui_tools/common check` (si aplica) y `make -C ew_gui_tools/hypodb check`.

### Fase 2: Núcleo de agrupación, parseo ARC/picks, magnitudes y preferidas en `hypodb_ingest.c` (**H3, H4 resto, H6, H7 resto, H8, H9, H10, H11 resto, H12 parcial**)
1. En `ew_gui_tools/csnhypodbp/csnhypodbp_group.c`:
   - En `csnhypodbp_parse_solution`: acotar offsets de cabecera a `l1` (longitud de la Línea 1 hasta `'\n'`) y distinguir `RMS` / `gap` en blanco (`NAN` / `-1`) frente a `0` explícito (**H10**).
2. En `ew_gui_tools/hypodb/hypodb_config.{h,c}`:
   - Subir `db_env_file` a `512` bytes y validar cotas numéricas en `hypodb_config_load` (**H12**).
3. En `ew_gui_tools/hypodb/hypodb_ingest.c`:
   - Eliminar `st->locators`/`st->nlocators` muertos y fijar `setlocale(LC_NUMERIC, "C")` en `hypodb_state_new` (**H11, H12**).
   - Soportar sufijos de huso horario `±HH[:MM]` en `iso_to_epoch` (**H4**).
   - Acotar `arc_vmodel` a `l1` recortando espacios iniciales/finales y aceptar `sol->rms >= 0.0` / `sol->gap >= 0` en `write_origin` (**H10**).
   - Añadir `qids[HYPODB_MAX_GROUP_QIDS]` a `HypodbGroup`, evaluar `same_event_in_time` sobre todos los `idx[nm-1 .. 0]` en `hypodb_assign_event`, buscar de más reciente a más antiguo en `find_group_by_qid`, e invertir el bucle de `hypodb_load_from_db` (`take - 1` a `0`) evitando además duplicar grupos ya presentes en `st->groups` (**H2, H3**).
   - Restaurar picadas `"manual"` en `st->mpick[]` durante `hypodb_load_from_db` y reescribir `hypodb_feed_pick` acotado a `len` y tolerante a amplitudes flotantes (**H8**).
   - Deduplicar `pick_id` en `write_origin` y `station_magnitude_id` en `hypodb_write_station_magnitudes`, y parsear `csnhypodbp_magchan_parse` una sola vez en `apply_magnitude` conservando `nchan = csnhypodbp_magchan_parse` en `hypodb_write_station_magnitudes` (**H7, H11**).
   - Deduplicar y reciclar por FIFO (`seq`) en `store_pending_mag`, y añadir logs `logit("e", ...)` con `ewguidb_last_error(st->db)` en todas las rutas de escritura SQL fallidas y truncamientos de ID (**H9, H12**).
   - Copiar `if (sol.pref_mag) g->pref_mag = sol.pref_mag;` en `hypodb_feed_confirmed` y recalcular `pref_mag` en `update_preferred` consultando las magnitudes de PostgreSQL con jerarquía `BMTYPI` > `Mww > Mwp > Ms > Mb > ML` y desempate por `pref_origin` > `CSNMan` > `pref_mod` (**H6**).

### Fase 3: Proceso EarthWorm `hypodb_ingest_main.c` — `GET_MISS`, `TYPE_HEARTBEAT`, reconexión activa y orden de `tport_attach` (**H1, H2 resto, H5, H12 resto**)
1. En `ew_gui_tools/hypodb/hypodb_ingest_main.c`:
   - Resolver `GetModId(cfg.my_module_id, &my_mod_id)`, `GetLocalInst`, `GetType("TYPE_HEARTBEAT", &t_hb)` y todas las `GetKey` + `malloc(buf)` + `hypodb_state_new` **antes** del primer `tport_attach` (**H5, H12**).
   - Pasar `(short)my_mod_id` a `logit_init(argv[1], (short)my_mod_id, 1024, cfg.log_file)` y emitir `TYPE_HEARTBEAT` cada `cfg.heartbeat_int` s (**H5**).
   - Purgar anillos con `!= GET_NONE` y drenar `PICK_RING` e `InRing*` procesando `GET_OK`, `GET_MISS` y `GET_NOTRACK`, y saltando/logueando `GET_TOOBIG`, preservando los patrones de `test_source_invariants.sh` (**H1**).
   - Detectar `db && !ewguidb_is_ok(db)` en el bucle principal para cerrar, poner `db = NULL` y reconectar automáticamente (**H2**).

### Fase 4: Ampliación de Tests y Verificación Integral
1. **`test_group_events.c`:**
   - Añadir caso de 2.ª iteración de un evento con `qid` reutilizado (`|Δotime| > EventMaxDtSec` respecto al evento viejo, `|Δotime| = 2 s` respecto a la 1.ª iteración del nuevo) verificando que mantiene el mismo `event_id` (**H3**).
   - Añadir caso de `hypodb_feed_mag` tras cambio de `qid` (`111` → `222`) en el mismo grupo (**H3**).
   - Añadir caso de `hypodb_feed_pick` con amplitudes decimales (`123.45`) y buffer sin NUL más allá de `len` (**H8**).
   - Añadir caso de llenado de `> 256` magnitudes pendientes (`HYPODB_MAX_PENDING_MAGS`) verificando desalojo FIFO sin fugas bajo Valgrind (**H9**).
2. **`test_ingest_db.c`:**
   - Añadir caso con dos picadas `GO01` misma fase en `HHZ` y `HNZ` verificando que el origen y `preferred_origin_id` se guardan sin error de `pick_pkey` (**H7**).
   - Añadir caso de `RMS = 0.00` verificando que `standard_error == 0.0` (no `NULL`/`9999.0`) (**H10**).
   - Añadir caso de reinicio (`hypodb_load_from_db`) verificando orden FIFO de `st->groups`, preservación de `pick_status == "manual"` y no degradación de `Mwp` al recibir `ML`, además de preferencia por el `mod` del origen preferido y respeto a `Mww` (**H3, H6, H8**).
3. **Ejecución de la suite completa:**
   ```bash
   source ./ew8_unix.sh
   make -C ew_gui_tools/hypodb clean
   make -C ew_gui_tools/hypodb check
   make -C ew_gui_tools/hypodb check-valgrind
   EWGUI_DB_TEST_ENV=run_working_v8/params/db.env ./ew_gui_tools/hypodb/test_ingest_db
   ```
   **Criterios de aceptación:**
   - `0` warnings con `-Wall -Wextra`.
   - `test_ids`, `test_group_events`, `test_mag_lines`, `test_source_invariants.sh`, `check-valgrind` y `test_ingest_db` en `OK`.
