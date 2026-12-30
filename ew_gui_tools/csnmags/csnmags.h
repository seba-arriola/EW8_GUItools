#ifndef CSNMAGS_H
#define CSNMAGS_H

/*
 * csnmags.h - Motor de magnitudes (ML, Mwp, Mb, Ms) de EW8_GUItools.
 *
 * Módulo C nativo con dos modos (el modo lo decide argv, patrón csnloc/pickS):
 *   csnmags <csnmags.d>                                  -> anillo (producción/replay)
 *   csnmags <csnmags.d> <hypos.jsonl> <traces> [--out F]   -> offline (reloj virtual, stdout)
 *
 * La respuesta instrumental se lee de ficheros SAC PZ en disco (generados por
 * tools/fetch_responses.py desde el FDSNWS de metadata). El modo offline no toca
 * los anillos: lee el trace directamente (patrón pickS/pick_FP).
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>

#include <earthworm.h>
#include <transport.h>
#include <trace_buf.h>
#include <rw_mag.h>

#define MAG_STR        256
#define MAG_MAX_STA    512
#define MAG_MAX_EVENTS 100
#define MAG_MAX_GRIDS  16
#define MAG_MAX_TRACE  2000000

/* ============================ Configuración ============================ */

typedef struct {
    char name[MAG_STR];
    int  level;              /* 0 global, 1 regional, 2 local */
    char file[MAG_STR];
} MagGridRef;

typedef struct {
    int    enabled;
    double min_delta, max_delta;
    double win_pre, win_post;   /* ventana alrededor de la fase, s */
    double band_lo, band_hi;    /* banda de trabajo, Hz */
} MagGate;

typedef struct {
    /* Módulo / anillos */
    char my_mod_id[MAG_STR];
    char in_ring[MAG_STR];
    char out_ring[MAG_STR];
    int  heartbeat;
    int  logfile;
    int  debug;

    /* Respuesta instrumental */
    char resp_dir[MAG_STR];
    char resp_pattern[MAG_STR];   /* printf con %S %C %N %L */
    int  resp_in_meters;
    int  allow_gain_fallback;     /* 0 = exigir PZ (recomendado), 1 = fallback gain */
    char sta_file[MAG_STR];
    char calib_file[MAG_STR];
    char sta_corr_file[MAG_STR];
    /* Ventanas por (estacion, magnitud) escritas por la GUI de csnhypodbp: las
     * franjas que el usuario arrastra. Mandan sobre la ventana derivada de la
     * config. Formato: `STA KIND T0_EPOCH T1_EPOCH` (KIND alineado con MT_*). */
    char win_ovr_file[MAG_STR];
    char tau_model[64];

    char store_root[MAG_STR];   /* store indexado (wstore) */

    /* Fuente de ondas (todo por configuracion, nada en el codigo):
     * lo reciente sale del store (wstore) y los eventos mas viejos que
     * sds_fallback_hours se piden al archivo SDS (SeisComP) en vez de a la
     * retencion local. sds_fallback_hours 0 = SDS desactivado. */
    int  sds_enabled;
    char sds_root[MAG_STR];
    int  sds_fallback_hours;

    /* ML */
    double wa_period, wa_damp, wa_gain;   /* Wood-Anderson */
    int    ml_dist_type;                  /* 0 hipocentral (IASPEI), 1 epicentral */
    int    ml_amp_mode;                   /* 0 zero-to-peak, 1 peak-to-peak */
    int    ml_horiz_mode;                 /* 0 geom (IASPEI), 1 arith, 2 max */
    double ml_slide_len;                  /* ventana deslizante p2p, s */
    double ml_clip_counts;                /* umbral de saturación en cuentas */
    int    ml_allow_vert, ml_require2h;
    double ml_c1, ml_c2, ml_c3;           /* C(R)=c1*log10 R + c2*R + c3 */
    char   ml_loga0_table[MAG_STR];       /* tabla -logA0 explícita (opcional) */
    double ml_snr;
    double ml_sg_speed, ml_t_a, ml_t_b;
    double ml_max_dist;
    int    ml_min_sta;
    MagGate ml;

    /* Mwp y Mwpd */
    double mwp_t0, mwp_start_off, mwp_highpass;
    double mwp_rho, mwp_alpha, mwp_fp;
    double mwp_snr;
    int    mwp_peak_mode;                 /* 0 SeisComP/Whitmore, 1 Tsuboi95 */
    int    mwp_whitmore;                  /* 1 aplica Mwp_LinCorr (Whitmore 2002) */
    double mwp_lin_a, mwp_lin_b;          /* Mwp_corr = a*Mwp + b */
    double mwp_dist_c1, mwp_dist_c2;      /* corrección regional c1*log10(Delta)+c2 */
    int    mwp_min_sta;
    int    mwpd_enable;                   /* Régimen B Lomax & Michelini (2009) */
    double mwpd_min_mag, mwpd_min_delta;
    MagGate mwp;

    /* Mb */
    double mb_period, mb_window, mb_snr;
    char   mb_q_table[MAG_STR];
    int    mb_min_sta;
    MagGate mb;

    /* Ms */
    int    ms_variant;                    /* 0 Ms_20, 1 Ms_BB */
    double ms_t, ms_band_lo, ms_band_hi, ms_k1, ms_k2;
    int    ms_deep_corr;
    double ms_window;             /* ventana mínima/fallback de Ms, s */
    double ms_snr;                /* SNR mínima pre-P */
    double ms_vel_min, ms_vel_max;/* velocidades de grupo Rayleigh, km/s */
    int    ms_min_sta;
    MagGate ms;

    /* Red */
    int    use_median;
    double trunc_k;

    /* Grillas (reuso de csnloc) */
    MagGridRef grids[MAG_MAX_GRIDS];
    int    n_grids;
} MagConfig;

