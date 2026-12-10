# Auditoría Técnica y Plan de Reparación — `ew_gui_tools/wavestore`

**Módulo auditado:** `ew_gui_tools/wavestore`  
**Alcance:** Librería core (`wstore*.c`, `wavesource.c`), escritor (`wstore_writer.c`), ingester en vivo (`wstore_ingest*.c`, `wstore_config.c`, `wstore_filter.c`), herramientas CLI (`wstore_import`, `wstore_export`, `wstore_query`, `wstore_prune`) y suite de tests (`test_*`).

---

## 1. Resumen Ejecutivo

La arquitectura general de `wavestore` (segmentos diarios `.ws` compatibles con flujos `TRACE2_HEADER + int32`, índice lateral `.idx` con publicación diferida de `count`, y sharding por canal sin locks cruzados de escritura) es sólida y limpia. Sin embargo, la auditoría línea por línea detectó **10 hallazgos técnicos** (4 **Críticos**, 3 **Altos**, 2 **Medios** y 1 **Bajo**) que afectan integridad de datos, estabilidad frente a paquetes malformados/big-endian, concurrencia entre shards, escalabilidad de descriptores/syscalls y observabilidad en EarthWorm.

| ID | Severidad | Archivos principales | Resumen del hallazgo |
|---|---|---|---|
| **H1** | **CRÍTICO** | `wstore_io.c:96-114`, `wstore.c:102`, `wstore_export.c:55`, `wstore_query.c:41` | `sscanf(name, "%4d%2d%2d.ws", ...)` devuelve `3` para archivos `.idx` (y `.bak`), haciendo que `wstore_get` y `wstore_export` abran cada `.idx` como si fuera un `.ws` de muestras, duplicando búsquedas e inyectando registros binarios corruptos cuando coinciden offsets. |
| **H2** | **CRÍTICO** | `wstore_ingest.c:324, 343-356` | `heap-buffer-overflow` (`SIGSEGV` o lectura de basura del heap) porque no se valida `size` del mensaje del anillo contra `nsamp * elem_size`, y pérdida silenciosa de paquetes válidos cuando `tport_getmsg` devuelve `GET_MISS` o `GET_NOTRACK`. |
| **H3** | **CRÍTICO** | `wstore_io.c:39-59`, `wstore_import.c:44-56`, `wstore_writer.c:129` | Tipos Big-Endian `"s4"` y `"s2"` no hacen byte-swap (ni de cabecera `TRACE2_HEADER` ni de muestras) en hosts x86_64 little-endian y se reetiquetan como `"i4"`, descartando el 100 % o corrompiendo amplitudes irreversiblemente. Además `wstore_import` desalinea `FILE*` ante `"f8"`/`"t8"`. |
| **H4** | **CRÍTICO** | `wstore_ingest.c:58-99, 198`, `wstore_io.c:75-84`, `wstore_import.c:58-76` | `wstore_scnl_dir` normaliza `loc == ""` a `"--"`, pero `scnl_hash` y `shard_writer` no: un canal que alterne `""` y `"--"` cae en **dos hilos shard distintos** escribiendo a la vez el mismo `.ws`/`.idx` y corrompiéndolo. Falta además acotar `'\0'` y sanitizar espacios/`'/'` en SCNL. |
| **H5** | **ALTO** | `wstore_writer.c:55-79, 135-162`, `wstore_index.c:89-144` | Tras un crash o `ENOSPC` con `h.count > 0`, `open_segment` no detecta bytes huérfanos/truncados al final del `.ws` (rompiendo la lectura secuencial de `pick_FP`/`csnmags`); `wstore_writer_append` muta `seg_size`/`count` antes de confirmar escrituras; y `wstore_index_rebuild` usa `O_TRUNC` en vivo en lugar de `rename` atómico. |
| **H6** | **ALTO** | `wstore_writer.c:119-134`, `wstore_io.c:86-94`, `wstore_index.c:119-130` | Falta validar `isfinite(starttime)`, `samprate > 0` y recalcular `endtime` cuando `nsamp == 1`. Un solo `NaN` en `.idx` rompe la búsqueda binaria (`wstore_index_lookup`) de todo el día y `(time_t)floor(NaN)` es UB. |
| **H7** | **ALTO** | `wstore_ingest.c:44, 74-99, 129, 192-227, 254-262, 358-365` | Agotamiento de descriptores (`EMFILE` a ~508 canales con `ulimit -n = 1024`), cola por shard sin cota de RAM (riesgo OOM), `TYPE_HEARTBEAT` nunca enviado al anillo, contador `dropped` jamás logueado en vivo y con *data race* entre hilos. |
| **H8** | **MEDIO** | `wstore.c:66-183` | `wstore_get` abre/cierra el mismo `.ws` y hace `malloc`/`free` **una vez por paquete** (miles de syscalls por traza), copia `char path[1300]` en cada `WMatch`, puede causar OOM/UB ante saltos de reloj GPS, no desempata `qsort` en solapes y pierde precisión IEEE-754 muestra a muestra. |
| **H9** | **MEDIO** | `wstore_export.c:49-87` | `wstore_export` escribe segmentos en el orden arbitrario de `readdir()` (desorden temporal al cruzar medianoche UTC) y no comprueba errores de `fwrite`/`fclose`. |
| **H10** | **BAJO** | `wavesource.c`, `wstore_io.c`, `wstore_index.c`, `wstore_config.h` | `wave_open` ignora fallos de `wstore_open`/`store_root` vacío; `trace_get` fuga `out->x` en error parcial y no es thread-safe (`fseek`/`fread` en vez de `pread`); `wstore_mkdir_p` trunca rutas largas; faltan wrappers `EINTR` para `pread`/`pwrite`, `_Static_assert` de ABI y nota sobre `ReorderMs`. |

---

## 2. Invariantes del Módulo (Reglas Obligatorias para el Agente Implementador)

Antes de tocar cualquier archivo, el agente que implemente este plan **debe respetar estrictamente** estas invariantes verificadas por `Makefile` y `test_source_invariants.sh`:

1. **Separación EarthWorm vs. Core Headless (`Makefile` líneas 3-5 y `test_source_invariants.sh` líneas 31-41):**
   - `wstore.c`, `wstore_io.c`, `wstore_index.c`, `wstore_writer.c`, `wstore_filter.c` y `wavesource.c` **NO** pueden llamar a `logit()` ni a funciones de `libew_mt.a` (como `WaveMsg2MakeLocal`), porque `test_wstore`, `test_wstore_concurrent`, `test_filter`, `test_prune` y los binarios `wstore_import`, `wstore_export`, `wstore_query`, `wstore_prune` **se enlazan sin `$(EWLIB)`**.
   - `wstore_config.c` usa `kom.h` (`k_*`), pero **tampoco** puede llamar a `logit()`.
2. **`logit()` exclusivo del hilo principal del anillo (`test_source_invariants.sh` líneas 31-41):**
   - Ni `shard_fn`, ni `shard_writer`, ni `wstore_writer.c` pueden contener llamadas a `logit(`. Todo log operativo (incluyendo `dropped`, `GET_MISS`, `GET_TOOBIG`, purgas y heartbeats) debe emitirse **únicamente** desde el hilo principal en `wstore_ingest_run_ring` o `wstore_ingest_main.c`.
3. **Compatibilidad binaria en disco:**
   - El `.ws` debe seguir siendo una secuencia estricta y contigua de registros `TRACE2_HEADER` (64 bytes, `datatype = "i4"`, little-endian nativo) seguidos de `nsamp * int32_t`, sin cabeceras extra ni basura intermedia.
   - El `.idx` mantiene el layout exacto `WSTIDX1` (`WStoreIdxHdr` = 56 bytes, `WStoreIdxEnt` = 40 bytes).
