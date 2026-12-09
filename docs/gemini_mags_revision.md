# Auditoría Sismológica y de Código de `csnmags` — Plan Maestro de Reparación y Modernización

**Módulo auditado:** `ew_gui_tools/csnmags/`  
**Documento de referencia:** `docs/MAGS_eng.md`  
**Alcance:** Revisión exhaustiva de física sismológica, procesamiento digital de señales, estadística de red y defectos de implementación en C/Python para `ML`, `Mwp` (prioritarias), `Mb` y `Ms`, manteniendo compatibilidad estricta de interfaz con `csnhypodbp` / `csnhypodbpQT` y anillos EarthWorm 8.

---

## 1. Resumen Ejecutivo

El módulo `csnmags` posee una arquitectura limpia, modular y autocontenida (sin dependencias pesadas externas y con buen soporte offline/anillo), pero presenta **defectos críticos tanto de software como de geofísica** que explican por qué `ML` funciona sólo "decente" con simplificaciones riesgosas y por qué `Mwp` entrega valores severamente distorsionados en operación real:

1. **En `Mwp` (actualmente rota en producción):** Se combinan una deconvolución espectral sin remoción de media/tendencia ni taper (que amplifica ruido DC/baja frecuencia por $\times 1000$ vía *water-level*), ausencia de pasa-altos (`Mwp_HighPass` se lee del `.d` pero jamás se invoca), una ventana fija de `95 s` desde $\Delta = 3^\circ$ sin acotar por la llegada de la onda **S** (integrando de lleno la onda S y ondas superficiales en casi toda la red regional chilena $3^\circ\text{–}9^\circ$), una medición ingenua `max(cum) - min(cum)` que captura rampa de deriva en vez del pulso de fuente de Tsuboi, ausencia de filtro SNR (coronando ruido integrado como magnitud preferida si supera `5.5`), y parámetros elásticos corticales fijos ($\rho=2700, \alpha=6000$) sin corrección de Whitmore et al. (2002) ni calibración regional (Bernardi et al., 2005).
2. **En `ML`:** Usa una ventana fija `[t_P + 8 s, t_P + 45 s]` que **pierde la onda S en estaciones cercanas ($R < 65\text{ km}$)** —midiendo coda tardía y subestimando hasta 1 unidad— y **pierde el tren $S_g/L_g$ a distancias $> 360\text{ km}$** (`Ml_SgSpeed` se parsea pero no se usa). Además ignora `Ml_SNR`, `Ml_AmpMode` y `Ml_Require2H`, usa por defecto distancia epicentral (`Ml_DistType = 1`) en una zona de subducción con hipocentros de 40–150 km bajo las estaciones, no detecta saturación (*clipping*) en `HH*/BH*` para conmutar a acelerógrafos `HN*`, e inicializa mal `mn = mx = 0.0` en `mag_amp_peak2peak`.
3. **Bugs transversales graves en el motor:**
   - `parse_arc` en modo anillo **fija `ev->depth = 10.0 km` para todos los sismos**, trunca las fracciones de segundo en `mag_ymdhms_epoch` (`(long long)ss`), ignora fases S en tarjetas ARC, no limpia estaciones al actualizar versión (`ver`), y publica siempre en `InRing` ignorando `OutRing`.
   - `wave_source.c` (`sds_get`) trunca microsegundos con `MS_HPTIME2EPOCH` entero (creando escalones artificiales entre bloques miniSEED) y tiene un **heap buffer overflow** cuando `off + rn > cap`.
   - `event_update_net` contiene comportamiento indefinido en C (`vals[k++] = ev->sm[type][k].mag;`) y el centinela `mag <= 0.0` censura sismos locales pequeños reales ($M_L \le 0$).

### Matriz de Hallazgos y Prioridades

| ID | Prioridad | Componente | Resumen del Hallazgo | Impacto Estimado |
|---|---|---|---|---|
| **H-T01** | **P0 Crítico** | `csnmags.c`, `mag_formula.c` | `parse_arc` clava `depth = 10.0 km`, trunca sub-segundos, falla en centésimas ARC/fases S, no resetea `ev->sm` entre versiones e ignora `OutRing`. | Error hasta $0.7\text{–}1.4$ u.m. en sismos profundos; `Ms` calculada en sismos de 150 km. |
| **H-T02** | **P0 Crítico** | `mag_response.c`, `csnmags.c`, `fetch_responses.py` | Deconvolución FFT sin demean, detrend, taper ni pre-filtro de 4 esquinas; fallback sin `.pz` silencioso e inválido; error si $f_n \ne f_0$ en StationXML. | Deriva gigante al integrar (`Mwp`), ringing de borde (`ML`, `Ms`) y magnitudes espurias sin PZ. |
| **H-T03** | **P0 Crítico** | `wave_source.c` | `MS_HPTIME2EPOCH` trunca fracciones de segundo por bloque miniSEED y `filled = off + rn` desborda `cap` (heap overflow). | Escalones artificiales en trazas SDS y corrupción/lectura fuera de heap. |
| **H-MWP01** | **P0 Crítico** | `csnmags.c` | Ventana `Mwp` fija de `95 s` desde `3°` sin cota por llegada de S; override de GUI pisado al calcular `i0, i1`. | Integra onda S entre $3^\circ\text{–}9^\circ$ ($\implies +0.5\text{ a }+0.9$ en `Mwp`). |
| **H-MWP02** | **P0 Crítico** | `csnmags.c` | `Mwp_HighPass` ignorado, solo `2 s` pre-P, sin remoción de línea base pre-P ni `Mwp_SNR`. | Sismos $M 3.5\text{–}4.5$ dan `Mwp 5.8–6.5` por deriva de ruido y pasan a `PREF`. |
| **H-MWP03** | **P0 Crítico** | `csnmags.c`, `mag_formula.c` | Integral medida como `max(cum)-min(cum)` en vez de algoritmo bipolar $\max(\|p_1\|, \|p_1-p_2\|)$ de Tsuboi (1995, 1999). | Mide rampa secular de ruido en vez de función temporal de la fuente + `pP`. |
| **H-ML01** | **P0 Crítico** | `csnmags.c` | Ventana fija `[t_P+8, t_P+45]` pierde la S a $<65\text{ km}$ y $>360\text{ km}$; `Ml_SgSpeed` sin usar; mide sobre bordes de FFT. | Subestima `ML` en $0.5\text{–}1.2$ u.m. en estaciones epicentrales y lejanas. |
| **H-ML02** | **P1 Alto** | `csnmags.c` | `Ml_SNR` ignorado; sin detección de *clipping*/gaps ni conmutación automática `HH*/BH*` $\to$ `HN*`; faltan canales `*1/*2`. | Ruido lejano infla `ML` en sismos chicos; saturación subestima `ML` en sismos fuertes. |
| **H-ML03** | **P1 Alto** | `csnmags.c`, `mag_amp.c`, `mag_config.c` | `Ml_DistType=1` (epicentral) por defecto, `wa_gain` se auto-cancela, `Ml_AmpMode`/`Ml_Require2H` muertos, `max(E,N)` fijo y bug `mn=mx=0` en `peak2peak`. | Sesgo de $-1.0\text{ a }-1.4$ u.m. sobre hipocentros profundos; sesgo $+0.07$ por `max(E,N)`. |
| **H-MWP04** | **P1 Alto** | `mag_formula.c`, `mag_config.c`, `mag_sta.c` | Constantes corticales fijas (`2700`, `6000`, `0.6`), sin corrección Whitmore (2002), sin corrección regional (Bernardi 2005) ni `corr_mwp`. | Sesgo sistemático de $-0.2\text{ a }-0.4$ u.m. en subducción/manto y dispersión regional. |
| **H-MWP05** | **P2 Medio** | `csnmags.c` | Falta Régimen B adaptativo por duración (`Mwpd`, Lomax & Michelini 2009) previsto en `docs/MAGS_eng.md`. | Saturación de `Mwp` de ventana fija para megaterremotos $M_w \ge 7.8\text{–}9.3$. |
| **H-T04** | **P1 Alto** | `csnmags.c`, `mag_formula.c`, `mag_out.c` | UB en `vals[k++] = ev->sm[type][k].mag`, `mag <= 0.0` descarta sismos reales, `mag_net` sensible a *masking* y cálculo duplicado P/S por estación. | Comportamiento indefinido C, censura en $M_L \le 0$, doble I/O+FFT innecesario. |
| **H-T05** | **P2 Medio** | `mag_calib.c`, `csnmags.c` | `mag_calib_for()` es código muerto y `calib/ml_loga0_default.tab` está hardcodeado. | Regionalización declarada en `calib_map.txt` no tiene ningún efecto. |
| **H-MB01** | **P1 Alto** | `csnmags.c`, `mag_amp.c` | `Mb_SNR` muerto, `1 s` pre-P insuficiente para IIR, sesgo sub-muestra en `mag_amp_period`, reemplazo ciego `per=1.0`, override roto y $Q(\Delta)$ sin profundidad. | Errores de $+0.2\text{ a }+0.6$ en `Mb` (especialmente en sismos intermedios chilenos). |
| **H-MS01** | **P1 Alto** | `csnmags.c`, `mag_config.c`, `mag_formula.c` | Ventana `[t_P, t_P+400 s]` no alcanza al tren Rayleigh en $20^\circ\text{–}160^\circ$; `Ms_Band` duplicado; sin validación $T\in[18,22]\text{ s}$ ni `Ms_BB` regional. | En rango telesísmico estándar, `Ms` jamás mide la onda Rayleigh real. |

---

## 2. Análisis Teórico: ¿Es Factible Integrar `Mwp` en una Ventana Estilo Fase W y Qué Correcciones Aplican?

### 2.1 ¿Tiene sentido teórico integrar escalarmente en una ventana tipo Fase W?

**Respuesta corta:** **No como integral escalar tipo `Mwp`**. Intentar aplicar la ecuación de `Mwp` integrando el desplazamiento sobre una ventana larga estilo Fase W (p. ej. $[t_P, \; t_P + 15\,\Delta_{\text{deg}}]$ filtrada a periodos largos) **carece de validez teórica y falla en la práctica**, porque confunde dos modelos físicos distintos:

1. **Modelo físico de `Mwp` (aproximación de rayo de onda P de campo lejano en espacio homogéneo, Kanamori 1977; Tsuboi et al. 1995):**
   $$u_z(t) = \frac{F_p}{4\pi \rho \alpha^3 r}\,\dot{M}_0(t) \implies \int_{t_P}^{t_P + T} u_z(t)\,dt \propto M_0$$
   Esta relación **sólo vale mientras el sismograma contenga exclusivamente la onda P directa** (y, con corrección bipolar, la interferencia inmediata `pP`/`sP`).
2. **Modelo físico de la Fase W (Kanamori & Rivera, 2008):**
   La ventana $[t_P, \; t_P + 15\,\Delta_{\text{deg}}]$ entre 100 s y 1000 s contiene una superposición compleja de **modos normales fundamentales y sobretonos ($P, PP, PPP, PcP, SP$, ondas acopladas y términos de campo cercano $1/r^2, 1/r^4$)**. La Fase W **no integra el área bajo la traza**: resuelve una **inversión lineal de mínimos cuadrados del tensor de momento completo ($M_{ij}$)** comparando la forma de onda contra **Funciones de Green sintéticas** precalculadas en PREM (módulo que este proyecto ya tiene separado en `csnwphase` como `Mww`).
