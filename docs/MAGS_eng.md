# Rapid Magnitude Determination — Methodology and Implementation Notes

**Scope.** Local, body-wave, surface-wave and P-wave moment magnitudes derived from phase picks and a hypocentral solution. The document describes the measurement model, the corrections that belong to each scale, and the implementation surface. It deliberately avoids quoting operational window lengths as if they were part of the method: they are configuration, and the method is defined by the physics, not by a number.

---

## 1. Processing chain

```
picks + hypocentre (ARC)
        │
        ├─ waveform request: indexed store (recent) or SDS (archived)
        │
        ├─ instrument response removal (SAC PZ, water level)
        │
        ├─ per-station amplitude / period measurement
        │
        ├─ per-station magnitude
        │
        └─ network magnitude (median or trimmed mean) → message per scale
```

A station contributes to a scale only if it has the required phase: ML, Mb and Mwp are anchored on P; Ms accepts P or S. The station must match the metadata table on station, network and channel; a channel-code mismatch removes it silently.

---

## 2. Signal preparation

### 2.1 Waveform source

Recent data are read from the indexed store; data older than a configured age are read from an SDS archive. If the SDS is not configured, only the store is used. Requests are per channel; the first channel available in the preference list is used, and amplitudes are not averaged across components.

### 2.2 Instrument response

Response files are SAC PZ (`CONSTANT`, `ZEROS`, `POLES`):

```
H(s) = k · ∏(s − z_i) / ∏(s − p_j),    s = j2πf
```

Deconvolution is performed in the frequency domain with water-level regularization at a fraction of the maximum response amplitude, then transformed back to the time domain. Two target responses are used:

| Target | Definition | Used by |
|---|---|---|
| Wood–Anderson | `T0 = 0.8 s`, `h = 0.7`, gain 2080 | ML |
| Flat displacement | unit gain | Mwp, Mb, Ms |

The Wood–Anderson constants are those of Uhrhammer & Collins (1990), adopted by the IASPEI standard. If no PZ is available, the trace is scaled by the station gain from the metadata table; that fallback is only as good as the gain calibration.

### 2.3 Measurement primitives

- **Zero-to-peak**: `max|x|` over the selected interval.
- **Half peak-to-peak**: `0.5·(max − min)` over a sliding window; used for ML as the zero-to-peak equivalent of a symmetric Wood–Anderson trace.
- **Period**: from zero crossings in the selected interval.
- **Band-pass**: Butterworth; an order-4 section is applied as two passes.

All amplitudes are measured on the **deconvolved** trace. Long-period noise introduced by deconvolution propagates into Ms and must be controlled by the band selection and by the window.

---

## 3. Magnitudes

### 3.1 ML — local magnitude

**Observable.** Maximum Wood–Anderson displacement of the S-wave train and short-period surface waves on the horizontal components.

**Procedure.**

1. Deconvolve each horizontal to the Wood–Anderson response.
2. Normalize by the Wood–Anderson gain.
3. Measure the maximum excursion in the S-wave train.
4. Take the larger of the two horizontals; the vertical is used only as a fallback.

**Equation.**

```
ML = log10(A) + corr(R)
```

Two equivalent parameterizations are in use:

```
corr(R) = c1·log10(R) + c2·R + c3            (Hutton–Boore form)
corr(R) = interp(−logA0)(R)                  (tabulated attenuation)
```

The additive constant and the amplitude unit are **coupled**: Hutton–Boore is written for Wood–Anderson amplitude in mm with the distance normalized at 100 km, while the digital IASPEI form uses the same linear coefficients with the amplitude in nm and a different constant. The constant must always be quoted together with the unit. A tabulated `−logA0` replaces the polynomial; it is a calibration, not an additional correction.

**Distance.** The standard is hypocentral distance for the digital form and 100 km-normalized hypocentral distance for the original Hutton–Boore form. Some implementations use epicentral distance; the choice must be stated because it changes the correction at depth. The `1/R` term and the anelastic term are the only distance corrections in the scale.