4. **Semántica de ventana de `wstore_get` y `WaveSource` (`test_wstore.c`, `test_wavesource.c`):**
   - `wstore_get` devuelve `0` con datos, `1` sin datos, `<0` en error.
   - Los registros que solapan `[t0, t1]` se ensamblan completos sobre la grilla `[m[0].start .. max(end)]` (contrato validado por `AC8: store == traces` en `test_wavesource.c` y `test_wstore.c:145-148`); **no** recortar muestras individuales de los extremos salvo que cambie explícitamente ese contrato.

---

## 3. Detalle de Hallazgos, Síntomas y Reparación

---

### H1 [CRÍTICO] — `wstore_seg_overlaps` acepta archivos `.idx` como segmentos `.ws`

- **Archivos afectados:**
  - `wstore_io.c:96-114` (`wstore_seg_overlaps`)
  - `wstore.c:102-170` (`wstore_get`)
  - `wstore_export.c:55-82` (`main`)
  - `wstore_query.c:41` (`main`)
  - `wstore.c:251-268` (`wstore_prune_ex`, donde ya existe la validación correcta duplicada)

- **Causa raíz:**
  En `wstore_io.c:104`:
  ```c
  if (sscanf(name, "%4d%2d%2d.ws", &y, &m, &d) != 3) return 0;
  ```
  En C estándar, `sscanf` evalúa de izquierda a derecha: convierte `%4d`, `%2d` y `%2d` (3 elementos asignados) **antes** de comparar el literal `.ws`. Cuando `readdir()` entrega `"20261210.idx"`, `sscanf` falla al comparar `'i'` con `'w'`, pero como ya completó las 3 conversiones numéricas **devuelve `3`**. Además, tampoco verifica fechas inválidas normalizadas por `timegm` (como `20260231.ws`).

- **Síntoma:**
  En **toda** llamada a `wstore_get()` y `wstore_export()`:
  1. `readdir()` entrega `YYYYMMDD.ws` y `YYYYMMDD.idx`. Ambos pasan `wstore_seg_overlaps()`.
  2. Cuando entra `YYYYMMDD.idx`, el código construye `segpath = ".../YYYYMMDD.idx"` e `idxp = ".../YYYYMMDD.idx"`, abre el `.idx` dos veces, ejecuta la búsqueda binaria por segunda vez y **duplica todas las entradas en `m[]`** apuntando al archivo `.idx` como si fuera un `.ws`.
  3. Al leer las muestras, `wstore_read_record(fd_del_idx, e.offset, &hh, &sm)` lee 64 bytes crudos desde mitad del archivo `.idx` interpretándolos como `TRACE2_HEADER`. En cuanto el `.idx` crece lo suficiente y `e.offset` cae en una posición donde los bytes `+4..+7` (`hh.nsamp`) valen entre `1` y `200000` (por ejemplo, con paquetes de `nsamp = 51` (`recsz = 268`), en el paquete `k = 3` (`offset = 804 = 56 + 18*40 + 28`), el campo `WStoreIdxEnt[18].nsamp == 51` aterriza **exactamente** sobre `TRACE2_HEADER.nsamp`!), `wstore_read_record` devuelve `0` (éxito):
     - `wstore_export` **escribe cabeceras falsas y bytes del `.idx` como formas de onda en `out.traces`**.
     - `wstore_get` puede sobreescribir muestras reales en `buf[]` o evaluar `(double)j / hh.samprate` con `samprate == 0.0` (`NaN`/UB).
  4. En `wstore_query.c:41`, `strstr(de->d_name, ".ws") != NULL` acepta respaldos como `20261016.ws.bak`.

- **Cómo se repara:**
  1. Declarar en `wstore_internal.h` e implementar en `wstore_io.c` una única función canónica:
     ```c
     /* 0 si `name` es exactamente "YYYYMMDD.ws" con fecha UTC real; <0 si no.
      * Si `day_utc` != NULL, deja el epoch de las 00:00:00 UTC de ese dia. */
     int wstore_parse_seg_name(const char *name, time_t *day_utc)
     {
         int       i, y, mo, d;
         struct tm ft, chk;
         time_t    day;

         if (!name || strlen(name) != 11 || strcmp(name + 8, ".ws") != 0) return -1;
         for (i = 0; i < 8; i++)
             if (name[i] < '0' || name[i] > '9') return -1;
         if (sscanf(name, "%4d%2d%2d", &y, &mo, &d) != 3) return -1;

         memset(&ft, 0, sizeof(ft));
         ft.tm_year = y - 1900;
         ft.tm_mon  = mo - 1;
         ft.tm_mday = d;
         day = timegm(&ft);
         if (!gmtime_r(&day, &chk)) return -1;
         if (chk.tm_year + 1900 != y || chk.tm_mon + 1 != mo || chk.tm_mday != d)
             return -1;
         if (day_utc) *day_utc = day;
         return 0;
     }
     ```
  2. Reescribir `wstore_seg_overlaps` usando `wstore_parse_seg_name`:
     ```c
     int wstore_seg_overlaps(const char *name, double t0, double t1)
     {
         time_t ds;
         double a, b;
         if (wstore_parse_seg_name(name, &ds) != 0) return 0;
         a = (double)ds;
         b = a + 86400.0;
         return (a <= t1 && b >= t0);
     }
     ```
  3. Reemplazar el bloque manual de `wstore_prune_ex` (`wstore.c:255-267`) y el `strstr` de `wstore_query.c:41` por `wstore_parse_seg_name(de->d_name, &day) == 0`.
  4. **Test de regresión (`test_wstore.c`):** Escribir 40 registros con `nsamp = 51` (`offset = 804` incluido) y verificar que `wstore_seg_overlaps("20231114.idx", ...)` devuelva `0`, que `wstore_seg_overlaps("20230231.ws", ...)` devuelva `0`, y que tanto `wstore_get` como `wstore_export` devuelvan exactamente los 40 registros intactos.

---

### H2 [CRÍTICO] — Desbordamiento de lectura en `buf` del anillo y descarte de mensajes `GET_MISS` / `GET_NOTRACK`

- **Archivos afectados:**
  - `wstore_ingest.c:314-356` (`wstore_ingest_run_ring`)

- **Causa raíz:**
  1. En `wstore_ingest.c:345-350`:
     ```c
     if (rc == GET_OK && size >= (long)sizeof(TRACE2_HEADER)) {
         TRACE2_HEADER *h = (TRACE2_HEADER *)buf;
         const void    *raw = buf + sizeof(TRACE2_HEADER);
         int            nr = wstore_normalize_samples(h, raw, &s);
     ```
     `buf` se reserva con `bufsz = MAX_TRACEBUF_SIZ + sizeof(TRACE2_HEADER) + 64` (`4224` bytes), pero **jamás se comprueba que `size` cubra `sizeof(TRACE2_HEADER) + nsamp * elem_size`**. Como `wstore_normalize_samples` permite `h->nsamp <= 200000` (hasta `800,000` bytes), cualquier mensaje truncado o con `nsamp` corrupto (`> 1040`) ejecuta `memcpy` leyendo hasta 800 KB más allá del bloque `malloc(4224)`.
  2. `tport_getmsg` (ver `ew_8.0/include/transport.h:100-112`) devuelve un mensaje válido en `buf` tanto con `GET_OK` (`1`) como con `GET_MISS` (`-1`, hubo hueco previo) y `GET_NOTRACK` (`-2`, tabla de tracking llena). Al exigir `rc == GET_OK`, ese mensaje válido recién leído se tira a la basura sin contar `dropped` ni avisar. Además, el drenaje inicial (`línea 324`: `while (tport_getmsg(...) == GET_OK) ;`) se detiene en seco si el primer mensaje viejo del anillo devuelve `GET_MISS` o `GET_TOOBIG`, ingiriendo todo el historial viejo del anillo.