/* ============================ Estaciones ============================ */

typedef struct {
    char   sta[8], net[8], chan[8], loc[8];
    double lat, lon, elev_m, gain;
    double corr_ml, corr_mb, corr_ms, corr_mwp;
} MagStation;

typedef struct {
    int n;
    MagStation st[MAG_MAX_STA];
} MagStationList;

/* ============================ Calibración ============================ */

typedef struct { int n; double x[256], y[256]; } Tab1D;

typedef struct {
    int    nd, nh;
    double d[128];
    double h[16];
    double v[16][128];
} Tab2D;

typedef struct {
    char   sta[8];
    double cml, cmb, cms, cmwp;
} RegStaCorr;

typedef struct {
    char   name[64];
    double latmin, latmax, lonmin, lonmax;
    char   loga0[MAG_STR], qtab[MAG_STR], stacorr[MAG_STR];
    Tab1D  loga0_tab;
    Tab1D  q_tab;
    Tab2D  q_tab2d;
    int    n_sc;
    RegStaCorr sc[MAG_MAX_STA];
} RegionCalib;

typedef struct {
    int       n_reg;
    RegionCalib regs[32];
    Tab1D     loga0_global;   /* -logA0 por defecto (Hutton-Boore) */
    Tab1D     q_global;       /* Q(Delta) por defecto (Gutenberg-Richter) */
    Tab2D     q_global2d;     /* Q(Delta, h) opcional si cabecera # Q2D */
} MagCalib;

/* ============================ Respuesta ============================ */

/* Polos/ceros propios (autocontenido; no depende del transfer de EarthWorm). */
typedef struct { double re, im; } MagCx;

typedef struct {
    double constant;           /* CONSTANT del SAC PZ */
    int    nz, np;
    MagCx  zeros[32];
    MagCx  poles[32];
} MagPZ;

typedef struct {
    int    loaded;
    int    has_pz;      /* PZ leído; si no, fallback al gain escalar */
    MagPZ  pz;
} MagResponse;