**Measurement window.** The amplitude is a maximum over the S train, so the search interval must start after the P coda and extend beyond the S arrival at the station distance. The S−P delay grows with distance (approximately 13 s per degree for crustal Vp/Vs), so the window is **distance-dependent by construction**; a single interval in seconds cannot be correct for a whole network.

**Station corrections.** Static station terms (`cML`) and a regional `−logA0` table absorb local site and path effects.

**Applicability.** Local to near-regional distances (up to about 1000 km). Beyond that the Wood–Anderson amplitude is no longer representative of the source.

**Saturation.** ML is not designed for large events; it tends to level off and is not a magnitude for M > 7.

**References.** Richter (1935); Hutton & Boore (1987); Uhrhammer & Collins (1990); IASPEI (2013).

---

### 3.2 Mwp and Mwpd — moment magnitude from the P wave

**Observable.** Far-field vertical P displacement. For a point double-couple in a homogeneous whole space,

```
u_z(t) = (1 / 4πρα³r) · Ṁ(t) · Fp
```

so the time integral of the displacement is the source time function scaled by the geometrical spreading. The **plateau** of the integral is proportional to the seismic moment.

**Procedure (common).**

1. Deconvolve the vertical component to displacement.
2. Integrate from the P arrival over an interval that contains the source time function.
3. Take the plateau value `D = max(cum) − min(cum)` of the cumulative integral.
4. Convert to moment and magnitude:

```
M0  = 4·π·ρ·α³·r·D / Fp
Mw  = (log10(M0) − 9.1) / 1.5
```

`r` is the hypocentral distance in metres, `D` the integrated displacement in m·s, `ρ` the density, `α` the P-wave velocity, and `Fp` the average P radiation pattern. `M0` is in N·m.

**Distance and attenuation.** The only distance term in the scale is the geometrical spreading `1/r`. Unlike mb, Mwp has no `Q(Δ)` table and no empirical attenuation curve. The far-field approximation is valid at teleseismic distances; at regional distances the free surface, the anelastic attenuation and the near-field terms are not represented. The practical remedies are (i) restrict the inversion to teleseismic recordings, or (ii) calibrate a station/distance term against CMT solutions for the network.

**Radiation pattern.** `Fp` is an average over the focal sphere, not a per-event mechanism. It absorbs the free-surface factor and the average radiation pattern. This is the largest single-station uncertainty and is reduced by averaging many stations.

**Integration window: two operational regimes.** The integral must cover the source time function and must not reach the S arrival. Both constraints are distance- and magnitude-dependent, which gives two complementary procedures.

**Regime A — Mw below 8: distance-bounded fixed window.** In this range the source duration is short compared with the S−P time over the usable distance range, so the window can be anchored to the expected source duration and bounded by the S arrival:

```
T_int = min( T_expected(Mw), t_S(Δ) − margin )
```

`T_expected` follows the self-similar scaling `log10(T) ≈ 0.5·Mw − 2.5` (order of magnitude), or a first-pass magnitude from ML/Mb. At regional distances the S bound dominates and prevents S and surface-wave contamination; at teleseismic distances the source-duration bound dominates. This is the classical Tsuboi (1995) Mwp made distance-aware.

**Regime B — Mw 8 and above: duration-adaptive (Mwpd).** When the source duration can exceed any fixed window — and, at regional distances, can exceed the S−P time — the window is taken from the data: measure the apparent P duration `T0` from the high-frequency P envelope and integrate over `[t_P, t_P + T0]` (Lomax & Michelini, 2009). Mwpd does not saturate up to Mw 9.3 and matches `Mw_CMT` within ±0.2 (σ ≈ 0.10) between 6.6 and 9.3. It also provides `Θ = log10(M0/T0³)` for tsunami screening. The cost is that the duration measurement is sensitive to noise, bandwidth and depth phases (pP, sP).