- **Síntoma:**
  - Crash por `SIGSEGV` del proceso `wstore_ingest` o grabación silenciosa de memoria residual del heap ante un paquete truncado/corrupto en `SLINK_RING`.
  - Pérdida adicional de paquetes válidos tras reinicios de `slink2ew` o micro-cortes de anillo (`GET_MISS`), y fallos de drenaje al arrancar.

- **Cómo se repara:**
  1. En el drenaje inicial (`línea 324`), drenar mientras `tport_getmsg(...) != GET_NONE`:
     ```c
     while (tport_getmsg(&region, &wavelogo, 1, &logo, &size, buf, bufsz) != GET_NONE) ;
     ```
  2. En el bucle principal (`líneas 343-364`):
     - Si `rc == GET_NONE`: `usleep(50000);` (tras revisar timers de heartbeat/purga).
     - Si `rc == GET_TOOBIG`: incrementar `ing->dropped++` y emitir un `logit("et", ...)` (con *rate-limit* para no inundar el log).
     - Si `rc == GET_OK || rc == GET_MISS || rc == GET_NOTRACK`:
       - Si `rc == GET_MISS`: registrar aviso `logit("et", "wstore_ingest: GET_MISS en %s\n", cfg->ring_name);` (acotado por ventana de tiempo, ej. máx. 1 aviso cada 10 s).
       - Validar `size >= (long)sizeof(TRACE2_HEADER)` y pasar el tamaño restante `(size_t)(size - (long)sizeof(TRACE2_HEADER))` al normalizador seguro (`wstore_normalize_packet`, ver **H3**), que comprobará `nsamp * elem_size <= raw_bytes` **después** de normalizar el endianness de la cabecera. Si falla, `ing->dropped++`.

---

### H3 [CRÍTICO] — Endianness rota para `"s4"` y `"s2"` y desalineación en `wstore_import`

- **Archivos afectados:**
  - `wstore_io.c:39-59` (`wstore_normalize_samples`)
  - `wstore_internal.h:49-51`
  - `wstore_ingest.c:345-356`
  - `wstore_import.c:44-56`

- **Causa raíz:**
  En EarthWorm (`trace_buf.h:217-225`), `"i4"`/`"i2"` son enteros little-endian (Intel/VAX) y `"s4"`/`"s2"` son enteros **big-endian** (Sun/SPARC), donde **tanto los números de `TRACE2_HEADER` (`pinno`, `nsamp`, `starttime`, `endtime`, `samprate`) como el arreglo de muestras vienen en big-endian**.
  - `wstore_normalize_samples` trata `"s4"` igual que `"i4"` (`memcpy` crudo) y `"s2"` igual que `"i2"` (`int16_t` sin swap).
  - `wstore_import.c:53` ni siquiera llama a `wstore_normalize_samples` cuando `datatype` es `"s4"`.
  - Luego `wstore_writer_append` estampa `memcpy(hh.datatype, "i4", 3)`, borrando para siempre que los bytes eran big-endian.
  - En `wstore_import.c:49`, `esz` vale `2` para `i2`/`s2` y `4` para **cualquier otro** código: si un archivo histórico contiene un registro `"f8"` o `"t8"` (8 bytes/muestra), `fread` lee sólo la mitad del registro y desalinea el archivo completo.

- **Síntoma:**
  En Linux x86_64 (little-endian):
  - Si llega un paquete `"s4"`/`"s2"` completo en big-endian, `h->nsamp` vale p. ej. `100` en BE = `1677721600` en LE (`> 200000`), descartándose el 100 % del flujo.
  - Si la cabecera tenía `nsamp` pequeño tras swap parcial o muestras `"s4"`/`"s2"`, se escriben muestras invertidas (`1` pasa a `16777216`) etiquetadas como `"i4"`.

- **Cómo se repara (sin depender de `libew_mt.a`):**
  1. Añadir en `wstore_io.c` helpers portables en C puro para endianness:
     ```c
     static int host_is_le(void)
     {
         uint16_t x = 1;
         return *((const uint8_t *)&x) == 1;
     }
     static uint16_t bswap16_u(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
     static uint32_t bswap32_u(uint32_t v) { return __builtin_bswap32(v); }
     static uint64_t bswap64_u(uint64_t v) { return __builtin_bswap64(v); }
     static void swap_f64(double *d)
     {
         uint64_t u;
         memcpy(&u, d, 8);
         u = bswap64_u(u);
         memcpy(d, &u, 8);
     }
     ```
  2. Crear `int wstore_ datatype_esz(const char dt[3], int *need_swap)`:
     - `"i4"` -> `4` (`swap = !le`), `"s4"` -> `4` (`swap = le`)
     - `"i2"` -> `2` (`swap = !le`), `"s2"` -> `2` (`swap = le`)
     - `"f4"`/`"t4"` -> `4` (no soportado para normalizar a `int32`, pero tamaño conocido para `wstore_import`)
     - `"f8"`/`"t8"` -> `8` (tamaño conocido para `wstore_import`)
     - Otro -> `0` (desconocido).
  3. Añadir `int wstore_localize_header(TRACE2_HEADER *h)` en `wstore_io.c`:
     - Si `datatype` es `"s4"`/`"s2"`/`"t4"`/`"t8"` en host LE (o `"i4"`/`"i2"`/`"f4"`/`"f8"` en host BE), y `h->nsamp` sin swap está fuera de `1..200000` (o siempre que el protocolo EW indique paquete crudo de red: ojo, en EW un paquete `"s4"` siempre tiene cabecera BE; verificar si `nsamp` sin swap está fuera de `1..200000` o `samprate` sin swap no es razonable vs. con swap: en concreto, en EarthWorm estándar `WaveMsg2MakeLocal` **siempre** hace swap de cabecera cuando `datatype` es `"s4"`/`"s2"` en `_INTEL`! Para no romper ningún test sintético que pusiera `datatype="s4"` con cabecera LE, se puede comprobar: en `"s4"`/`"s2"` sobre LE, hacer swap de `pinno`, `nsamp`, `starttime`, `endtime`, `samprate` cuando `datatype` es `"s4"`/`"s2"`, **y** actualizar el test unitario con paquetes `"s4"`/`"s2"` reales en BE).
     - Nota clave: tras hacer swap de la cabecera en `wstore_localize_header(h)`, **no** cambiar todavía `h->datatype` hasta que `wstore_normalize_samples_n(h, raw, raw_bytes, &s)` convierta también las muestras con `bswap32_u`/`bswap16_u`, o mejor aún, ofrecer una sola función atómica:
       ```c
       /* Normaliza cabecera (in-place) y muestras (a *out malloc int32 LE) a partir
        * de un paquete crudo de `raw_bytes` de payload.
        * 0 OK, 1 datatype no soportado, <0 paquete truncado/invalido. */
       int wstore_normalize_packet(TRACE2_HEADER *h, const void *raw,
                                   size_t raw_bytes, int32_t **out);
       ```
       Manteniendo `wstore_normalize_samples(h, raw, out)` como wrapper (`raw_bytes = SIZE_MAX`, haciendo byte-swap de muestras si `h->datatype` es `"s4"`/`"s2"` en LE) para compatibilidad con llamadores existentes.
  4. En `wstore_import.c`:
     - Si `h` viene en `"s4"`/`"s2"`/`"t4"`/`"t8"` en LE, hacer swap de cabecera primero para conocer el `h.nsamp` real, obtener `esz` (`2`, `4` u `8`; si `0`, abortar porque no se conoce el largo del registro), leer `h.nsamp * esz` bytes y pasar por `wstore_normalize_samples`.
  5. **Test de regresión (`test_wstore.c`):** Construir un paquete `"s4"` y uno `"s2"` reales en big-endian (cabecera y muestras invertidas con `htonl`/`htons`), pasarlos por `wstore_normalize_packet` y por `wstore_import`, y verificar que las muestras leídas coincidan exactamente con los enteros originales.