3. **Cuatro razones por las que una "integración escalar en ventana W" fracasa:**
   - **Cancelación destructiva `P + pP`:** En sismos interplaca ($h = 15\text{–}55\text{ km}$), la reflexión libre `pP` tiene polaridad opuesta a `P`. Integrar linealmente un pulso positivo seguido de uno negativo sin Funciones de Green cancela la integral ($\int (u_P + u_{pP})\,dt \to 0$), subestimando severamente $M_0$.
   - **Contaminación por onda S a distancias regionales chilenas ($\Delta < 12^\circ$):** En corteza/manto superior, $t_S - t_P \approx 11\text{–}13\text{ s/grado}$. Una ventana de `15 s/grado` invade la onda **S**. Como la amplitud de S escala con $1/\beta^3$ en vez de $1/\alpha^3$ y $(\alpha/\beta)^3 \approx (1.73)^3 \approx 5.2$, integrar energía S multiplicándola por $\alpha^3$ sobreestima $M_0$ por un factor $> 5$ ($+0.48$ unidades de $M_w$).
   - **Violación de esparcimiento geométrico $1/r$:** Las fases $PP$, $SP$ y modos guiados presentes en esa ventana tienen otro decaimiento geométrico y otra impedancia.
   - **Explosión de deriva secular:** Integrar desplazamiento de banda ultra-ancha durante 200–600 s acumula el ruido instrumental e inclinación barométrica ($1/\omega^2$ en aceleración/velocidad) como una parábola que sepulta cualquier sismo $M_w < 7.5$.

### 2.2 ¿Qué mecanismos en el dominio del tiempo SÍ tienen sustento teórico y provienen de esa línea de trabajo?

Lo que **sí es totalmente factible, riguroso y recomendable** tomar de la familia W-phase / Tsuboi / Lomax es:

1. **Deconvolución e integración recursiva en el dominio del tiempo (Tsuboi et al., 1995; Kanamori & Rivera, 2008) — o deconvolución espectral estabilizada con 4 esquinas:**
   - Kanamori & Rivera (2008) introdujeron filtros IIR recursivos en el dominio del tiempo para deconvolucionar un sistema de 2 polos (sensor banda ancha o acelerómetro) sin usar FFT ni *water-level*. Su gran ventaja en tiempo real es que **es estrictamente causal: jamás introduce *pre-ringing* antes del arribo P**, permitiendo fijar la línea base pre-P con exactitud quirúrgica antes de integrar. (En `csnmags` podemos lograr estabilidad equivalente corrigiendo la deconvolución FFT con detrend + taper + filtro coseno de 4 esquinas y ventana de guarda pre-P de 30–60 s, o añadiendo el integrador/deconvolucionador recursivo para canales de 2 polos).
2. **Ventana temporal adaptativa en dos regímenes (alineado con `docs/MAGS_eng.md` §3.2):**
   - **Régimen A (`Mwp` acotado por S, $M_w < 7.8$):**
     $$T_{\text{int}}(\Delta, h) = \min\!\Big(T_{\max}, \; t_S(\Delta, h) - t_P(\Delta, h) - \max\big(3.0\text{ s}, \; 0.12\,(t_S - t_P)\big)\Big)$$
     Nunca cruza hacia la onda S y permite usar estaciones regionales desde $\Delta \ge 1.5^\circ\text{–}2.0^\circ$ ($t_S - t_P \approx 20\text{–}25\text{ s}$, suficiente para la función temporal de fuente de hasta $M_w \approx 7.3\text{–}7.5$, cuya duración de ruptura típica es $T_{\text{rup}} \approx 10\text{–}20\text{ s}$).
   - **Régimen B (`Mwpd` duración-amplitud, Lomax & Michelini, 2009, para $M_w \ge 7.5\text{–}8.0$):**
     Para megaterremotos de subducción (como Maule 2010 $M_w 8.8$ o Illapel 2015 $M_w 8.3$), donde la ruptura dura 60–150 s, se mide la duración aparente $T_0$ en la envolvente de alta frecuencia (`1–5 Hz`) de la onda P en estaciones a $\Delta \ge 8^\circ\text{–}10^\circ$ y se integra el desplazamiento en $[t_P, t_P + T_0]$. Evita la saturación hasta $M_w 9.3$.

### 2.3 Las 4 Correcciones de `Mwp` de la Literatura Científica que Deben Incorporarse

| Corrección | Referencia | Fórmula / Mecanismo | Qué problema físico resuelve |
|---|---|---|---|
| **1. Corrección bipolar por fases de profundidad (`pP`, `sP`)** | Tsuboi et al. (1995, 1999) | $D = \max\big(\|p_1\|, \; \|p_1 - p_2\|\big)$ donde $p_1$ es el 1.er extremo de $\int u_z dt$ y $p_2$ el extremo subsiguiente de pendiente opuesta (previo control de deriva). | Compensa la interferencia destructiva de la reflexión superficial `pP` de signo invertido en sismos someros/interplaca. |
| **2. Corrección lineal dependiente de magnitud** | Whitmore et al. (2002) *(estándar PTWC y SeisComP)* | $M_{wp}^{\text{corr}} = a \cdot M_{wp} + b$ con defaults $a = 1.186, \; b = -1.222$ (configurable en `.d`). | Corrige la compresión sistemática de escala de `Mwp` cruda frente a $M_w(\text{GCMT})$ entre $M_w 5.5$ y $8.2$. |
| **3. Propiedades elásticas en la fuente según profundidad + superficie libre** | Aki & Richards (2002); Bernardi et al. (2005) | Impedancia efectiva $\rho(z)\,\alpha(z)^3$: corteza ($z < 35\text{ km}$: $2800\text{ kg/m}^3, 6500\text{ m/s}$) vs contacto interplaca/manto ($z \ge 35\text{ km}$: $3400\text{ kg/m}^3, 7900\text{ m/s}$, estándar Tsuboi), con $F_p$ acoplado al factor de superficie libre ($\approx 0.8\text{–}1.0$). | Usar $\alpha=6000\text{ m/s}$ fijo en subducción subestima $\alpha^3$ por un factor $(7900/6000)^3 = 2.28$ ($-0.24$ unidades de $M_w$). |
| **4. Corrección de atenuación regional y por estación** | Bernardi et al. (2005, *JGR*) | Término empírico opcional $\gamma \log_{10}(\Delta) + \delta$ para $\Delta < 20^\circ$ + corrección estática `corr_mwp` en `StaCorrFile`. | En redes alargadas regionales como Chile (CSN), compensa el decaimiento regional de $P_n$ / manto superior y efectos de sitio. |

---

## 3. Detalle Exhaustivo de Hallazgos, Síntomas y Reparaciones

### 3.1 Hallazgos Transversales (Motor, Parser ARC, Señal, SDS y Red)

---

#### H-T01 (P0 Crítico) — Defectos múltiples en `parse_arc`, `mag_ymdhms_epoch`, estado entre versiones y `OutRing`

- **Ubicación:**
  - `ew_gui_tools/csnmags/csnmags.c`: líneas `548–629` (`epoch_from_str`, `parse_arc`), `542`, `661`, `714` (`ring_run`).
  - `ew_gui_tools/csnmags/mag_formula.c`: líneas `182–195` (`mag_ymdhms_epoch`).
- **Síntoma detallado:**
  1. **Profundidad clavada a `10.0 km`:** En `csnmags.c:591` está escrito literalmente `ev->depth = 10.0;`. El campo `z[5]` del encabezado `TYPE_HYP2000ARC` (offset `31`, 5 caracteres en centésimas de km `DDDdd`, ver `ew_8.0/include/read_arc.h:171`) **jamás se lee**.
     - *Consecuencia:* En tiempo real, un sismo intraplaca a $130\text{ km}$ de profundidad bajo una estación ($\Delta_{\text{epi}} = 10\text{ km}$) se procesa con $R_{\text{hipo}} = \sqrt{10^2 + 10^2} = 14.1\text{ km}$ en vez de $130.4\text{ km}$, subestimando `Mwp` en $-0.64$ unidades y `ML` hipocentral en $-1.07$ unidades. Además, el filtro `if (c->cfg.ms_deep_corr == 0 && ev->depth > 60.0) return;` (`csnmags.c:429`) **queda completamente inoperante** en modo anillo.
  2. **Truncamiento de sub-segundos y formato de centésimas ARC:**
     - En `mag_formula.c:193`: `secs = (unsigned long long)((long long)(hh * 3600 + mi * 60) + (long long)ss);` convierte `double ss` a `long long`, **truncando todos los milisegundos/centésimas** de `t0` y de todas las picadas.
     - En `csnmags.c:569`: copia `%.14s` del tiempo origen, descartando las centésimas (`msg + 14..15`).
     - En `csnmags.c:607, 616`: lee `pts` (`line + 17`, 17 chars) y pasa `pts + 12` (`line + 29`, 5 chars) a `atof()`. En el estándar Hyp2000 ARC, las columnas `29..33` son centésimas implícitas `5I` (`" 2345"` = `23.45 s`). Si la tarjeta no trae punto decimal explícito, `atof(" 2345")` entrega **`2345.0` segundos (+39 minutos)**.
  3. **Fases S ignoradas o mal leídas en tarjetas Hyp2000:** En una tarjeta de fase Hyp2000, `line[14]` y `line+29..33` corresponden sólo a la fase **P**; la fase **S** viaja en `line[47]` (`Slabel`) con sus segundos en `line+41..45` (`5 chars`). Hoy una tarjeta solo-S tiene `line[14] == ' '` y `line+29..33` en blanco (`0.0 s`), y una tarjeta combinada P+S pierde la S.
  4. **Contaminación entre versiones del mismo evento:** En `parse_arc` (`csnmags.c:586-593`), cuando llega `ver > ev->version`, **no se limpian `ev->nsta[]` ni `ev->sm[][]`**. Las estaciones de versiones preliminares que fueron descartadas por el refinador permanecen vivas en el arreglo y contaminan la magnitud final.
  5. **`OutRing` ignorado:** `lookup()` (`csnmags.c:542`) sólo resuelve `in_key = GetKey(c->cfg.in_ring)` y `ring_run()` publica `TYPE_MAGNITUDE` en `&c->region` (`in_ring`). Si `InRing` y `OutRing` difieren en el `.d`, escribe en el anillo equivocado.
- **Cómo se repara:**
  1. En `mag_ymdhms_epoch` (`mag_formula.c`):
     ```c
     double day_sec = (double)((long long)days * 86400LL + (long long)hh * 3600LL + (long long)mi * 60LL);
     return day_sec + ss;
     ```
  2. Crear helper `parse_arc_sec(const char *s, int width)` que lea `width` caracteres: si contiene `'.'`, retorna `atof(buf)`; si no contiene `'.'`, retorna `atof(buf) / 100.0` (centésimas Hyp2000). Usarlo para `originTime` (`msg + 12`, width `4`), `P_sec` (`line + 29`, width `5`) y `S_sec` (`line + 41`, width `5`).
  3. Leer `ev->depth` de `msg + 31` (width `5`): si contiene `'.'` usar `atof(z)`, si no `atof(z) / 100.0` (validando rango `0.0 .. 800.0 km`).
  4. En `parse_arc`, al aceptar un mensaje nuevo, ejecutar `memset(ev->nsta, 0, sizeof(ev->nsta)); memset(ev->sm, 0, sizeof(ev->sm)); memset(ev->calc, 0, sizeof(ev->calc)); memset(ev->used, 0, sizeof(ev->used)); memset(ev->err, 0, sizeof(ev->err)); memset(ev->drop_s, 0, sizeof(ev->drop_s));`.
  5. En cada tarjeta de fase (`len >= 100 && line[0] != '$'`), inspeccionar **independientemente** si hay P (`line[14] == 'P' || line[14] == 'p'` y peso P col 16 `< '4'`) y si hay S (`len >= 48 && (line[47] == 'S' || line[47] == 's')` y peso S col 49 `< '4'`).
  6. En `MagCtx`, añadir `SHM_INFO out_region; long out_key; int same_ring;`. Si `strcmp(cfg.in_ring, cfg.out_ring) == 0`, publicar en `&c->region`; si no, adjuntar `out_region` a `out_key` y publicar en `&c->out_region`.