/* ============================ Traza ============================ */

typedef struct {
    double   t0;        /* época del primer sample */
    double   dt;        /* 1/samprate */
    double   samprate;
    long     n;
    double   coverage;  /* fracción [0..1] de muestras pobladas en la traza */
    double  *x;         /* muestras (cuentas o unidades tras deconvolución) */
} MagTrace;

/* ============================ Fuente de onda ============================ */

typedef enum { WSRC_TRACES, WSRC_STORE, WSRC_MEM } WaveSourceMode;

typedef struct {
    char   sta[8], net[8], chan[8], loc[8];
    double starttime;
    long   nsamp;
    long   offset;       /* offset del int32[0] en el fichero/buffer trace */
    double samprate;
} MagTraceIndex;

typedef struct {
    WaveSourceMode mode;
    FILE *trace;                    /* modo offline fichero */
    char  trace_path[MAG_STR];
    const uint8_t *mem_buf;         /* modo pipe en memoria (sin disco) */
    size_t         mem_len;
    MagTraceIndex *idx;             /* índice del trace (offline / mem) */
    int   nidx;
    void *store;                   /* WStore* (modo store) */
    /* Fuente SDS (archivo SeisComP): copia de la config en wave_open. */
    int   sds_enabled;
    char  sds_root[MAG_STR];
    int   sds_fallback_hours;
} WaveSource;

/* ============================ Fórmulas ============================ */

double tab1d_interp(const Tab1D *t, double x);
int    tab1d_load(const char *path, Tab1D *t);
int    tab2d_load(const char *path, Tab2D *t);
double tab2d_interp(const Tab2D *t, double d, double h);
double mag_mb_q(double amp_nm, double period_s, double q_val);

double mag_ml(double amp_nm, double dist_km, const Tab1D *loga0,
              double c1, double c2, double c3);
double mag_mwp(double int_disp_nm_s, double dist_km, double delta_deg,
               double rho, double alpha, double fp);
double mag_mwp_integrate(const double *u_nm, long n, long i0, long i1,
                         double dt, int peak_mode);
double mag_sp_delay_s(double delta_deg, double depth_km);
double mag_mwpd_duration(const double *raw, long n, long i0, long i1, double dt);
double mag_mb(double amp_nm, double period_s, double delta_deg,
              const Tab1D *qtab);
double mag_ms(double amp_nm, double period_s, double delta_deg, int variant,
              double k1, double k2);

/* Agregación de red. Devuelve la magnitud; puebla sigma y n_used. */
double mag_net(const double *per_sta, int n, int use_median, double trunc_k,
               double *sigma_out, int *n_used_out);

/* ============================ Amplitud ============================ */

double mag_amp_zero2peak(const double *x, long n, long i0, long i1);
double mag_amp_peak2peak(const double *x, long n, long i0, long i1, double dt,
                         double window_s);
double mag_amp_period(const double *x, long n, long i0, long i1, double dt);
double mag_rms(const double *x, long n);
double mag_rms_range(const double *x, long n, long i0, long i1);
int    mag_trace_clipped(const double *raw, long n, long i0, long i1,
                         double clip_thresh);
void   mag_bandpass(double *x, long n, double dt, double f_lo, double f_hi,
                    int order);

/* ============================ Respuesta ============================ */

int  mag_resp_load(const MagConfig *cfg, const MagStation *st, MagResponse *out);
void mag_resp_free(MagResponse *r);
int  mag_resp_make_wa(MagPZ *wa, double period, double damp, double gain);
int  mag_resp_make_disp(MagPZ *disp, double gain);   /* plano, nm->1 */
void mag_detrend_linear(double *x, long n);
void mag_taper_tukey(double *x, long n, double edge_frac);
/* Convierte `x` (cuentas) desde `orig` hacia la respuesta `target`. 0 si OK. */
int  mag_resp_convert(const MagPZ *orig, const MagPZ *target,
                      double *x, long n, double dt);