---

### H4 [CRÍTICO] — Colisión concurrente de escritores entre shards por `loc` (`""` vs `"--"`) y falta de sanitización SCNL

- **Archivos afectados:**
  - `wstore_io.c:75-84` (`wstore_scnl_dir`)
  - `wstore_ingest.c:58-99, 186-200` (`scnl_hash`, `shard_writer`, `wstore_ingest_feed`)
  - `wstore_import.c:58-76`

- **Causa raíz:**
  1. `wstore_scnl_dir` mapea `loc == ""` y `loc == "--"` al **mismo directorio y archivo**:
     ```c
     l = (loc && loc[0]) ? loc : "--";
     r = snprintf(buf, n, "%s/%s.%s.%s.%s", root, net, sta, l, chan);
     ```
  2. En cambio, `scnl_hash(h->sta, h->net, h->loc, h->chan)` y `shard_writer` usan `h->loc` sin normalizar:
     - `scnl_hash("ST01", "CX", "", "HHZ") != scnl_hash("ST01", "CX", "--", "HHZ")`.
     - Con `IngestShards > 1`, los dos paquetes caen en **shards (hilos) distintos**.
     - Incluso en el mismo shard, `strncmp(s->ch[i].loc, h->loc, 3)` falla (`"" != "--"`) y abre **dos `WStoreWriter` distintos** sobre el mismo `<day>.ws` y `<day>.idx`. Cada `WStoreWriter` lleva su propio `w->seg_size` y `w->count` en memoria, pisándose mutuamente los offsets y corrompiendo ambos archivos.
  3. Además:
     - `wstore_filter_accept` recorta espacios (`" FAR1 "` pasa el filtro de `"FAR1"`), pero `wstore_scnl_dir` no los recorta (crea `"CX. FAR1 .--.HHZ"` en disco, inalcanzable por `wstore_get("FAR1", ...)`).
     - Si un `TRACE2_HEADER` corrupto trae `sta`/`net`/`chan`/`loc` sin `'\0'` dentro de sus `7/9/4/3` bytes, `scnl_hash` y `snprintf("%s")` leen campos contiguos (p. ej. `h->loc` invade `h->version[2]` que no lleva `'\0'`).
     - Si contiene `'/'` o `".."`, `wstore_mkdir_p` crea directorios fuera del layout esperado.

- **Cómo se repara:**
  1. Crear en `wstore_io.c` (declarada en `wstore_internal.h`):
     ```c
     /* Normaliza y valida los 4 campos SCNL a strings terminados en NUL, sin
      * espacios laterales, con loc vacia convertida a "--", y sin caracteres
      * peligrosos ('/', '.', espacios internos o control).
      * `max_*` permite pasar el tope del origen (7,9,3,4 desde TRACE2_HEADER,
      * o sizeof desde argumentos C normales). 0 OK, <0 SCNL invalido. */
     int wstore_norm_scnl_n(const char *sta_in, size_t max_sta,
                            const char *net_in, size_t max_net,
                            const char *loc_in, size_t max_loc,
                            const char *chan_in, size_t max_chan,
                            char sta[8], char net[10], char loc[4], char chan[8]);
     ```
     Reglas de `wstore_norm_scnl_n`:
     - Copiar hasta `strnlen(in, max_in)` bytes.
     - Recortar espacios/tabs al inicio y al final.
     - Si `loc` queda vacío (`""`), copiar `"--"`.
     - Rechazar (`return -1`) si `sta`, `net` o `chan` quedan vacíos, o si cualquiera de los 4 contiene `'/'`, `'\\'`, `'.'` o caracteres de control (`<= ' '` o `>= 0x7f`).
  2. Usar `wstore_norm_scnl_n` en:
     - `wstore_scnl_dir` (con `max = 7, 9, 3, 4` o límites de buffer `7, 9, 3, 7`), de modo que llamadas a `wstore_get(s, " FAR1 ", ...)` o `loc = ""` resuelvan siempre al mismo directorio limpio.
     - `wstore_ingest_feed`: normalizar una copia `TRACE2_HEADER hc = *h` al inicio (con límites exactos `TRACE2_STA_LEN`, `TRACE2_NET_LEN`, `TRACE2_LOC_LEN`, `TRACE2_CHAN_LEN`); si falla devolver `-1` (e incrementar `dropped` en el anillo). Así `wstore_filter_accept`, `scnl_hash` y `shard_writer` ven **exactamente el mismo SCNL canónico** (`loc` siempre `"--"` cuando era `""`).
     - `wstore_import.c`: normalizar `h` antes de buscar en `ents[]` y abrir el `WStoreWriter`.
  3. **Test de regresión (`test_ingest.c`):** Alimentar `wstore_ingest_feed` alternando `loc = ""` y `loc = "--"` (y `" -- "`) sobre 4 shards para el mismo canal y comprobar que `wstore_scnls` reporta 1 solo directorio, 0 `dropped` y todas las muestras íntegras.

---

### H5 [ALTO] — Recuperación incompleta ante crash / `ENOSPC` y `O_TRUNC` no atómico en `.idx`

- **Archivos afectados:**
  - `wstore_writer.c:37-90, 112-163`
  - `wstore_index.c:89-144`

- **Causa raíz:**
  1. **Detección insuficiente en `open_segment` (`wstore_writer.c:55-62`):**
     Sólo reconstruye si `wstore_index_hdr_read != 0` o si `h.count == 0 && w->seg_size > 0`. Si el segmento tenía `h.count = 100` registros y el proceso cayó tras escribir parcial o totalmente el registro #101 en `.ws` (antes de `write_hdr`), al reiniciar `h.count` vale `100 != 0`, por lo que **no reconstruye ni trunca**: empieza a escribir el registro #102 detrás de los bytes huérfanos/truncados del #101. El `.ws` queda permanentemente corrupto para cualquier lector secuencial (`pick_FP`, `pickS`, `csnmags`, `wstore_import` y futuros `wstore_index_rebuild`).
  2. **Mutación prematura en `wstore_writer_append` (`wstore_writer.c:135-153`):**
     `w->seg_size = nsz` ocurre antes de `fflush(w->seg)`, y `w->count++` antes de `write_hdr(w)`. Si `fflush` o `pwrite` devuelven error (p. ej. `ENOSPC`), el estado en RAM del `WStoreWriter` diverge del archivo en disco.
  3. **`O_TRUNC` en vivo en `wstore_index_rebuild` (`wstore_index.c:102`):**
     `open(idx_path, O_RDWR | O_CREAT | O_TRUNC, 0644)` vacía el `.idx` en caliente y escribe `count = 0`: cualquier lector concurrente (`wstore_get`) que consulte ese canal mientras se escanea el `.ws` ve `h.count == 0` y devuelve falsamente `"sin datos"` (`1`). Además, para todo segmento nuevo del día (`seg_size == 0`), `open_segment` abre `.idx`, falla `hdr_read`, lo cierra, llama a `wstore_index_rebuild` con `O_TRUNC` y vuelve a abrirlo (3 `open` innecesarios).
  4. **`wstore_writer_flush` (`wstore_writer.c:160`):**
     Hace `fdatasync(fileno(w->seg))` (ignorando error) pero **no** hace `fdatasync(w->idx_fd)`.