---

#### H-T02 (P0 Crítico) — Deconvolución espectral inestable (`mag_resp_convert`), fallback sin `.pz` peligroso y normalización $f_n \ne f_0$ en `fetch_responses.py`

- **Ubicación:**
  - `ew_gui_tools/csnmags/mag_response.c`: líneas `157–204`.
  - `ew_gui_tools/csnmags/csnmags.c`: líneas `239–258`.
  - `ew_gui_tools/csnmags/tools/fetch_responses.py`: líneas `91–139`.
- **Síntoma detallado:**
  1. `mag_resp_convert` copia `x[0..n-1]` en cuentas crudas (con offset DC de miles de cuentas y tendencia lineal) y rellena con ceros `re[n..nfft-1] = 0.0` sin restar media/tendencia ni aplicar ventana coseno (*taper*). Ese escalón abrupto en `n-1` inyecta energía impulsiva de banda ancha en toda la FFT; al dividir por $H_{\text{orig}}(f)$ (que tiene 2–3 ceros en el origen: $H(f) \propto (j2\pi f)^3$ para sensores de velocidad llevados a desplazamiento) regularizado únicamente por `wl = 1e-3 * wmax`, las frecuencias ultra-bajas y el DC se multiplican por $+60\text{ dB}$ ($1000\times$).
     - Para acelerómetros (`HN*`, 2 ceros en `orig`) deconvolucionados a Wood-Anderson (2 ceros en `target`), $H_{\text{WA}}(0)/H_{\text{orig}}(0) \ne 0$: el offset DC crudo pasa directo a la traza Wood-Anderson.
     - Para `Mwp` y `Ms` (`target = disp` sin ceros), el resultado contiene una rampa y oscilación de borde gigantescas.
  2. En `deconv()` (`csnmags.c:251-257`), si no existe el archivo `.pz`, divide las cuentas por `st->gain` (o `1e9`) **en silencio** y devuelve `0` (éxito). Pero `gain` en StationXML está en $\text{cuentas}/(\text{m/s})$ (velocidad), **no** en $\text{cuentas}/\text{nm}$ de desplazamiento ni incluye la respuesta Wood-Anderson (y `compute_ml` además vuelve a dividir por `2080`). Una sola estación sin `.pz` mete errores de 3 a 6 unidades de magnitud.
  3. En `tools/fetch_responses.py:132`, `constant_m = a0 * s0` multiplica el `NormalizationFactor` $A_0$ (definido en `NormalizationFrequency` $f_n$) por la sensibilidad `InstrumentSensitivity` $S_0$ (definida en $f_0$). Cuando el StationXML tiene $f_n \ne f_0$, $|A_0 \, H_{pz}(j2\pi f_0)| \ne 1$, introduciendo un error sistemático de amplitud en el `.pz` generado.
- **Cómo se repara:**
  1. En `mag_response.c`, implementar pre-acondicionamiento obligatorio antes de la FFT y cambiar la firma (o añadir `mag_resp_convert_band`):
     ```c
     int mag_resp_convert_ex(const MagPZ *orig, const MagPZ *target,
                             double *x, long n, double dt,
                             const double pre_filt[4], double taper_frac);
     ```
     Pasos internos exactos:
     - **Paso 1 (Detrend lineal por mínimos cuadrados):** Ajustar $y(i) = a + b \cdot i$ sobre `0..n-1` y restar `x[i] -= (a + b * i)` (elimina tanto el offset DC como la deriva lineal entre extremos).
     - **Paso 2 (Taper Tukey simétrico):** Con `taper_frac` (default `0.05`, mín. 5 muestras), multiplicar primeros y últimos $M = \lfloor \text{taper\_frac} \cdot n \rfloor$ puntos por $0.5 \cdot (1 - \cos(\pi i / M))$.
     - **Paso 3 (Zero-padding holgado):** Usar `nfft = next_pow2(n + 2 * M)` para evitar *wrap-around* circular de convolución.
     - **Paso 4 (Filtro coseno de 4 esquinas `f1 < f2 < f3 < f4` en frecuencia, estilo SAC `transfer freqlimits` / ObsPy `pre_filt`):**
       Para cada frecuencia $|f|$:
       - $|f| \le f_1 \implies W(f) = 0$ (en particular **$W(0) = 0$ siempre**: ¡jamás amplificar DC!).
       - $f_1 < |f| < f_2 \implies W(f) = 0.5 \cdot \big(1 - \cos(\pi (|f| - f_1)/(f_2 - f_1))\big)$.
       - $f_2 \le |f| \le f_3 \implies W(f) = 1$.
       - $f_3 < |f| < f_4 \implies W(f) = 0.5 \cdot \big(1 + \cos(\pi (|f| - f_3)/(f_4 - f_3))\big)$.
       - $|f| \ge f_4 \implies W(f) = 0$.
       Multiplicar la división regularizada por $W(f)$. Mantener `mag_resp_convert` como wrapper con esquinas seguras por defecto `(0.005, 0.01, 0.40/dt, 0.48/dt)` y usar esquinas específicas por escala:
       - `ML`: `(0.20, 0.40, 0.40*f_nyq, 0.48*f_nyq)` (corta deriva microsísmica/doble integración de acelerómetros por debajo de 0.4 Hz sin tocar la banda Wood-Anderson 0.8–20 Hz).
       - `Mwp`: `(0.002, 0.005, 0.40*f_nyq, 0.48*f_nyq)` (o adaptado a $1 / (2.5 \, T_{\text{int}})$).
       - `Mb`: `(0.20, 0.40, 4.0, 6.0)`.
       - `Ms`: `(0.010, 0.020, 0.40, 0.60)`.
  2. En `deconv()` (`csnmags.c`): Si no existe `.pz`, registrar advertencia explícita (`logit` / `stderr` con SCNL, una vez por estación o en debug) y **devolver `-1`** por defecto. Añadir clave opcional `AllowGainFallback 0` (default `0`): nunca inventar respuestas sin `.pz`.
  3. En `tools/fetch_responses.py`: Calcular siempre el factor de normalización directamente evaluando los polos y ceros originales (antes de añadir `n_add` ceros) **en la frecuencia de sensibilidad $f_0$**:
     ```python
     s0_cx = complex(0.0, 2.0 * math.pi * f0)
     num = math.prod(...) # prod(s0_cx - z) sobre zeros originales
     den = math.prod(...) # prod(s0_cx - p) sobre poles
     a0_at_f0 = abs(den / num)
     constant_m = a0_at_f0 * s0
     ```
     Así `|H_vel(j*2*pi*f0)| == s0` se cumple con precisión de máquina aunque $f_n \ne f_0$ en el StationXML.

---

#### H-T03 (P0 Crítico) — Truncamiento de tiempo miniSEED y Heap Buffer Overflow en `wave_source.c` (`sds_get` y `trace_get`)

- **Ubicación:** `ew_gui_tools/csnmags/wave_source.c`: líneas `218`, `244–259`, `269`, y `118–133`.
- **Síntoma detallado:**
  1. En `wave_source.c:218`: `rstart = MS_HPTIME2EPOCH(msr_starttime(msr));`. En `libmseed2`, `MS_HPTIME2EPOCH` divide dos enteros `int64_t` (`X / 1000000`), **descartando los microsegundos** del inicio de cada bloque miniSEED de 512 bytes. Al calcular `off = lround((rstart - t0) * rate)`, cada registro de pocos segundos queda desplazado hasta $\pm 0.99\text{ s}$, dejando huecos con `0.0` o pisando muestras vecinas con saltos discontinuos.
  2. En `wave_source.c:257-258`: `if (off + rn > filled) filled = off + rn;` y luego `out->n = filled;`. El buffer `samples` se reservó con `cap = (long)((t1 - t0) * rate) + 2`. Cuando el último bloque miniSEED cruza `t1`, `off + rn > cap`. Aunque el bucle interno salta `k >= cap`, `out->n` recibe `filled > cap`. Acto seguido, `deconv()` y `mag_bandpass()` leen y **escriben** hasta `tr.n`, corrompiendo el heap más allá de `samples[cap-1]`.
  3. En `trace_get` (`wave_source.c:118-132`, modo offline), los paquetes se concatenan secuencialmente sin respetar huecos temporales ni recortar a `[t0, t1]`.
- **Cómo se repara:**
  1. En `sds_get`:
     ```c
     rstart = (double)msr_starttime(msr) / (double)HPTMODULUS;
     ```
  2. Actualizar `filled` **dentro** del bucle sólo para muestras válidas copiadas:
     ```c
     for (i = 0; i < rn; i++) {
         long k = off + i;
         if (k < 0 || k >= cap) continue;
         /* copiar muestra en samples[k] ... */
         if (k + 1 > filled) filled = k + 1;
     }
     ```
  3. Además, llevar un contador de muestras efectivamente escritas `n_written` o una máscara para detectar **gaps** dentro de la ventana de medición (`n_written < 0.90 * expected_samples` $\implies$ descartar traza por gap de datos en vez de dejar tramos de ceros exactos en medio del sismograma). Aplicar la misma ubicación por offset temporal `lround((e->starttime - t0) * rate)` en `trace_get`.

---

#### H-T04 (P1 Alto) — Comportamiento indefinido C en `event_update_net`, centinela `mag <= 0.0`, estadística sensible a *masking* y procesamiento duplicado P/S

- **Ubicación:**
  - `ew_gui_tools/csnmags/csnmags.c`: líneas `205–207`, `219`, `362`, `409`, `450`, `479`, `504–511`, `618–620`.
  - `ew_gui_tools/csnmags/mag_formula.c`: líneas `121–159`.
  - `ew_gui_tools/csnmags/mag_out.c`: líneas `18`, `47`.
- **Síntoma detallado:**
  1. **Undefined Behavior en C (`csnmags.c:206`):**
     ```c
     if (k != i) ev->sm[type][k] = ev->sm[type][i];
     vals[k++] = ev->sm[type][k].mag;
     ```
     `k` se modifica (`k++`) y se lee (`ev->sm[type][k]`) en la misma expresión sin punto de secuencia.
  2. **Centinela `mag <= 0.0` censura sismos pequeños reales:** Un sismo local $M_L = -0.3$ (o una estación cercana con magnitud individual $-0.1$) es descartado porque `csnmags` usa `mag <= 0.0` como indicador de fallo. Esto sesga artificialmente hacia arriba la media de red de micro-sismos ($M_L < 1.0$) al eliminar sólo las estaciones con residuo negativo.
  3. **Estadística de red (`mag_net`):**
     - Con `use_median = 1`, la incertidumbre reportada `sigma_out` se calcula con desviación cuadrática estándar respecto a la mediana incluyendo outliers extremos (`9.0`), inflando falsamente el error. Debe usarse **MAD escalado** ($1.4826 \times \text{mediana}(|x_i - \tilde{x}|)$).
     - Con `use_median = 0` (media truncada), calcular `mean` y `sd` sobre la muestra contaminada sufre *masking*: un solo outlier extremo infla `sd` tanto que $|x_i - \text{mean}| \le 2\,\text{sd}$ no logra expulsarlo. Filtrar outliers respecto a la **mediana y MAD** ($|x_i - \tilde{x}| \le K \cdot \max(0.15, \; 1.4826\,\text{MAD})$) y luego promediar los sobrevivientes (con `sd` muestral `/ (used - 1)` sobre los sobrevivientes) es mucho más robusto.
  4. **Doble procesamiento por estación:** Cuando una estación trae picada P y picada S, el bucle llama a `compute_ml`, `compute_mwp`, `compute_mb` y `compute_ms` **dos veces** (haciendo I/O y FFT también para la S aunque `ML/Mwp/Mb` descarten `prio == 0`).