**Selection rule.**

1. First pass: Mwp with the distance-bounded window. Fast and deterministic.
2. If Mwp ≥ 8, or the cumulative displacement does not plateau within the S bound, or the P coda is anomalously long, switch to Mwpd.
3. Report both when available and flag the event if `|Mwp − Mwpd| > 0.2`.

| | Distance-bounded Mwp (Mw < 8) | Mwpd (Mw ≥ 8) |
|---|---|---|
| Window | `min(T_expected, t_S − margin)` | measured `T0` |
| Strength | fast, deterministic, standard | no saturation, tsunami proxy |
| Weakness | saturates if the source is longer than expected | needs a robust duration measurement |
| Range | ~5–8 | 6.6–9.3 |
| Extra output | — | `Θ` |

**Magnitude-dependent correction.** Whitmore et al. (2002) apply `Mw = 1.186·Mwp − 1.222` to bring Mwp into agreement with CMT; it is a magnitude correction, not a distance correction, and it is used operationally by SeisComP.

**Design rule.** Both regimes satisfy

```
T_int ≤ t_S(Δ) − margin
```

so that S does not enter the integral, and both are long enough to contain the source duration. Regime A fixes the length from the expected magnitude and lets the S bound trim it; regime B measures the duration and uses it directly.

**References.** Kanamori (1977); Hanks & Kanamori (1979); Tsuboi, Abe, Takano & Yamanaka (1995); Tsuboi, Whitmore & Sokolowski (1999); Whitmore et al. (2002); Lomax & Michelini (2009).

---

### 3.3 Mb — short-period body-wave magnitude

**Observable.** `A/T` of the first P cycles, in a short-period band around 1 s.

**Procedure.**

1. Deconvolve the vertical to displacement.
2. Band-pass around 1 s.
3. Measure zero-to-peak amplitude and zero-crossing period over the first P cycles.
4. If the measured period is not physical, substitute the nominal period of the band.

**Equation.**

```
mb = log10(A/T) + Q(Δ) − 3.0        (A in nm)
```

The classical form uses `A` in µm with no additive constant; the `−3.0` is the nm equivalent. `Q(Δ)` is the Gutenberg–Richter attenuation function, tabulated and interpolated by epicentral distance. **The table is part of the scale**: without it the magnitude is undefined, not zero.

**Distance.** `Q(Δ)` is the only distance correction and is a function of epicentral distance, not depth. The standard range is teleseismic (20–100° in the IASPEI definition; some operational systems widen it).

**Measurement window.** The first P cycles, ending before the S arrival. The S−P delay sets the upper limit, so the window is distance-dependent.

**Saturation.** mb levels off around 6.5 and is not a magnitude for large events.

**References.** Gutenberg (1945); Gutenberg & Richter (1956); Bormann & Dewey (2012).

---

### 3.4 Ms — surface-wave magnitude

**Observable.** `A/T` of the Rayleigh wave train near the 20 s period.

**Procedure.**

1. Deconvolve the vertical to displacement.
2. Band-pass around 20 s.
3. Measure zero-to-peak amplitude and zero-crossing period over the surface-wave train.

**Equation.**

```
Ms = log10(A/T) + 1.66·log10(Δ) + 0.3        (A in nm)
```

The `+0.3` is the nm form of the Prague formula (`+3.3` with `A` in µm). The distance term is the surface-wave geometrical spreading and is the only distance correction.

**Applicability.** Shallow events only: a 20 s Rayleigh train is not generated at depth, so the scale is restricted to the upper crust. The standard distance range is 20–160°.

**Measurement window.** The window must cover the Rayleigh train from the P arrival to the group-velocity arrival at that distance. Group velocity is low, so the required length grows with distance; a global constant is not correct.

**Saturation.** Ms levels off around 8.3.

**References.** Gutenberg (1945); Vaněk et al. (1962); Bormann & Dewey (2012); IASPEI (2013).