- **Cómo se repara:**
  1. **Camino rápido para segmento nuevo en `open_segment`:**
     Si `w->seg_size == 0` y `fstat(w->idx_fd, &ist) == 0 && ist.st_size == 0`: inicializar directamente `w->count = 0; w->flags = WSTORE_IDX_FLAG_SORTED; w->last_start = -1.0e300;` y llamar `write_hdr(w)` sin pasar por `wstore_index_rebuild`.
  2. **Verificación exacta de consistencia `.ws` ↔ `.idx` en `open_segment`:**
     Cuando `wstore_index_hdr_read` tiene éxito:
     - Comprobar `fstat(w->idx_fd, &ist)` -> `ist.st_size == (off_t)WSTORE_IDX_HDR_SIZE + (off_t)h.count * WSTORE_IDX_ENT_SIZE`.
     - Si `h.count == 0`: el tamaño esperado de `.ws` es `0`.
     - Si `h.count > 0`: leer la entrada `h.count - 1` (`e_last`); validar `e_last.nsamp > 0 && e_last.nsamp <= 200000 && e_last.offset >= 0` y calcular `expected_ws = e_last.offset + wstore_record_size(e_last.nsamp)`.
     - Si `ist.st_size` no cuadra o `w->seg_size != expected_ws`, activar `need_rebuild = 1`.
     - Tras `need_rebuild`, actualizar `fseeko(w->seg, 0, SEEK_END); w->seg_size = (int64_t)ftello(w->seg);` (por si `rebuild` truncó una cola parcial).
  3. **Truncado de cola parcial + `rename()` atómico en `wstore_index_rebuild`:**
     - Al terminar el escaneo del `.ws` en `off`: si `off < (int64_t)st.st_size`, truncar la cola corrupta del `.ws` con `truncate(seg_path, (off_t)off)` para restaurar la validez secuencial del `.ws`.
     - Escribir el índice nuevo en `<idx_path>.tmp.<pid>` (`snprintf(..., "%s.tmp.%d", idx_path, (int)getpid())`), escribir entradas y cabecera final, `fdatasync(fd)`, `close(fd)`, y publicar con `rename(tmp_path, idx_path)` (limpiando `unlink(tmp_path)` si algo falla antes del `rename`).
  4. **Rollback transaccional en `wstore_writer_append`:**
     ```c
     off = w->seg_size;
     if (wstore_append_record(w->seg, off, &hh, samples, &nsz) != 0 ||
         fflush(w->seg) != 0) {
         clearerr(w->seg);
         (void)fflush(w->seg);
         (void)ftruncate(fileno(w->seg), (off_t)off);
         return -1;
     }
     new_flags = w->flags;
     if (w->count > 0 && e.start < w->last_start) new_flags &= ~WSTORE_IDX_FLAG_SORTED;
     if (wstore_index_ent_write(w->idx_fd, w->count, &e) != 0) {
         (void)ftruncate(fileno(w->seg), (off_t)off);
         return -1;
     }
     /* Preparar hdr con count = w->count + 1 y flags = new_flags */
     if (write_hdr_vals(w->idx_fd, w->count + 1, new_flags) != 0) {
         (void)ftruncate(fileno(w->seg), (off_t)off);
         return -1;
     }
     w->seg_size   = nsz;
     w->flags      = new_flags;
     w->last_start = e.start;
     w->count++;
     return 0;
     ```
  5. En `wstore_writer_flush`: sincronizar ambos descriptores (`fdatasync(fileno(w->seg))` y `if (w->idx_fd >= 0) fdatasync(w->idx_fd)`).
  6. **Test de regresión (`test_wstore.c`):** Escribir 3 registros, anexar 100 bytes basura al final del `.ws` simulando un crash a mitad del 4.º registro, reabrir `WStoreWriter`, escribir un 4.º registro válido y verificar que tanto `wstore_get` como una lectura secuencial directa (`WaveSource` en modo `WSRC_TRACES`) lean exactamente los 4 registros sin basura intermedia.

---

### H6 [ALTO] — Falta de validación de `starttime`, `samprate` y `endtime` (`nsamp == 1`, `NaN`/`Inf`)

- **Archivos afectados:**
  - `wstore_io.c:86-94` (`wstore_day_of`)
  - `wstore_writer.c:119-134` (`wstore_writer_append`)
  - `wstore_index.c:119-130` (`wstore_index_rebuild`)
  - `wstore_ingest.c:185-191` (`wstore_ingest_feed`)

- **Causa raíz:**
  - `wstore_day_of` ejecuta `time_t tt = (time_t)floor(t_epoch);` sin verificar `isfinite(t_epoch)` ni acotar el rango de año a 4 dígitos (`0000..9999`, o `1900..2100`). En C, convertir `NaN` o `Inf` a entero con signo es **Undefined Behavior**, y un año de 5 dígitos o negativo genera ficheros que `wstore_prune` jamás borrará.
  - Ni `wstore_writer_append`, ni `wstore_ingest_feed`, ni `wstore_index_rebuild` rechazan `samprate <= 0.0` o `!isfinite(samprate)` (y `wstore_writer_append` tampoco valida `samples != NULL` ni `1 <= nsamp <= 200000`).
  - Para `nsamp == 1`, `wstore_writer.c:132` tiene `if (hh.nsamp > 1 && hh.samprate > 0.0)`, dejando `hh.endtime` sin inicializar si el productor envió `0` o basura.

- **Síntoma:**
  Un paquete corrupto con `starttime = NaN` o `samprate = 0` inserta `NaN`/`Inf` en `WStoreIdxEnt.{start, end, rate}`. En `wstore_index_lookup`, cualquier comparación contra `NaN` en el punto medio `m` evalúa a `false`, desviando la búsqueda binaria hacia `lo = m + 1` y **haciendo invisibles horas enteras de formas de onda válidas** del mismo día.

- **Cómo se repara:**
  1. En `wstore_day_of` (`wstore_io.c:86`):
     - Comprobar `if (!out || n < 9 || !isfinite(t_epoch)) return -1;`
     - Acotar `t_epoch` a épocas con año UTC representable en 4 dígitos: `[-62167219200.0, 253402300799.0]` (`0000-01-01` a `9999-12-31`, o `[ -2208988800.0, 4102444800.0 ]` si se prefiere `1900..2100`; el rango `1900..2200` `[-2208988800.0, 7258118400.0]` cubre sismología histórica y futura evitando archivos basura con nombres de 5 dígitos).
     - Verificar que `year = tm.tm_year + 1900` cumpla `year >= 1900 && year <= 2200`.
  2. Crear helper `int wstore_header_valid(const TRACE2_HEADER *h)` en `wstore_io.c`:
     - `h != NULL`
     - `h->nsamp >= 1 && h->nsamp <= 200000`
     - `isfinite(h->starttime) && isfinite(h->samprate) && h->samprate > 0.0 && h->samprate <= 100000.0`
     - `wstore_day_of(h->starttime, day, sizeof(day)) == 0`
  3. Invocar `wstore_header_valid` en `wstore_writer_append` (además de `samples != NULL`), `wstore_ingest_feed`, `wstore_read_record` y `wstore_index_rebuild`.
  4. En `wstore_writer_append`, calcular siempre `hh.endtime` también para `nsamp == 1`:
     ```c
     hh.endtime = hh.starttime + (hh.nsamp > 1 ? (double)(hh.nsamp - 1) / hh.samprate : 0.0);
     ```
     Y preservar `TRACE2_VERSION11` (`'1'`) si `TRACE2_HEADER_VERSION_IS_21(h)`, fijando `'2','0'` en caso contrario.