- **Cómo se repara:**
  1. Separar en dos sentencias: `vals[k] = ev->sm[type][k].mag; k++;`.
  2. Reemplazar el centinela `0.0` por bandera booleana explícita `ok` (y `NAN` en funciones puras `mag_ml`, `mag_mwp`, `mag_mb`, `mag_ms` cuando los argumentos sean inválidos, aceptando magnitudes válidas en el rango físico `[-2.0, 10.0]`).
  3. Antes de iterar por escalas en `offline_run` y `parse_arc`, consolidar una tabla temporal de fases por estación `StaPicks { int sidx; char loc[8]; int has_p, has_s; double t_p, t_s; }` y llamar **una sola vez** por estación a cada escala pasándole tanto `t_p` como `t_s` (si existe).
  4. Actualizar `mag_net` para usar `1.4826 * MAD` en modo mediana y rechazo basado en mediana/MAD antes de la media truncada, marcando además qué estaciones sobrevivieron al truncamiento.

---

#### H-T05 (P2 Medio) — Calibración regional (`mag_calib_for`) nunca invocada y ruta `ml_loga0_default.tab` hardcodeada

- **Ubicación:** `ew_gui_tools/csnmags/mag_calib.c`: líneas `22`, `44–55`; `csnmags.c`: líneas `312`, `408`, `795`.
- **Síntoma detallado:** `mag_calib_for()` está escrita pero tiene cero llamadas en todo el código; además `mag_calib_load` intenta abrir `"calib/ml_loga0_default.tab"` con ruta fija en código. Si ese archivo existe, anula silenciosamente `Ml_Coeffs`.
- **Cómo se repara:** Añadir clave opcional `Ml_LogA0Table` en `mag_config.c` (vacía por defecto = usar `Ml_Coeffs`), pre-cargar en `RegionCalib` las `Tab1D` `loga0_tab` y `q_tab` durante `mag_calib_load`, y al evaluar un evento consultar `const RegionCalib *rc = mag_calib_for(&c->calib, ev->lat, ev->lon);` para usar su tabla regional si está definida.

---

### 3.2 Hallazgos en `ML` (Magnitud Local — Alta Prioridad)

---

#### H-ML01 (P0 Crítico) — Ventana fija `[t_P + 8 s, t_P + 45 s]` pierde la onda S a distancias cortas y regionales, y mide sobre bordes sin guarda

- **Ubicación:** `ew_gui_tools/csnmags/csnmags.c`: líneas `273–275`, `290`, `297`, `305`; `mag_config.c`: línea `48`.
- **Síntoma detallado:**
  - Con los valores por defecto (`ml_t_a = 10.0`, `ml_t_b = 45.0`), `compute_ml` extrae `[pick_t + 8.0, pick_t + 45.0]` y mide `mag_amp_peak2peak` sobre **toda** la traza extraída (`0 .. tr.n`).
  - **Fallo en campo cercano ($R_{\text{hipo}} < 65\text{ km}$):** Para estaciones entre 10 y 60 km del hipocentro, $t_S - t_P \approx 1.2\text{ a }7.5\text{ s}$. La onda S —donde ocurre el máximo de amplitud Wood-Anderson— **pasa antes de `pick_t + 8.0 s`**. `compute_ml` mide sólo coda residual, subestimando `ML` en **0.5 a 1.2 unidades** justo en las estaciones más cercanas.
  - **Fallo en campo regional ($360\text{ km} < R < 600\text{ km}$):** A 500 km, el tren $S_g / L_g$ ($v \approx 3.3\text{–}3.5\text{ km/s}$) llega entre `pick_t + 62 s` y `pick_t + 95 s`, fuera del corte de `45 s`. El parámetro `Ml_SgSpeed` ya existe en `MagConfig` (`3.98 km/s`), pero nunca se conectó.
  - **Contaminación de borde:** Al pasar `i0 = 0, i1 = tr.n`, el pico se busca encima de las regiones afectadas por el taper/transitorio de la FFT.
- **Cómo se repara:**
  1. Calcular la ventana física de medición `[t_meas0, t_meas1]` dependiente de la distancia hipocentral $R_{\text{hipo}}$ y de `t_s` (si hay picada S observada):
     - Si la estación tiene `t_s` observada válida (`t_s > pick_t`): $t_{S,\text{ref}} = t_s$; de lo contrario estimar $t_{S,\text{ref}} = \text{pick\_t} + R_{\text{hipo}} / 8.0$ (usando relación estándar cortical/subducción $1/V_S - 1/V_P \approx 1/8.0\text{ s/km}$).
     - Inicio de medición:
       $$t_{\text{meas},0} = \max\!\big(\text{pick\_t} - 0.5, \; t_{S,\text{ref}} - \max(2.0, \; 0.15\,(t_{S,\text{ref}} - \text{pick\_t}))\big)$$
       *(Para estaciones muy cercanas con $t_S - t_P < 3\text{ s}$, empieza `0.5 s` antes de P garantizando capturar P y S íntegras; a 200 km ($t_S - t_P \approx 25\text{ s}$), empieza ~`3.7 s` antes de S evitando ruido pre-S innecesario pero sin cortar nunca el inicio de S).*
     - Fin de medición: usando velocidad mínima de grupo $L_g$ (`v_lg = (cfg.ml_sg_speed > 1.0) ? cfg.ml_sg_speed : 3.3`, recomendando ajustar default de `Ml_SgSpeed` a `3.3 km/s`):
       $$t_{Lg,\text{end}} = \text{ev->t0} + \frac{R_{\text{hipo}}}{v_{Lg}} + 10.0$$
       $$t_{\text{meas},1} = \min\!\big(\text{pick\_t} + 180.0, \; \max(t_{S,\text{ref}} + 15.0, \; t_{Lg,\text{end}})\big)$$
     - Si existe override manual en `WindowOverridesFile` para esa estación y `MT_ML`, `[t_meas0, t_meas1]` toma exactamente el override del usuario.
  2. Añadir **márgenes de guarda** al pedir la forma de onda para ruido pre-P y taper de deconvolución:
     - Pedir `wave_get` en `[t_req0, t_req1]` con `t_req0 = pick_t - 15.0` (incluye ventana de ruido pre-P `[pick_t - 12.0, pick_t - 2.0]` + `3 s` de taper izquierdo) y `t_req1 = t_meas1 + 5.0` (`5 s` de taper derecho).
     - Medir la amplitud estrictamente entre los índices `i0 = round((t_meas0 - tr.t0)/tr.dt)` e `i1 = round((t_meas1 - tr.t0)/tr.dt)`.

---

#### H-ML02 (P1 Alto) — `Ml_SNR` ignorado, falta de detección de saturación (*clipping*) con conmutación a `HN*`, y omisión de canales horizontales `*1` / `*2`

- **Ubicación:** `ew_gui_tools/csnmags/csnmags.c`: líneas `267–310`; `mag_config.c`: líneas `47, 139`.
- **Síntoma detallado:**
  1. `c->cfg.ml_snr` (`3.5`) nunca se evalúa. Cuando la GUI o el localizador pasa picadas P débiles o teóricas (`Teo`) a 300–600 km para un sismo $M_L 2.8$, la amplitud del ruido microsísmico en estaciones lejanas multiplicada por $+\log_{10} A_0(500\text{ km})$ produce magnitudes por estación falsas de $3.8\text{–}4.4$.
  2. `chan_try` prueba `{"HHE", "BHE", "HNE"}` y se queda con el primero que exista en disco (`HHE`), **aunque `HHE` esté saturado (clipped)** por un sismo fuerte cercano ($M \ge 5.5$), desperdiciando el acelerógrafo co-localizado `HNE`!
  3. Estaciones con sensores orientados `HH1`/`HH2`, `BH1`/`BH2` o `HN1`/`HN2` (comunes en pozos/borehole y estaciones GSN/IU/G) son ignoradas.
- **Cómo se repara:**
  1. Crear helper `mag_trace_is_clipped_or_gapped(const MagTrace *raw, long i0, long i1, double clip_counts)`:
     - Detecta saturación si `max|raw| >= clip_counts` (default `Ml_ClipCounts = 8.0e6` cuentas para 24 bits $\pm 2^{23} = 8{,}388{,}608$, configurable) o si el valor máximo absoluto se repite plano en $\ge 4$ muestras consecutivas (clipping de digitalizador o sensor).
  2. Modificar la selección de canal horizontal en `compute_ml`:
     - Lista Componente 1: `{"HHE", "HH1", "BHE", "BH1", "HNE", "HN1", NULL}`.
     - Lista Componente 2: `{"HHN", "HH2", "BHN", "BH2", "HNN", "HN2", NULL}`.
     - Iterar candidatos en orden: si un canal de banda ancha (`HH*`/`BH*`) está *clipped* en la ventana cruda, descartarlo y pasar automáticamente al siguiente candidato (`HN*` acelerómetro).
  3. Tras deconvolucionar a Wood-Anderson, calcular el nivel de ruido en `[pick_t - 12.0, pick_t - 2.0]` (p. ej. `noise_amp = mag_amp_peak2peak(tr.x, tr.n, in0, in1, ...)` o `1.414 * rms_noise`). Si `cfg.ml_snr > 0.0` y `sig_amp / noise_amp < cfg.ml_snr`, descartar esa componente.

---

#### H-ML03 (P1 Alto) — Distancia epicentral por defecto en subducción, auto-cancelación de `wa_gain`, `Ml_AmpMode`/`Ml_Require2H` muertos, combinación de horizontales y bug en `mag_amp_peak2peak`

- **Ubicación:**
  - `ew_gui_tools/csnmags/mag_config.c`: líneas `41–46`.
  - `ew_gui_tools/csnmags/csnmags.c`: líneas `283`, `286`, `290–316`.
  - `ew_gui_tools/csnmags/mag_amp.c`: líneas `25–53`.
- **Síntoma detallado:**
  1. **`Ml_DistType` default = `1` (epicentral):** En Chile, los sismos interplaca ocurren a $35\text{–}55\text{ km}$ bajo la costa y los intraplaca a $80\text{–}150\text{ km}$ bajo la depresión intermedia/precordillera. Con distancia epicentral, una estación situada justo encima de un sismo a $100\text{ km}$ de profundidad ($\Delta_{\text{epi}} = 5\text{ km}$) evalúa `1.11 * log10(5) = 0.78` en lugar de `1.11 * log10(100.1) = 2.22`, **subestimando `ML` en $1.44$ unidades** (IASPEI 2013 exige distancia hipocentral $R$ en km).
  2. **Auto-cancelación de `wa_gain` y unidades de `amp_out`:** `mag_resp_make_wa(..., wa_gain)` multiplica por `2080` y `csnmags.c:313` divide `best / c->cfg.wa_gain` (`2080`). Con `c3 = -2.09`, la fórmula IASPEI `log10(A_ground_nm) + 1.11*log10(R) + 0.00189*R - 2.09` **es numéricamente correcta** porque `-2.09` ya incorpora $\log_{10}(2080 \times 10^{-6}) + 0.591 = -2.091$; sin embargo, cambiar `wa_gain` en `WoodAndersonCoefs` no produce ningún efecto, y `*amp_out = best` guarda nm amplificados ($\times 2080$) mientras `mag_ml` recibe nm de suelo ($\times 1$).
  3. **`Ml_AmpMode` y `Ml_Require2H` ignorados; `max(E, N)` fijo:** `compute_ml` ignora `ml_amp_mode` (`0` = zero-to-peak, `1` = half peak-to-peak), ignora `ml_require2h`, y toma `max(A_E, A_N)` en vez de la media IASPEI $\frac{1}{2}(A_E + A_N)$ o media geométrica $\sqrt{A_E A_N}$ (que difiere en $\approx 0.06\text{–}0.10$ unidades).
  4. **Bug exacto en `mag_amp_peak2peak` (`mag_amp.c:36, 41`) y costo $O(N \cdot W)$:**
     `double mn = 0.0, mx = 0.0;` en la primera ventana: si las muestras de `[i0, i0+w)` son todas positivas o todas negativas, `mn` o `mx` se queda clavado en `0.0`, falseando la amplitud. Además, el doble bucle anidado recalcula toda la ventana en cada paso ($O(N \cdot W)$).