---

### 3.5 Mw and Mww

Mw from a centroid-moment tensor is not a by-product of these measurements. The only moment estimate in the P-wave chain is `M0` from Mwp/Mwpd. The W-phase inversion is a separate, on-demand procedure that writes `magnitude(Mww)` and `tensor` when the solution is confirmed. A P-wave moment and a centroid moment are different estimates of the same physical quantity and should not be presented as interchangeable.

---

## 4. Network magnitude

Per-station magnitudes are aggregated after removing stations without the required phase. Two aggregators are supported:

- **Median**: robust to outliers; no formal uncertainty.
- **Trimmed mean**: compute the mean, discard stations farther than `K` standard deviations, recompute over the survivors; report the scatter before truncation.

The reported uncertainty is the station scatter, not a formal error. With few stations it is not meaningful and should not be over-interpreted. A minimum number of stations per scale is required before the magnitude is published; below it the scale is absent, not zero.

The preferred magnitude used for display is a ranking (Mwp/Mwpd, then Ms, then Mb, then ML) and does not modify the individual values.

---

## 5. Output contract

One message per scale. The payload carries the network magnitude, its scatter, the number of stations, the scale identifier and the per-station contributions (amplitude, period, station magnitude). The database projection stores:

```
magnitude_id      = <origin_id>/mag/<TYPE>
magnitude_value   = network magnitude
magnitude_type    = ML | Mb | Ms | Mwp
mag_uncertainty   = station scatter
calculation_method= algorithm identifier
station_count     = number of stations used
station_magnitude = <magnitude_id>/<NSLCO>
read_amplitude    = per-station amplitude
amplitude_type    = AML | AMb | AMS
```

The output is per solution, not per event; the event-level projection is done downstream.

---

## 6. Configuration parameters

No numeric values are given here: the correct value is the one calibrated for the network, the magnitude range and the distance range of the catalogue. The table lists what each parameter controls.

### Common

| Parameter | Role |
|---|---|
| `InRing`, `OutRing` | input ARCs / output magnitude messages |
| `StoreRoot`, `SdsRoot`, `SdsEnabled`, `SdsFallbackHours` | waveform source and archive age |
| `ResponseDir`, `ResponsePattern`, `ResponseInMeters` | PZ location and unit convention |
| `StaFile`, `CalibFile`, `StaCorrFile` | station metadata, regional calibration, static corrections |
| `WindowOverridesFile` | per-station window override (manual adjustment) |
| `TauModel` | travel-time model used for theoretical phases |

### ML

| Parameter | Role |
|---|---|
| `WoodAndersonCoefs` | Wood–Anderson period, damping, gain |
| `Ml_DistType` | hypocentral vs epicentral distance |
| `Ml_SlideLen` | length of the sliding peak-to-peak window |
| `Ml_AllowVerticals` | allow the vertical as a fallback |
| `Ml_Coeffs` / `−logA0` table | attenuation parameterization |
| `Ml_TA`, `Ml_TB` | start and end of the amplitude search, relative to P |
| `Ml_MinDelta`, `Ml_MaxDelta`, `Ml_MaxDist` | distance gates |
| `Ml_MinSta`, `Ml_Enable` | minimum stations, on/off |

### Mwp

| Parameter | Role |
|---|---|
| `Mwp_T0`, `Mwp_StartOff` | integration length and offset from P |
| `Mwp_Rho`, `Mwp_Alpha`, `Mwp_Fp` | density, P velocity, average radiation pattern |
| `Mwp_MinDelta`, `Mwp_MaxDelta` | distance gates |
| `Mwp_MinSta`, `Mwp_Enable` | minimum stations, on/off |

### Mb

| Parameter | Role |
|---|---|
| `Mb_Period`, `Mb_Window`, `Mb_Band` | nominal period, search interval, band |
| `Mb_QTable` | `Q(Δ)` table (required) |
| `Mb_MinDelta`, `Mb_MaxDelta` | distance gates |
| `Mb_MinSta`, `Mb_Enable` | minimum stations, on/off |