---

### H7 [ALTO] — Agotamiento de FDs (`EMFILE`), cola sin cota (OOM), `TYPE_HEARTBEAT` ausente y `dropped` mudo / con *data race*

- **Archivos afectados:**
  - `wstore_ingest.c:35-56, 74-137, 159-267, 293-370`
  - `wstore_ingest_main.c:29-44`

- **Causa raíz:**
  1. **Descriptores abiertos sin límite (`EMFILE`):** Cada `WChan` mantiene un `WStoreWriter` con **2 FDs abiertos permanentemente** (`FILE *seg` + `int idx_fd`). Con `RLIMIT_NOFILE` blando por defecto en Linux (`1024`), al llegar a ~508 canales (`~170 estaciones × 3 canales` o `~85 estaciones × 6 canales`), `fopen`/`open` fallan con `EMFILE`.
  2. **Cola por shard ilimitada:** `wstore_ingest_feed` hace `malloc` y encola en `s->head`/`s->tail` sin tope; si el disco se frena (p. ej. ráfaga de `fdatasync` en el rollover de las `00:00:00 UTC` o almacenamiento lento), la RAM crece sin techo hasta OOM.
  3. **`TYPE_HEARTBEAT` ausente:** `wstore_ingest.c:359` hace `if (now - then >= cfg->heartbeat_int) then = now;` sin enviar jamás ningún mensaje `TYPE_HEARTBEAT` al anillo. Si `statmgr` vigila `MOD_WSTORE`, lo declarará muerto y lo reiniciará en bucle.
  4. **`dropped` con *data race* y nunca registrado en el log:** `s->dropped++` en `shard_fn` (`línea 129`) se ejecuta sin mutex y `wstore_ingest_dropped` (`línea 260`) lo lee desde otro hilo sin sincronización. Además, `wstore_ingest_run_ring` nunca consulta ni loguea `dropped`: una pérdida del 100 % por `EMFILE` o `ENOSPC` es completamente silenciosa en `EW_LOG`.
  5. **Espera activa en `wstore_ingest_flush` (`líneas 216-220`):** Hace `usleep(1000)` en bucle esperando `!s->head`, cuando `shard_fn` ya drena `s->head` antes de atender `flush_req > flush_done`.

- **Cómo se repara:**
  1. **Subir `RLIMIT_NOFILE` + LRU de descriptores abiertos por shard:**
     - En `wstore_ingest_open` (o `wstore_ingest_main.c`), llamar `getrlimit(RLIMIT_NOFILE, &rl)` e intentar subir `rl.rlim_cur` a `min(rl.rlim_max, 65536)` si es menor.
     - Además, añadir `void wstore_writer_suspend(WStoreWriter *w)` en `wstore_writer.{h,c}` que cierre `w->seg` (con `fflush`, sin destruir `WStoreWriter` ni requerir `fdatasync` si no es rollover) y `w->idx_fd = -1`, de forma que el próximo `wstore_writer_append` lo reabra transparentemente (`w->seg == NULL`). En `shard_writer`, mantener un contador `open_writers` por shard con tope seguro (p. ej. `WSTORE_MAX_OPEN_PER_SHARD = 64`; con 4 shards = máx. 512 FDs aunque existan 5,000 canales): al superar el tope, suspender el `WChan` menos recientemente usado (`last_used_seq`).
  2. **Cota de cola por shard y `dropped` thread-safe:**
     - Añadir `int qlen;` en `WShard` (bajo `s->m`) con tope `WSTORE_MAX_SHARD_QUEUE` (p. ej. `16384` paquetes por shard). Si `s->qlen >= WSTORE_MAX_SHARD_QUEUE`, liberar `it`, incrementar `s->dropped++` **dentro de `pthread_mutex_lock(&s->m)`** y devolver `-1`.
     - En `shard_fn`, incrementar `s->dropped++` bajo `s->m` (justo al retomar el lock en `línea 132`) y en `wstore_ingest_dropped`, leer `s->dropped` tomando `s->m` (o declarando `_Atomic long dropped` en `<stdatomic.h>`).
  3. **Eliminar el `usleep(1000)` de `wstore_ingest_flush`:**
     Basta con:
     ```c
     pthread_mutex_lock(&s->m);
     s->flush_req++;
     pthread_cond_signal(&s->c);
     while (s->flush_done < s->flush_req)
         pthread_cond_wait(&s->c, &s->m);
     pthread_mutex_unlock(&s->m);
     ```
     (porque `shard_fn` procesa todos los nodos de `s->head` antes de entrar en `if (!s->head && s->flush_req > s->flush_done)`).
  4. **Emitir `TYPE_HEARTBEAT` real y log periódico de `dropped` en `wstore_ingest_run_ring` (sólo hilo principal):**
     - Resolver `GetLocalInst(&inst_local)`, `GetModId(cfg->module_id, &mod_id)` y `GetType("TYPE_HEARTBEAT", &type_hb)`.
     - Crear helper `send_heartbeat(&region, &hblogo, now)` que formatee `"%ld %d\n", (long)now, (int)getpid()` y llame `tport_putmsg`. Llamarlo al iniciar el bucle (`then = 0` inicial o llamada explícita) y cada `cfg->heartbeat_int > 0` segundos.
     - En ese mismo pulso de `heartbeat_int` en el hilo principal, consultar `long cur_dropped = wstore_ingest_dropped(ing);`: si `cur_dropped > prev_dropped`, emitir `logit("et", "wstore_ingest: descartados +%ld (total=%ld)\n", cur_dropped - prev_dropped, cur_dropped); prev_dropped = cur_dropped;`. *(Verifica luego `sh ./test_source_invariants.sh` para confirmar que ningún `logit` entró en `shard_fn` o `shard_writer`)*.

---

### H8 [MEDIO] — Rendimiento I/O, memoria, orden de solapes y precisión numérica en `wstore_get()`

- **Archivos afectados:**
  - `wstore.c:66-183` (`WMatch`, `cmp_match`, `wstore_get`)

- **Causa raíz:**
  1. **Tormenta de syscalls y asignaciones:**
     - En la fase de búsqueda (`líneas 109-135`), abre `tfd = open(segpath, O_RDONLY)` y lo cierra sin usarlo jamás.
     - Lee las entradas `[f..l]` del `.idx` con un `pread()` individual de 40 bytes por entrada.
     - En `WMatch`, incrusta `char path[1300]` (`1344` bytes por registro; 3,600 paquetes = ~4.8 MB duplicando la misma ruta y moviéndola en `qsort`).
     - En la fase de lectura (`líneas 155-170`), ejecuta `open(m[k].path)` + `wstore_read_record` (2 `pread` + `malloc` + `free`) + `close(fd)` **por cada paquete**. Para 100 estaciones en paralelo leyendo ventanas de 700 s (`Ms`), esto dispara decenas de miles de `open`/`close`/`malloc` innecesarios.
  2. **Riesgo de OOM / UB en el tamaño de grilla:**
     - No valida `isfinite(t0) && isfinite(t1) && t0 <= t1`.
     - Inicializa `last_end = -1.0` (incorrecto si `e.end < -1.0` en sismos históricos anteriores a 1970).
     - `n = (long)llround((last_end - tt0) * rate) + 1;` sin cota superior: un paquete con reloj GPS desenganchado (p. ej. año 1970 mezclado con 2026) pide gigabytes en `calloc` o desborda `llround` (UB).
  3. **Solapes no deterministas:**
     `cmp_match` sólo compara `e.start`. Como `readdir` no está ordenado y `qsort` no es estable, dos paquetes retransmitidos con igual `start` pueden quedar en cualquier orden, violando `"solapes = el último gana"`.
  4. **Cancelación catastrófica IEEE-754 y cambio de `samprate`:**
     `double ts = hh.starttime + (double)j / hh.samprate; idx = lround((ts - tt0) * rate);` suma `j / samprate` sobre épocas `~1.7e9` s (1 ULP ≈ `2.4e-7` s) antes de restar `tt0`, introduciendo jitter de redondeo intra-paquete y ejecutando una división + `lround` por cada muestra. Además no ignora registros cuya `hh.samprate` difiera de `rate` o sea `<= 0`.

