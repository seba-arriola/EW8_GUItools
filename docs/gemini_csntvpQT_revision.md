# Auditoría Técnica y Plan de Reparación — `csntvpQT`

Módulo auditado: `ew_gui_tools/csntvpQT/` (y sus unidades puras compiladas in situ desde `../common/src/{ewgui_wave,ewgui_dsp,ewgui_ring}.c` y `../csntvp/csntvp_util.c`)  
Alcance: ingesta de trazas en tiempo real (`TYPE_TRACEBUF2`), indexación del buffer circular, pipeline DSP y cálculo de envolventes para despliegue, renderizado Cairo/BGRA, filtros causales, gestión de estaciones (`Clean view` / `Reload` / `Stations per screen`), sistema de colores y `Dark mode`, picado manual e ingesta de picks (`TYPE_PICK_SCNL`), reloj de ventana/HOLD/replay y robustez general.

---

## 0. Reglas e Invariantes de Arquitectura (Lectura Obligatoria para el Agente Implementador)

Antes de modificar cualquier línea de código, el agente que implemente este plan **debe respetar estrictamente estos invariantes** (verificados automáticamente por `make -C ew_gui_tools/csntvpQT check`):

1. **Frontera estricta C / C++ (`c/tvq_capi.h`)** (`tests/test_ui_invariants.sh` §1–§2):
   - Los archivos en `ui/` **sólo** pueden incluir `<Qt...>`, cabeceras estándar de C++, `ewguiqt/*` y `tvq_capi.h`. **Prohibido** incluir cabeceras de EarthWorm, Cairo, GTK, `libpq` o `sys/shm.h` en `ui/`.
   - Los archivos en `c/` **no** pueden incluir nada de Qt (`<Q...>`, `QString`, `QWidget`, etc.).
   - `c/tvq_capi.h` **sólo** puede tener `#include` de `<stddef.h>`, `<stdio.h>` y `<time.h>` (`test_ui_invariants.sh` línea 39 falla si se añade `<stdint.h>` o cualquier otra cabecera en `tvq_capi.h`!). Usa tipos C estándar (`int`, `long`, `long long`, `double`) en `tvq_capi.h`; `<stdint.h>` va en `c/tvq_internal.h`.
2. **Prohibición de términos de color por componente (`test_ui_invariants.sh` §10)**:
   - **TRAMPA CRÍTICA**: `test_ui_invariants.sh` ejecuta un `grep` que **hace fallar el test** si aparece cualquiera de estas cadenas (incluso dentro de un comentario C/C++ o test) en `c/`, `ui/`, `tests/`, `README.md`, `AGENTS.md` o `csntvpqt.d`:
     `\b[zZnNeE]Color\b`, `TVQ_COLOUR_(Z|N|E)`, `tvq_colour_for_chan`, `Component [ZNE]`, `Z/N/E` o `z/n/e`.
   - **Jamás escribas `Z/N/E` o `z/n/e` en comentarios ni mensajes dentro de `ew_gui_tools/csntvpQT/`** (escribe `"las 3 componentes"` o `"HHZ, HHN y HHE"`).