### Ms

| Parameter | Role |
|---|---|
| `Ms_T`, `Ms_Band`, `Ms_Coeffs` | nominal period, band, distance coefficients |
| `Ms_Window` | surface-wave search interval |
| `Ms_DeepCorr` | depth control |
| `Ms_MinDelta`, `Ms_MaxDelta` | distance gates |
| `Ms_MinSta`, `Ms_Enable` | minimum stations, on/off |

### Network

| Parameter | Role |
|---|---|
| `UseMedian`, `TruncK` | aggregator and truncation |

### Station file

`STA NET CHAN LOC lat lon elev gain`. The gain is used only in the no-PZ fallback.

---

## 7. Code map

| File | Contents |
|---|---|
| `csnmags.c` | main loop, ARC parsing, per-scale computation, aggregation, output |
| `mag_formula.c` | pure formulas and geometry |
| `mag_config.c` | defaults and parser |
| `mag_response.c` | PZ evaluation, target responses, deconvolution |
| `mag_amp.c` | amplitude, period, band-pass |
| `mag_sta.c` | station table and static corrections |
| `mag_calib.c` | `−logA0` and `Q(Δ)` tables |
| `mag_out.c` | magnitude message construction |
| `wave_source.c` | store/SDS dispatch |

Signatures:

```c
double mag_ml(double amp_nm, double dist_km, const Tab1D *loga0,
              double c1, double c2, double c3);
double mag_mwp(double int_disp_nm_s, double dist_km, double delta_deg,
               double rho, double alpha, double fp);
double mag_mb(double amp_nm, double period_s, double delta_deg,
              const Tab1D *qtab);
double mag_ms(double amp_nm, double period_s, double delta_deg, int variant,
              double k1, double k2);
double mag_net(const double *per_sta, int n, int use_median, double trunc_k,
               double *sigma_out, int *n_used_out);
double mag_amp_zero2peak(const double *x, long n, long i0, long i1);
double mag_amp_peak2peak(const double *x, long n, long i0, long i1, double dt,
                         double window_s);
double mag_amp_period(const double *x, long n, long i0, long i1, double dt);
void   mag_bandpass(double *x, long n, double dt, double f_lo, double f_hi, int order);
int    mag_resp_make_wa(MagPZ *wa, double period, double damp, double gain);
int    mag_resp_make_disp(MagPZ *disp, double gain);
int    mag_resp_convert(const MagPZ *orig, const MagPZ *target, double *x, long n, double dt);
int    mag_pz_read(const char *path, MagPZ *out);
int    mag_sta_find(const MagStationList *list, const char *sta, const char *net,
                    const char *chan, const char *loc);
```

---

## 8. Scaling and sensitivity

| Change | Effect |
|---|---|
| Amplitude ×2 | +0.301 in ML, Mb, Ms; +0.201 in Mw from M0 |
| Amplitude ×10 | +1.000 in ML, Mb, Ms |
| Period ×2 at fixed amplitude | −0.301 in Mb and Ms |
| `Fp` −10 % | +0.03 in Mw |
| `α` +8 % | +0.07 in Mw |
| ML correction, distance doubled | +0.52 with the Hutton–Boore coefficients |
| `Mwp` vs `Mwpd` divergence > 0.2 | flag the event; the duration-adaptive value is the one to trust for Mw ≥ 8 |

Physical rules that set the design:

- S−P delay ≈ 13 s per degree (crustal Vp/Vs): it fixes the upper limit of every P-window.
- Rayleigh group velocity ≈ 3.5 km/s: it fixes the length of the Ms window at each distance.
- Source duration scales as `10^(0.5·Mw)`: it fixes the integration length for Mwp.

---

## 9. Design rules