- **Cómo se repara:**
  1. Validar al inicio de `wstore_get`:
     ```c
     if (!s || !out || !isfinite(t0) || !isfinite(t1) || t1 < t0) return -1;
     ```
  2. Guardar una tabla dinámica pequeña de segmentos coincidentes `WSegRef { char path[1400]; time_t day; }` (normalmente 1 o 2 días) y reducir `WMatch` a:
     ```c
     typedef struct {
         WStoreIdxEnt e;
         int          seg_idx;
     } WMatch;   /* 48 bytes en lugar de 1344 bytes (28x menos memoria) */
     ```
     Eliminar el `tfd = open(segpath, O_RDONLY)` muerto de la fase 1, y leer el rango `[f..l]` del `.idx` con **un solo `pread`** a un buffer temporal `WStoreIdxEnt *ents` (`(l - f + 1) * sizeof(WStoreIdxEnt)`).
  3. En `cmp_match`, desempatar por segmento cronológico y por offset en el `.ws`:
     ```c
     if (x->e.start != y->e.start) return (x->e.start < y->e.start) ? -1 : 1;
     if (x_day != y_day)           return (x_day < y_day) ? -1 : 1;
     if (x->e.offset != y->e.offset) return (x->e.offset < y->e.offset) ? -1 : 1;
     return 0;
     ```
     Así el registro escrito más tarde en disco **siempre** se aplica último y gana en cualquier solape.
  4. Inicializar `last_end = m[0].e.end;` y proteger el cálculo de `n`:
     ```c
     #define WSTORE_MAX_GET_SAMPLES (50L * 1000L * 1000L) /* 200 MB tope seguro */
     double span_samples = (last_end - tt0) * rate;
     if (!isfinite(span_samples) || span_samples < 0.0 ||
         span_samples > (double)(WSTORE_MAX_GET_SAMPLES - 1)) {
         free(m); free(segs); return -1;
     }
     n = (long)llround(span_samples) + 1;
     ```
  5. En la fase 2:
     - Mantener `cur_seg_idx = -1` y `cur_fd = -1` para abrir cada `.ws` **una sola vez** mientras se leen registros consecutivos del mismo día.
     - Reutilizar un único buffer `uint8_t *recbuf` dimensionado al `max_nsamp` visto en `m[]`, leyendo cabecera + muestras en **un solo `pread`** por registro (`sizeof(TRACE2_HEADER) + e.nsamp * 4`).
     - Verificar `hh.samprate > 0.0 && isfinite(hh.samprate)`; si `fabs(hh.samprate - rate) <= 1e-4 * rate`, calcular `long idx0 = lround((hh.starttime - tt0) * rate);` una sola vez por paquete y copiar el tramo visible en `[0, n)` con `memcpy` directo! Si la tasa difiere ligeramente (dentro de `1 %`), usar `idx = lround(((hh.starttime - tt0) + (double)j / hh.samprate) * rate)` (restando `hh.starttime - tt0` **antes** de sumar `j / hh.samprate` para no perder precisión); si difiere `> 1 %`, omitir ese paquete corrupto/incompatible.

---

### H9 [MEDIO] — `wstore_export` escribe segmentos diarios desordenados y no verifica escrituras

- **Archivos afectados:**
  - `wstore_export.c:49-87`

- **Causa raíz:**
  Itera `readdir(dp)` (orden hash del filesystem) volcando registros directamente a `out`. Cuando `[t0, t1]` cruza las `00:00:00 UTC` (dos archivos `.ws`) o un segmento tiene `!WSTORE_IDX_FLAG_SORTED`, los paquetes del archivo `.traces` resultante quedan desordenados cronológicamente. Además ignora el valor de retorno de `fwrite` y `fclose`.

- **Síntoma:**
  Herramientas consumidoras (`pick_FP`, `pickS`) ven retrocesos de tiempo de 24 h al cruzar medianoche, reseteando ventanas STA/LTA o descartando trazas; ante disco lleno, `wstore_export` devuelve código `0` dejando un `.traces` truncado.

- **Cómo se repara:**
  1. Igual que en `wstore_get`, recolectar las coincidencias `(seg_idx, WStoreIdxEnt)` de los archivos que pasen `wstore_seg_overlaps` (ya corregido en **H1**), ordenarlas con el mismo comparador `(e.start, seg_day, e.offset)`, y luego escribirlas abriendo cada `.ws` una sola vez.
  2. Comprobar cada `fwrite(...)` y el `fflush(o) != 0 || fclose(o) != 0`; si falla cualquiera, hacer `unlink(out)` y salir con código `1`.
  3. **Test de regresión (`test/test_convert.sh`):** Añadir un caso de exportación que cruce `dayend` (dos días UTC) y comprobar que los `starttime` en `out.traces` sean estrictamente crecientes.

---

### H10 [BAJO] — Robustez en `wavesource.c`, `wstore_mkdir_p`, helpers `pread`/`pwrite` y opciones reservadas

- **Archivos afectados:**
  - `wavesource.c:44-201`
  - `wstore_io.c:25-35, 116-132`
  - `wstore_index.c:12-45`
  - `wstore_internal.h:17-34`
  - `README.md` / `wstore_config.h`

- **Detalles y cómo se repara cada uno:**
  1. **`wavesource.c`:**
     - En `wave_open` (`líneas 171-180`):
       - Rechazar modos desconocidos (`cfg->mode != WSRC_TRACES && cfg->mode != WSRC_STORE -> return -1`).
       - En `WSRC_STORE`, exigir `w->store_root[0] != '\0'` y comprobar `if (wstore_open(&w->store, w->store_root, NULL) != 0) { free(w); return -1; }`.
     - En `trace_index` (`líneas 56-60`): usar `off_t offset = ftello(w->traces);` / `fseeko`, y validar `head.samprate > 0.0 && isfinite(head.samprate) && isfinite(head.starttime)` antes de indexar (evita división por cero en `1.0 / e->rate`). Guardar `int64_t offset` en `WsTraceEnt`.
     - En `trace_get` (`líneas 104-127`):
       - Usar `pread(fileno(w->traces), buf, ...)` en lugar de `fseek` + `fread`, haciendo `WaveSource` **thread-safe en ambos modos** (`WSRC_TRACES` y `WSRC_STORE`).
       - Si al terminar el bucle `out->n == 0`, ejecutar `free(out->x); out->x = NULL;` antes de `return -1;` para eliminar la fuga de memoria.
  2. **`wstore_mkdir_p` (`wstore_io.c:116-132`):**
     - Comprobar truncado de `snprintf`:
       ```c
       int r = snprintf(tmp, sizeof(tmp), "%s", path);
       if (r <= 0 || (size_t)r >= sizeof(tmp)) return -1;
       ```
  3. **Wrappers `wstore_pread_full` / `wstore_pwrite_full` y `_Static_assert` (`wstore_internal.h`, `wstore_io.c`, `wstore_index.c`):**
     - Añadir en `wstore_internal.h`:
       ```c
       _Static_assert(sizeof(WStoreIdxHdr) == WSTORE_IDX_HDR_SIZE, "WStoreIdxHdr layout");
       _Static_assert(sizeof(WStoreIdxEnt) == WSTORE_IDX_ENT_SIZE, "WStoreIdxEnt layout");
       ```
     - Implementar `wstore_pread_full(int fd, void *buf, size_t n, off_t off)` y `wstore_pwrite_full(int fd, const void *buf, size_t n, off_t off)` que reintenten si `errno == EINTR` y completen lecturas/escrituras parciales, usándolos en `wstore_io.c` y `wstore_index.c`.
  4. **Opciones reservadas (`ReorderMs`, `WStoreOpts`):**
     - Documentar explícitamente en `wstore_config.h` y `README.md` que `ReorderMs` es una clave reservada sin efecto actual (el desorden ya se absorbe marcando `~WSTORE_IDX_FLAG_SORTED` en el `.idx` y ordenando en `wstore_get`).