- **Cómo se repara:**
  1. Cambiar el default de `ml_dist_type` a `0` (**hipocentral**, estándar IASPEI) en `mag_config_defaults` (respetando si un `.d` existente fuerza explícitamente `Ml_DistType 1`).
  2. Honrar `c->cfg.ml_amp_mode` (`0` $\to$ `mag_amp_zero2peak`, `1` $\to$ `mag_amp_peak2peak`) y `c->cfg.ml_require2h` (si es `1` y falta una de las dos horizontales, no usar la estación salvo fallback explícito).
  3. Añadir clave opcional `Ml_HorizCombine` (`0` = media geométrica $\sqrt{A_1 A_2}$ recomendada IASPEI, `1` = media aritmética $0.5(A_1+A_2)$, `2` = `max(A_1, A_2)` para compatibilidad estricta si se desea; documentar claramente el default elegido).
  4. En `mag_amp_peak2peak`: inicializar siempre `mn = mx = x[i0];` y optimizar el barrido deslizante en tiempo lineal $O(N)$ mediante dos colas monótonas de índices (`min_deque`, `max_deque`).
  5. Documentar en `csnmags.h` que con `c3 = -2.09` (IASPEI 2013), `mag_resp_make_wa` con ganancia unitaria `1.0` entrega directamente desplazamiento equivalente WA en `nm` de suelo (o si se sintetiza con `wa_gain = 2080`, escalar `amp_nm = best / 2080.0` sólo respecto al nominal IASPEI `2080.0` para que cambiar `wa_gain` a `2800` realmente refleje la relación `wa_gain / 2080.0`).

---

### 3.3 Hallazgos en `Mwp` y `Mwpd` (Magnitud de Momento de Onda P — Máxima Prioridad)

---

#### H-MWP01 (P0 Crítico) — Ventana fija de `95 s` desde `3°` sin cota por arribo S y bug en `win_ovr_apply`

- **Ubicación:** `ew_gui_tools/csnmags/csnmags.c`: líneas `334–351`; `mag_config.c`: líneas `56, 59`.
- **Síntoma detallado:**
  1. Con `mwp.min_delta = 3.0°` y `mwp_t0 = 95.0 s`, en todas las estaciones entre $3^\circ$ y $9^\circ$ ($t_S - t_P \approx 36\text{ a }98\text{ s}$) la ventana de integración **atraviesa la onda S y las ondas superficiales**, sobreestimando `Mwp` en $+0.5\text{ a }+0.9$ unidades.
  2. En `csnmags.c:341`, `win_ovr_apply(st->sta, MT_MWP, &t0, &t1)` aplica el ajuste manual de la GUI a `t0, t1`, pero en las líneas `347–348` `i0` e `i1` se vuelven a calcular usando `pick_t + c->cfg.mwp_start_off` y `+ c->cfg.mwp_t0`, ignorando el inicio y fin ajustados por el usuario.
- **Cómo se repara:**
  1. Calcular el límite superior físico antes de la onda S:
     - Si existe `t_s` observada en la estación: `dt_sp = t_s - pick_t`.
     - Si no existe `t_s`: estimar `dt_sp` con aproximación radial conservadora dependiente de distancia/profundidad (p. ej. tabla IASP91 embebida ligera `mag_iasp91_sp_delay(delta_deg, depth_km)` de ~25 puntos en $\Delta \in [0^\circ, 105^\circ]$, o cota inferior conservadora `dt_sp = 10.5 * dist_deg` para $\Delta < 25^\circ$ y tabla telesísmica arriba de $25^\circ$).
     - Margen de seguridad pre-S: `margin_s = fmax(2.5, 0.12 * dt_sp)`.
     - Duración de integración efectiva:
       $$T_{\text{int}} = \min\!\big(\text{cfg.mwp\_t0}, \; \text{dt\_sp} - \text{margin\_s}\big)$$
     - Si `T_int < 5.0 s` (estación demasiado cercana, típicamente $\Delta < 0.7^\circ$), descartar estación para `Mwp`. (Recomendación operativa para Chile: permitir `Mwp_MinDelta = 1.5°` cuando esta cota S esté activa).
  2. Definir explícitamente la ventana de integración `[win_t0, win_t1] = [pick_t + cfg.mwp_start_off, pick_t + cfg.mwp_start_off + T_int]`, aplicar `win_ovr_apply(st->sta, MT_MWP, &win_t0, &win_t1)` sobre **esa** ventana, pedir a `wave_get` el rango con guarda `[win_t0 - pre_guard, win_t1 + post_guard]` (`pre_guard = 30.0 s` para ruido/HP/taper, `post_guard = 10.0 s`), y calcular:
     ```c
     i0 = lround((win_t0 - tr.t0) / tr.dt);
     i1 = lround((win_t1 - tr.t0) / tr.dt);
     ```

---

#### H-MWP02 (P0 Crítico) — `Mwp_HighPass` ignorado, ausencia de remoción de línea base pre-P y ausencia de `Mwp_SNR`

- **Ubicación:** `ew_gui_tools/csnmags/csnmags.c`: líneas `339–366`; `mag_config.c`: línea `56`; `csnmags.c`: línea `634`.
- **Síntoma detallado:**
  - `Mwp_HighPass` (`0.01 Hz`) nunca se aplica, sólo se piden `2 s` antes de `pick_t`, y no se resta el desplazamiento medio previo a `P`. Al integrar `tr.x[i] * tr.dt`, cualquier micro-offset o deriva microsísmica de largo periodo crece linealmente con $T_{\text{int}}$.
  - Sin chequeo de `SNR`, en sismos pequeños ($M_L 3.0\text{–}4.8$) la deriva integrada de 3 estaciones regionales supera fácilmente `Mwp = 5.5`, activando `pref_mag_type` (`csnmags.c:634`) y publicando una magnitud preferida completamente falsa.
- **Cómo se repara:**
  1. Con `pre_guard = 30.0 s` (o `60.0 s` si `mwp_highpass < 0.01`), deconvolucionar a desplazamiento usando `mag_resp_convert_ex` con `pre_filt = {0.5 * f_hp, f_hp, 0.40 * f_nyq, 0.48 * f_nyq}` donde `f_hp = (cfg.mwp_highpass > 0.0) ? cfg.mwp_highpass : 0.008`.
  2. Si `cfg.mwp_highpass > 0.0`, aplicar además un filtro pasa-altos Butterworth causal de orden 2 a `f_hp` (habiendo restado antes la media de la ventana pre-P `[win_t0 - 20.0, win_t0 - 1.0]` para que la condición inicial del filtro sea cero y no introduzca escalón transitorio).
  3. **Remoción exacta de línea base pre-P antes de integrar:** Calcular la media `u_base` del desplazamiento en `[win_t0 - 5.0, win_t0 - 0.5]` y restarla (`tr.x[i] -= u_base`) para que en $t = \text{win\_t0}$ el integrando parta centrado en cero.
  4. **Puerta de SNR en banda ancha (`Mwp_SNR`, default `3.0`):** Comparar `rms_signal` (o pico de desplazamiento `max|u_z|`) en `[win_t0, win_t1]` contra `rms_noise` en `[win_t0 - 20.0, win_t0 - 1.0]`. Si `snr < cfg.mwp_snr`, descartar la estación. Asimismo, si el canal `HHZ`/`BHZ` está *clipped*, descartarlo (no usar acelerómetro `HNZ` para `Mwp` salvo que `snr >= 10.0` y $M \ge 6.0$, pues triple integración de `HNZ` amplifica ruido de 16–24 bits en eventos moderados).

---

#### H-MWP03 (P0 Crítico) — Reemplazo de `mx - mn` por la medición bipolar corregida de Tsuboi et al. (1995, 1999)

- **Ubicación:** `ew_gui_tools/csnmags/csnmags.c`: líneas `353–360`.
- **Síntoma detallado:** `mx - mn` mide la diferencia entre el máximo global y el mínimo global de la integral acumulada en cualquier orden temporal y aunque provengan de una rampa lineal de ruido.
- **Cómo se repara:** Implementar la función pura `mag_mwp_integrate_tsuboi(const double *u_nm, long i0, long i1, double dt, double *int_disp_out)`:
  1. Construir la integral acumulada $I[k] = \sum_{j=i_0}^{k} u_{\text{nm}}[j] \cdot dt$ con $I[i_0 - 1] = 0$.
  2. *(Control opcional de rampa residual estilo Tsuboi/SeisComP):* Si la ventana pre-P muestra pendiente lineal residual $\bar{u}_{\text{pre}}$, ya fue removida en H-MWP02.
  3. Encontrar el extremo primario absoluto $P_1$ (con signo, en índice $k_1 \in [i_0, i_1)$ tal que $|I[k_1]|$ es máximo, o el primer pico dominante seguido de inversión).
  4. Buscar el extremo subsiguiente de signo/pendiente opuesta $P_2$ en $k_2 \in (k_1, i_1)$ (el mínimo de $I[k]$ para $k > k_1$ si $P_1 > 0$; el máximo de $I[k]$ para $k > k_1$ si $P_1 < 0$) dentro de una ventana razonable post-$P_1$ (correspondiente al retardo `pP - P`, acotada por `win_t1`).
  5. Evaluar según **Tsuboi et al. (1995, 1999)**:
     - Si $P_1$ y $P_2$ tienen signos opuestos (o si se mide la caída hacia $P_2$ por `pP` sobrepuesta):
       $$D_{\text{eff}} = \max\!\big(|P_1|, \; 0.5\,|P_1 - P_2|\big) \quad \text{o la variante PTWC/Tsuboi } \max\!\big(|P_1|, \; |P_1 - P_2|\big)$$
       **Nota crítica de acoplamiento de calibración:** En Tsuboi et al. (1999) y Whitmore et al. (2002) (usado en PTWC y SeisComP), se define $D = \max(|P_1|, |P_1 - P_2|)$ (o equivalente excursión pico-a-pico dividida por 2 cuando se omite el factor $1/2$ de reflexión libre; específicamente en SeisComP `AMwp` se toma el máximo pico absoluto de $|\int u_z dt|$ tras polinomio de detrend y luego se aplica la regresión de Whitmore $1.186\,M_{wp} - 1.222$). Para evitar doble conteo:
       - Ofrecer `Mwp_PeakMode`:
         - `0` (*estándar SeisComP / Tsuboi 1999 con Whitmore 2002*): $D = \max_{k \in [i_0, i_1)} |I_{\text{detrended}}[k]|$ (o $\max(|P_1|, 0.5|P_1 - P_2|)$) acoplado con Whitmore `1.186 * Mwp - 1.222`.
         - `1` (*Tsuboi 1995 puro sin Whitmore*): $D = \max(|P_1|, |P_1 - P_2|)$ con corrección aditiva $+0.2$.
       - Documentar y validar ambos con un test sintético de fuente triangular + pulso `pP` invertido.