int  mag_resp_convert_ex(const MagPZ *orig, const MagPZ *target,
                         double *x, long n, double dt,
                         const double f4[4], double taper_frac);
/* Evaluación/lectura expuestas para tests. */
int  mag_pz_read(const char *path, MagPZ *out);
int  mag_pz_eval(const MagPZ *pz, double f_hz, MagCx *out);
void mag_fft(double *re, double *im, long n, int inverse);

/* ============================ Config / STA / Calib ============================ */

int  mag_config_load(const char *path, MagConfig *cfg);
void mag_config_defaults(MagConfig *cfg);

int  mag_sta_load(const char *path, MagStationList *out);
int  mag_sta_find(const MagStationList *list, const char *sta, const char *net,
                  const char *chan, const char *loc);
void mag_sta_apply_corr(MagStationList *list, const char *sta_corr_file);

int  mag_calib_load(const MagConfig *cfg, MagCalib *out);
const RegionCalib *mag_calib_for(const MagCalib *c, double lat, double lon);
const RegStaCorr  *mag_calib_stacorr(const RegionCalib *rc, const char *sta);
void mag_calib_free(MagCalib *c);

/* ============================ Fuente de onda ============================ */

int  wave_open(WaveSource *w, const MagConfig *cfg, const char *traces_or_null);
int  wave_open_mem(WaveSource *w, const MagConfig *cfg, const void *buf, size_t len);
void wave_close(WaveSource *w);
/* Extrae la ventana [t0,t1] de un SCNL. Devuelve 0 si OK, -1 si no hay datos. */
int  wave_get(WaveSource *w, const char *sta, const char *net, const char *chan,
              const char *loc, double t0, double t1, MagTrace *out);

/* ============================ Offline IO ============================ */

/* Un origen leído de hypos.jsonl (schema del csnloc offline). */
typedef struct {
    char   event_id[24];
    double t0, lat, lon, depth_km;
    int    nphases;
    struct {
        char   sta[8], net[8], chan[8], loc[8];
        char   phase[4];
        double t_epoch;
    } ph[256];
} MagHypo;

int mag_hypos_open(const char *path);
int mag_hypos_next(MagHypo *out);   /* 1 = hay, 0 = fin, -1 = error */
int mag_hypos_parse_line(const char *line, MagHypo *out);
void mag_hypos_close(void);

/* Emite una línea JSON por evento (magnitudes + n_sta + motivo "n/d"). */
void mag_json_emit(FILE *out, const char *event_id, double t0, double lat,
                   double lon, double depth_km,
                   int has_ml, double ml, int nml,
                   int has_mwp, double mwp, int nmwp,
                   int has_mb, double mb, int nmb,
                   int has_ms, double ms, int nms);

/* ============================ Utilidades ============================ */

double mag_great_circle_deg(double lat1, double lon1, double lat2, double lon2);
double mag_epi_km(double delta_deg);
double mag_hypo_km(double epi_km, double depth_km);
double mag_ymdhms_epoch(int y, int m, int d, int hh, int mi, double ss);
const char *mag_magtype_name(int imagtype);

/* ============================ Publicación ============================ */

/* Publica una magnitud. `origin_version` lleva el MODULO ORIGEN del ARC que la
   genero (csnloc 162 / hyp2000 163 / nlloc 164), para que el consumidor pueda
   asociarla a la solucion exacta y no solo al qid (ver mag_key.h). */
int mag_out_publish(SHM_INFO *region, MSG_LOGO *logo, const char *event_id,
                    int imagtype, const char *szmagtype, double mag,
                    double err, double qual, double mindist, int gap,
                    int nsta, int origin_version, const MAG_CHAN_INFO *chans,
                    int nchan);

#endif /* CSNMAGS_H */