---

## 4. Plan de Implementación Paso a Paso (Ordenado en Fases Atómicas)

Para que cualquier agente pueda ejecutar estas reparaciones sin romper compilación ni invariantes, aplicar los cambios exactamente en estas **5 fases secuenciales**, ejecutando `make -C ew_gui_tools/wavestore check` al final de cada fase:

### Fase 1: Núcleo de I/O, validación de nombres/cabeceras y endianness (**H1, H3, H6, H10 parcial**)
1. En `wstore_internal.h`:
   - Añadir los `_Static_assert` de `WStoreIdxHdr` y `WStoreIdxEnt`.
   - Declarar `wstore_pread_full`, `wstore_pwrite_full`, `wstore_parse_seg_name`, `wstore_header_valid`, `wstore_norm_scnl_n`, `wstore_datatype_esz` y `wstore_normalize_packet`.
2. En `wstore_io.c`:
   - Implementar `wstore_pread_full` / `wstore_pwrite_full` y usarlos en `wstore_read_record` y `wstore_index.c`.
   - Implementar `wstore_parse_seg_name` y actualizar `wstore_seg_overlaps`.
   - Implementar `wstore_header_valid` y endurecer `wstore_day_of` + `wstore_mkdir_p`.
   - Implementar `wstore_norm_scnl_n` y usarla en `wstore_scnl_dir`.
   - Implementar soporte real de endianness (`"s4"`, `"s2"`, `"i4"`, `"i2"`) en `wstore_normalize_packet` y `wstore_normalize_samples`.
3. Actualizar `wstore_prune_ex` (`wstore.c`), `wstore_query.c` y `wstore_import.c` para usar `wstore_parse_seg_name`, `wstore_norm_scnl_n` y `wstore_datatype_esz` / `wstore_normalize_packet`.
4. Añadir casos unitarios en `test_wstore.c` para:
   - rechazo de `.idx` y fechas imposibles en `wstore_seg_overlaps` (incluyendo 40 registros de `nsamp = 51`),
   - paquetes big-endian `"s4"` y `"s2"`,
   - rechazo de `NaN`/`Inf`/`samprate <= 0` y `endtime` correcto con `nsamp == 1`.

### Fase 2: Atomicidad del escritor y reconstrucción segura del índice (**H5**)
1. En `wstore_index.c`:
   - Validar `wstore_header_valid(&head)` en `wstore_index_rebuild`.
   - Truncar cualquier cola parcial del `.ws` (`off < st.st_size`) y escribir el `.idx` mediante fichero temporal `<idx_path>.tmp.<pid>` + `fdatasync` + `rename()` atómico.
2. En `wstore_writer.{h,c}`:
   - Añadir camino directo para segmento nuevo vacío (`seg_size == 0` e `.idx` de `0` B).
   - Validar en `open_segment` que `ist.st_size` y `w->seg_size` coincidan con la última entrada del `.idx`; si no, disparar `wstore_index_rebuild`.
   - Hacer `wstore_writer_append` transaccional (actualizar `w->seg_size`, `w->count`, `w->flags`, `w->last_start` sólo al final; `ftruncate` a `off` ante fallo) y sincronizar `w->idx_fd` en `wstore_writer_flush`.
   - Añadir `wstore_writer_suspend(WStoreWriter *w)` para soporte de LRU de descriptores.
3. Añadir test de recuperación tras cola truncada en `test_wstore.c`.

### Fase 3: Ingester concurrente, exclusividad SCNL, FDs, cota de cola y heartbeat (**H2, H4, H7**)
1. En `wstore_ingest.c`:
   - Normalizar `TRACE2_HEADER` con `wstore_norm_scnl_n` al inicio de `wstore_ingest_feed` antes de filtrar y de calcular `scnl_hash` / `shard_writer`.
   - Añadir cota `WSTORE_MAX_SHARD_QUEUE` por shard, proteger `s->dropped` sin *data race*, y quitar `usleep(1000)` de `wstore_ingest_flush`.
   - Añadir subida de `RLIMIT_NOFILE` + LRU de `WStoreWriter` abiertos por shard (`wstore_writer_suspend` cuando un shard supere `WSTORE_MAX_OPEN_PER_SHARD`).
   - En `wstore_ingest_run_ring`: drenar inicio con `!= GET_NONE`, procesar `GET_OK | GET_MISS | GET_NOTRACK`, validar `size` con `wstore_normalize_packet`, enviar `TYPE_HEARTBEAT` cada `heartbeat_int` s y loguear incrementos de `dropped` y `GET_TOOBIG`/`GET_MISS` **exclusivamente desde el hilo principal**.
2. Añadir tests en `test_ingest.c`:
   - mezcla de `loc = ""` y `loc = "--"` sobre 4 shards,
   - apertura de > 300 canales con tope bajo de writers abiertos por shard (`LRU`),
   - cota de descartes (`dropped`) sin *data race*.

### Fase 4: Optimización y robustez de lectura y exportación (**H8, H9, H10 resto**)
1. En `wstore.c` (`wstore_get`):
   - Tabla `WSegRef`, `WMatch` compacto (48 B), lectura en bloque del `.idx`, desempate determinista en `cmp_match`, validación `t0 <= t1` y tope `WSTORE_MAX_GET_SAMPLES`, caché del `fd` abierto por segmento y copia rápida con `memcpy` cuando `samprate` coincide.
2. En `wstore_export.c`:
   - Ordenar entradas antes de exportar y verificar todos los `fwrite`/`fflush`/`fclose`.
3. En `wavesource.c`:
   - Validar apertura de `WSRC_STORE` y modos inválidos, cambiar `trace_get` a `pread` y liberar `out->x` si `out->n == 0`.
4. Añadir test de solapes con igual `starttime`, cruce de medianoche en `test/test_convert.sh` y errores de apertura en `test_wavesource.c`.

### Fase 5: Verificación integral
Ejecutar en entorno WSL/Linux con variables de EarthWorm cargadas:

```bash
source ./ew8_unix.sh
make -C ew_gui_tools/wavestore clean
make -C ew_gui_tools/wavestore check
```

Criterios de aceptación final:
- `0` warnings de compilación con `-Wall -Wextra`.
- Todos los binarios de `TESTS` (`test_wstore`, `test_wstore_concurrent`, `test_ingest`, `test_wavesource`, `test_filter`, `test_config`, `test_prune`) en `OK`.
- `test_source_invariants.sh` en `OK` (garantiza log propio y ausencia total de `logit` fuera del hilo principal).
- `test/test_convert.sh` en `OK` (incluyendo comparación byte-idéntica `cmp` y cruce de medianoche).