---

#### H-MWP04 (P1 Alto) — Parámetros físicos $\rho(z), \alpha(z)$, corrección de Whitmore et al. (2002), extensión regional (Bernardi et al., 2005) y `corr_mwp`

- **Ubicación:** `mag_config.c:57`, `mag_formula.c:69–80`, `csnmags.h:126`, `mag_sta.c:73–95`.
- **Síntoma detallado:**
  - `mwp_rho = 2700`, `mwp_alpha = 6000`, `mwp_fp = 0.6` modelan granito cortical superior. En Chile la gran mayoría de los sismos $M_w \ge 5.0$ nuclean en el contacto interplaca ($30\text{–}55\text{ km}$) o dentro del slab oceánico ($60\text{–}200\text{ km}$) y las ondas P regionales/telesísmicas viajan por el manto superior ($\rho \approx 3400\text{ kg/m}^3, \alpha \approx 7900\text{ m/s}$). La diferencia en $\rho \alpha^3$ es un factor $2.87$ ($\approx 0.30$ unidades de $M_w$).
  - Tampoco existe la corrección dependiente de magnitud de Whitmore et al. (2002) citada en `docs/MAGS_eng.md` (§3.2 línea 157: `Mw = 1.186*Mwp - 1.222`), ni corrección regional por distancia, ni `corr_mwp` en `MagStation`.
- **Cómo se repara:**
  1. Actualizar defaults de Tsuboi/SeisComP o usar modelo de 2 capas por profundidad hipocentral (`Mwp_DepthModel 1` default):
     - Si `depth < 35.0 km` (cortical): $\rho_s = 2800\text{ kg/m}^3, \alpha_s = 6500\text{ m/s}$ (impedancia media fuente-receptor $\sqrt{\rho_s \rho_r}\,\alpha_s^{5/2}\alpha_r^{1/2}$ con receptor cortical $\rho_r=2750, \alpha_r=6000$), o permitir los valores escalares de Tsuboi ($\rho = 3400, \alpha = 7900, F_p = 1.0$ donde $F_p = \bar{\mathcal{R}}^P \cdot C_{\text{free}} \approx 0.52 \times 1.92 \approx 1.0$) cuando se activa Whitmore (2002), ya que los coeficientes `1.186` y `-1.222` de Whitmore fueron calibrados exactamente sobre $\rho = 3400, \alpha = 7900$.
  2. Añadir en `MagConfig` claves opcionales:
     - `Mwp_WhitmoreCorr 1` (default `1` o configurable) y `Mwp_LinCorr 1.186 -1.222` ($M_{wp}^{\text{out}} = a \cdot M_{wp}^{\text{raw}} + b$, aplicada a nivel de red o por estación según convención SeisComP — en SeisComP se aplica a la magnitud de red o por estación antes de promediar; aplicarla por estación permite ver residuales coherentes en la GUI de `csnhypodbpQT`!).
     - `Mwp_DistCorr 0.0 0.0` (coeficientes opcionales $d_1 \log_{10}(\Delta) + d_2$ estilo Bernardi et al. 2005 para ajuste empírico con el catálogo CMT del CSN).
  3. Añadir `double corr_mwp;` en `MagStation` (`csnmags.h`) y soportar una 4.ª columna opcional en `StaCorrFile` (`sscanf(line, "%31s %lf %lf %lf %lf", sta, &cml, &cmb, &cms, &cmwp)` con default `0.0` si el archivo existente sólo tiene 3 columnas, manteniendo 100 % retrocompatibilidad).

---

#### H-MWP05 (P2 Medio) — Implementación del Régimen B `Mwpd` (Lomax & Michelini, 2009) para $M_w \ge 7.5\text{–}8.0$

- **Ubicación:** `docs/MAGS_eng.md` (§3.2 líneas 141–166); ausente en `csnmags.c`.
- **Síntoma detallado:** En terremotos gigantes ($M_w \ge 8.0$), la duración de ruptura $T_0$ supera cualquier ventana fija corta o requiere medir $T_0$ sobre la envolvente de alta frecuencia de P.
- **Cómo se repara (extensión modular):**
  1. En una función separada `compute_mwpd_duration(...)` (en un nuevo archivo `mag_mwpd.c` o en `mag_amp.c`):
     - Cuando la primera pasada de `Mwp` arroje `ev->net[MT_MWP] >= 7.5` (o configurable `Mwpd_Threshold 7.5`), para estaciones con $\Delta \ge 8^\circ$ (donde $t_S - t_P \ge 85\text{ s}$):
     - Filtrar copia de la traza vertical cruda en alta frecuencia `1.0–5.0 Hz`, calcular envolvente cuadrática suavizada $E(t)$, hallar $E_{\max}$ tras `t_P`, y medir $T_0$ como el tiempo hasta que $E(t)$ cae de forma sostenida por debajo de $w_{\text{end}} \cdot E_{\max}$ ($w_{\text{end}} \approx 0.10\text{–}0.20$ según Lomax & Michelini 2009), acotado siempre por $t_S - \text{margen}$.
     - Integrar el desplazamiento positivo/envolvente en $[t_P, t_P + T_0]$ aplicando corrección de atenuación de Lomax & Michelini (2009), registrar diagnóstico `Mwpd` y `Theta = log10(M0 / T0^3)` en el log de `csnmags` y marcar advertencia si `|Mwp - Mwpd| > 0.2`.

---

### 3.4 Hallazgos en `Mb` y `Ms`

---

#### H-MB01 (P1 Alto) — Mejoras IASPEI en `compute_mb` y corrección de `mag_amp_period`

- **Ubicación:** `ew_gui_tools/csnmags/csnmags.c`: líneas `369–414`; `mag_amp.c`: líneas `55–83`.
- **Síntoma detallado:**
  1. **Bug de índices en `mag_amp_period` (`mag_amp.c:73–82`):** Toma índices enteros *interiores* al lóbulo en ambos cruces por cero (`zc_before = i` y `zc_after = i`), acortando sistemáticamente el periodo en $\sim 2\cdot dt$ y devolviendo `0.0` en pulsos estrechos.
  2. **Sustitución ciega de periodo:** Si `per <= 0.0 || per > 5.0`, `csnmags.c:407` sustituye `per = c->cfg.mb_period` (`1.0 s`) en vez de descartar una medición inválida; además IASPEI exige $T < 3.0\text{ s}$ para $m_b$.
  3. **Ventana sin cota S y override roto:** Si se baja `Mb_MinDelta` en la GUI (p. ej. a $2^\circ$), `mb_window = 30 s` invade la onda S; además `i0, i1` ignoran `win_ovr_apply`.
  4. **Pre-buffer de `1.0 s` insuficiente y `Mb_SNR` ignorado:** El pasabanda causal `0.5–2.0 Hz` necesita al menos `5–10 s` antes de `pick_t` para estabilizar su transitorio, y `mb_snr` nunca se evalúa.
  5. **Tabla $Q(\Delta)$ 1D sin profundidad focal:** Para sismos chilenos de profundidad intermedia ($h = 80\text{–}250\text{ km}$), $Q(\Delta, h)$ de Gutenberg-Richter / Veith-Clawson varía hasta $0.4\text{–}0.6$ unidades respecto a $h = 0$.
- **Cómo se repara:**
  1. En `mag_amp_period`: interpolar linealmente ambos cruces por cero con precisión sub-muestra:
     ```c
     double y1 = x[i - 1] - mean, y2 = x[i] - mean;
     zc_before = (double)(i - 1) + fabs(y1) / (fabs(y1) + fabs(y2));
     ```
     y análogamente entre `i` e `i + 1` para `zc_after`:
     ```c
     double y1 = x[i] - mean, y2 = x[i + 1] - mean;
     zc_after = (double)i + fabs(y1) / (fabs(y1) + fabs(y2));
     ```
  2. En `compute_mb`:
     - Acotar la ventana por defecto a `min(cfg.mb_window, dt_sp - 2.0)` (respetando `win_ovr_apply` sobre `[win_t0, win_t1]` y calculando `i0, i1` desde `win_t0, win_t1`).
     - Pedir `15.0 s` de pre-guarda antes de `win_t0` para estabilizar el filtro y medir `Mb_SNR` en `[pick_t - 12.0, pick_t - 2.0]`. Si `snr < cfg.mb_snr`, descartar.
     - Exigir periodo físico IASPEI `0.2 <= per && per <= 3.0`: si está fuera de rango, **descartar la estación** en vez de inventar `per = 1.0`.
     - Soportar opcionalmente tabla 2D `Tab2D` $Q(\Delta, h)$ si el archivo `Mb_QTable` comienza con cabecera `# Q2D` (filas $\Delta$, columnas de profundidad `0, 33, 75, 100, 150, 200, 300, 600 km`), manteniendo 100 % compatibilidad con tablas 1D de 2 columnas.

---

#### H-MS01 (P1 Alto) — Ventana de velocidad de grupo Rayleigh para `Ms_20` y soporte `Ms_BB` regional/telesísmico

- **Ubicación:** `ew_gui_tools/csnmags/csnmags.c`: líneas `416–455`; `mag_config.c`: líneas `72–81, 176`; `mag_formula.c`: líneas `95–101`.
- **Síntoma detallado:**
  1. Con `[pick_t, pick_t + 400 s]`, para **toda** distancia $\Delta \ge 20^\circ$ ($2224\text{ km}$), el tren Rayleigh ($U \approx 2.8\text{–}4.0\text{ km/s}$) llega después de `pick_t + 450 s`, quedando completamente fuera de la ventana.
  2. `Ms_Band` actualiza `c->ms_band_lo/hi` pero no `c->ms.band_lo/hi`.
  3. No valida que el periodo medido en `Ms_20` pertenezca a $[16, 25]\text{ s}$ (IASPEI: $18\text{–}22\text{ s}$) ni evalúa `SNR`.
  4. `ms_variant == 1` (`Ms_BB` banda ancha IASPEI 2013) está declarado en `MagConfig` pero no implementado.
- **Cómo se repara:**
  1. Anclar la ventana por defecto de `Ms` en la **velocidad de grupo superficial** desde el tiempo origen `ev->t0` y la distancia epicentral `epi_km`:
     - Velocidades de grupo Rayleigh: $U_{\max} = 4.2\text{ km/s}$, $U_{\min} = 2.6\text{ km/s}$ (configurables vía `Ms_GroupVel 2.6 4.2`, conservando `Ms_Window` como ancho mínimo o fallback si el usuario fija ventana relativa).
     - Ventana física: `win_t0 = fmax(pick_t, ev->t0 + epi_km / 4.2 - 30.0)` y `win_t1 = ev->t0 + epi_km / 2.6 + 60.0` (acotada a los datos disponibles o a `win_ovr_apply` si hay override manual de la GUI).
     - Nota operativa importante: en tiempo real inmediato (pocos segundos tras el origen), los datos de Rayleigh aún no existen en `wstore` (tardan $\Delta_{\text{km}}/3.0\text{ s}$ en llegar); gracias al filtro de periodo y `Ms_SNR` (default `3.0` respecto a pre-P filtrado a 20 s), `compute_ms` devolverá limpiamente `ok = 0` en vez de publicar un `Ms` falso medido sobre ruido o sobre la P.
  2. Unificar `c->ms.band_lo/hi` con `c->ms_band_lo/hi` en `mag_config.c`.
  3. En variante `Ms_20` (`ms_variant == 0`): validar `16.0 <= per && per <= 25.0` (descartar si no cumple).
  4. En variante `Ms_BB` (`ms_variant == 1`, estándar IASPEI 2013 Bormann & Dewey 2012):
     - Deconvolucionar a **velocidad** en `nm/s` (o derivar desplazamiento filtrado en banda ancha `0.0167–0.333 Hz`, es decir `3–60 s`), medir $V_{\max}$ zero-to-peak en la ventana Rayleigh y aplicar:
       $$M_s(\text{BB}) = \log_{10}\!\left(\frac{V_{\max,\text{nm/s}}}{2\pi}\right) + 1.66\,\log_{10}(\Delta_{\text{deg}}) + 0.3$$
       válida desde **$\Delta = 2^\circ$ hasta $160^\circ$**, permitiendo obtener `Ms` con la red regional chilena cuando el usuario habilite `Ms_Variant 1` y `Ms_MinDelta 2.0`.