1. **Windows are distance- and duration-dependent.** Any window expressed as a single number of seconds is a compromise; it must be stated as such and validated over the distance and magnitude range of the catalogue.
2. **Two P-moment regimes.** Use the distance-bounded Mwp below Mw 8 and the duration-adaptive Mwpd at Mw 8 and above. Report both and flag a divergence larger than 0.2.
3. **Gates are part of the scale**, not arbitrary filters: ML is local/regional, Mb teleseismic, Ms teleseismic and shallow, Mwp teleseismic.
4. **Saturation limits:** mb around 6.5, Ms around 8.3, fixed-window Mwp above the range its window was sized for. A centroid moment is the final reference for the largest events.
5. **Depth limits:** Ms requires a shallow source; Mwp must account for depth phases (pP, sP) in deep events.
6. **Units are part of the formula.** The additive constant of ML, the `−3.0` of mb and the `+0.3` of Ms are tied to the amplitude unit; quote them together.
7. **No mechanism correction in Mwp.** The radiation pattern is averaged; the remaining scatter is reduced by using many stations.
8. **Station corrections and regional calibration** are not optional for a local network: they absorb site response and path effects that the global coefficients cannot.

---

## 10. References

- Bormann, P., & Dewey, J. W. (2012). The new IASPEI standards for determining magnitudes from digital data and their relation to classical magnitudes. *NMSOP-2*, IS 3.3, 1–44. GFZ Potsdam. doi:10.2312/GFZ.NMSOP-2_IS_3.3
- Bormann, P., & Saul, J. (2008). The new IASPEI standard broadband magnitude mB. *Seismological Research Letters*, 79(5), 698–705.
- Gutenberg, B. (1945). Amplitudes of P, PP, and S and magnitude of shallow earthquakes. *BSSA*, 35(2), 57–69.
- Gutenberg, B., & Richter, C. F. (1956). Magnitude and energy of earthquakes. *Annals of Geophysics*, 9(1), 1–15.
- Hanks, T. C., & Kanamori, H. (1979). A moment magnitude scale. *JGR*, 84(B5), 2348–2350. doi:10.1029/JB084iB05p02348
- Hutton, L. K., & Boore, D. M. (1987). The ML scale in Southern California. *BSSA*, 77(6), 2074–2094.
- IASPEI (2013). *Summary of Magnitude Working Group Recommendations*. Commission on Seismological Observation and Interpretation.
- Kanamori, H. (1977). The energy release in great earthquakes. *JGR*, 82(20), 2981–2987.
- Lomax, A., & Michelini, A. (2009). Mwpd: a duration–amplitude procedure for rapid determination of earthquake magnitude and tsunamigenic potential from P waveforms. *Geophysical Journal International*, 176(1), 200–214. doi:10.1111/j.1365-246X.2008.03971.x
- Richter, C. F. (1935). An instrumental earthquake magnitude scale. *BSSA*, 25(1), 1–32.
- Tsuboi, S., Abe, K., Takano, K., & Yamanaka, Y. (1995). Rapid determination of Mw from broadband P waveforms. *BSSA*, 85(2), 606–613.
- Tsuboi, S., Whitmore, P. M., & Sokolowski, T. J. (1999). Application of Mwp to deep and teleseismic earthquakes. *BSSA*, 89(5), 1345–1351.
- Uhrhammer, R. A., & Collins, E. R. (1990). Synthesis of Wood-Anderson seismograms from broadband digital records. *BSSA*, 80(3), 702–716.
- Vaněk, J., Zátopek, A., Kárník, V., et al. (1962). Standardization of magnitude scales. *Izvestiya Akademii Nauk SSSR, Seriya Geofizicheskaya*, No. 2, 108–111.
- Whitmore, P. M., Tsuboi, S., Hirshorn, B., & Sokolowski, T. J. (2002). Theory and application of Mwp in the Pacific Tsunami Warning Center. *Science of Tsunami Hazards*, 20(3), 187–192.