3. **Sin desplegables propios ni `QSettings` en `ui/` (`test_ui_invariants.sh` §5)**:
   - Prohibido usar `QComboBox`, `QMenuButton`, `GtkDropDown` (bug WSLg #1299) o `QSettings`.
4. **Paridad estricta de `csntvpqt.d` con `csntvp.d` (`test_ui_invariants.sh` §6 y `test_integration.sh`)**:
   - `run_working_v8/params/csntvpqt.d` **sólo** puede diferir de `csntvp.d` en `MyModuleId`. No agregues claves nuevas a `csntvpqt.d` salvo que se documenten y añadan idénticas a `csntvp.d`.
5. **Contratos numéricos fijados por los tests existentes**:
   - `TVQ_PANEL_WIDTH` debe mantenerse en **`90`** (`tests/test_core.c:59,63` calcula `210.0 / 310.0` asumiendo `400 - 90 = 310`).
   - La barra de menús (`QMenuBar`) debe conservar **exactamente 6 menús** (`^menu=6` en `tests/test_ui.sh:63`) y el menú `Colours` **exactamente las 6 acciones** `Waveforms|Background|Font|Separator|P picks|S picks` (`tests/test_ui.sh:104-106`).
   - `minimumSizeHint()` de la ventana debe mantenerse **`<= 700x800`** (`tests/test_ui.sh:67-73`, evita Error 71 en WSLg).
   - `tvq_core_sample(c, row, abs_idx, &v)` usa `abs_idx = llround(t * rate)` (para `t = 1000.0, rate = 100.0` ⇒ `100000LL`, verificado en `tests/test_trace.c:35-49`).
   - Si se modifican archivos compartidos (`../common/src/ewgui_wave.c`, `../common/src/ewgui_dsp.c`, `../csntvp/csntvp_util.c`), mantener intactas sus firmas públicas en `.h` y correr también los tests de `common` y `csntvp`.

---

## 1. Diagnóstico de la Captura Adjunta (Spikes, Bloques Negros y Trazas Aplastadas)

Al inspeccionar la imagen adjunta junto con el código de ingesta (`c/tvq_trace.c`) y el pipeline de despliegue (`c/tvq_env.c` → `common/src/ewgui_wave.c` → `common/src/ewgui_dsp.c` → `c/tvq_paint.c`), se observa un hecho clave:

- El módulo automático `pickS` (que lee el **mismo** anillo `SLINK_RING`) detectó y marcó correctamente el arribo `S(A)` del sismo con moveout coherente en `PB09`, `PB01`, `PB03`, `PB02`, `TA03`, `PB08`, `HMBCX` y `PB23`.
- Sin embargo, mientras `PB16`, `AP01`, `PB08`, `TA02`, `PB01`, `PB02` y `PB03` se ven limpias, otras estaciones presentan **tres familias de artefactos severos de ingesta/despliegue**:
  1. **Bloques rectangulares negros sólidos unilaterales sobre línea plana** (`TA01 HHZ C1`, `TA03 HHZ C1` hacia arriba; `PATCX HHZ CX` hacia abajo, donde en `TA03` el sismo real bajo `S(A)` desaparece convertido en una línea recta plana).
  2. **Pulsos / spikes tipo "aleta" o transitorios bipolares intercalados con segmentos horizontales perfectamente planos** (`PB18`, `PB12`, `AP02`, `PSGCX`, `HMBCX`, `PB20`, `PB09`).
  3. **Un spike/glitch puntual aislado que aplasta 6 minutos de señal real a una línea plana de 2 px** (`PB23 HHZ CX`, donde apenas sobrevive la onda S junto a `S(A)` porque un spike al ~65 % de la ventana infló `env_max_abs`).
  4. **Etiquetas cortadas y solapadas**: en el panel izquierdo `PSGCX HHZ CX`, `HMBCX HHZ CX` y `PATCX HHZ CX` tienen la `X` final recortada; en `TA01` dos etiquetas `S(A)` se pisan entre sí; y en `PB08`/`PB01`/`PB02`/`PB03` el texto negro `S(A)` se funde con la onda negra.

Estos síntomas provienen de la combinación exacta de **C1 + C2 + C3 + A1** detallados a continuación.

---

## 2. Resumen Ejecutivo de Hallazgos

| ID | Severidad | Categoría | Resumen del hallazgo | Archivos afectados |
|---|---|---|---|---|
| **C1** | Crítica | Ingesta / SCNL | `tvq_core_ingest_trace` empareja sólo `(sta, chan)` ignorando `net` y `loc` (mezcla distintos `LOC` con diferente DC/tasa en el mismo buffer circular) y hace `strcmp` sin acotar sobre campos fijos de `TRACE2_HEADER`. | `c/tvq_trace.c` |
| **C2** | Crítica | DSP / Despliegue | `ewgui_trace_envelope` interpola rectas sobre **todos** los gaps sin límite de duración (dibujando líneas planas falsas en cortes de minutos y sesgando la media DC), y `biquad_causal` resetea su estado a `0` tras cada gap generando **spikes artificiales de respuesta al escalón** en cada reanudación. | `../common/src/ewgui_wave.c`, `../common/src/ewgui_dsp.c` |
| **C3** | Crítica | Buffer circular / Tiempo | Off-by-one en `last_abs` **borra con `TVQ_GAP` la última muestra válida de cada paquete contiguo**; `(int64_t)(t * rate)` trunca sin `llround` dejando huecos/basura de hace 120 min; y mutar `s->rate` en cada paquete desplaza índices miles de muestras ante micro-jitter de `samprate` (Blockette 100). | `c/tvq_trace.c`, `../common/src/ewgui_wave.c` |
| **C4** | Crítica | Endianness / EW | `read_sample_at` lee `"s2"`, `"s4"`, `"t4"` (big-endian) con `memcpy` crudo sin llamar a `WaveMsg2MakeLocal()`, descartando paquetes o generando spikes de $\pm 2\times 10^9$ cuentas. | `c/tvq_trace.c` |
| **C5** | Crítica | Memoria / Hilos | **Use-after-free / puntero colgante** en `csntvp_pick_parse`: `otz = getenv("TZ")` queda invalidado o sobreescrito por `setenv("TZ", "GMT", 1)`, además de corromper `environ` sin locks frente a hilos internos de Qt6. | `../csntvp/csntvp_util.c` |
| **A1** | Alta | Escala / Render | `env_max_abs` usa el máximo absoluto crudo de toda la ventana: **1 sola muestra con glitch** aplasta 6 minutos de sismo real a una línea plana de 2 px (`PB23`); además hay micro-cortes verticales entre columnas a `< 1` muestra/px. | `../common/src/ewgui_wave.c`, `c/tvq_paint.c` |
| **A2** | Alta | Caché / HOLD & STALE | Redimensionar la ventana durante `STALE DATA` **hace desaparecer todas las trazas** (`tvq_env_update` ignora `env_w != width`); y en `HOLD` los paquetes tardíos que llegan para la ventana congelada nunca refrescan la pantalla. | `c/tvq_env.c`, `c/tvq_trace.c`, `../common/include/ewgui/wave.h` |
| **A3** | Alta | Reloj / Replay / HOLD | `tvq_core_ingest_trace` nunca actualiza `c->latest_t` (dejando muerto el reloj de playback `> 24 h`); y activar `HOLD` antes del primer tick fija `hold_t = 0.0`, permitiendo inyectar picks con fecha **1969/1970** en `PICK_RING`. | `c/tvq_trace.c`, `c/tvq_core.c`, `c/tvq_pick.c` |
| **A4** | Alta | Picado P/S | `PickReplaceWindow` (15 s) borra picks **de la otra fase** (picar `S` en un sismo local con $S-P < 15\text{ s}$ destruye el pick `P`); fallo silencioso si `ewgui_ring_put != PUT_OK`; `break` prematuro en estaciones multicomponente; y etiquetas `S(A)` ilegibles/solapadas sobre traza negra. | `c/tvq_pick.c`, `c/tvq_paint.c`, `tests/test_pick.c` |
| **M1** | Media-Alta | Estaciones / Scroll | `StaFile` relativo falla si `csntvpQT` no se lanza desde `$EW_PARAMS`; cambiar `Stations per screen` o `Clean view` desancla la estación visible en el scroll; lienzo mudo con `0` estaciones; y falta modo no destructivo para ocultar estaciones sin datos sin perder 120 min de buffer. | `c/tvq_sta.c`, `c/tvq_config.c`, `c/tvq_core.c`, `c/tvq_paint.c`, `ui/tvq_mainwindow.cxx` |
| **M2** | Media | Colores / Dark mode | `Dark mode` arranca desincronizado si el tema inicial es oscuro; panel izquierdo y eje UTC ignoran colores personalizados dejando texto invisible; cursor armado `S` queda negro invisible en `Dark mode`; y configuración de color va a `stdout` sin `fflush` en vez del log. | `ui/tvq_mainwindow.cxx`, `c/tvq_paint.c`, `c/tvq_axis.c` |
| **M3** | Media | Filtros / UX | Filtro con corte $\ge$ Nyquist inventa un pasa-banda falso (`0.475·nyq .. 0.95·nyq`); `tvq_core_set_filter` no valida `f1 < f2` en BP; y la barra superior no indica qué filtro está activo al picar. | `../common/src/ewgui_wave.c`, `c/tvq_core.c`, `ui/tvq_mainwindow.cxx` |
| **B1** | Baja-Media | Layout / Diagnóstico | Recorte de códigos de 5 letras en panel izquierdo (`PSGCX`, `HMBCX`, `PATCX` en captura); colisión de horas en eje UTC estrecho + truncamiento de `t_right`; y pérdidas `GET_MISS`/`GET_TOOBIG` silenciadas sin log. | `c/tvq_paint.c`, `c/tvq_axis.c`, `c/tvq_core.c` |

---

## 3. Catálogo Detallado de Hallazgos y Cómo Repararlos

---

### [C1] Mezcla de flujos por emparejamiento incompleto `(sta, chan)` sin `net`/`loc` y lectura no acotada de `TRACE2_HEADER`

- **Archivo y líneas**: `ew_gui_tools/csntvpQT/c/tvq_trace.c:100-112`
- **Detalle del síntoma**:
  1. `StaFile` (`stations_to_view.sta`) configura SCNL explícito (`TA01 HHZ C1 --`, `PB18 HHZ CX --`, `PAYG HHZ IU 10`, `SPB HHZ G 00`), pero `tvq_core_ingest_trace()` busca la pista comparando **únicamente** `sta` y `chan`:
     ```c
     for (int i = 0; i < c->n_sta; i++) {
         if (strcmp(c->sta[i].sta, h.sta) == 0 &&
             strcmp(c->sta[i].chan, h.chan) == 0) {
             s = &c->sta[i];
             break;
         }
     }
     ```
  2. Cuando en `SLINK_RING` una estación transmite más de un `LOC` para `HHZ` (ej. `--` y `00`/`01`/`10`, habitual en estaciones multiparamétricas/pozo de `CX` y `C1`), **ambos flujos escriben en el mismo buffer circular `s->circ`**.
     - Como cada sensor/canal de digitalizador tiene su propio **offset DC** (diferencias típicas de $10^4$ a $10^6$ cuentas), al intercalarse paquetes o muestras de ambos `LOC`:
       - En **Raw**: la traza salta continuamente entre `DC_1` y `DC_2`, dibujando **bloques rectangulares negros sólidos** desde la línea base hasta el tope superior o inferior (`TA01`, `TA03`, `PATCX`). Ese salto infla `env_max_abs` entre $100\times$ y $1000\times$, aplastando el sismo real ($\pm 500$ cuentas) a una línea recta de 2 px (por eso bajo `S(A)` en `TA03` sólo se ve una recta horizontal).
       - En **Filtrado (`HP`/`BP`)**: cada frontera entre paquetes de distinto `LOC` introduce un escalón de $10^5$ cuentas en el filtro IIR causal, produciendo **spikes periódicos** cada pocos segundos (`PB18`, `PB12`, `PSGCX`, `HMBCX`, `PB09`).
       - Si además los dos `LOC` difieren en `samprate`, `ensure_buffer()` realoca y **borra a `TVQ_GAP` las 2 horas de buffer en cada paquete alternado**.
  3. Además, si `StaFile` lista deliberadamente dos `LOC` de la misma `(sta, chan)`, el `break` deja la segunda fila permanentemente sin datos.
  4. `strcmp(c->sta[i].sta, h.sta)` asume que `h.sta[7]`, `h.chan[4]`, `h.net[9]`, `h.loc[3]` traen siempre `'\0'` dentro del arreglo fijo; un paquete corrupto sin terminador NUL provoca lectura fuera de límites de `h`.
- **Cómo se repara**:
  1. En `c/tvq_trace.c`, extraer `sta`, `chan`, `net`, `loc` de `TRACE2_HEADER` con copia acotada por `sizeof` garantizando `'\0'`:
     ```c
     static void extract_hdr_str(char *dst, size_t dst_sz, const char *src, size_t src_max)
     {
         size_t n = 0;
         while (n < src_max && src[n] != '\0' && src[n] != ' ')
             n++;
         if (n >= dst_sz)
             n = dst_sz - 1;
         memcpy(dst, src, n);
         dst[n] = '\0';
     }

     static int loc_is_null(const char *loc)
     {
         return (!loc || loc[0] == '\0' || strcmp(loc, "--") == 0 ||
                 strcmp(loc, "  ") == 0);
     }

     static int loc_matches(const char *a, const char *b)
     {
         if (loc_is_null(a) && loc_is_null(b))
             return 1;
         return (a && b && strcmp(a, b) == 0);
     }
     ```
  2. Emparejar por **SCNL completo** (`sta`, `chan`, `net`, `loc_matches`), y procesar todas las filas coincidentes (por si el operador puso la misma pista dos veces en `StaFile`) en una función auxiliar `ingest_into_station(TvqCore *c, TvqStation *s, ...)`:
     ```c
     if (strcmp(c->sta[i].sta, sta) == 0 &&
         strcmp(c->sta[i].chan, chan) == 0 &&
         strcmp(c->sta[i].net, net) == 0 &&
         loc_matches(c->sta[i].loc, loc)) {
         matched += ingest_into_station(c, &c->sta[i], ...);
     }
     ```

---

### [C2] Interpolación artificial de *todos* los gaps, spikes IIR por escalón tras huecos y sesgo de DC en `ewgui_trace_envelope` y `biquad_causal`

- **Archivos y líneas**:
  - `ew_gui_tools/common/src/ewgui_wave.c:218-281, 297-305, 340-353`
  - `ew_gui_tools/common/src/ewgui_dsp.c:70-96`
- **Detalle del síntoma**:
  1. **Líneas rectas falsas ocultando cortes de telemetría**: En `ewgui_trace_envelope()` (`ewgui_wave.c:225-258`), un bucle heredado del viejo prototipo rellena con `first_valid` todo el inicio sin datos, con una **recta interpolada cualquier hueco interno sin importar si dura 30 segundos o 10 minutos**, y con `last_valid` toda la cola sin datos. Esto **destruye todos los marcadores `INT_MAX`** de `trace_buf` (volviendo código muerto las comprobaciones `if (trace_buf[k] == INT_MAX) continue;` en las líneas 299 y 344). En estaciones con telemetría intermitente (`PB18`, `PB12`, `AP02`, `PSGCX`, `PB23`, `HMBCX`, `PB20`, `PB09`), los cortes de decenas de segundos se dibujan como una **línea horizontal negra continua**, engañando al operador al aparentar señal plana activa donde en realidad no llegaron paquetes.
  2. **Media DC sesgada**: `ewgui_wave.c:262-265` calcula `sum / num_samps` incluyendo hasta 30 s de `pad_secs` rellenados artificialmente y minutos enteros de rectas sintéticas o colas retenidas en `last_valid` (que puede haber quedado clavado en la cresta de un sismo o un glitch), desplazando verticalmente toda la traza.
  3. **Spikes artificiales al filtrar tramos con huecos o deriva DC**:
     - Con la rampa actual: cada cambio brusco de pendiente entre una rampa sintética larga y el inicio/fin de un paquete real excita oscilaciones transitorias (spikes) en el filtro Butterworth causal de orden 4.
     - Y al preservar correctamente `INT_MAX` en gaps reales ($\ge 0.5\text{ s}$), mira lo que hace `biquad_causal()` en `ewgui_dsp.c:70-96`:
       ```c
       static void biquad_causal(int32_t *data, size_t n, const EwBiquad *q, int is_lp)
       {
           double x1 = (double)data[0], x2 = (double)data[0];
           double y1 = 0.0, y2 = 0.0;
           ...
           for (size_t i = 0; i < n; i++) {
               if (data[i] == INT_MAX) {
                   x1 = x2 = 0.0;
                   y1 = y2 = 0.0;
                   continue;
               }
       ```
       Tras cualquier gap (`INT_MAX`), el filtro queda con estado `x1 = x2 = y1 = y2 = 0.0`. Cuando entra la primera muestra válida `x0` del siguiente paquete —cuyo offset DC local tras un demean global de 6 minutos difiere fácilmente en varios miles de cuentas por deriva térmica del sensor—, el biquad causal recibe un **escalón instantáneo `0 -> x0`** y dispara un **spike gigante `y0 = b0 * x0`** con cola exponencial de $\sim 1/f_c$ segundos al comienzo de **cada** paquete tras un corte.
- **Cómo se repara**:
  1. **En `ew_gui_tools/common/src/ewgui_dsp.c:70-96` (`biquad_causal`)**: usar una bandera `need_init = 1` para sembrar el estado estacionario del biquad en la **primera muestra válida de cada segmento contiguo** (tanto al inicio `i = 0` si había `INT_MAX` iniciales como inmediatamente después de cualquier gap `INT_MAX`):
     ```c
     static void biquad_causal(int32_t *data, size_t n, const EwBiquad *q, int is_lp)
     {
         double x1 = 0.0, x2 = 0.0;
         double y1 = 0.0, y2 = 0.0;
         int need_init = 1;

         for (size_t i = 0; i < n; i++) {
             if (data[i] == INT_MAX) {
                 need_init = 1;
                 continue;
             }
             double x0 = (double)data[i];
             if (need_init) {
                 x1 = x0;
                 x2 = x0;
                 y1 = is_lp ? x0 : 0.0;
                 y2 = is_lp ? x0 : 0.0;
                 need_init = 0;
             }
             double y0 = q->b0*x0 + q->b1*x1 + q->b2*x2 - q->a1*y1 - q->a2*y2;
             if (!isfinite(y0)) {
                 need_init = 1;
                 data[i] = 0;
                 continue;
             }
             x2 = x1; x1 = x0;
             y2 = y1; y1 = y0;
             data[i] = clamp_i32(y0);
         }
     }
     ```
     *(Propiedad exacta: en HP Butterworth $b_0 + b_1 + b_2 = 0 \implies y_0 = 0$ para nivel constante $x_0$, eliminando al 100 % el spike de escalón DC tras cualquier gap; en LP Butterworth $b_0 + b_1 + b_2 = 1 + a_1 + a_2 \implies y_0 = x_0$ sin transitorio de carga).* Same fix para `ewgui_filter_wood_anderson()` (`ewgui_dsp.c:296`: sembrar `x1 = x2 = x0, y1 = y2 = 0.0` tras gap, ya que su numerador tiene ganancia DC cero $b_0 + b_1 + b_2 = 0$).
  2. **En `ew_gui_tools/common/src/ewgui_wave.c:225-266` (`ewgui_trace_envelope`)**:
     - Detectar `found_first` comprobando si existe al menos una muestra `!= INT_MAX` en `trace_buf[0 .. num_samps - 1]`.
     - Si `found_first`:
       - Llamar a `ewgui_interpolate_short_gaps(trace_buf, (size_t)num_samps, rate);` (interpola **sólo** micro-huecos $< 0.5\text{ s}$ —mínimo 10 muestras— flanqueados a ambos lados por muestras válidas; los huecos reales $\ge 0.5\text{ s}$ y las zonas antes del primer paquete o después de `last_abs_idx` permanecen como `INT_MAX` y **no se dibujan**, mostrando el corte real de telemetría en blanco).
       - Si `fp.filter_type != 0`, quitar la media DC **por cada segmento contiguo válido** (entre `INT_MAX`) antes de filtrar, o llamar a `ewgui_demean(trace_buf, (size_t)num_samps, trace_buf)` en modo Raw (`fp.filter_type == 0`) calculando la media **únicamente sobre las muestras válidas dentro de la ventana visible `[draw_start_idx, real_samps_end)`** (para que ni los `INT_MAX` ni los 30 s de `pad_secs` sesguen el centrado vertical de la vista Raw).

---

### [C3] Corrupción en fronteras de paquete (`last_abs` off-by-one), truncamiento `(int64_t)` sin redondeo e inestabilidad ante jitter de `samprate`

- **Archivos y líneas**:
  - `ew_gui_tools/csntvpQT/c/tvq_trace.c:58-89, 114-171`
  - `ew_gui_tools/common/src/ewgui_wave.c:191-192, 293, 334-335`
- **Detalle del síntoma**:
  Cuatro errores aritméticos degradan el buffer circular en tiempo real:
  1. **Off-by-one que borra con `TVQ_GAP` la última muestra de cada paquete contiguo** (`tvq_trace.c:134-149, 168`):
     - En `TRACE2_HEADER`, `h.endtime` es el tiempo de la **última muestra del paquete** (`starttime + (nsamp - 1)/rate`), **no** de la siguiente.
     - Al terminar el paquete 1, `s->last_abs = abs_end` guarda el índice inclusivo de esa última muestra.
     - Cuando llega el paquete 2 perfectamente contiguo (`abs_start == s->last_abs + 1`), la guarda `if (s->last_abs > 0 && abs_start > s->last_abs)` se cumple con `gap = 1`, y la iteración `g = 0` ejecuta `s->circ[TVQ_CIRC_IDX(s->last_abs + 0, ...)] = TVQ_GAP;`, **destruyendo la última muestra válida del paquete 1**.
  2. **Truncamiento `(int64_t)(t_samp * rate)` sin `llround` y recálculo flotante por muestra** (`tvq_trace.c:136, 164`):
     - A epoch actual ($t \approx 1.8 \times 10^9\text{ s}$) y $100\text{ Hz}$, `t * rate` es $\sim 1.8 \times 10^{11}$. En `double` IEEE-754 (53 bits de mantisa), `t_start + (double)k / rate` multiplicado por `rate` produce frecuentemente `N.999969`, que `(int64_t)` trunca a `N` en lugar de `N + 1`.
     - Dos muestras consecutivas `k - 1` y `k` pisan el mismo slot `N` dejando `N + 1` sin escribir. Si el paquete llegó fuera de orden (`abs_start <= s->last_abs`), el slot `N + 1` no fue limpiado a `TVQ_GAP` y conserva una muestra **de hace 120 minutos** con otro offset DC ⇒ **spike aislado de 1 muestra en mitad del paquete**.
  3. **Mutación de `s->rate = rate` en cada paquete (`ensure_buffer`, `tvq_trace.c:68-71`)**:
     - En registros miniSEED con Blockette 100 (donde la tasa instantánea viaja en `float` de 32 bits), `h.samprate` fluctúa ligeramente entre paquetes (p. ej. `100.0000076` vs `99.9999924`). Ambos redondean a `rate_int = 100`, así que `ensure_buffer` no realoca pero **sobreescribe `s->rate = rate`**.
     - Como el índice absoluto multiplica `t_start` ($1.8 \times 10^9\text{ s}$) por `rate`, esa variación de $1.5 \times 10^{-5}\text{ Hz}$ desplaza `abs_start` en **$\pm 27\,000$ muestras ($\pm 4.5$ minutos)** entre un paquete y el siguiente, regando islas de 5 s rodeadas de `TVQ_GAP` por todo el buffer y moviendo la ventana leída por `ewgui_trace_envelope`.
  4. **Falta de validación de timestamps corruptos**: un único paquete con `starttime` no finito, negativo o con salto espurio de reloj al futuro lejano empuja `s->last_abs` al futuro y deshabilita permanentemente el relleno de huecos y `real_samps_end`.
- **Cómo se repara**:
  1. **Estabilizar `s->rate` en `ensure_buffer()` (`c/tvq_trace.c:58-89`)**:
     - Normalizar tasas cuasi-enteras: `double snapped = (fabs(rate - (double)rate_int) < 1e-2) ? (double)rate_int : rate;`.
     - Si el buffer ya existe (`s->circ && s->circ_size == want`) y `fabs(snapped - s->rate) <= 1e-3 * s->rate`, **no mutar `s->rate`** (conservar exactamente el `s->rate` con el que se indexó el buffer). Si la tasa cambió de verdad ($> 0.1\%$), reiniciar el buffer a `TVQ_GAP`, `s->has_data = 0`, `s->last_abs = 0` y fijar `s->rate = snapped`.
  2. **Indexación entera por paquete con `llround` y relleno de huecos desde `s->last_abs + 1` (`c/tvq_trace.c:134-171`)**:
     ```c
     if (!isfinite(h.starttime) || h.starttime <= 0.0 || !isfinite(h.samprate))
         return 0;
     /* Rechazar saltos de reloj absurdos al futuro (> 60 s sobre reloj local si ya habia datos en tiempo real) */
     const double now_wall = tvq_now_epoch();
     if (h.starttime > now_wall + 60.0)
         return 0;

     abs_start = (int64_t)llround(t_start * s->rate);
     abs_end   = abs_start + (int64_t)nsamp - 1;

     if (s->has_data && abs_start > s->last_abs + 1) {
         int64_t gap = abs_start - (s->last_abs + 1);
         int64_t fill_start = s->last_abs + 1;
         if (gap > s->circ_size) {
             fill_start = abs_start - s->circ_size;
             gap = s->circ_size;
         }
         for (int64_t g = 0; g < gap; g++) {
             int idx = TVQ_CIRC_IDX(fill_start + g, s->circ_size);
             s->circ[idx] = TVQ_GAP;
         }
         if (s->cache.proc_valid && (abs_start - 1) >= s->cache.proc_abs_start)
             s->cache.proc_valid = 0;
     }

     for (int k = 0; k < nsamp; k++) {
         int32_t x;
         if (read_sample_at(datatype, pdata, k, &x) != 0) { ... }
         if (x == TVQ_GAP)
             x = TVQ_GAP - 1; /* evitar que una muestra saturada a INT32_MAX se interprete como hueco */
         int idx = TVQ_CIRC_IDX(abs_start + (int64_t)k, s->circ_size);
         s->circ[idx] = x;
     }

     if (!s->has_data || abs_end > s->last_abs)
         s->last_abs = abs_end;
     ```
     *(Nota: proteger también `if (x == TVQ_GAP) x = TVQ_GAP - 1;` evita que una muestra real en saturación `INT32_MAX` sea confundida con un gap. Y `llround(1000.0 * 100.0) == 100000LL` mantiene compatibilidad total con `tests/test_trace.c`).*
  3. **Usar `llround` en `ewgui_wave.c:191-192, 293, 334-335`**:
     ```c
     int64_t abs_start = (int64_t)llround(extract_start * rate);
     int64_t abs_end   = (int64_t)llround(t_end * rate);
     ```
     y `long p_local_start = (long)llround((px_t_start - extract_start) * rate);`.

---

### [C4] Falta de conversión de orden de bytes (`WaveMsg2MakeLocal`) para paquetes big-endian `"s2"`, `"s4"`, `"t4"`

- **Archivo y líneas**: `ew_gui_tools/csntvpQT/c/tvq_trace.c:25-49, 98-103`
- **Detalle del síntoma**:
  - `read_sample_at()` agrupa `"i2"` con `"s2"`, `"i4"` con `"s4"` y `"f4"` con `"t4"` haciendo el **mismo `memcpy` sin byte-swap**, y lee `h.nsamp`, `h.starttime` y `h.samprate` sin invocar `WaveMsg2MakeLocal()`.
  - En EarthWorm (`trace_buf.h` / `swap.h`), `"s2"`, `"s4"` y `"t4"` son formato **SUN/SPARC big-endian** (tanto cabecera como muestras). En Linux x86_64 (`_INTEL`), no convertirlos hace que `h.nsamp` invertido dé negativo (descartando silenciosamente toda la estación) o que las muestras big-endian leídas como little-endian salten entre $+2.13\times 10^9$ y $-2.14\times 10^9$ cada vez que el byte bajo cruza `0x7F -> 0x80`.
- **Cómo se repara**:
  - Nota importante de enlazado: `WaveMsg2MakeLocal()` vive en `ew_8.0/lib/swap.o` y **no** dentro de `libew_mt.a`. Para no alterar `EWLIBS`/`TEST_LIBS` del `Makefile` ni asignar memoria temporal para el payload, implementar en `c/tvq_trace.c` el byte-swap nativo sin copias (`bswap16_u`, `bswap32_u`, `bswap64_u` condicionados a endianness del host vs prefijo `'s'`/`'t'` vs `'i'`/`'f'`), invirtiendo los 5 campos numéricos de la copia en stack de `TRACE2_HEADER` (`pinno`, `nsamp`, `starttime`, `endtime`, `samprate`) y cada muestra al vuelo en `read_sample_at()` (soportando además `"f8"`/`"t8"`).

---

### [C5] Use-After-Free / Corrupción de `TZ` y carrera de hilos en `csntvp_pick_parse`

- **Archivo y líneas**: `ew_gui_tools/csntvp/csntvp_util.c:47-53` (compilado directamente en `csntvpQT` vía `Makefile` `C_SIBLING := csntvp_util`)
- **Detalle del síntoma**:
  ```c
  char *otz = getenv("TZ");
  setenv("TZ", "GMT", 1);
  tzset();
  out->t = (double)mktime(&pt) + (psec - (int)psec);
  if (otz) setenv("TZ", otz, 1);
  else     unsetenv("TZ");
  tzset();
  ```
  1. **Use-After-Free / corrupción de memoria**: `getenv("TZ")` devuelve un puntero interno al arreglo `environ`. La llamada inmediata `setenv("TZ", "GMT", 1)` o bien **sobreescribe in-place** esa cadena con `"GMT"` (perdiendo para siempre la zona horaria original del proceso, p. ej. `"America/Santiago"`), o bien **hace `free()`** del bloque si realoca, dejando `otz` como **puntero colgante (dangling pointer)** que en la línea 51 se pasa a `setenv("TZ", otz, 1)` (comportamiento indefinido / crash de heap).
  2. **Condición de carrera en Qt6**: Qt6 mantiene hilos secundarios activos (XCB/Wayland, DBus, diálogos de archivo). Mutar `environ` con `setenv`/`unsetenv` hasta 500 veces por tick en `drain_picks()` sin sincronización provoca crashes aleatorios si cualquier hilo de Qt llama a `getenv()`, además de penalizar CPU con `tzset()`.
- **Cómo se repara**:
  - En `ew_gui_tools/csntvp/csntvp_util.c` (definiendo `#define _DEFAULT_SOURCE` antes de `#include <time.h>`), sustituir las líneas 46-53 por `timegm(&pt)`:
    ```c
    struct tm pt;
    memset(&pt, 0, sizeof(pt));
    pt.tm_year  = py - 1900;
    pt.tm_mon   = pmo - 1;
    pt.tm_mday  = pd;
    pt.tm_hour  = phh;
    pt.tm_min   = pmn;
    pt.tm_sec   = (int)psec;
    pt.tm_isdst = 0;

    time_t sec_utc = timegm(&pt);
    if (sec_utc == (time_t)-1 && py < 1970)
        return 0;
    out->t = (double)sec_utc + (psec - (double)(int)psec);
    ```
  - Validar ejecutando tanto `make -C ew_gui_tools/csntvpQT check` como `make -C ew_gui_tools/csntvp test`.

---

### [A1] Auto-escalado (`env_max_abs`) destruido por un único glitch aislado (`PB23`) y micro-cortes entre columnas

- **Archivos y líneas**:
  - `ew_gui_tools/common/src/ewgui_wave.c:290-356`
  - `ew_gui_tools/csntvpQT/c/tvq_paint.c:207-246`
- **Detalle del síntoma**:
  1. **Vulnerabilidad total a 1 muestra corrupta (`PB23 HHZ CX` en captura)**: `env_max_abs` toma el `max(|trace_buf[k]|)` absoluto sobre las ~36.000 muestras de los 6 minutos visibles. Un único glitch puntual de telemetría o pulso espurio de $10^6$ cuentas fija `auto_scale = (th * 0.425) / 1e6` durante **6 minutos completos**, aplastando tanto el ruido sísmico como los sismos reales ($\pm 500$ cuentas) a una línea horizontal de 2 px.
  2. **Fragmentación visual a baja densidad de muestras/píxel**: En `ewgui_wave.c:331-338`, cuando una ventana corta (1 min) y una estación de 20 Hz se pintan en pantalla ancha/HiDPI ($< 1$ muestra por columna física), `p_local_end == p_local_start` toma 1 sola muestra por columna y `tvq_paint.c` dibuja puntos aislados de 2 px sin trazo vertical entre `trace_buf[k]` y `trace_buf[k+1]`. Incluso con $> 1$ muestra/px, la frontera entre el último punto de `px` (`p_local_end - 1`) y el primero de `px + 1` (`p_local_end`) queda desconectada en pendientes rápidas.
- **Cómo se repara (preservando al 100 % `tests/test_norm.c`)**:
  1. **Continuidad entre columnas contiguas en `ewgui_wave.c:331-355`**:
     - Para cada columna `px`, tras barrer `local_k` en `[p_local_start, p_local_end)`, si `px_has` es 1, comprobar la muestra inmediatamente siguiente `p_local_end` (si `p_local_end < real_samps_end && trace_buf[p_local_end] != INT_MAX` y `trace_buf[p_local_end - 1] != INT_MAX`): expandir `p_min`/`p_max` hasta el punto medio `0.5 * (trace_buf[p_local_end - 1] + trace_buf[p_local_end])` (y análogamente hacia `p_local_start - 1` si es válido). Así las columnas contiguas se tocan siempre sin dejar huecos de aire verticales, y **nunca** unen a través de un `INT_MAX`.
     - Cuando `p_local_start == p_local_end` ($< 1$ muestra/px), interpolar linealmente el valor de la onda en `px_t_start` y `px_t_end` entre las dos muestras adyacentes `k0` y `k0 + 1` (sólo si ambas son `< real_samps_end` y `!= INT_MAX`), produciendo una línea continua suave en lugar de puntos desconectados.
  2. **Auto-escala robusta frente a spikes aislados en `ewgui_wave.c`**:
     - Calcular primero las columnas `env_min[px]` / `env_max[px]` / `env_has[px]`.
     - Para cada columna válida `env_has[px] == 1` (`N_valid` columnas), obtener su amplitud pico `col_amp = fmax(fabs(env_max[px]), fabs(env_min[px]))` y el máximo global `raw_max`.
     - Si `N_valid >= 64`: calcular el **percentil 98.5** (`p985`) de `col_amp` sobre las `N_valid` columnas (usando un arreglo temporal o `nth_element`/selección parcial de tamaño `width`, que es apenas ~1000–3000 doubles).
     - **Regla anti-glitch**:
       - En una senoide continua (`tests/test_norm.c`) o en un sismo real (cuya onda P+S+coda dura 10–60 s $\implies$ decenas o cientos de columnas), `raw_max / p985` está entre `1.0` y `~4.0`.
       - Sólo cuando **`p985 >= 1.0 && raw_max > 10.0 * p985`** (es decir, menos del 1.5 % de las columnas —un puñado de píxeles de un glitch puntual— tiene una amplitud más de **10 veces mayor** que el 98.5 % restante de la traza), fijar `c->env_max_abs = 2.5 * p985` en lugar de `raw_max`.
       - Como `tvq_paint.c:220-221` ya aplica `cairo_rectangle(..., TVQ_PANEL_WIDTH, y_top, area_w, th); cairo_clip(cr);`, el glitch aislado simplemente se recorta limpio en el borde de su propia pista sin invadir pistas vecinas, mientras el sismo real y el ruido de fondo recuperan su escala normal.
       - **Verificación con `tests/test_norm.c`**: en las senoides de `test_norm.c`, `raw_max / p985 ≈ 1.001 < 10.0`, por lo que `env_max_abs` vale exactamente `raw_max` y `N1`/`N2`/`N3` pasan sin variación alguna.

---

### [A2] Desaparición de ondas al redimensionar en `STALE DATA` y congelamiento de paquetes tardíos en `HOLD`

- **Archivos y líneas**:
  - `ew_gui_tools/csntvpQT/c/tvq_env.c:39-72`
  - `ew_gui_tools/csntvpQT/c/tvq_trace.c:148, 170`
  - `ew_gui_tools/common/include/ewgui/wave.h:30`
- **Detalle del síntoma**:
  1. **Pantalla en blanco al redimensionar en `STALE DATA`**:
     En `tvq_env_update()` (`c/tvq_env.c:54-71`):
     ```c
     if (force) {
         should = 1;
     } else if (c->hold) {
         if (c->env_w != width || !c->env_ok)
             should = 1;
     } else if (!(fabs(t_right - c->env_t_right) < 0.5 && c->stale)) {
         ...
         if ((now - c->env_wall) * 1000.0 >= interval_ms || c->env_w != width)
             should = 1;
     }
     ```
     Si dejan de entrar datos durante 10 s (`c->stale == 1` y `t_right == c->env_t_right`) y el usuario agranda/maximiza la ventana (`width` sube de `810` a `1800` px), `tvq_paint_traces()` llama a `tvq_env_update(c, env_w, 0)` (`force = 0`). Como `!c->hold` y `fabs(...) < 0.5 && c->stale` es **verdadero**, **no entra en ninguna rama** y no recalcula `env_w`. Acto seguido, `tvq_paint.c:207` comprueba `s->cache.env_width >= env_w` (`810 >= 1800` ⇒ **falso**) y **deja de dibujar absolutamente todas las trazas**.
  2. **Estaciones con latencia truncadas en `HOLD`**:
     Cuando el analista pulsa `HOLD` al ver llegar un sismo en las primeras estaciones, las estaciones remotas con 3–15 s de latencia SeedLink siguen entregando paquetes cuyo `starttime` cae dentro de la ventana congelada `[t_left, hold_t]`. `tvq_core_ingest_trace()` pone `s->cache.proc_valid = 0`, pero **no marca `c->env_ok = 0`**. En el siguiente tick, `tvq_env_update()` ve `c->hold == 1`, `c->env_w == width` y `c->env_ok == 1` y **no recalcula nada**: los arribos que llegaron 3 s después de pulsar `HOLD` jamás aparecen en pantalla.
  3. **Tipos inconsistentes en `EwTraceCache` (`wave.h:30`)**: `proc_abs_start` y `proc_abs_end` son `long` en vez de `int64_t` (desbordarían 32 bits en plataformas ILP32/LLP64).
- **Cómo se repara**:
  1. En `c/tvq_env.c:54-71`, evaluar cambio de ancho o invalidación **antes** de `hold` y `stale`:
     ```c
     if (force || !c->env_ok || c->env_w != width) {
         should = 1;
     } else if (!c->hold && !(fabs(t_right - c->env_t_right) < 0.5 && c->stale)) {
         double window_secs = (double)c->time_window_min * 60.0;
         double interval_ms = (window_secs / (double)width) * 1000.0;
         if (interval_ms < 500.0)  interval_ms = 500.0;
         if (interval_ms > 1500.0) interval_ms = 1500.0;
         if ((now - c->env_wall) * 1000.0 >= interval_ms)
             should = 1;
     }
     ```
  2. En `c/tvq_trace.c`, cada vez que un paquete entrante invalide `s->cache.proc_valid = 0` (porque solapa o rellena huecos dentro de `[s->cache.proc_abs_start, s->cache.proc_abs_end]`), añadir un flag en `TvqCore` (`c->env_dirty = 1;`). En `tvq_env_update()`, si `c->hold && c->env_dirty && (now - c->env_wall) >= 0.3`, activar `should = 1` y limpiar `c->env_dirty = 0`. Así en `HOLD` el tiempo sigue 100 % congelado (`hold_t` no se mueve, cumpliendo `tests/test_core.c:51`), pero los paquetes atrasados rellenan su hueco en vivo.
  3. En `ew_gui_tools/common/include/ewgui/wave.h:30`, cambiar `long proc_abs_start, proc_abs_end;` a `int64_t proc_abs_start, proc_abs_end;`.

---

### [A3] Reloj de playback histórico (`> 24 h`) muerto y riesgo de picks en año 1970 al pulsar `HOLD` temprano

- **Archivos y líneas**:
  - `ew_gui_tools/csntvpQT/c/tvq_trace.c:173-176`
  - `ew_gui_tools/csntvpQT/c/tvq_core.c:252-292, 323-342`
  - `ew_gui_tools/csntvpQT/c/tvq_pick.c:139-158`
- **Detalle del síntoma**:
  1. **Playback histórico (`tankplayer`) inoperante**: `update_clock()` (`tvq_core.c:273-287`) conserva la rama del GTK para seguir suavemente datos con más de 24 h de desfase (`TVQ_MAX_REALTIME_SKEW`), pero al portar `tvq_trace.c` **se omitió actualizar `c->latest_t`** con el tiempo de los paquetes recibidos (que en `csntvp_data.c:256-258` sí estaba). Como `c->latest_t` arranca en `0.0`, el primer `tvq_core_tick()` entra en `if (c->latest_t <= 0.0 ...)` y clava `c->latest_t = now - 2.0` para siempre; un replay histórico jamás muestra ondas en pantalla.
  2. **Picks en `1969-12-31` / `1970-01-01`**: Si el usuario pulsa `HOLD` antes de que corra el primer `update_clock()` válido (o con `c->smooth_t == 0.0`), `tvq_core_set_hold()` copia `c->hold_t = c->smooth_t` (`0.0`). `tvq_core_view_range()` devuelve `t_left = -360.0, t_right = 0.0`, y `tvq_core_place_pick()` acepta `t <= 0.0` e **inyecta un `TYPE_PICK_SCNL` del año 1969 en `PICK_RING`**.
- **Cómo se repara**:
  1. En `c/tvq_trace.c`, al final de `tvq_core_ingest_trace()` calcular `double pkt_end = t_start + (double)(nsamp - 1) / s->rate;`. Si `fabs(s->last_packet_wall - pkt_end) > TVQ_MAX_REALTIME_SKEW`:
     - Si `fabs(s->last_packet_wall - c->latest_t) <= TVQ_MAX_REALTIME_SKEW` (veníamos del reloj de pared inicial sin datos) o `pkt_end > c->latest_t`: fijar `c->latest_t = pkt_end;` (y si `c->smooth_t <= 0.0` o estaba en época de pared, `c->smooth_t = pkt_end; c->changed |= TVQ_CH_TIME;`).
     *(Nota: no quitar la guardia `if (h.starttime > now_wall + 60.0) return 0;` de C3 para el futuro; el replay histórico es siempre en el pasado `pkt_end < s->last_packet_wall - TVQ_MAX_REALTIME_SKEW`).*
  2. En `c/tvq_core.c:331` (`tvq_core_set_hold`):
     ```c
     if (on) {
         if (c->smooth_t <= 0.0)
             c->smooth_t = tvq_now_epoch() - 2.0;
         c->hold_t = c->smooth_t;
     }
     ```
  3. En `c/tvq_pick.c:144` (`tvq_core_place_pick`): rechazar tiempos inválidos añadiendo `if (!isfinite(t) || t <= 0.0) return 0;`.

---

### [A4] Picado P/S: `PickReplaceWindow` destruye la fase opuesta en sismos locales, fallo silencioso de anillo, multicomponente y etiquetas ilegibles

- **Archivos y líneas**:
  - `ew_gui_tools/csntvpQT/c/tvq_pick.c:45-62, 83-116, 139-192`
  - `ew_gui_tools/csntvpQT/c/tvq_paint.c:250-281`
  - `ew_gui_tools/csntvpQT/tests/test_pick.c:75-84`
- **Detalle del síntoma**:
  1. **`PickReplaceWindow` (default `15.0 s`) borra picks de la otra fase**:
     `tvq_pick_replace_near()` (`tvq_pick.c:45-62`) desactiva cualquier pick dentro de `±15 s` **sin comprobar su fase** (`P` vs `S`). En sismología local/regional cercana ($< 120\text{ km}$), $t_S - t_P$ es de **2 a 14 segundos** ($< 15\text{ s}$). Cuando el analista entra en `HOLD`, pica `P` en una estación y luego arma `S` y pica la onda `S` 8 segundos más tarde, **`tvq_pick_replace_near()` borra de la vista el pick `P` recién hecho** (o borra el `P(A)` automático al picar `S(M)`).
  2. **Éxito falso cuando falla `ewgui_ring_put()`**:
     En `tvq_core_place_pick()` (`tvq_pick.c:159-189`), primero se desactivan picks previos y se inserta el nuevo pick en `s->picks` (`tvq_pick_add`), y recién al final se intenta `ewgui_ring_put()`. Si `ewgui_ring_put() != PUT_OK`, sólo escribe en el log pero **deja el pick dibujado en pantalla y devuelve `1`**, haciendo creer al operador que `csnloc` recibió el pick.
  3. **Picks externos en estaciones multicomponente**:
     En `tvq_core_ingest_pick()` (`tvq_pick.c:104-112`), la búsqueda de estación hace `break` en la primera fila cuyo `sta` coincida. Si `StaFile` contiene `AAA HHZ`, `AAA HHN` y `AAA HHE`, un pick `S(A)` generado por `pickS` sobre `AAA.HHE` sólo aparece en `AAA HHZ` y **nunca en `AAA HHE`**.
  4. **Etiquetas `S(A)`/`P(A)` ilegibles sobre ondas negras y textos superpuestos** (visible en la captura adjunta en `TA01`, `PB08`, `PB01`, `PB02`, `PB03`):
     - Por defecto `sColor` y `waveformsColor` son ambos `#000000` (negro): `S(A)` se pinta en negro directamente encima de la coda negra de la onda S sin fondo ni halo.
     - Cuando hay dos picks cercanos en la misma pista (`TA01`), ambos textos se dibujan a la misma altura `y_top + font + 2` y se pisan volviéndose ilegibles.
- **Cómo se repara**:
  1. **Filtrar `tvq_pick_replace_near` por la misma fase**:
     - Cambiar firma interna en `c/tvq_internal.h` y `c/tvq_pick.c` a `void tvq_pick_replace_near(TvqCore *c, TvqStation *s, double t, double window, char phase);` y exigir `if (s->picks[i].phase != phase) continue;` antes de `fabs(s->picks[i].t - t) <= window`.
     - **ATENCIÓN CON `tests/test_pick.c:76-80`**: actualmente la línea 77 de `test_pick.c` coloca una `'S'` a 3 s de una `'P'` previa para probar `PickReplaceWindow` (`tvq_core_place_pick(c, 0, 1003.0, 'S')`). Al corregir este bug, actualizar `tests/test_pick.c:76-84` para que:
       - Verifique que una `'S'` a `1003.0` **convive** con la `'P'` en `1000.0` (`si.n_picks == 2`), y
       - Verifique que una segunda `'P'` en `1003.0` **sí reemplaza** a la `'P'` de `1000.0` dejando la `'S'` intacta (`si.n_picks == 2`), y otra `'S'` en `1005.0` reemplaza a la `'S'` de `1003.0` (`si.n_picks == 2`).
  2. **Orden transaccional en `tvq_core_place_pick()` (`c/tvq_pick.c:155-190`)**:
     - Primero formatear `msg` en un buffer local con `next_seq = c->pick_seq`.
     - Si `c->pick.attached`, publicar primero con `ewgui_ring_put()`; si devuelve `!= PUT_OK`, registrar el error en `tvq_logf` y **devolver `0` sin mutar `s->picks` ni avanzar `c->pick_seq`**.
     - Sólo tras `PUT_OK` (o si `!c->pick.attached` en modo offline/test), ejecutar `tvq_pick_replace_near`, `tvq_pick_add`, copiar a `c->last_pick_msg` y avanzar `c->pick_seq`.
  3. **Emparejamiento inteligente en `tvq_core_ingest_pick()` (`c/tvq_pick.c:104-115`)**:
     - Primera pasada: buscar todas las pistas con `strcmp(c->sta[i].sta, pm.sta) == 0 && strcmp(c->sta[i].chan, pm.chan) == 0` y agregarles el pick.
     - Si **ninguna** pista coincidió en `(sta, chan)` (caso habitual de `stations_to_view.sta` con sólo `HHZ` recibiendo picks `S` de `HHE`/`HHN`), segunda pasada: agregar el pick a las pistas con `strcmp(c->sta[i].sta, pm.sta) == 0` (conservando intacta la superposición de `pickS` sobre `HHZ` documentada en `AGENTS.md`).
  4. **Fondo legible y anti-colisión de etiquetas de pick en `c/tvq_paint.c:250-281`**:
     - Antes del bucle de picks de una estación, llevar `double last_lbl_right[2] = { -1e9, -1e9 };` (2 niveles verticales de etiqueta dentro de la pista cuando `th >= 2 * (font + 4)`).
     - Medir `cairo_text_extents(cr, p->label, &ext)`. Elegir fila 0 (`y_lbl = y_top + font + 2`) si `x_pos + 3 >= last_lbl_right[0]`, o fila 1 (`y_lbl = y_top + 2 * font + 5`) si colisiona y cabe en `th`.
     - Pintar detrás del texto un pequeño rectángulo con el color efectivo de fondo de pista con `alpha = 0.82` (`cairo_set_source_rgba(cr, eff_bg[0], eff_bg[1], eff_bg[2], 0.82)`), de `ext.width + 4` × `font + 2`, y encima `cairo_show_text(cr, p->label)`. Así `S(A)` negro sobre traza negra se lee con nitidez perfecta.

---

### [M1] Resolución de `StaFile` relativo, preservación de scroll en `Stations per screen`/`Clean view` y ocultamiento no destructivo de estaciones sin datos

- **Archivos y líneas**:
  - `ew_gui_tools/csntvpQT/c/tvq_config.c:140-143, 211`
  - `ew_gui_tools/csntvpQT/c/tvq_sta.c:45-61`
  - `ew_gui_tools/csntvpQT/c/tvq_core.c:116-171, 373-386`
  - `ew_gui_tools/csntvpQT/c/tvq_paint.c:150-158`
  - `ew_gui_tools/csntvpQT/ui/tvq_mainwindow.cxx:455-504`
- **Detalle del síntoma**:
  1. **`StaFile` relativo falla fuera de `$EW_PARAMS`**: `tvq_capi.h:61` promete `StaFile (relativo a $EW_PARAMS)`, pero `tvq_sta_load()` hace `fopen(path, "r")` directo. Lanzar `csntvpQT run_working_v8/params/csntvpqt.d` desde la raíz del repo aborta con `no puedo abrir el StaFile <stations_to_view.sta>`.
  2. **Salto brusco de estación al cambiar `Stations per screen` o `Clean view`**: `m_scrollY` está en píxeles. Si el operador está viendo la estación #60 (`m_scrollY = 3000` px con `th = 50`) y duplica `Stations per screen` (`th = 25`), `m_scrollY` permanece en `3000` px y la vista salta de golpe a la **estación #120**.
  3. **Destrucción de 120 minutos de ondas al restaurar estaciones (`Reload station list`)**: Hoy la única forma de ocultar estaciones muertas es `Clean view...` (que libera sus `TvqStation`) y la única forma de volver a verlas es `Reload station list`, la cual llama a `free_stations(c)` y **borra las 2 horas de ondas y todos los picks de todas las estaciones activas**, dejando la pantalla completamente en blanco. Además, si `Clean view...` deja `n_sta == 0`, el lienzo queda vacío sin ningún mensaje explicativo.
- **Cómo se repara**:
  1. **Resolución de ruta de `StaFile` en `c/tvq_sta.c` (o `tvq_config.c`)**:
     - Si `sta_file[0] != '/'` y `access(sta_file, R_OK) != 0`:
       1. Probar `<dirname(config_path)>/<sta_file>` (guardando `cfg_dir` al cargar el `.d` o resolviendo `cfg->sta_file` si el archivo existe allí — Nota: `--print-config` en `tests/test_config.sh` verifica `sta_file=stations_to_view.sta` literal, así que **no modifiques `cfg->sta_file`**! Resuelve la ruta efectiva al abrir en `tvq_sta_load()` probando `path` tal cual y, si `path[0] != '/'` y falla `fopen`, probando `$EW_PARAMS/<path>`!).
  2. **Re-anclar `m_scrollY` por índice de estación en `ui/tvq_mainwindow.cxx`**:
     - En `onStationsPerScreen()`: antes de `tvq_core_set_stations_per_screen`, calcular `const int oldTh = tvq_core_track_height(m_core, m_traces->height()); const double topRow = oldTh > 0 ? (double)m_scrollY / (double)oldTh : 0.0;`. Después de cambiar `v`, calcular `newTh` y llamar a `updateScrollRange(); applyScroll((int)(topRow * newTh + 0.5));`.
     - En `tvq_core_set_stations_per_screen()` (`c/tvq_core.c:385`): activar `c->changed |= TVQ_CH_STATIONS | TVQ_CH_TRACES;`.
  3. **Mensaje informativo cuando `n_sta == 0` en `c/tvq_paint.c`**:
     - Si `c->n_sta == 0`, pintar centrado en el área de trazas (`TVQ_PANEL_WIDTH .. w`) un aviso gris discreto: `"No stations in view (use Display -> Reload station list)"`.
  4. **Ocultamiento no destructivo `Hide stations without data` en el menú `Display`**:
     - **CUIDADO CON `tests/test_clean.c:43`**: `test_clean.c` exige que `tvq_core_reload_stations()` reinicie las 3 estaciones del archivo para que un `tvq_core_clean(c, 60.0)` posterior devuelva `3`. Por tanto, **no cambies la semántica destructiva de `tvq_core_clean` ni `tvq_core_reload_stations`**.
     - En su lugar, añade en `TvqCore` un flag de vista no destructivo `void tvq_core_set_hide_empty(TvqCore *c, int on); int tvq_core_hide_empty(const TvqCore *c);` y una acción checkable `"Hide stations without data"` dentro del menú `&Display` existente (no cambia `menu=6` ni `colour_actions=6`!).
     - Cuando `hide_empty == 1`, una tabla de mapeo visible `vis_rows[]` en `TvqCore` filtra en `tvq_paint_traces`, `tvq_core_canvas_height` y `tvq_core_hit` sólo las estaciones con `s->has_data != 0` (conservando en segundo plano los buffers de todas las estaciones para que aparezcan automáticamente en cuanto reciban su primer paquete o al desmarcar la casilla, sin perder ni una muestra!).

---

### [M2] Desincronización de `Dark mode` al arranque, colores personalizados ilegibles y cursor `S` invisible en modo oscuro

- **Archivos y líneas**:
  - `ew_gui_tools/csntvpQT/ui/tvq_mainwindow.cxx:118-121, 391-432, 557-573`
  - `ew_gui_tools/csntvpQT/c/tvq_paint.c:109-123, 162-165, 187-190, 222-226, 267-271`
  - `ew_gui_tools/csntvpQT/c/tvq_axis.c:36-49, 64-67`
- **Detalle del síntoma**:
  1. **Desincronización inicial de `Dark mode`**: En `buildMenu()` (`tvq_mainwindow.cxx:120-121`), `m_dark->setChecked(ewguiqt::dark_mode(*qApp))` se ejecuta **antes** de `connect(m_dark, &QAction::toggled, ...)`. Si la aplicación arranca con tema oscuro activo, el menú marca `Dark mode = true` pero `tvq_core_set_dark(m_core, 1)` **nunca se invoca**, dejando el lienzo blanco brillante dentro de una ventana oscura.
  2. **Panel izquierdo y eje UTC ignoran `backgroundColor`/`fontColor`**:
     - `tvq_paint.c:117-120` pinta el panel izquierdo con gris fijo `0.96` (claro) o `0.15` (oscuro) ignorando `TVQ_COLOUR_BG`. Si el usuario elige en `Colours` un `Background` oscuro (ej. `#101820`) y un `Font` blanco (`#FFFFFF`) sin activar `Dark mode`, las etiquetas de estación quedan blancas sobre fondo gris `0.96` (**completamente invisibles**).
     - `tvq_axis.c:36-41, 64-67` igualmente fuerza blanco `1.0` y texto negro `0.0` ignorando `TVQ_COLOUR_BG` y `TVQ_COLOUR_FONT`.
  3. **Cursor armado `S` invisible e inconsistente en `Dark mode`**:
     - En `Dark mode`, `tvq_paint.c:267-269` sustituye el color negro por defecto de `S` por celeste `(0.45, 0.78, 1.0)` al pintar la línea de pick en el lienzo, pero `TvqMainWindow::updatePickCursor()` (`tvq_mainwindow.cxx:401-402`) pide `tvq_core_get_colour(m_core, TVQ_COLOUR_S, rgb)` crudo (`(0, 0, 0)`), dibujando un círculo negro con borde gris oscuro `(25, 25, 25)` sobre el lienzo `(0.12, 0.12, 0.12)` (**prácticamente invisible**).
  4. **Bloque de colores no llega al log bajo `startstop`**: `onColour()` (`tvq_mainwindow.cxx:572`) llama `tvq_core_print_colour_config(m_core, stdout)` sin `fflush(stdout)` ni `tvq_logf`, por lo que `diag.sh log csntvpQT` no registra los colores elegidos.
- **Cómo se repara**:
  1. En `TvqMainWindow::buildMenu()` (`ui/tvq_mainwindow.cxx:121`), justo después del `connect`, sincronizar el core:
     ```cpp
     if (m_core)
         tvq_core_set_dark(m_core, m_dark->isChecked() ? 1 : 0);
     ```
  2. Centralizar una función pura en `c/` (p. ej. `tvq_effective_colour(const TvqCore *c, int role, double out[3])` expuesta en `tvq_capi.h` o usada internamente + para el cursor):
     - Devuelve el color efectivo de cada rol teniendo en cuenta `c->dark_mode` (las mismas inversiones de fondo blanco → `0.12`, traza negra → `(0.85, 0.90, 0.95)`, pick S negro → `(0.45, 0.78, 1.0)`, fuente negra → `0.90`, separador claro → `0.30`).
     - Para el panel izquierdo (`tvq_paint.c:117`) y el eje UTC (`tvq_axis.c:36`): derivar su fondo desplazando ligeramente la luminancia del `eff_bg` efectivo (`eff_bg * 0.96` si es claro, `eff_bg + 0.03` si es oscuro) en vez de hardcodear `0.96` / `1.0`! Así, en configuración por defecto (`bg = #FFFFFF`) da **exactamente el mismo `(0.96, 0.96, 0.96)`** que valida `tests/test_paint.c:83` (`count_near(buf, W, H, 245, 245, 245) > 100`), y si el usuario elige un `Background` oscuro personalizado, el panel y el eje acompañan ese fondo manteniendo siempre contraste con `Font`!
     - En `updatePickCursor()` (`ui/tvq_mainwindow.cxx`), usar el color efectivo del rol P/S (y borde blanco cuando el fondo efectivo sea oscuro, texto negro cuando el relleno del círculo sea muy claro como amarillo/blanco) para que el cursor siempre sea visible.
  3. En `c/tvq_core.c` (`tvq_core_print_colour_config`), hacer `fflush(out);` y además registrar una línea resumen en `tvq_logf(...)` al cambiar un color desde la UI.

---

### [M3] Comportamiento anómalo del filtro con frecuencias $\ge$ Nyquist, validación C en `tvq_core_set_filter` e indicador visual de filtro activo

- **Archivos y líneas**:
  - `ew_gui_tools/common/src/ewgui_wave.c:111-118, 268-281`
  - `ew_gui_tools/csntvpQT/c/tvq_core.c:412-432`
  - `ew_gui_tools/csntvpQT/ui/tvq_mainwindow.cxx:148-167, 540-548`
- **Detalle del síntoma**:
  1. **Banda falsa cuando `f1 >= Nyquist` en estaciones de menor tasa**: Si la lista mezcla estaciones de `100 Hz` (Nyquist 50 Hz) y `20 Hz` (Nyquist 10 Hz) y el analista aplica un Band-Pass `12 – 18 Hz`:
     ```c
     if (safe_f1 >= nyquist) safe_f1 = nyquist * 0.95; // 9.5 Hz
     if (fp.filter_type == 3) {
         if (safe_f2 >= nyquist) safe_f2 = nyquist * 0.95; // 9.5 Hz
         if (safe_f1 >= safe_f2) safe_f1 = safe_f2 * 0.5;  // 4.75 Hz!
     }
     ```
     En la estación de `20 Hz`, en vez de atenuar toda la señal (porque la banda `12–18 Hz` no existe por debajo de 10 Hz), el código **fabrica silenciosamente un pasa-banda de `4.75 – 9.5 Hz`**, mostrando energía falsa de 5–9 Hz. Análogamente, un High-Pass de `15 Hz` sobre `20 Hz` se convierte en `9.5 Hz`.
  2. **Falta de validación en `tvq_core_set_filter()`**: si se invoca `tvq_core_set_filter(c, 3, 5.0, 2.0, 4)` (`f1 >= f2` en Band-Pass) o `f1 == 0.0` con `type != 0`, el core guarda parámetros inválidos.
  3. **Sin indicador de filtro activo en la ventana principal**: la barra superior muestra `HOLD` y `pick: off`, pero **no indica si las ondas mostradas están en `Raw` o filtradas**. Como el filtro de `csntvpQT` es causal (`zerophase = 0`, que introduce retardo de grupo de $\sim 0.1\text{–}0.3\text{ s}$ cerca de $f_c$), picar sin advertir que hay un filtro activo sesga los tiempos enviados a `PICK_RING`.
- **Cómo se repara**:
  1. En `ewgui_wave.c` (`ewgui_trace_envelope` y `ewgui_trace_filter`):
     - Para **HP (`type == 1`)**: si `fp.f1 >= nyquist * 0.98`, toda la banda útil está por debajo del corte ⇒ poner las muestras válidas (`!= INT_MAX`) a `0`.
     - Para **LP (`type == 2`)**: si `fp.f1 >= nyquist * 0.98`, el corte supera Nyquist ⇒ no filtrar (dejar sólo demean, toda la banda pasa).
     - Para **BP (`type == 3`)**: si `fp.f1 >= nyquist * 0.98`, la banda pedida está completamente por encima de Nyquist ⇒ poner muestras válidas a `0`; si `fp.f1 < nyquist * 0.98 && fp.f2 >= nyquist * 0.98`, la cota superior supera Nyquist ⇒ aplicar **únicamente `HP(fp.f1)`** (en vez de inventar `f1 = 0.475 * nyquist`!).
  2. En `c/tvq_core.c` (`tvq_core_set_filter`): si `type == 1 || type == 2` y `f1 <= 0.0`, caer a `type = 0`; si `type == 3` y `(f1 <= 0.0 || f2 <= 0.0 || f1 >= f2)`, caer a `type = 0` (manteniendo intactos los tests de `tests/test_env.c:69-74`).
  3. En `ui/tvq_mainwindow.cxx` (`buildUi` + `syncFilterLabel()`): añadir junto a `m_phase` un `QLabel *m_filter` compacto (`filter: Raw`, `filter: HP 0.70 Hz`, `filter: LP 2.00 Hz`, `filter: BP 0.70-2.00 Hz`), actualizado al arrancar y al cerrar `onFilterOptions()`. Verificar con `--layout` que `minimum` siga muy por debajo de `700x800`.

---

### [B1] Recorte de nombres de 5 caracteres en el panel izquierdo, colisión en eje UTC estrecho y diagnóstico de pérdidas en anillos

- **Archivos y líneas**:
  - `ew_gui_tools/csntvpQT/c/tvq_paint.c:159-182`
  - `ew_gui_tools/csntvpQT/c/tvq_axis.c:53-89`
  - `ew_gui_tools/csntvpQT/c/tvq_core.c:189-250`
- **Detalle del síntoma**:
  1. **Recorte de etiquetas `PSGCX HHZ CX`, `HMBCX HHZ CX`, `PATCX HHZ CX`** (visible directamente en el panel izquierdo de la captura adjunta):
     Con `TVQ_PANEL_WIDTH = 90` px, clip en `88` px (`90 - 2`) y `font = 12.0` px Monospace (`~7.2` px/glifo), una estación de 5 caracteres + `"HHZ CX"` ocupa `6 + 5*7.2 + 6 + 6*7.2 = 91.2` px $> 88$ px, cortando la última letra de la red (`CX`).
  2. **Solape de etiquetas UTC en ventanas angostas y jitter de segundo**: en `tvq_paint_axis()`, `(time_t)t_right` trunca en vez de redondear, y cuando `w < 370` px (el mínimo permitido es `320` px) las tres marcas `"HH:MM:SS"` se superponen entre sí.
  3. **Pérdidas de anillo silenciosas**: en `drain_waves()` y `drain_picks()`, `GET_MISS`, `GET_NOTRACK` y `GET_TOOBIG` no dejan ningún rastro en el log del módulo, dificultando diagnosticar saturación de `SLINK_RING`.
- **Cómo se repara**:
  1. **Auto-ajuste de etiqueta dentro de `TVQ_PANEL_WIDTH = 90` (`c/tvq_paint.c:159-182`)** *(recuerda: NO cambiar `TVQ_PANEL_WIDTH = 90` para no romper `tests/test_core.c:59`)*:
     - Reducir márgenes laterales de `6 + 6` a `4 + 4` px.
     - Medir `ext_sta.x_advance` (en Bold) y `ext_comp.x_advance` (en Normal) a tamaño `font`. Si `total_w = 4.0 + ext_sta.x_advance + 4.0 + ext_comp.x_advance > (double)TVQ_PANEL_WIDTH - 3.0`, escalar `double fit_font = font * ((double)TVQ_PANEL_WIDTH - 11.0) / (ext_sta.x_advance + ext_comp.x_advance);` (con piso `4.0`) y re-medir `ext_sta`. Así `PSGCX HHZ CX` entra completa y nítida en `87` px sin tocar `TVQ_PANEL_WIDTH`.
  2. **En `c/tvq_axis.c:53-89`**:
     - Usar `tr = (time_t)llround(t_right); tl = (time_t)llround(t_left); tc = (time_t)llround(0.5 * (t_left + t_right));`.
     - Medir `area_w = w - TVQ_PANEL_WIDTH`: dibujar `sc` (hora central) sólo si `area_w >= 280`, y `sl` (hora izquierda) sólo si `area_w >= 180`.
  3. **En `c/tvq_core.c:189-250`**:
     - Añadir contadores/timestamps en `TvqCore` (`double last_ring_warn_wall; unsigned long missed_waves, toobig_waves;`) y emitir a lo sumo 1 línea cada 30 s en `tvq_logf` cuando se observe `GET_MISS`, `GET_NOTRACK` o `GET_TOOBIG`.

---

## 4. Plan de Implementación Paso a Paso (Orden Recomendado para el Agente)

Para minimizar riesgo y poder verificar regresiones de forma incremental, ejecutar la reparación en **4 fases atómicas**:

### Fase 1 — Seguridad de memoria/hilos e ingesta SCNL + indexación exacta (`C5`, `C1`, `C3`, `C4`, `A3`)
1. Editar `ew_gui_tools/csntvp/csntvp_util.c`: reemplazar `getenv`/`setenv`/`mktime`/`tzset` por `timegm(&pt)`.
2. Editar `ew_gui_tools/csntvpQT/c/tvq_trace.c`:
   - Incluir `"swap.h"` y normalizar paquetes big-endian (`"s2"`, `"s4"`, `"t4"`) con `WaveMsg2MakeLocal` sobre copia local alineada.
   - Extraer `sta`, `chan`, `net`, `loc` con lectura acotada y emparejar por **SCNL completo** (`loc_matches` tratando `""`, `"  "`, `"--"` como equivalentes).
   - Fijar `s->rate` estable en `ensure_buffer()` frente a micro-jitter ($< 0.1\%$).
   - Indexar con `abs_start = (int64_t)llround(t_start * s->rate)` y `abs_idx = abs_start + k`; corregir el relleno de huecos a `s->has_data && abs_start > s->last_abs + 1` (rellenando desde `s->last_abs + 1`, sin pisar `s->last_abs`); proteger `x == TVQ_GAP`; rechazar `starttime` no finito / `<= 0` / futuro `> now + 60 s`; y actualizar `c->latest_t` cuando `|last_packet_wall - pkt_end| > TVQ_MAX_REALTIME_SKEW`.
3. Editar `ew_gui_tools/csntvpQT/c/tvq_core.c`: inicializar `smooth_t` si vale `<= 0.0` al entrar en `HOLD`, y añadir logs *rate-limited* en `drain_waves`/`drain_picks`.
4. **Tests nuevos en `tests/test_trace.c`**:
   - Dos `LOC` distintos (`AAA HHZ XX --` con DC `+1000` y paquete `AAA HHZ XX 00` con DC `-500000`): verificar que `00` **no contamina** la pista `--`.
   - Dos paquetes contiguos de 100 muestras (`t=1000.00` y `t=1001.00`): verificar que la muestra `100099` (última del primer paquete) **no es borrada a `TVQ_GAP`** al ingresar el segundo paquete.
   - Micro-jitter de `samprate` (`100.00001` y `99.99999`) a epoch realista `1798553443.0`: verificar continuidad sin saltos de índice.
   - Paquete big-endian `"s4"` construido invirtiendo cabecera y muestras: verificar decodificación exacta tras `WaveMsg2MakeLocal`.

### Fase 2 — Pipeline DSP, envolventes, auto-escala anti-glitch y caché HOLD/STALE (`C2`, `A1`, `A2`, `M3` en C)
1. Editar `ew_gui_tools/common/include/ewgui/wave.h`: cambiar `proc_abs_start` y `proc_abs_end` a `int64_t`.
2. Editar `ew_gui_tools/common/src/ewgui_dsp.c`:
   - En `biquad_causal()` y `ewgui_filter_wood_anderson()`, implementar `need_init = 1` para sembrar estado estacionario (`x1 = x2 = x0`, `y1 = y2 = is_lp ? x0 : 0.0`) al inicio y tras cada `INT_MAX`.
3. Editar `ew_gui_tools/common/src/ewgui_wave.c`:
   - Usar `llround` en `abs_start`, `abs_end`, `p_local_start`, `p_local_end`.
   - Sustituir la interpolación ilimitada de gaps por `ewgui_interpolate_short_gaps()` (`< 0.5 s`), preservando `INT_MAX` en cortes reales ($\ge 0.5\text{ s}$) y extremos sin datos.
   - Calcular remoción de DC sólo sobre muestras válidas (por segmento contiguo si hay filtro activo; sobre muestras válidas visibles si es Raw).
   - Corregir el manejo de cortes $\ge$ Nyquist en HP/LP/BP (sin fabricar `0.475 * nyquist`).
   - Asegurar continuidad entre columnas contiguas sin `INT_MAX` y aplicar tope anti-glitch `env_max_abs = 2.5 * p985` cuando `raw_max > 10.0 * p985`.
4. Editar `ew_gui_tools/csntvpQT/c/tvq_env.c` y `c/tvq_core.c`:
   - Mover `force || !c->env_ok || c->env_w != width` al inicio de `tvq_env_update()` (arregla desaparición en `STALE DATA`) y refrescar con `c->env_dirty` cuando lleguen paquetes atrasados en `HOLD`.
   - Validar `f1 < f2` y frecuencias positivas en `tvq_core_set_filter()`.
5. **Tests nuevos en `tests/test_env.c` y `tests/test_norm.c`**:
   - Gap real de 10 s entre dos paquetes con offset DC de `+50000` y filtro HP/BP orden 4: verificar que las columnas centrales del gap tienen `env_has == 0` (en blanco, sin línea falsa) y que el inicio del segundo paquete **no presenta spike de escalón**.
   - Senoide de amplitud `500` con 1 única muestra corrupta de `500000`: verificar en `test_norm.c` que la senoide sigue ocupando $> 30\%$ del alto de pista en lugar de colapsar a 2 px, y que las pruebas `N1`/`N2`/`N3` existentes siguen pasando intactas.
   - Resize de ancho `400 -> 600` durante `stale == 1`: verificar que la traza sigue pintándose.

### Fase 3 — Picado P/S, legibilidad de etiquetas y panel/eje (`A4`, `B1`)
1. Editar `ew_gui_tools/csntvpQT/c/tvq_pick.c` y `c/tvq_internal.h`:
   - Rechazar `t <= 0.0 || !isfinite(t)` en `tvq_core_place_pick()`.
   - Publicar primero en `OutRing` (si `attached`) antes de mutar `s->picks`.
   - Restringir `tvq_pick_replace_near()` a `s->picks[i].phase == phase`.
   - En `tvq_core_ingest_pick()`, priorizar `(sta, chan)` exacto con fallback a `sta`.
2. Editar `ew_gui_tools/csntvpQT/tests/test_pick.c`: actualizar el bloque 4 (`PickReplaceWindow`) para validar coexistencia `P`+`S` cercanos y reemplazo `P`→`P` / `S`→`S`.
3. Editar `ew_gui_tools/csntvpQT/c/tvq_paint.c` y `c/tvq_axis.c`:
   - Auto-ajustar tamaño/márgenes del texto `STA CHAN NET` dentro de `TVQ_PANEL_WIDTH = 90` para que nombres de 5 caracteres (`PSGCX HHZ CX`) no se recorten.
   - Pintar pastilla de fondo semitransparente y escalonado de 2 filas en etiquetas `P(A)`/`S(A)`/`P(M)`/`S(M)`.
   - Redondear tiempos y evitar colisión de etiquetas en `tvq_paint_axis()` cuando la ventana es estrecha.

### Fase 4 — Estaciones, colores, Dark mode e interfaz Qt (`M1`, `M2`, `M3` en UI)
1. Editar `ew_gui_tools/csntvpQT/c/tvq_sta.c`: fallback a `$EW_PARAMS/<path>` cuando `path` sea relativo y no abra en el directorio actual (sin alterar `cfg->sta_file`).
2. Editar `ew_gui_tools/csntvpQT/c/tvq_core.c`, `c/tvq_paint.c`, `c/tvq_axis.c` y `c/tvq_capi.h`:
   - Añadir `tvq_core_effective_colour()` (para que panel, eje y cursor respeten tanto `Dark mode` como colores personalizados), `fflush(out)` en `tvq_core_print_colour_config()`, aviso visual cuando `n_sta == 0`, y modo no destructivo `tvq_core_set_hide_empty()`.
3. Editar `ew_gui_tools/csntvpQT/ui/tvq_mainwindow.h` y `ui/tvq_mainwindow.cxx`:
   - Sincronizar `tvq_core_set_dark()` en `buildMenu()` al arrancar.
   - Usar color efectivo y contraste garantizado en `updatePickCursor()`.
   - Re-anclar `m_scrollY` por fila visible al cambiar `Stations per screen`.
   - Añadir acción checkable `"Hide stations without data"` en `&Display` y etiqueta informativa `filter: ...` en la barra superior.

---

## 5. Checklist de Verificación Final

El agente implementador **no debe dar por terminada la tarea** hasta que todos estos comandos pasen con código de salida `0`:

```bash
# 1. Compilación limpia e instalación local del módulo Qt6
source ./ew8_unix.sh
make -C ew_gui_tools/csntvpQT clean
make -C ew_gui_tools/csntvpQT all

# 2. Suite completa de csntvpQT (10 binarios C + 5 scripts: config, invariantes, no-gtk, UI offscreen 1x/1.5x/2x e integración)
make -C ew_gui_tools/csntvpQT check

# 3. Verificar que los módulos hermanos que comparten csntvp_util.c y common/ (ewgui_wave/ewgui_dsp) no sufrieron regresiones
make -C ew_gui_tools/csntvp test
make -C ew_gui_tools/common test
```

*(Recordatorio final: revisar `git diff` antes de terminar para confirmar que ningún comentario ni identificador nuevo disparó la regla §10 de `tests/test_ui_invariants.sh` ni alteró `run_working_v8/params/csntvpqt.d`).*