---

## 4. Plan de Ejecución Paso a Paso (Guía para el Agente Implementador)

> **Reglas estrictas para el agente que ejecute este plan:**
> 1. **No romper interfaces externas:** Conservar todas las claves existentes de `csnmags.d`, el formato de `WindowOverridesFile` (`STA KIND T0_EPOCH T1_EPOCH`), la firma CLI de `csnmags` (anillo, offline `<hypos.jsonl> <traces>`, `--store`, `--test-arc`) y el formato `TYPE_MAGNITUDE` (`wr_mag_scnl`). `csnhypodbp` y `csnhypodbpQT` leen `csnmags.d` directamente; cualquier clave nueva debe tener valor por defecto razonable en `mag_config_defaults()`.
> 2. **Compilar y pasar tests al cierre de cada fase:** Ejecutar `make clean && make check` dentro de `ew_gui_tools/csnmags` verificando cero warnings con `-Wall -Wextra`.
> 3. **No tocar `ew_8.0/`** (árbol vendorizado de solo lectura).

---

### Fase 1: Saneamiento Crítico de Infraestructura, Tiempo, SDS y Parser ARC
*(Resuelve H-T01, H-T03 y la parte estructural de H-T04)*

1. **`mag_formula.c` (`mag_ymdhms_epoch`):**
   - Conservar la fracción de `double ss`: sumar `ss` en coma flotante al epoch entero de `days * 86400 + hh * 3600 + mi * 60`.
   - Añadir test en `test/test_formula.c` verificando `mag_ymdhms_epoch(2024, 5, 1, 12, 30, 45.678)` con tolerancia `1e-6`.
2. **`wave_source.c` (`sds_get` y `trace_get`):**
   - Sustituir `MS_HPTIME2EPOCH(msr_starttime(msr))` por `(double)msr_starttime(msr) / (double)HPTMODULUS`.
   - Actualizar `filled` sólo dentro del bucle de copia cuando `0 <= k && k < cap` (`if (k + 1 > filled) filled = k + 1;`). Nunca permitir `out->n > cap`.
   - Contabilizar muestras efectivamente pobladas `populated` en el rango solicitado y poblar un campo nuevo `double coverage;` (`0.0..1.0`) en `MagTrace` para descartar trazas con gaps severos (`coverage < 0.85`).
   - En `trace_get`, ubicar cada paquete en un buffer dimensionado a `[t0, t1]` usando `off = lround((e->starttime - t0) * rate)` igual que `sds_get`, evitando desalineación si hay gaps entre paquetes.
3. **`csnmags.c` (`parse_arc`, `event_update_net`, `ring_run`, agrupación por estación):**
   - Implementar `parse_arc_num_implied(const char *s, int len, double scale)`: copia `len` bytes, si hay `'.'` usa `strtod`, si no usa `strtod / scale`.
   - Leer `originTime` completo (`YYYYMMDDHHMM` + `parse_arc_num_implied(msg + 12, 4, 100.0)`).
   - Leer `ev->depth = parse_arc_num_implied(msg + 31, 5, 100.0)` (clamp a `[0.0, 800.0]`).
   - Resetear los acumuladores por estación (`ev->nsta`, `ev->sm`, `ev->calc`, `ev->used`, `ev->err`, `ev->drop_s`, `ev->ml_vert`) al inicio de cada nueva versión en `parse_arc` y de cada evento en `offline_run`.
   - En `parse_arc`, extraer tanto la fase P (`line[14]`, `line + 29`, 5 chars, peso `line[16]`) como la fase S (`line[47]`, `line + 41`, 5 chars, peso `line[49]`).
   - Agrupar todas las fases del evento en un arreglo por estación `MagStaPhase { int sidx; char loc[8]; int has_p, has_s; double t_p, t_s; }` antes de calcular magnitudes. Cambiar la firma de `ComputeFn` para recibir `(const MagStaPhase *sp)` de modo que cada estación se procese **una sola vez por escala**, disponiendo simultáneamente de `t_p` y `t_s`.
   - Corregir el UB en `event_update_net`: `vals[k] = ev->sm[type][k].mag; k++;`.
   - Reemplazar el chequeo `mag > 0.0` por `ok && isfinite(mag) && mag >= -2.0 && mag <= 10.0` en `csnmags.c` y `mag_out.c`.
   - Soportar `OutRing != InRing` adjuntando `out_region` cuando difieran.

---

### Fase 2: Pipeline de Señal, Deconvolución Estabilizada, SNR y Respuestas PZ
*(Resuelve H-T02 y prepara primitivas para Fase 3–5)*

1. **`mag_response.c` y `csnmags.h`:**
   - Añadir `mag_detrend_linear(double *x, long n)` y `mag_taper_tukey(double *x, long n, double alpha)`.
   - Implementar `mag_resp_convert_ex(const MagPZ *orig, const MagPZ *target, double *x, long n, double dt, const double f4[4], double taper_alpha)`:
     -Ejecutar `mag_detrend_linear` $\to$ `mag_taper_tukey` $\to$ `nfft = next_pow2(n + 2 * m_taper)` $\to$ FFT $\to$ división con *water-level* `1e-4 * wmax` multiplicada por el filtro coseno de 4 esquinas `W(f)` (forzando `re[0] = im[0] = 0.0` en $f = 0\text{ Hz}$ siempre) $\to$ IFFT.
   - Mantener `mag_resp_convert(...)` llamando a `mag_resp_convert_ex` con `f4 = {0.005, 0.01, 0.40/dt, 0.48/dt}` y `taper_alpha = 0.05`.
2. **`mag_amp.c`:**
   - Añadir `int mag_trace_clipped(const double *raw, long i0, long i1, double clip_thresh)` (detecta `|raw[i]| >= clip_thresh` o $\ge 4$ muestras consecutivas idénticas con `|raw[i]| > 1e4`).
   - Añadir `double mag_rms_range(const double *x, long n, long i0, long i1)` (RMS restando la media local del tramo `[i0, i1)`).
   - Corregir `mag_amp_peak2peak`: inicializar `mn = mx = x[i0]` y reemplazar el bucle interno por deque monótono $O(N)$.
   - Corregir `mag_amp_period`: usar interpolación lineal sub-muestra en `zc_before` y `zc_after`.
3. **`csnmags.c` (`deconv`) y `tools/fetch_responses.py`:**
   - En `deconv()`: si `!r.has_pz` y `!cfg->allow_gain_fallback`, devolver `-1` (y loguear en `cfg->debug`).
   - En `tools/fetch_responses.py`: calcular siempre `a0` evaluando `abs(den / num)` directamente en `s = j * 2 * pi * f0` (`InstrumentSensitivity/Frequency`) antes de añadir los ceros de conversión a desplazamiento.
4. **Tests (`test/test_pz.c` y `test/test_amp.c`):**
   - Añadir test de deconvolución de una sinusoide montada sobre un **offset DC de `+25000` cuentas + rampa lineal** con un PZ realista de 2 polos y 3 ceros: verificar que la amplitud recuperada tiene error $< 2\%$ (frente al fallo catastrófico actual).
   - Añadir test de `mag_amp_peak2peak` con señal estrictamente positiva (`+100 + 5*sin(...)`) y test de `mag_amp_period` con frecuencias no divisoras de `fs`.

---

### Fase 3: Modernización de `ML` (Magnitud Local)
*(Resuelve H-ML01, H-ML02, H-ML03)*

1. **`mag_config.c` y `csnmags.h`:**
   - Cambiar default `c->ml_dist_type = 0` (distancia hipocentral IASPEI; verificar si los `.d` de producción especifican `Ml_DistType` explícitamente) y `c->ml_sg_speed = 3.3`.
   - Añadir claves opcionales:
     - `Ml_HorizMode` (`0` = media geométrica $\sqrt{A_1 A_2}$, `1` = media aritmética, `2` = máximo; default `0` o `2` según se desee continuidad con histórico — usar `0` para estándar IASPEI 2013).
     - `Ml_ClipCounts` (default `8.0e6`).
     - `Ml_LogA0Table` (default `""`).
2. **`compute_ml` (`csnmags.c`):**
   - Exigir `sp->has_p`.
   - Calcular `[win_t0, win_t1]` dependiente de `dist_km` (hipocentral) y de `sp->t_s` (si `sp->has_s`, usarla como $t_{S,\text{ref}}$; si no, `pick_t + hypo_km / 8.0`), según las fórmulas de **H-ML01**, y aplicar `win_ovr_apply(st->sta, MT_ML, &win_t0, &win_t1)`.
   - Extraer traza con guarda `[fmin(pick_t - 15.0, win_t0 - 5.0), win_t1 + 5.0]`.
   - Probar listas ampliadas Componente 1 `{"HHE","HH1","BHE","BH1","HNE","HN1",NULL}` y Componente 2 `{"HHN","HH2","BHN","BH2","HNN","HN2",NULL}`:
     - Antes de deconvolucionar, verificar `coverage >= 0.85` y `!mag_trace_clipped(...)`; si un `HH*`/`BH*` está saturado, descartarlo y seguir al `HN*` de la misma orientación.
     - Deconvolucionar con `mag_resp_make_wa(&wa, cfg.wa_period, cfg.wa_damp, 1.0)` (ganancia unitaria en nm de suelo equivalente WA; escalar por `cfg.wa_gain / 2080.0` sólo si el usuario configuró otra ganancia distinta de `2080`).
     - Evaluar `Ml_SNR` comparando la amplitud en `[i0, i1]` contra la ventana de ruido pre-P `[pick_t - 12.0, pick_t - 2.0]`.
     - Medir amplitud según `cfg.ml_amp_mode` (`0` zero-to-peak, `1` half peak-to-peak con `cfg.ml_slide_len`).
   - Respetar `cfg.ml_require2h` y combinar las dos horizontales válidas según `cfg.ml_horiz_mode` (cayendo a vertical sólo si ambas horizontales fallaron y `cfg.ml_allow_vert == 1`).
   - Evaluar tabla regional (`mag_calib_for`) $\to$ `Ml_LogA0Table` $\to$ polinomio `Ml_Coeffs` + `st->corr_ml`.

---

### Fase 4: Rediseño Completo de `Mwp` y Adición de `Mwpd`
*(Resuelve H-MWP01, H-MWP02, H-MWP03, H-MWP04, H-MWP05)*

1. **`mag_config.c`, `csnmags.h` y `mag_sta.c`:**
   - Añadir `corr_mwp` en `MagStation` y leer 4.ª columna opcional en `mag_sta_apply_corr`.
   - Actualizar/añadir claves de configuración `Mwp`:
     - Mantener `Mwp_Rho` (default `3400.0`), `Mwp_Alpha` (default `7900.0`), `Mwp_Fp` (default `1.0`) — valores canónicos de Tsuboi/Whitmore/SeisComP — más `Mwp_CrustalModel 1` opcional si se desea interpolar corteza/manto por profundidad cuando Whitmore está apagado.
     - `Mwp_SNR` (default `3.0`).
     - `Mwp_Whitmore 1` (default `1`) y `Mwp_LinCorr 1.186 -1.222`.
     - `Mwp_DistCorr 0.0 0.0` (términos regionales opcionales $d_1 \log_{10}(\Delta) + d_2$).
     - `Mwp_MinDelta` (default `1.5` grados ahora que la ventana está protegida contra la onda S).
     - `Mwpd_Enable 1`, `Mwpd_MinMag 7.5`, `Mwpd_MinDelta 8.0`.
2. **Tabla ligera de retardo $S - P$ (`mag_formula.c`):**
   - Implementar `double mag_sp_delay_s(double delta_deg, double depth_km)` con interpolación bilineal sobre una minitabla IASP91 embebida en `const static double` ($\Delta \in \{0.5, 1, 2, 3, 5, 8, 10, 15, 20, 30, 40, 60, 80, 100^\circ\} \times h \in \{10, 50, 120, 250, 600\text{ km}\}$). Cero archivos externos y exactitud $< 1.5\text{ s}$ en todo el globo.
3. **`compute_mwp` (`csnmags.c`) + `mag_mwp_integrate` (`mag_formula.c` o `mag_amp.c`):**
   - Calcular `dt_sp = (sp->has_s && sp->t_s > sp->t_p) ? (sp->t_s - sp->t_p) : mag_sp_delay_s(dist_deg, ev->depth)`.
   - Calcular `t_int = fmin(cfg.mwp_t0, dt_sp - fmax(2.5, 0.12 * dt_sp))`; si `t_int < 5.0` y no hay override manual, retornar `ok = 0`.
   - Definir `win_t0 = sp->t_p + cfg.mwp_start_off`, `win_t1 = win_t0 + t_int`, y aplicar `win_ovr_apply(st->sta, MT_MWP, &win_t0, &win_t1)`.
   - Pedir traza `{"HHZ", "BHZ", NULL}` (solo velocidad banda ancha; permitir `"HNZ"` únicamente si `HHZ/BHZ` está *clipped* y el evento preliminar o el pico de aceleración supera umbral fuerte) en `[win_t0 - 40.0, win_t1 + 10.0]`.
   - Rechazar si `coverage < 0.90` o `mag_trace_clipped`.
   - Deconvolucionar a desplazamiento (`nm`) con `mag_resp_convert_ex` y `f_hp = fmax(0.002, cfg.mwp_highpass)`.
   - Restar la media y tendencia estimadas en la ventana pre-P `[win_t0 - 15.0, win_t0 - 0.5]`; si `cfg.mwp_highpass > 0`, filtrar pasa-altos orden 2.
   - Verificar `SNR`: `rms(win_t0..win_t1) / rms(win_t0-20..win_t0-1) >= cfg.mwp_snr`.
   - Integrar `I[k]` en `[i0, i1]` y extraer `D_nm_s` con el algoritmo bipolar de Tsuboi (**H-MWP03**), descartando si la integral no presenta un extremo físico claro antes del borde `i1` o está dominada por deriva monótona de un solo signo sin inflexión cuando $T_{\text{int}}$ es larga.
   - Calcular `mwp_raw = mag_mwp(D_nm_s, dist_km, dist_deg, rho, alpha, fp)`.
   - Aplicar corrección lineal de Whitmore (`if (cfg.mwp_whitmore) mwp = cfg.mwp_lin_a * mwp_raw + cfg.mwp_lin_b;`), corrección regional por distancia y `+ st->corr_mwp`.
4. **Segunda pasada opcional `Mwpd` (Régimen B):**
   - Si `cfg.mwpd_enable && ev->calc[MT_MWP] && ev->net[MT_MWP] >= cfg.mwpd_min_mag`, ejecutar `compute_mwpd_event` sobre estaciones con $\Delta \ge \text{cfg.mwpd\_min\_delta}$, midiendo $T_0$ en la envolvente `1–5 Hz` de P, integrando en $[t_P, t_P + T_0]$ y emitiendo diagnóstico en `logit` (`Mwpd`, `T0_med`, `Theta` y alerta si `|Mwp - Mwpd| > 0.2`).

---

### Fase 5: Ajustes Estándar IASPEI en `Mb` y `Ms`
*(Resuelve H-MB01 y H-MS01)*

1. **`compute_mb` (`csnmags.c`):**
   - Acotar `win_t1 = sp->t_p + fmin(cfg.mb_window, dt_sp - 2.0)` y aplicar `win_ovr_apply` **antes** de calcular `i0, i1`.
   - Extraer con `15.0 s` de pre-guarda, deconvolucionar con `f4 = {0.2, 0.4, 4.0, 6.0}`, aplicar `mag_bandpass` (`0.5–2.0 Hz`) y verificar `Mb_SNR` respecto a `[t_p - 12.0, t_p - 2.0]`.
   - Medir `amp` y `per` (ya con interpolación sub-muestra). Si `per < 0.2 || per > 3.0`, descartar la estación (`ok = 0`).
   - Evaluar tabla `Q` regional (`mag_calib_for`) o global (con soporte opcional 2D $Q(\Delta, h)$).
2. **`compute_ms` (`csnmags.c` y `mag_config.c`):**
   - Sincronizar `Ms_Band` en `MagConfig` y añadir `Ms_SNR` (default `3.0`) y `Ms_GroupVel` (default `2.6 4.2` km/s).
   - Calcular ventana Rayleigh `[ev->t0 + epi_km / u_max - 30.0, ev->t0 + epi_km / u_min + 60.0]` (aplicando `win_ovr_apply` si el usuario la ajustó manualmente en la GUI).
   - Pedir `60.0 s` de pre-guarda, deconvolucionar con `f4 = {0.01, 0.02, 0.40, 0.60}`.
   - Si `ms_variant == 0` (`Ms_20`): filtrar en `ms_band_lo..ms_band_hi` (`0.045–0.056 Hz`), validar `Ms_SNR`, exigir `16.0 <= per && per <= 25.0` y evaluar Praga.
   - Si `ms_variant == 1` (`Ms_BB`): filtrar en `0.0167–0.333 Hz` (`3–60 s`), derivar velocidad vertical $v_z(t)$ en `nm/s`, validar `Ms_SNR`, medir $V_{\max}$ y calcular $\log_{10}(V_{\max}/(2\pi)) + k_1\log_{10}(\Delta) + k_2$.

---

### Fase 6: Estadística Robusta de Red, Calibración Regional y Suite de Verificación
*(Resuelve H-T04 estadístico y H-T05)*

1. **`mag_calib.c`:** Pre-cargar las tablas de cada `RegionCalib` en `mag_calib_load` y conectar `mag_calib_for` en `csnmags.c`.
2. **`mag_net` (`mag_formula.c`):**
   - Implementar `mad_of(const double *a, int n, double med)` que devuelva `1.4826 * median(|a[i] - med|)`.
   - Si `use_median == 1`: retornar `med` y `*sigma_out = mad_of(per_sta, n, med)`.
   - Si `use_median == 0`: cuando `n >= 3` y `trunc_k > 0`, usar centro robusto `med` y escala `s_rob = fmax(0.15, mad_of(per_sta, n, med))` para rechazar estaciones con `|per_sta[i] - med| > trunc_k * s_rob`, calcular la media aritmética y la desviación estándar muestral `sqrt(sum2 / (used - 1))` de los sobrevivientes.
3. **Nuevos tests obligatorios en `ew_gui_tools/csnmags/test/`:**
   - **`test_formula.c`:**
     - Precisión fraccionaria de `mag_ymdhms_epoch`.
     - Sismos con `ML < 0` (p. ej. `amp_nm = 2.0` a `10 km` $\implies M_L \approx -0.66$).
     - Robustez de `mag_net` con 1 outlier extremo (`{4.2, 4.3, 4.1, 4.2, 9.8}`) tanto en mediana (`MAD < 0.2`) como en media truncada (descarta `9.8` sin sufrir *masking*).
     - Tabla `mag_sp_delay_s` en distancias locales, regionales y telesísmicas.
   - **`test_amp.c`:**
     - `mag_amp_peak2peak` sobre señal con offset positivo puro y equivalencia exacta contra barrido ingenuo.
     - `mag_amp_period` sub-muestra con error $< 1\%$ a `fs = 20 Hz`.
     - `mag_trace_clipped` sobre traza saturada a `8.38e6` cuentas.
   - **`test_pz.c`:**
     - Deconvolución de pulso de fuente sintético (triángulo de Brune / momento conocido $M_0 = 10^{19}\text{ N}\cdot\text{m}$ + fase `pP` invertida) contaminado con offset DC de `+15000` cuentas, verificando que `compute_mwp` / `mag_mwp_integrate` recupera $M_w = 6.60 \pm 0.10$.
   - **`test_arc_parse` (nuevo o en `test_offline.sh`):**
     - Tarjeta ARC sintética con `depth = 125.40 km` (`12540`), centésimas de segundo implícitas y fases P+S: verificar que `csnmags --test-arc` lee `125.4 km`, anula `Ms` por profundidad (`> 60 km`) y respeta sub-segundos.

---

## 5. Referencias Bibliográficas Clave Aplicadas en este Plan

1. **Bormann, P., & Dewey, J. W. (2012) / IASPEI (2013).** *The new IASPEI standards for determining magnitudes from digital data and their relation to classical magnitudes.* NMSOP-2, IS 3.3. (Estándares de $M_L$ hipocentral con constante $-2.09$, $m_b$, $M_s(20)$ y $M_s(\text{BB})$).
2. **Tsuboi, S., Abe, K., Takano, K., & Yamanaka, Y. (1995).** *Rapid determination of $M_w$ from broadband P waveforms.* BSSA, 85(2), 606–613. (Ecuación fundamental de $M_{wp}$ y corrección bipolar $\max(|p_1|, |p_1 - p_2|)$).
3. **Tsuboi, S., Whitmore, P. M., & Sokolowski, T. J. (1999).** *Application of $M_{wp}$ to deep and teleseismic earthquakes.* BSSA, 89(5), 1345–1351.
4. **Whitmore, P. M., Tsuboi, S., Hirshorn, B., & Sokolowski, T. J. (2002).** *Theory and application of $M_{wp}$ in the Pacific Tsunami Warning Center.* Science of Tsunami Hazards, 20(3), 187–192. (Calibración lineal $M_w = 1.186\,M_{wp} - 1.222$).
5. **Bernardi, F., Braunmiller, J., & Giardini, D. (2005).** *Regional moment magnitude determination using $M_{wp}$.* JGR: Solid Earth, 110(B5), B05303. (Extensión de $M_{wp}$ a distancias regionales $\Delta < 30^\circ$, ventanas acotadas antes de S y correcciones de atenuación/estación).
6. **Kanamori, H., & Rivera, L. (2008).** *Source inversion of W phase: speeding up seismic tsunami warning.* GJI, 175(1), 222–238. (Física de la Fase W vs onda P de cuerpo y deconvolución recursiva causal en dominio del tiempo).
7. **Lomax, A., & Michelini, A. (2009).** *$M_{wpd}$: a duration–amplitude procedure for rapid determination of earthquake magnitude and tsunamigenic potential from P waveforms.* GJI, 176(1), 200–214.
8. **Uhrhammer, R. A., & Collins, E. R. (1990).** *Synthesis of Wood-Anderson seismograms from broadband digital records.* BSSA, 80(3), 702–716.
