#include "csnmags.h"
#include "mag_key.h"

#include <math.h>
#include <string.h>
#include <locale.h>
#include <unistd.h>
#include <sys/types.h>

#include <kom.h>

/*
 * csnmags.c - Motor de magnitudes ML/Mwp/Mb/Ms.
 *
 *   csnmags <csnmags.d>                                   modo anillo
 *   csnmags <csnmags.d> <hypos.jsonl> <traces> [--out F]    modo offline
 *
 * Tipo de magnitud índice: 0=ML 1=Mwp 2=Mb 3=Ms
 */

#define MT_ML   0
#define MT_MWP  1
#define MT_MB   2
#define MT_MS   3

/* --- Overrides de ventana por (estacion, magnitud) -------------------------
   Los escribe la GUI de csnhypodbp: son las franjas de ventana que el usuario
   arrastra por estacion, y mandan sobre la ventana derivada de la config (unico
   modo de que un ajuste por estacion llegue al motor). Formato de linea:
   `STA KIND T0_EPOCH T1_EPOCH`  (KIND: 0=ML 1=Mwp 2=Mb 3=Ms). */
typedef struct { char sta[32]; int kind; double t0, t1; } MagWinOvr;
static MagWinOvr g_win_ovr[2048];
static int       g_win_ovr_n = 0;

static void win_ovr_load(const char *file)
{
    FILE *fp;
    char line[256];

    g_win_ovr_n = 0;
    if (!file || !file[0]) return;
    fp = fopen(file, "r");
    if (!fp) {
        fprintf(stderr, "csnmags: no se pudo abrir WindowOverridesFile <%s>\n", file);
        return;
    }
    while (fgets(line, sizeof(line), fp)) {
        char sta[32];
        int kind;
        double t0, t1;

        if (line[0] == '#') continue;
        if (sscanf(line, "%31s %d %lf %lf", sta, &kind, &t0, &t1) < 4) continue;
        if (kind < MT_ML || kind > MT_MS) continue;
        if (g_win_ovr_n >= (int)(sizeof(g_win_ovr) / sizeof(g_win_ovr[0]))) break;
        snprintf(g_win_ovr[g_win_ovr_n].sta, sizeof(g_win_ovr[0].sta), "%s", sta);
        g_win_ovr[g_win_ovr_n].kind = kind;
        g_win_ovr[g_win_ovr_n].t0 = t0;
        g_win_ovr[g_win_ovr_n].t1 = t1;
        g_win_ovr_n++;
    }
    fclose(fp);
}

/* Sustituye t0/t1 si hay override para esa estacion y esa magnitud. */
static void win_ovr_apply(const char *sta, int kind, double *t0, double *t1)
{
    int i;

    if (!sta || !sta[0] || g_win_ovr_n <= 0) return;
    for (i = 0; i < g_win_ovr_n; i++) {
        if (g_win_ovr[i].kind != kind) continue;
        if (strcmp(g_win_ovr[i].sta, sta) != 0) continue;
        if (!(g_win_ovr[i].t1 > g_win_ovr[i].t0)) return;   /* ventana invalida */
        *t0 = g_win_ovr[i].t0;
        *t1 = g_win_ovr[i].t1;
        return;
    }
}
#define MT_N    4

/* MAGTYPE_* de EarthWorm (earthworm_defs.h) */
#define IMAG_ML   1
#define IMAG_MB   3
#define IMAG_MS   4
#define IMAG_MWP  5

typedef struct {
    char   sta[8];
    char   net[8];
    char   loc[8];
    char   chan[8];
    double mag;
    double amp;
    double per;
    int    prio;      /* 1 = ancla P; 0 = solo S (no ancla de ML/Mb/Mwp) */
} MagStaMag;

typedef struct {
    int    active;
    char   key[32];        /* "(qid)|(mod)": identifica la SOLUCION, no solo el sismo */
    int    mod;            /* modulo origen del ARC (162 csnloc / 163 hyp2000 / 164 nlloc) */
    char   event_id[24];   /* qid desnudo, para la salida (mag.qid) */
    double t0, lat, lon, depth;
    unsigned int version;
    int    nsta[MT_N];
    MagStaMag sm[MT_N][MAG_MAX_STA];
    double net[MT_N];
    int    used[MT_N];
    int    drop_s[MT_N];   /* estaciones ignoradas por no tener P */
    int    ml_vert;        /* estaciones ML que usaron la vertical (diagn.) */
    double err[MT_N];
    int    calc[MT_N];
    time_t last_update;
} MagEvent;

typedef struct {
    int    sidx;
    char   loc[8];
    int    has_p;
    int    has_s;
    double t_p;
    double t_s;
} MagStaPhase;

static void sta_phases_add(MagStaPhase *arr, int *n, int maxn,
                           int sidx, const char *loc, char phase, double t_epoch)
{
    int i, idx = -1;
    int is_p = (phase == 'P' || phase == 'p');
    int is_s = (phase == 'S' || phase == 's');
    if (!is_p && !is_s) return;
    for (i = 0; i < *n; i++) {
        if (arr[i].sidx == sidx) { idx = i; break; }
    }
    if (idx < 0) {
        if (*n >= maxn) return;
        idx = (*n)++;
        memset(&arr[idx], 0, sizeof(arr[idx]));
        arr[idx].sidx = sidx;
        snprintf(arr[idx].loc, sizeof(arr[idx].loc), "%s", (loc && loc[0]) ? loc : "--");
    }
    if (is_p && (!arr[idx].has_p || t_epoch < arr[idx].t_p)) {
        arr[idx].has_p = 1;
        arr[idx].t_p = t_epoch;
        if (loc && loc[0]) snprintf(arr[idx].loc, sizeof(arr[idx].loc), "%s", loc);
    } else if (is_s && (!arr[idx].has_s || t_epoch < arr[idx].t_s)) {
        arr[idx].has_s = 1;
        arr[idx].t_s = t_epoch;
    }
}

typedef struct {
    MagConfig      cfg;
    MagStationList stas;
    MagCalib       calib;
    WaveSource     wave;
    MagEvent       ev[MAG_MAX_EVENTS];
    /* Earthworm */
    unsigned char  MyInstId, MyModId, TypeHeartBeat, TypeError,
                   TypeHyp2000Arc, TypeMagnitude;
    SHM_INFO       region;
    SHM_INFO       out_region;
    long           in_key;
    long           out_key;
    int            same_ring;
    int            ring_attached;
    int            out_ring_attached;
    pid_t          MyPid;
    /* offline */
    int            offline;
    FILE          *off;
} MagCtx;

/* ------------------------------ eventos ------------------------------ */

static MagEvent *event_get(MagCtx *c, const char *key)
{
    int i, slot = -1;
    time_t now = time(NULL);
    for (i = 0; i < MAG_MAX_EVENTS; i++) {
        if (c->ev[i].active && strcmp(c->ev[i].key, key) == 0) return &c->ev[i];
        if (!c->ev[i].active && slot < 0) slot = i;
    }
    if (slot < 0) {
        time_t oldest = now; slot = 0;
        for (i = 0; i < MAG_MAX_EVENTS; i++)
            if (c->ev[i].last_update < oldest) { oldest = c->ev[i].last_update; slot = i; }
    }
    memset(&c->ev[slot], 0, sizeof(c->ev[slot]));
    c->ev[slot].active = 1;
    snprintf(c->ev[slot].key, sizeof(c->ev[slot].key), "%s", key);
    /* qid desnudo (para salida/log): parte de la clave antes del '|'. */
    {
        const char *bar = strchr(key, '|');
        size_t qn = bar ? (size_t)(bar - key) : strlen(key);
        if (qn >= sizeof(c->ev[slot].event_id)) qn = sizeof(c->ev[slot].event_id) - 1;
        memcpy(c->ev[slot].event_id, key, qn);
        c->ev[slot].event_id[qn] = '\0';
    }
    c->ev[slot].last_update = now;
    return &c->ev[slot];
}

static void event_register(MagCtx *c, MagEvent *ev, int type,
                           const char *sta, const char *net, const char *loc,
                           const char *chan, double mag, double amp, double per,
                           int prio)
{
    int i, *n = &ev->nsta[type];
    MagStaMag *s;
    (void)c;
    for (i = 0; i < *n; i++) {
        if (strcmp(ev->sm[type][i].sta, sta) == 0) {
            s = &ev->sm[type][i];
            /* La P manda sobre la S; nunca se pisa una P con una S. */
            if (prio < s->prio) return;
            s->mag = mag; s->amp = amp; s->per = per; s->prio = prio;
            snprintf(s->chan, sizeof(s->chan), "%s", chan ? chan : "");
            return;
        }
    }
    if (*n >= MAG_MAX_STA) return;
    s = &ev->sm[type][*n];
    snprintf(s->sta, sizeof(s->sta), "%s", sta);
    snprintf(s->net, sizeof(s->net), "%s", net ? net : "");
    snprintf(s->loc, sizeof(s->loc), "%s", loc ? loc : "");
    snprintf(s->chan, sizeof(s->chan), "%s", chan ? chan : "");
    s->mag = mag; s->amp = amp; s->per = per; s->prio = prio;
    (*n)++;
}

static void event_update_net(MagEvent *ev, int type, const MagConfig *cfg)
{
    double vals[MAG_MAX_STA];
    int i, k = 0, drops = 0, n = ev->nsta[type];
    int minsta = (type == MT_ML) ? cfg->ml_min_sta
               : (type == MT_MWP) ? cfg->mwp_min_sta
               : (type == MT_MB) ? cfg->mb_min_sta : cfg->ms_min_sta;

    /* ML/Mb/Mwp se anclan en P. Ms puede usar P o S (su ventana es otra). */
    for (i = 0; i < n; i++) {
        int use = (type == MT_MS) ? 1 : (ev->sm[type][i].prio > 0);

        if (!use) { drops++; continue; }
        if (k != i) ev->sm[type][k] = ev->sm[type][i];
        vals[k] = ev->sm[type][k].mag;
        k++;
    }
    ev->nsta[type] = k;
    ev->drop_s[type] += drops;

    if (k == 0 || k < minsta) {
        ev->calc[type] = 0;
        ev->used[type] = 0;
        ev->net[type] = 0.0;
        return;
    }
    ev->net[type] = mag_net(vals, k, cfg->use_median, cfg->trunc_k,
                            &ev->err[type], &ev->used[type]);
    if (ev->used[type] < minsta || !isfinite(ev->net[type]) ||
        ev->net[type] < -2.0 || ev->net[type] > 10.0) {
        ev->calc[type] = 0;
        ev->used[type] = 0;
        ev->net[type] = 0.0;
        return;
    }
    ev->calc[type] = 1;
}

/* ------------------------------ geofísica ------------------------------ */

static double sta_corr_for(const RegionCalib *rc, const MagStation *st, int type)
{
    const RegStaCorr *sc = mag_calib_stacorr(rc, st->sta);
    if (sc) {
        if (type == MT_ML)  return sc->cml;
        if (type == MT_MWP) return sc->cmwp;
        if (type == MT_MB)  return sc->cmb;
        return sc->cms;
    }
    if (type == MT_ML)  return st->corr_ml;
    if (type == MT_MWP) return st->corr_mwp;
    if (type == MT_MB)  return st->corr_mb;
    return st->corr_ms;
}

/* Deconvoluciona in-place a la respuesta objetivo con pre-filtro opcional f4.
 * Devuelve 0 si OK, -1 si falta PZ (salvo AllowGainFallback=1) o falla. */
static int deconv_ex(const MagConfig *cfg, const MagStation *st, const char *chan,
                     double *x, long n, double dt, const MagPZ *target,
                     const double f4[4])
{
    MagResponse r;
    MagStation s2 = *st;
    int rc;
    snprintf(s2.chan, sizeof(s2.chan), "%s", chan);
    if (mag_resp_load(cfg, &s2, &r) && r.has_pz) {
        rc = f4 ? mag_resp_convert_ex(&r.pz, target, x, n, dt, f4, 0.05)
                : mag_resp_convert(&r.pz, target, x, n, dt);
        mag_resp_free(&r);
        return (rc == 0) ? 0 : -1;
    }
    if (!cfg->allow_gain_fallback) {
        if (cfg->debug)
            fprintf(stderr, "csnmags: sin PZ para %s.%s.%s (descartado)\n",
                    st->net, st->sta, chan);
        return -1;
    }
    /* Fallback explícito sin PZ: escalar por gain. */
    {
        double g = (st->gain > 0.0) ? st->gain : 1.0e9;
        long i;
        mag_detrend_linear(x, n);
        for (i = 0; i < n; i++) x[i] /= g;
    }
    return 0;
}

/* Selecciona y deconvoluciona un canal vertical ("HHZ","BHZ", y "HNZ" ya sea
 * siempre o sólo si un banda ancha saturó cuando `sm_only_on_clip == 1`).
 * Exige cobertura de al menos 80% de la ventana física [win_t0, win_t1],
 * ausencia de gaps internos (>=85%), ausencia de clipping y PZ válido.
 * Si `f4_rel_nyq` != 0, f4[2..3] se completan a 0.80/0.96 * f_nyq. */
static int fetch_deconv_z(MagCtx *c, const MagStation *st, const char *loc,
                          double win_t0, double win_t1,
                          double req_t0, double req_t1,
                          const MagPZ *target, const double f4_in[4],
                          int f4_rel_nyq, int sm_only_on_clip,
                          MagTrace *tr_out, long *i0_out, long *i1_out,
                          char *chan_out, size_t csz)
{
    static const char *cands[] = { "HHZ", "BHZ", "HNZ", NULL };
    int ci, any_bb_clipped = 0;

    for (ci = 0; cands[ci]; ci++) {
        MagTrace tr;
        long i0, i1;
        double want_n, f4[4];
        int is_sm = (cands[ci][1] == 'N');

        if (is_sm && sm_only_on_clip && !any_bb_clipped) continue;
        if (wave_get(&c->wave, st->sta, st->net, cands[ci], loc,
                     req_t0, req_t1, &tr) != 0)
            continue;
        want_n = (win_t1 - win_t0) / tr.dt;
        i0 = lround((win_t0 - tr.t0) / tr.dt);
        i1 = lround((win_t1 - tr.t0) / tr.dt);
        if (i0 < 0) i0 = 0;
        if (i1 > tr.n) i1 = tr.n;
        if (want_n < 5.0 || (double)(i1 - i0) < 0.80 * want_n ||
            i1 - i0 < 5 || tr.coverage < 0.85) {
            free(tr.x);
            continue;
        }
        if (mag_trace_clipped(tr.x, tr.n, i0, i1, c->cfg.ml_clip_counts)) {
            if (!is_sm) any_bb_clipped = 1;
            free(tr.x);
            continue;
        }
        f4[0] = f4_in[0]; f4[1] = f4_in[1];
        if (f4_rel_nyq) {
            double fnyq = 0.5 / tr.dt;
            f4[2] = 0.80 * fnyq;
            f4[3] = 0.96 * fnyq;
        } else {
            f4[2] = f4_in[2];
            f4[3] = f4_in[3];
        }
        if (deconv_ex(&c->cfg, st, cands[ci], tr.x, tr.n, tr.dt, target, f4) != 0) {
            free(tr.x);
            continue;
        }
        *tr_out = tr;
        *i0_out = i0;
        *i1_out = i1;
        if (chan_out && csz) snprintf(chan_out, csz, "%s", cands[ci]);
        return 0;
    }
    return -1;
}

/* ------------------------------ magnitudes ------------------------------ */

/* Evalúa una familia de canales candidatos para ML (p.ej. HHE/HH1/BHE/HNE):
 * salta canales saturados (clipping), truncados o con gaps, deconvoluciona a WA
 * unitaria, aplica filtro de SNR pre-P y mide amplitud en [win_t0, win_t1].
 * Devuelve 1 si encontró amplitud válida (>0) en `amp_out` (nm de suelo WA). */
static int ml_measure_comp(MagCtx *c, const MagStation *st, const char *loc,
                           const char *chan_list[], double pick_t,
                           double win_t0, double win_t1,
                           double req_t0, double req_t1, const MagPZ *wa_unit,
                           double *amp_out, char *chan_out, size_t csz)
{
    int ci;
    for (ci = 0; chan_list[ci]; ci++) {
        MagTrace tr;
        long i0, i1, in0, in1;
        double want_n, fnyq, f4[4], a;
        if (wave_get(&c->wave, st->sta, st->net, chan_list[ci], loc,
                     req_t0, req_t1, &tr) != 0)
            continue;
        want_n = (win_t1 - win_t0) / tr.dt;
        i0 = lround((win_t0 - tr.t0) / tr.dt);
        i1 = lround((win_t1 - tr.t0) / tr.dt);
        if (i0 < 0) i0 = 0;
        if (i1 > tr.n) i1 = tr.n;
        if (want_n < 5.0 || (double)(i1 - i0) < 0.80 * want_n ||
            i1 - i0 < 5 || tr.coverage < 0.85 ||
            mag_trace_clipped(tr.x, tr.n, i0, i1, c->cfg.ml_clip_counts)) {
            free(tr.x);
            continue;
        }
        fnyq = 0.5 / tr.dt;
        f4[0] = 0.20; f4[1] = 0.40;
        f4[2] = 0.80 * fnyq; f4[3] = 0.96 * fnyq;
        if (deconv_ex(&c->cfg, st, chan_list[ci], tr.x, tr.n, tr.dt, wa_unit, f4) != 0) {
            free(tr.x);
            continue;
        }
        a = (c->cfg.ml_amp_mode == 0)
            ? mag_amp_zero2peak(tr.x, tr.n, i0, i1)
            : mag_amp_peak2peak(tr.x, tr.n, i0, i1, tr.dt, c->cfg.ml_slide_len);
        if (a <= 0.0 || !isfinite(a)) {
            free(tr.x);
            continue;
        }
        if (c->cfg.ml_snr > 0.0) {
            in0 = lround((pick_t - 12.0 - tr.t0) / tr.dt);
            in1 = lround((pick_t - 1.5  - tr.t0) / tr.dt);
            if (in0 < 0) in0 = 0;
            if (in1 > tr.n) in1 = tr.n;
            if (in1 - in0 >= (long)(1.0 / tr.dt)) {
                double nrms = mag_rms_range(tr.x, tr.n, in0, in1);
                if (nrms > 0.0 && (a / (1.41421356237 * nrms)) < c->cfg.ml_snr) {
                    free(tr.x);
                    continue;
                }
            }
        }
        free(tr.x);
        *amp_out = a;
        if (chan_out && csz) snprintf(chan_out, csz, "%s", chan_list[ci]);
        return 1;
    }
    return 0;
}

static void compute_ml(MagCtx *c, MagEvent *ev, const MagStation *st,
                       const MagStaPhase *sp, int *ok, double *mag,
                       double *amp_out, double *per_out, char *chan_out,
                       size_t chan_n)
{
    static const char *h1[] = { "HHE", "HH1", "BHE", "BH1", "HNE", "HN1", NULL };
    static const char *h2[] = { "HHN", "HH2", "BHN", "BH2", "HNN", "HN2", NULL };
    static const char *hv[] = { "HHZ", "BHZ", "HNZ", NULL };
    MagPZ wa_unit;
    double pick_t = sp->t_p;
    const char *loc = sp->loc;
    double dist_deg, epi_km, hypo_km, dist_km;
    double t_s_ref, v_lg, t_lg_end, win_t0, win_t1, req_t0, req_t1;
    double a1 = 0.0, a2 = 0.0, av = 0.0, amp_g = 0.0, gain_scale;
    int    ok1 = 0, ok2 = 0, okv = 0;
    char   ch1[8] = "", ch2[8] = "", chv[8] = "", best_chan[8] = "";

    *ok = 0; *mag = 0.0; *amp_out = 0.0; *per_out = 0.0;
    if (!sp->has_p) return;
    dist_deg = mag_great_circle_deg(ev->lat, ev->lon, st->lat, st->lon);
    if (dist_deg < c->cfg.ml.min_delta || dist_deg > c->cfg.ml.max_delta) return;
    epi_km = mag_epi_km(dist_deg);
    hypo_km = mag_hypo_km(epi_km, ev->depth);
    dist_km = (c->cfg.ml_dist_type == 0) ? hypo_km : epi_km;
    if (dist_km > c->cfg.ml_max_dist) return;

    /* Ventana dependiente de distancia (anclada en S observada o teórica;
     * Lg guiada cortical usa distancia epicentral para h <= 50 km). */
    t_s_ref = (sp->has_s && sp->t_s > pick_t) ? sp->t_s : (pick_t + hypo_km / 8.0);
    v_lg = (c->cfg.ml_sg_speed > 1.0) ? c->cfg.ml_sg_speed : 3.3;
    t_lg_end = (ev->depth <= 50.0) ? (ev->t0 + epi_km / v_lg + 10.0) : (t_s_ref + 20.0);
    {
        double min_start = (c->cfg.ml_t_a < 0.0) ? (pick_t + c->cfg.ml_t_a) : (pick_t - 0.5);
        double max_post  = (c->cfg.ml_t_b > 180.0) ? c->cfg.ml_t_b : 180.0;
        win_t0 = fmax(min_start, t_s_ref - fmax(2.0, 0.15 * (t_s_ref - pick_t)));
        win_t1 = fmin(pick_t + max_post, fmax(t_s_ref + 15.0, t_lg_end));
    }
    win_ovr_apply(st->sta, MT_ML, &win_t0, &win_t1);

    req_t0 = fmin(pick_t - 15.0, win_t0 - 5.0);
    req_t1 = win_t1 + 5.0;

    if (mag_resp_make_wa(&wa_unit, c->cfg.wa_period, c->cfg.wa_damp, 1.0) != 0) return;

    ok1 = ml_measure_comp(c, st, loc, h1, pick_t, win_t0, win_t1,
                          req_t0, req_t1, &wa_unit, &a1, ch1, sizeof(ch1));
    ok2 = ml_measure_comp(c, st, loc, h2, pick_t, win_t0, win_t1,
                          req_t0, req_t1, &wa_unit, &a2, ch2, sizeof(ch2));

    if (c->cfg.ml_require2h && !(ok1 && ok2)) return;

    if (ok1 && ok2) {
        if (c->cfg.ml_horiz_mode == 1)      amp_g = 0.5 * (a1 + a2);
        else if (c->cfg.ml_horiz_mode == 2) amp_g = (a1 >= a2) ? a1 : a2;
        else                                amp_g = sqrt(a1 * a2);
        snprintf(best_chan, sizeof(best_chan), "%s", (a1 >= a2) ? ch1 : ch2);
    } else if (ok1) {
        amp_g = a1;
        snprintf(best_chan, sizeof(best_chan), "%s", ch1);
    } else if (ok2) {
        amp_g = a2;
        snprintf(best_chan, sizeof(best_chan), "%s", ch2);
    } else if (c->cfg.ml_allow_vert) {
        okv = ml_measure_comp(c, st, loc, hv, pick_t, win_t0, win_t1,
                              req_t0, req_t1, &wa_unit, &av, chv, sizeof(chv));
        if (okv) {
            amp_g = av;
            snprintf(best_chan, sizeof(best_chan), "%s", chv);
        }
    }
    if (amp_g <= 0.0) return;

    gain_scale = (c->cfg.wa_gain > 0.0) ? (c->cfg.wa_gain / 2080.0) : 1.0;
    {
        const RegionCalib *rc = mag_calib_for(&c->calib, ev->lat, ev->lon);
        const Tab1D *loga0 = NULL;
        if (rc && rc->loga0_tab.n > 0)           loga0 = &rc->loga0_tab;
        else if (c->calib.loga0_global.n > 0)    loga0 = &c->calib.loga0_global;
        (*mag) = mag_ml(amp_g * gain_scale, dist_km, loga0,
                        c->cfg.ml_c1, c->cfg.ml_c2, c->cfg.ml_c3)
                 + sta_corr_for(rc, st, MT_ML);
    }
    if (isfinite(*mag) && *mag >= -2.0 && *mag <= 10.0) {
        *amp_out = amp_g * ((c->cfg.wa_gain > 0.0) ? c->cfg.wa_gain : 2080.0);
        if (chan_out && chan_n) snprintf(chan_out, chan_n, "%s", best_chan);
        *ok = 1;
    }
}

static void compute_mwp(MagCtx *c, MagEvent *ev, const MagStation *st,
                        const MagStaPhase *sp, int *ok, double *mag,
                        double *amp_out, double *per_out, char *chan_out,
                        size_t chan_n)
{
    MagTrace tr;
    MagPZ disp;
    const RegionCalib *rc;
    double pick_t = sp->t_p;
    const char *loc = sp->loc;
    double dist_deg, epi_km, dist_km, dt_sp, margin_s, t_int;
    double win_t0, win_t1, req_t0, req_t1, f_hp, f4[4];
    double int_disp, mwp_raw, mwp_val;
    long i0 = 0, i1 = 0, in0, in1, ib0, ib1;
    char chan[8] = "";

    *ok = 0; *mag = 0.0; *amp_out = 0.0; *per_out = 0.0;
    if (!sp->has_p) return;
    dist_deg = mag_great_circle_deg(ev->lat, ev->lon, st->lat, st->lon);
    if (dist_deg < c->cfg.mwp.min_delta || dist_deg > c->cfg.mwp.max_delta) return;
    epi_km = mag_epi_km(dist_deg);
    dist_km = mag_hypo_km(epi_km, ev->depth);

    /* Ventana acotada estrictamente antes de la llegada S (observada o IASP91). */
    dt_sp = (sp->has_s && sp->t_s > pick_t)
            ? (sp->t_s - pick_t)
            : mag_sp_delay_s(dist_deg, ev->depth);
    margin_s = fmax(2.5, 0.12 * dt_sp);
    t_int = fmin(c->cfg.mwp_t0, dt_sp - margin_s);

    win_t0 = pick_t + c->cfg.mwp_start_off;
    win_t1 = win_t0 + t_int;
    win_ovr_apply(st->sta, MT_MWP, &win_t0, &win_t1);
    if (win_t1 - win_t0 < 5.0) return;

    req_t0 = win_t0 - 40.0;
    req_t1 = win_t1 + 10.0;

    f_hp = (c->cfg.mwp_highpass > 0.002) ? c->cfg.mwp_highpass : 0.002;
    f4[0] = 0.5 * f_hp;
    f4[1] = f_hp;
    f4[2] = 0.0; f4[3] = 0.0;

    mag_resp_make_disp(&disp, 1.0);
    if (fetch_deconv_z(c, st, loc, win_t0, win_t1, req_t0, req_t1,
                       &disp, f4, 1, 1, &tr, &i0, &i1, chan, sizeof(chan)) != 0)
        return;

    /* Centrado de línea base pre-P [win_t0 - 10 s, win_t0 - 0.5 s] (el corte
     * pasa-altos ya fue aplicado en fase cero por f4 en deconv_ex). */
    ib0 = lround((win_t0 - 10.0 - tr.t0) / tr.dt);
    ib1 = lround((win_t0 - 0.5  - tr.t0) / tr.dt);
    if (ib0 < 0) ib0 = 0;
    if (ib1 > i0) ib1 = i0;
    if (ib1 - ib0 >= 5) {
        double base = 0.0;
        long j;
        for (j = ib0; j < ib1; j++) base += tr.x[j];
        base /= (double)(ib1 - ib0);
        for (j = 0; j < tr.n; j++) tr.x[j] -= base;
    }

    /* Control de relación señal/ruido pre-P */
    if (c->cfg.mwp_snr > 0.0) {
        in0 = lround((win_t0 - 20.0 - tr.t0) / tr.dt);
        in1 = lround((win_t0 - 1.0  - tr.t0) / tr.dt);
        if (in0 < 0) in0 = 0;
        if (in1 > i0) in1 = i0;
        if (in1 - in0 >= (long)(2.0 / tr.dt)) {
            double nrms = mag_rms_range(tr.x, tr.n, in0, in1);
            double srms = mag_rms_range(tr.x, tr.n, i0, i1);
            if (nrms > 0.0 && (srms / nrms) < c->cfg.mwp_snr) {
                free(tr.x);
                return;
            }
        }
    }

    int_disp = mag_mwp_integrate(tr.x, tr.n, i0, i1, tr.dt, c->cfg.mwp_peak_mode);
    free(tr.x);
    if (int_disp <= 0.0 || !isfinite(int_disp)) return;

    mwp_raw = mag_mwp(int_disp, dist_km, dist_deg, c->cfg.mwp_rho,
                      c->cfg.mwp_alpha, c->cfg.mwp_fp);
    if (!isfinite(mwp_raw)) return;

    mwp_val = mwp_raw;
    if (c->cfg.mwp_peak_mode == 1) {
        mwp_val += 0.2;
    } else if (c->cfg.mwp_whitmore) {
        mwp_val = c->cfg.mwp_lin_a * mwp_raw + c->cfg.mwp_lin_b;
    }
    if (dist_deg > 0.0 && (c->cfg.mwp_dist_c1 != 0.0 || c->cfg.mwp_dist_c2 != 0.0))
        mwp_val += c->cfg.mwp_dist_c1 * log10(dist_deg) + c->cfg.mwp_dist_c2;
    rc = mag_calib_for(&c->calib, ev->lat, ev->lon);
    mwp_val += sta_corr_for(rc, st, MT_MWP);

    *mag = mwp_val;
    if (isfinite(*mag) && *mag >= -2.0 && *mag <= 10.0) {
        *amp_out = int_disp;
        if (chan_out && chan_n) snprintf(chan_out, chan_n, "%s", chan);
        *ok = 1;
    }
}

/* Régimen B: Mwpd (Lomax & Michelini 2009) disparado cuando Mwp >= Mwpd_MinMag.
 * Estima duración aparente T0 en alta frecuencia (1-5 Hz), integra en [t_P, t_P+T0]
 * sin aplicar Whitmore (Mwpd no satura) y reporta Theta = log10(M0 / T0^3). */
static void mwpd_check_event(MagCtx *c, MagEvent *ev, const MagStaPhase *sp, int nsp)
{
    static const char *bb_z[] = { "HHZ", "BHZ", NULL };
    double mwpd_vals[MAG_MAX_STA], t0_vals[MAG_MAX_STA];
    int nm = 0, s;

    if (!c->cfg.mwpd_enable || !ev->calc[MT_MWP] || ev->net[MT_MWP] < c->cfg.mwpd_min_mag)
        return;

    for (s = 0; s < nsp && nm < MAG_MAX_STA; s++) {
        const MagStation *st = &c->stas.st[sp[s].sidx];
        MagPZ disp;
        double dist_deg, epi_km, dist_km, dt_sp, win_max;
        int ci;

        if (!sp[s].has_p) continue;
        dist_deg = mag_great_circle_deg(ev->lat, ev->lon, st->lat, st->lon);
        if (dist_deg < c->cfg.mwpd_min_delta || dist_deg > c->cfg.mwp.max_delta) continue;
        epi_km = mag_epi_km(dist_deg);
        dist_km = mag_hypo_km(epi_km, ev->depth);
        dt_sp = (sp[s].has_s && sp[s].t_s > sp[s].t_p)
                ? (sp[s].t_s - sp[s].t_p) : mag_sp_delay_s(dist_deg, ev->depth);
        win_max = fmin(200.0, dt_sp - fmax(3.0, 0.10 * dt_sp));
        if (win_max < 20.0) continue;

        mag_resp_make_disp(&disp, 1.0);
        for (ci = 0; bb_z[ci]; ci++) {
            MagTrace tr;
            long i0, i1, i_dur, ib0, ib1;
            double want_n, t0_dur, fnyq, f4[4], int_disp, m_val;

            if (wave_get(&c->wave, st->sta, st->net, bb_z[ci], sp[s].loc,
                         sp[s].t_p - 40.0, sp[s].t_p + win_max + 10.0, &tr) != 0)
                continue;
            want_n = win_max / tr.dt;
            i0 = lround((sp[s].t_p - tr.t0) / tr.dt);
            i1 = lround((sp[s].t_p + win_max - tr.t0) / tr.dt);
            if (i0 < 0) i0 = 0;
            if (i1 > tr.n) i1 = tr.n;
            if ((double)(i1 - i0) < 0.80 * want_n || i1 - i0 < 20 ||
                tr.coverage < 0.85 ||
                mag_trace_clipped(tr.x, tr.n, i0, i1, c->cfg.ml_clip_counts)) {
                free(tr.x);
                continue;
            }
            t0_dur = mag_mwpd_duration(tr.x, tr.n, i0, i1, tr.dt);
            if (t0_dur < 5.0) { free(tr.x); continue; }
            if (t0_dur > win_max) t0_dur = win_max;

            fnyq = 0.5 / tr.dt;
            f4[0] = 0.002; f4[1] = 0.004; f4[2] = 0.80 * fnyq; f4[3] = 0.96 * fnyq;
            if (deconv_ex(&c->cfg, st, bb_z[ci], tr.x, tr.n, tr.dt, &disp, f4) != 0) {
                free(tr.x);
                continue;
            }
            /* Centrar línea base pre-P antes de integrar la duración T0 */
            ib0 = lround((sp[s].t_p - 15.0 - tr.t0) / tr.dt);
            ib1 = lround((sp[s].t_p - 0.5  - tr.t0) / tr.dt);
            if (ib0 < 0) ib0 = 0;
            if (ib1 > i0) ib1 = i0;
            if (ib1 - ib0 >= 5) {
                double base = 0.0;
                long j;
                for (j = ib0; j < ib1; j++) base += tr.x[j];
                base /= (double)(ib1 - ib0);
                for (j = i0; j < tr.n; j++) tr.x[j] -= base;
            }
            i_dur = i0 + lround(t0_dur / tr.dt);
            if (i_dur > tr.n) i_dur = tr.n;
            int_disp = mag_mwp_integrate(tr.x, tr.n, i0, i_dur, tr.dt, 0);
            free(tr.x);
            m_val = mag_mwp(int_disp, dist_km, dist_deg, c->cfg.mwp_rho,
                            c->cfg.mwp_alpha, c->cfg.mwp_fp);
            if (isfinite(m_val)) {
                const RegionCalib *rc = mag_calib_for(&c->calib, ev->lat, ev->lon);
                m_val += sta_corr_for(rc, st, MT_MWP);
                mwpd_vals[nm] = m_val;
                t0_vals[nm] = t0_dur;
                nm++;
            }
            break;
        }
    }
    if (nm >= 2) {
        double sig = 0.0, t0_med = 0.0, mwpd, log_m0, theta;
        int used = 0, used_t = 0;
        mwpd = mag_net(mwpd_vals, nm, 1, 2.0, &sig, &used);
        t0_med = mag_net(t0_vals, nm, 1, 2.0, NULL, &used_t);
        log_m0 = 1.5 * mwpd + 9.1;
        theta = (t0_med > 0.0) ? (log_m0 - 3.0 * log10(t0_med)) : 0.0;
        if (c->offline) {
            fprintf(stderr, "csnmags: [ID %s] Mwpd=%.2f (%d) T0=%.1fs Theta=%.2f%s\n",
                    ev->event_id, mwpd, used, t0_med, theta,
                    (fabs(mwpd - ev->net[MT_MWP]) > 0.2) ? " [DIVERGE>0.2]" : "");
        } else {
            logit("t", "CSNmags_Red: [ID %s] Mwpd=%.2f (%d) T0=%.1fs Theta=%.2f%s\n",
                  ev->event_id, mwpd, used, t0_med, theta,
                  (fabs(mwpd - ev->net[MT_MWP]) > 0.2) ? " [DIVERGE>0.2]" : "");
        }
    }
}

static void compute_mb(MagCtx *c, MagEvent *ev, const MagStation *st,
                       const MagStaPhase *sp, int *ok, double *mag,
                       double *amp_out, double *per_out, char *chan_out,
                       size_t chan_n)
{
    MagTrace tr;
    MagPZ disp;
    const RegionCalib *rc;
    double pick_t = sp->t_p;
    const char *loc = sp->loc;
    double dist_deg, dt_sp, win_t0, win_t1, req_t0, req_t1;
    double amp, per, q_val = NAN;
    double f4[4] = { 0.20, 0.40, 4.0, 6.0 };
    long i0 = 0, i1 = 0, in0, in1;
    char chan[8] = "";

    *ok = 0; *mag = 0.0; *amp_out = 0.0; *per_out = 0.0;
    if (!sp->has_p) return;
    dist_deg = mag_great_circle_deg(ev->lat, ev->lon, st->lat, st->lon);
    if (dist_deg < c->cfg.mb.min_delta || dist_deg > c->cfg.mb.max_delta) return;

    dt_sp = (sp->has_s && sp->t_s > pick_t)
            ? (sp->t_s - pick_t) : mag_sp_delay_s(dist_deg, ev->depth);
    win_t0 = pick_t;
    win_t1 = pick_t + fmin(c->cfg.mb_window, fmax(3.0, dt_sp - 2.0));
    win_ovr_apply(st->sta, MT_MB, &win_t0, &win_t1);
    if (win_t1 - win_t0 < 2.0) return;

    req_t0 = fmin(pick_t - 15.0, win_t0 - 10.0);
    req_t1 = win_t1 + 5.0;

    mag_resp_make_disp(&disp, 1.0);
    if (fetch_deconv_z(c, st, loc, win_t0, win_t1, req_t0, req_t1,
                       &disp, f4, 0, 0, &tr, &i0, &i1, chan, sizeof(chan)) != 0)
        return;

    if (c->cfg.mb.band_lo > 0.0 || c->cfg.mb.band_hi > 0.0)
        mag_bandpass(tr.x, tr.n, tr.dt, c->cfg.mb.band_lo, c->cfg.mb.band_hi, 4);

    amp = mag_amp_zero2peak(tr.x, tr.n, i0, i1);
    per = mag_amp_period(tr.x, tr.n, i0, i1, tr.dt);

    if (c->cfg.mb_snr > 0.0) {
        in0 = lround((pick_t - 12.0 - tr.t0) / tr.dt);
        in1 = lround((pick_t - 1.5  - tr.t0) / tr.dt);
        if (in0 < 0) in0 = 0;
        if (in1 > i0) in1 = i0;
        if (in1 - in0 >= (long)(1.0 / tr.dt)) {
            double nrms = mag_rms_range(tr.x, tr.n, in0, in1);
            if (nrms > 0.0 && (amp / (1.41421356237 * nrms)) < c->cfg.mb_snr) {
                free(tr.x);
                return;
            }
        }
    }
    free(tr.x);

    /* Estándar IASPEI para mb: periodo físico en [0.2, 3.0] s */
    if (per < 0.2 || per > 3.0) return;

    rc = mag_calib_for(&c->calib, ev->lat, ev->lon);
    if (rc && rc->q_tab2d.nd > 0)
        q_val = tab2d_interp(&rc->q_tab2d, dist_deg, ev->depth);
    else if (rc && rc->q_tab.n > 0)
        q_val = tab1d_interp(&rc->q_tab, dist_deg);
    else if (c->calib.q_global2d.nd > 0)
        q_val = tab2d_interp(&c->calib.q_global2d, dist_deg, ev->depth);
    else if (c->calib.q_global.n > 0)
        q_val = tab1d_interp(&c->calib.q_global, dist_deg);
    else
        return;

    *mag = mag_mb_q(amp, per, q_val) + sta_corr_for(rc, st, MT_MB);
    if (isfinite(*mag) && *mag >= -2.0 && *mag <= 10.0) {
        *amp_out = amp; *per_out = per;
        if (chan_out && chan_n) snprintf(chan_out, chan_n, "%s", chan);
        *ok = 1;
    }
}

static void compute_ms(MagCtx *c, MagEvent *ev, const MagStation *st,
                       const MagStaPhase *sp, int *ok, double *mag,
                       double *amp_out, double *per_out, char *chan_out,
                       size_t chan_n)
{
    MagTrace tr;
    MagPZ disp;
    const RegionCalib *rc;
    double pick_t = sp->has_p ? sp->t_p : sp->t_s;
    const char *loc = sp->loc;
    double dist_deg, epi_km, u_min, u_max, min_span, win_t0, win_t1, req_t0, req_t1;
    double amp = 0.0, per = 0.0;
    double f4[4] = { 0.010, 0.020, 0.40, 0.60 };
    long i0 = 0, i1 = 0, in0, in1;
    char chan[8] = "";

    *ok = 0; *mag = 0.0; *amp_out = 0.0; *per_out = 0.0;
    if (!sp->has_p && !sp->has_s) return;
    dist_deg = mag_great_circle_deg(ev->lat, ev->lon, st->lat, st->lon);
    if (dist_deg < c->cfg.ms.min_delta || dist_deg > c->cfg.ms.max_delta) return;
    if (c->cfg.ms_deep_corr == 0 && ev->depth > 60.0) return;
    epi_km = mag_epi_km(dist_deg);

    /* Ventana de velocidad de grupo Rayleigh anclada en tiempo origen y distancia,
     * respetando Ms_Window si el usuario configura un mínimo explícito. */
    u_min = (c->cfg.ms_vel_min > 0.5) ? c->cfg.ms_vel_min : 2.6;
    u_max = (c->cfg.ms_vel_max > u_min) ? c->cfg.ms_vel_max : 4.2;
    min_span = (c->cfg.ms_window > 60.0 && c->cfg.ms_window < 300.0)
               ? c->cfg.ms_window : 60.0;
    win_t0 = fmax(pick_t, ev->t0 + epi_km / u_max - 30.0);
    win_t1 = ev->t0 + epi_km / u_min + 60.0;
    if (win_t1 < win_t0 + min_span) win_t1 = win_t0 + min_span;
    win_ovr_apply(st->sta, MT_MS, &win_t0, &win_t1);

    req_t0 = fmin(pick_t - 30.0, win_t0 - 60.0);
    req_t1 = win_t1 + 30.0;

    mag_resp_make_disp(&disp, 1.0);
    if (fetch_deconv_z(c, st, loc, win_t0, win_t1, req_t0, req_t1,
                       &disp, f4, 0, 0, &tr, &i0, &i1, chan, sizeof(chan)) != 0)
        return;
    if (i1 - i0 < 20) { free(tr.x); return; }

    if (c->cfg.ms_variant == 1) {
        /* Ms_BB (IASPEI 2013): banda ancha 3-60 s sobre velocidad vertical (nm/s) */
        double *vel = (double *)calloc((size_t)tr.n, sizeof(double));
        long j;
        if (!vel) { free(tr.x); return; }
        mag_bandpass(tr.x, tr.n, tr.dt, 1.0 / 60.0, 1.0 / 3.0, 4);
        for (j = 1; j < tr.n - 1; j++)
            vel[j] = (tr.x[j + 1] - tr.x[j - 1]) / (2.0 * tr.dt);
        amp = mag_amp_zero2peak(vel, tr.n, i0, i1);
        per = mag_amp_period(vel, tr.n, i0, i1, tr.dt);
        if (c->cfg.ms_snr > 0.0) {
            in0 = lround((pick_t - 25.0 - tr.t0) / tr.dt);
            in1 = lround((pick_t - 2.0  - tr.t0) / tr.dt);
            if (in0 < 0) in0 = 0;
            if (in1 > i0) in1 = i0;
            if (in1 - in0 >= (long)(5.0 / tr.dt)) {
                double nrms = mag_rms_range(vel, tr.n, in0, in1);
                if (nrms > 0.0 && (amp / (1.41421356237 * nrms)) < c->cfg.ms_snr) {
                    free(vel); free(tr.x);
                    return;
                }
            }
        }
        free(vel);
        free(tr.x);
        if (per < 3.0 || per > 60.0) return;
    } else {
        /* Ms_20 clásico: desplazamiento filtrado ~20 s */
        mag_bandpass(tr.x, tr.n, tr.dt, c->cfg.ms_band_lo, c->cfg.ms_band_hi, 4);
        amp = mag_amp_zero2peak(tr.x, tr.n, i0, i1);
        per = mag_amp_period(tr.x, tr.n, i0, i1, tr.dt);
        if (c->cfg.ms_snr > 0.0) {
            in0 = lround((pick_t - 25.0 - tr.t0) / tr.dt);
            in1 = lround((pick_t - 2.0  - tr.t0) / tr.dt);
            if (in0 < 0) in0 = 0;
            if (in1 > i0) in1 = i0;
            if (in1 - in0 >= (long)(5.0 / tr.dt)) {
                double nrms = mag_rms_range(tr.x, tr.n, in0, in1);
                if (nrms > 0.0 && (amp / (1.41421356237 * nrms)) < c->cfg.ms_snr) {
                    free(tr.x);
                    return;
                }
            }
        }
        free(tr.x);
        if (per < 16.0 || per > 25.0) return;
    }

    rc = mag_calib_for(&c->calib, ev->lat, ev->lon);
    *mag = mag_ms(amp, per, dist_deg, c->cfg.ms_variant, c->cfg.ms_k1, c->cfg.ms_k2)
           + sta_corr_for(rc, st, MT_MS);
    if (isfinite(*mag) && *mag >= -2.0 && *mag <= 10.0) {
        *amp_out = amp; *per_out = per;
        if (chan_out && chan_n) snprintf(chan_out, chan_n, "%s", chan);
        *ok = 1;
    }
}

/* ------------------------------ pipeline ------------------------------ */

typedef void (*ComputeFn)(MagCtx *, MagEvent *, const MagStation *,
                          const MagStaPhase *, int *, double *, double *,
                          double *, char *, size_t);

static ComputeFn g_fn[MT_N] = { compute_ml, compute_mwp, compute_mb, compute_ms };
/* Alineado con MT_*: MT_ML=0, MT_MWP=1, MT_MB=2, MT_MS=3 */
static const int g_imag[MT_N] = { IMAG_ML, IMAG_MWP, IMAG_MB, IMAG_MS };

static void process_station_type(MagCtx *c, MagEvent *ev, const MagStation *st,
                                 int type, const MagStaPhase *sp)
{
    int ok = 0, prio; double mag = 0.0, amp = 0.0, per = 0.0;
    char chan[8] = "";
    MagGate gate = (type == MT_ML) ? c->cfg.ml :
                   (type == MT_MWP) ? c->cfg.mwp :
                   (type == MT_MB) ? c->cfg.mb : c->cfg.ms;
    if (!gate.enabled) return;
    if (type != MT_MS && !sp->has_p) {
        ev->drop_s[type]++;
        return;
    }
    g_fn[type](c, ev, st, sp, &ok, &mag, &amp, &per, chan, sizeof(chan));
    if (!ok || !isfinite(mag) || mag < -2.0 || mag > 10.0) return;

    prio = sp->has_p ? 1 : 0;
    if (type == MT_ML && chan[2] == 'Z') ev->ml_vert++;
    event_register(c, ev, type, st->sta, st->net, sp->loc, chan, mag, amp, per,
                   prio);
}

static void event_reset_mags(MagEvent *ev)
{
    memset(ev->nsta, 0, sizeof(ev->nsta));
    memset(ev->sm, 0, sizeof(ev->sm));
    memset(ev->net, 0, sizeof(ev->net));
    memset(ev->used, 0, sizeof(ev->used));
    memset(ev->drop_s, 0, sizeof(ev->drop_s));
    memset(ev->err, 0, sizeof(ev->err));
    memset(ev->calc, 0, sizeof(ev->calc));
    ev->ml_vert = 0;
}

/* ------------------------------ offline ------------------------------ */

static void offline_run(MagCtx *c, const char *hypofile, const char *trace, FILE *out)
{
    MagHypo h;
    (void)trace;

    if (mag_hypos_open(hypofile) != 0) { fprintf(stderr, "csnmags: no abro %s\n", hypofile); return; }

    while (mag_hypos_next(&h) == 1) {
        int p, s, type, nsp = 0;
        MagStaPhase sp[MAG_MAX_STA];
        MagEvent *ev = event_get(c, h.event_id);
        event_reset_mags(ev);
        ev->t0 = h.t0; ev->lat = h.lat; ev->lon = h.lon; ev->depth = h.depth_km;

        for (p = 0; p < h.nphases; p++) {
            int sidx = mag_sta_find(&c->stas, h.ph[p].sta, h.ph[p].net, h.ph[p].chan, h.ph[p].loc);
            if (sidx < 0) continue;
            sta_phases_add(sp, &nsp, MAG_MAX_STA, sidx, h.ph[p].loc,
                           h.ph[p].phase[0], h.ph[p].t_epoch);
        }
        for (s = 0; s < nsp; s++) {
            for (type = 0; type < MT_N; type++)
                process_station_type(c, ev, &c->stas.st[sp[s].sidx], type, &sp[s]);
        }
        for (type = 0; type < MT_N; type++) event_update_net(ev, type, &c->cfg);
        mwpd_check_event(c, ev, sp, nsp);

        mag_json_emit(out, ev->event_id, ev->t0, ev->lat, ev->lon, ev->depth,
                      ev->calc[MT_ML], ev->net[MT_ML], ev->used[MT_ML],
                      ev->calc[MT_MWP], ev->net[MT_MWP], ev->used[MT_MWP],
                      ev->calc[MT_MB], ev->net[MT_MB], ev->used[MT_MB],
                      ev->calc[MT_MS], ev->net[MT_MS], ev->used[MT_MS]);
        printf("csnmags: evento %s  ML=%.2f(%d) Mwp=%.2f(%d) Mb=%.2f(%d) Ms=%.2f(%d)\n",
               ev->event_id, ev->net[MT_ML], ev->used[MT_ML],
               ev->net[MT_MWP], ev->used[MT_MWP],
               ev->net[MT_MB], ev->used[MT_MB],
               ev->net[MT_MS], ev->used[MT_MS]);
        ev->active = 0;
    }
    mag_hypos_close();
}

static void pipe_json_field(FILE *out, const char *name, int has, double val, int nsta)
{
    if (has && isfinite(val) && val >= -2.0 && val <= 10.0)
        fprintf(out, "\"%s\":%.2f,\"n%s\":%d,", name, val, name, nsta);
    else
        fprintf(out, "\"%s\":null,\"n%s\":0,", name, name);
}

/* Modo --pipe: recibe OVR + HYPO + TRACES por stdin (sin archivos temporales)
 * y emite en stdout una linea JSON con resumen y lecturas por estacion. */
static int pipe_run(MagCtx *c)
{
    static const char *const kNames[MT_N] = { "ML", "Mwp", "Mb", "Ms" };
    char line[65536];
    MagHypo h;
    int have_hypo = 0;
    uint8_t *tbuf = NULL;
    size_t tlen = 0;
    MagStaPhase sp[MAG_MAX_STA];
    int nsp = 0, p, s, type, first_sta = 1;
    MagEvent *ev;

    g_win_ovr_n = 0;
    memset(&h, 0, sizeof(h));

    while (fgets(line, sizeof(line), stdin)) {
        if (strncmp(line, "OVR ", 4) == 0) {
            char sta[32];
            int kind;
            double t0, t1;
            if (sscanf(line + 4, "%31s %d %lf %lf", sta, &kind, &t0, &t1) == 4 &&
                kind >= MT_ML && kind <= MT_MS &&
                g_win_ovr_n < (int)(sizeof(g_win_ovr) / sizeof(g_win_ovr[0]))) {
                snprintf(g_win_ovr[g_win_ovr_n].sta, sizeof(g_win_ovr[0].sta),
                         "%s", sta);
                g_win_ovr[g_win_ovr_n].kind = kind;
                g_win_ovr[g_win_ovr_n].t0 = t0;
                g_win_ovr[g_win_ovr_n].t1 = t1;
                g_win_ovr_n++;
            }
        } else if (strncmp(line, "HYPO ", 5) == 0) {
            if (mag_hypos_parse_line(line + 5, &h) == 1)
                have_hypo = 1;
        } else if (strncmp(line, "TRACES ", 7) == 0) {
            unsigned long long nb = 0;
            size_t got = 0;
            if (sscanf(line + 7, "%llu", &nb) != 1 || nb > 512ULL * 1024ULL * 1024ULL) {
                fprintf(stderr, "csnmags --pipe: tamano TRACES invalido\n");
                return 1;
            }
            tlen = (size_t)nb;
            if (tlen > 0) {
                tbuf = (uint8_t *)malloc(tlen);
                if (!tbuf) {
                    fprintf(stderr, "csnmags --pipe: sin memoria para %zu bytes\n", tlen);
                    return 1;
                }
                while (got < tlen) {
                    size_t r = fread(tbuf + got, 1, tlen - got, stdin);
                    if (r == 0) break;
                    got += r;
                }
                if (got < tlen) {
                    free(tbuf);
                    fprintf(stderr, "csnmags --pipe: stream TRACES truncado (%zu/%zu)\n",
                            got, tlen);
                    return 1;
                }
            }
            break;
        }
    }

    if (!have_hypo) {
        free(tbuf);
        fprintf(stderr, "csnmags --pipe: falta linea HYPO\n");
        return 1;
    }
    if (wave_open_mem(&c->wave, &c->cfg, tbuf, tlen) != 0) {
        free(tbuf);
        fprintf(stderr, "csnmags --pipe: fallo indexando trazas en memoria\n");
        return 1;
    }

    ev = event_get(c, h.event_id[0] ? h.event_id : "0");
    event_reset_mags(ev);
    ev->t0 = h.t0;
    ev->lat = h.lat;
    ev->lon = h.lon;
    ev->depth = h.depth_km;

    for (p = 0; p < h.nphases; p++) {
        int sidx = mag_sta_find(&c->stas, h.ph[p].sta, h.ph[p].net,
                                h.ph[p].chan, h.ph[p].loc);
        if (sidx < 0) continue;
        sta_phases_add(sp, &nsp, MAG_MAX_STA, sidx, h.ph[p].loc,
                       h.ph[p].phase[0], h.ph[p].t_epoch);
    }
    for (s = 0; s < nsp; s++) {
        for (type = 0; type < MT_N; type++)
            process_station_type(c, ev, &c->stas.st[sp[s].sidx], type, &sp[s]);
    }
    for (type = 0; type < MT_N; type++)
        event_update_net(ev, type, &c->cfg);
    mwpd_check_event(c, ev, sp, nsp);

    fprintf(stdout, "{\"event\":\"%s\",\"t0\":%.3f,\"lat\":%.4f,\"lon\":%.4f,\"depth_km\":%.1f,",
            ev->event_id, ev->t0, ev->lat, ev->lon, ev->depth);
    pipe_json_field(stdout, "ML",  ev->calc[MT_ML],  ev->net[MT_ML],  ev->used[MT_ML]);
    pipe_json_field(stdout, "Mwp", ev->calc[MT_MWP], ev->net[MT_MWP], ev->used[MT_MWP]);
    pipe_json_field(stdout, "Mb",  ev->calc[MT_MB],  ev->net[MT_MB],  ev->used[MT_MB]);
    pipe_json_field(stdout, "Ms",  ev->calc[MT_MS],  ev->net[MT_MS],  ev->used[MT_MS]);
    fprintf(stdout, "\"stations\":[");
    for (type = 0; type < MT_N; type++) {
        int k;
        if (!ev->calc[type]) continue;
        for (k = 0; k < ev->nsta[type]; k++) {
            const MagStaMag *sm = &ev->sm[type][k];
            if (!isfinite(sm->mag)) continue;
            fprintf(stdout,
                    "%s{\"kind\":%d,\"type\":\"%s\",\"sta\":\"%s\",\"net\":\"%s\","
                    "\"chan\":\"%s\",\"loc\":\"%s\",\"amp\":%.4f,\"mag\":%.3f}",
                    first_sta ? "" : ",",
                    type, kNames[type], sm->sta, sm->net, sm->chan, sm->loc,
                    isfinite(sm->amp) ? sm->amp : 0.0, sm->mag);
            first_sta = 0;
        }
    }
    fprintf(stdout, "],\"done\":true}\n");
    fflush(stdout);

    ev->active = 0;
    wave_close(&c->wave);
    free(tbuf);
    return 0;
}

/* ------------------------------ ring ------------------------------ */

static void lookup(MagCtx *c)
{
    if (GetLocalInst(&c->MyInstId) != 0 ||
        GetModId(c->cfg.my_mod_id, &c->MyModId) != 0 ||
        GetType("TYPE_HEARTBEAT", &c->TypeHeartBeat) != 0 ||
        GetType("TYPE_ERROR", &c->TypeError) != 0 ||
        GetType("TYPE_HYP2000ARC", &c->TypeHyp2000Arc) != 0 ||
        GetType("TYPE_MAGNITUDE", &c->TypeMagnitude) != 0) {
        fprintf(stderr, "csnmags: error en Lookup (revisa MyModuleId/anillos)\n");
        exit(-1);
    }
    if ((c->in_key = GetKey(c->cfg.in_ring)) == -1) {
        fprintf(stderr, "csnmags: no encuentro el anillo %s\n", c->cfg.in_ring);
        exit(-1);
    }
    c->same_ring = (strcmp(c->cfg.in_ring, c->cfg.out_ring) == 0);
    if (c->same_ring) {
        c->out_key = c->in_key;
    } else if ((c->out_key = GetKey(c->cfg.out_ring)) == -1) {
        fprintf(stderr, "csnmags: no encuentro el anillo de salida %s\n", c->cfg.out_ring);
        exit(-1);
    }
}

/* Parsea un campo numérico Hyp2000 de ancho fijo: si trae '.', usa strtod;
 * si no trae '.', interpreta centésimas implícitas (dividido por `scale`). */
static int parse_arc_num_implied(const char *s, int width, double scale, double *out)
{
    char buf[32];
    char *end = NULL;
    int i, has_digit = 0, has_dot = 0;
    double v;
    if (!s || width <= 0 || width >= (int)sizeof(buf)) return 0;
    memcpy(buf, s, (size_t)width);
    buf[width] = '\0';
    for (i = 0; i < width; i++) {
        if (buf[i] >= '0' && buf[i] <= '9') has_digit = 1;
        if (buf[i] == '.') has_dot = 1;
    }
    if (!has_digit) return 0;
    v = strtod(buf, &end);
    if (end == buf) return 0;
    *out = has_dot ? v : (v / scale);
    return 1;
}

static double epoch_from_ymdhms12(const char *s12, double ss)
{
    int y  = atoi((char[]){s12[0], s12[1], s12[2], s12[3], 0});
    int mo = atoi((char[]){s12[4], s12[5], 0});
    int d  = atoi((char[]){s12[6], s12[7], 0});
    int hh = atoi((char[]){s12[8], s12[9], 0});
    int mi = atoi((char[]){s12[10], s12[11], 0});
    return mag_ymdhms_epoch(y, mo, d, hh, mi, ss);
}

static int parse_arc(MagCtx *c, const char *msg, int mod, MagEvent **evout)
{
    char event_id[24] = {0}, key[32] = {0};
    char *pe, *line;
    int  line_count = 0, got = 0, nsp = 0, s, type;
    double eq_lat, eq_lon, eq_depth = 10.0, ot_ss = 0.0;
    size_t msglen = strlen(msg);
    MagStaPhase sp[MAG_MAX_STA];

    if (msglen < 146) return 0;

    snprintf(event_id, sizeof(event_id), "%.10s", msg + 136);
    for (pe = event_id + strlen(event_id) - 1; pe >= event_id && *pe == ' '; pe--) *pe = '\0';
    mag_key(key, sizeof(key), event_id, mod);

    parse_arc_num_implied(msg + 12, 4, 100.0, &ot_ss);

    {
        char latd[3] = {0}, latm[6] = {0}, lond[4] = {0}, lonm[6] = {0};
        char ldir, ndir;
        snprintf(latd, sizeof(latd), "%.2s", msg + 16); ldir = msg[18];
        snprintf(latm, sizeof(latm), "%.4s", msg + 19);
        snprintf(lond, sizeof(lond), "%.3s", msg + 23); ndir = msg[26];
        snprintf(lonm, sizeof(lonm), "%.4s", msg + 27);
        eq_lat = atof(latd) + (atof(latm) / 100.0) / 60.0; if (ldir == 'S') eq_lat = -eq_lat;
        eq_lon = atof(lond) + (atof(lonm) / 100.0) / 60.0; if (ndir == 'W') eq_lon = -eq_lon;
    }

    if (parse_arc_num_implied(msg + 31, 5, 100.0, &eq_depth)) {
        if (eq_depth < 0.0) eq_depth = 0.0;
        if (eq_depth > 800.0) eq_depth = 800.0;
    } else {
        eq_depth = 10.0;
    }

    {
        MagEvent *ev = event_get(c, key);
        unsigned int ver = 0; char vs[5] = {0};
        if (msglen >= 182) {
            snprintf(vs, sizeof(vs), "%.4s", msg + 178);
            ver = (unsigned int)atoi(vs);
        }
        if (ver && ver <= ev->version) return 0;
        event_reset_mags(ev);
        ev->version = ver;
        ev->mod = mod;
        snprintf(ev->event_id, sizeof(ev->event_id), "%s", event_id);
        ev->t0 = epoch_from_ymdhms12(msg, ot_ss);
        ev->lat = eq_lat; ev->lon = eq_lon; ev->depth = eq_depth;
        *evout = ev;
    }

    line = (char *)msg;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        int   len = nl ? (int)(nl - line) : (int)strlen(line);
        while (len > 0 && line[len - 1] == '\r') len--;
        if (len >= 34 && len < 256 && line[0] != '$' && line_count >= 1) {
            char sta[8] = {0}, net[4] = {0}, comp[6] = {0}, loc[6] = {0};
            char *p;
            snprintf(sta, sizeof(sta), "%.5s", line + 0);
            snprintf(net, sizeof(net), "%.2s", line + 5);
            snprintf(comp, sizeof(comp), "%.3s", line + 9);
            if (len >= 113) snprintf(loc, sizeof(loc), "%.2s", line + 111);
            for (p = sta + strlen(sta) - 1; p >= sta && *p == ' '; p--) *p = '\0';
            for (p = net + strlen(net) - 1; p >= net && *p == ' '; p--) *p = '\0';
            for (p = comp + strlen(comp) - 1; p >= comp && *p == ' '; p--) *p = '\0';
            if (!sta[0]) goto next;
            if (loc[0] == ' ' || loc[0] == '\0') snprintf(loc, sizeof(loc), "--");
            {
                int sidx = mag_sta_find(&c->stas, sta, net, comp, loc);
                double p_ss = 0.0, s_ss = 0.0;
                int is_p = (line[14] == 'P' || line[14] == 'p' ||
                            line[13] == 'P' || line[13] == 'p');
                int is_s = (len >= 50 && (line[47] == 'S' || line[47] == 's' ||
                                          line[46] == 'S' || line[46] == 's'));
                if (sidx < 0) goto next;
                /* Fase P (cols 14-15, peso col 16, segs cols 29-33) */
                if (is_p && line[16] != '4' && line[16] != '9' &&
                    parse_arc_num_implied(line + 29, 5, 100.0, &p_ss)) {
                    double pt = epoch_from_ymdhms12(line + 17, p_ss);
                    if (pt < (*evout)->t0) pt = (*evout)->t0;
                    sta_phases_add(sp, &nsp, MAG_MAX_STA, sidx, loc, 'P', pt);
                    got = 1;
                }
                /* Fase S (cols 46-47, peso col 49, segs cols 41-45) */
                if (is_s && line[49] != '4' && line[49] != '9' &&
                    parse_arc_num_implied(line + 41, 5, 100.0, &s_ss)) {
                    double stt = epoch_from_ymdhms12(line + 17, s_ss);
                    if (stt < (*evout)->t0) stt = (*evout)->t0;
                    sta_phases_add(sp, &nsp, MAG_MAX_STA, sidx, loc, 'S', stt);
                    got = 1;
                }
            }
        }
next:
        if (nl) line = nl + 1; else break;
        line_count++;
    }

    for (s = 0; s < nsp; s++) {
        for (type = 0; type < MT_N; type++)
            process_station_type(c, *evout, &c->stas.st[sp[s].sidx], type, &sp[s]);
    }
    if (got && *evout) {
        for (type = 0; type < MT_N; type++) event_update_net(*evout, type, &c->cfg);
        mwpd_check_event(c, *evout, sp, nsp);
    }
    return got;
}

static const char *pref_mag_type(const MagCtx *c, MagEvent *ev, double *val)
{
    (void)c;
    if (ev->calc[MT_MWP] && ev->used[MT_MWP] >= 3 && ev->net[MT_MWP] >= 5.5) { *val = ev->net[MT_MWP]; return "Mwp"; }
    if (ev->calc[MT_MS]  && ev->used[MT_MS]  >= 3) { *val = ev->net[MT_MS];  return "Ms"; }
    if (ev->calc[MT_MB]  && ev->used[MT_MB]  >= 3) { *val = ev->net[MT_MB];  return "Mb"; }
    if (ev->calc[MT_ML]  && ev->used[MT_ML]  >  0) { *val = ev->net[MT_ML];  return "ML"; }
    *val = 0.0; return "None";
}

static void status_beat(MagCtx *c)
{
    MSG_LOGO logo;
    char msg[64];
    time_t t;
    logo.instid = c->MyInstId; logo.mod = c->MyModId; logo.type = c->TypeHeartBeat;
    time(&t);
    snprintf(msg, sizeof(msg), "%ld %d\n", (long)t, (int)getpid());
    tport_putmsg(&c->region, &logo, (long)strlen(msg), msg);
}

static void ring_run(MagCtx *c)
{
    MSG_LOGO getlogo[1], reclogo;
    long recsize;
    char msg[65536];
    int  res;
    time_t now, lastbeat = 0;

    c->MyPid = getpid();
    tport_attach(&c->region, c->in_key);
    c->ring_attached = 1;
    if (!c->same_ring) {
        tport_attach(&c->out_region, c->out_key);
        c->out_ring_attached = 1;
    }
    getlogo[0].instid = 0; getlogo[0].mod = 0; getlogo[0].type = c->TypeHyp2000Arc;

    logit("t", "csnmags: Listo. Esperando hipocentros en %s\n", c->cfg.in_ring);

    while (tport_getflag(&c->region) != TERMINATE &&
           tport_getflag(&c->region) != c->MyPid) {
        MagEvent *ev = NULL;
        time(&now);
        if (now - lastbeat >= c->cfg.heartbeat) { lastbeat = now; status_beat(c); }

        res = tport_getmsg(&c->region, getlogo, 1, &reclogo, &recsize, msg, sizeof(msg) - 1);
        if (res == GET_OK || res == GET_MISS) {
            int type;
            msg[recsize] = '\0';
            if (parse_arc(c, msg, reclogo.mod, &ev) && ev) {
                MSG_LOGO logo; double pref; const char *pt;
                pt = pref_mag_type(c, ev, &pref);
                logit("t", "CSNmags_Red: [ID %s] ML=%.2f (%d) | Mb=%.2f (%d) | Ms=%.2f (%d) | MWp=%.2f (%d) -> PREF: %s %.2f\n",
                      ev->event_id, ev->net[MT_ML], ev->used[MT_ML],
                      ev->net[MT_MB], ev->used[MT_MB],
                      ev->net[MT_MS], ev->used[MT_MS],
                      ev->net[MT_MWP], ev->used[MT_MWP], pt, pref);
                if (ev->drop_s[MT_ML] || ev->drop_s[MT_MWP] ||
                    ev->drop_s[MT_MB] || ev->ml_vert)
                    logit("t", "CSNmags_Red: [ID %s] sinP ML=%d Mwp=%d Mb=%d "
                               "ml_vertical=%d (solo diagnostico)\n",
                          ev->event_id, ev->drop_s[MT_ML], ev->drop_s[MT_MWP],
                          ev->drop_s[MT_MB], ev->ml_vert);
                logo.instid = c->MyInstId; logo.mod = c->MyModId; logo.type = c->TypeMagnitude;
                for (type = 0; type < MT_N; type++) {
                    if (ev->calc[type] && ev->used[type] > 0) {
                        int i, n = ev->nsta[type];
                        MAG_CHAN_INFO *ch = NULL;
                        if (n > 0) {
                            ch = calloc((size_t)n, sizeof(*ch));
                            if (ch) {
                                for (i = 0; i < n; i++) {
                                    MagStaMag *s = &ev->sm[type][i];
                                    snprintf(ch[i].sta, sizeof(ch[i].sta), "%s", s->sta);
                                    snprintf(ch[i].comp, sizeof(ch[i].comp), "%s", s->chan);
                                    snprintf(ch[i].net, sizeof(ch[i].net), "%s", s->net);
                                    snprintf(ch[i].loc, sizeof(ch[i].loc), "%s", s->loc);
                                    ch[i].mag = s->mag;
                                    ch[i].Amp1 = (float)s->amp;
                                    ch[i].Period1 = (float)s->per;
                                }
                            } else {
                                n = 0;
                            }
                        }
                        mag_out_publish(c->same_ring ? &c->region : &c->out_region,
                                        &logo, ev->event_id, g_imag[type],
                                        mag_magtype_name(g_imag[type]), ev->net[type],
                                        ev->err[type], 1.0, 0.0, -1, ev->used[type],
                                        ev->mod, ch, n);
                        free(ch);
                    }
                }
            }
        } else {
            sleep_ew(500);
        }
    }
}

/* ------------------------------ main ------------------------------ */

int main(int argc, char **argv)
{
    /* static: MagCtx es grande (eventos × estaciones); en la pila desbordaría. */
    static MagCtx c;

    /* Los mensajes TYPE_MAGNITUDE usan sprintf/sscanf de EarthWorm, sensibles
     * al locale (separador decimal). Forzamos C para publicar siempre con
     * punto, independientemente del entorno del proceso. */
    setlocale(LC_NUMERIC, "C");

    /* Modo de prueba: parsea un ARC real y calcula con un trace (ruta online). */
    if (argc >= 5 && strcmp(argv[1], "--test-arc") == 0) {
        const char *arcf = argv[3];
        FILE *fp;
        char *buf;
        size_t n;
        MagEvent *ev = NULL;

        memset(&c, 0, sizeof(c));
        if (mag_config_load(argv[2], &c.cfg) != 0) { fprintf(stderr, "config?\n"); return 1; }
        mag_sta_load(c.cfg.sta_file, &c.stas);
        mag_sta_apply_corr(&c.stas, c.cfg.sta_corr_file);
    win_ovr_load(c.cfg.win_ovr_file);
        mag_calib_load(&c.cfg, &c.calib);
        if (wave_open(&c.wave, &c.cfg, argv[4]) != 0) { fprintf(stderr, "trace?\n"); return 1; }
        fp = fopen(arcf, "rb");
        if (!fp) { perror(arcf); return 1; }
        buf = malloc(524288);
        n = fread(buf, 1, 524287, fp);
        buf[n] = '\0';
        fclose(fp);
        if (parse_arc(&c, buf, 0, &ev) && ev) {
            printf("ARC %s: ML=%.2f(%d) Mwp=%.2f(%d) Mb=%.2f(%d) Ms=%.2f(%d)\n",
                   ev->event_id, ev->net[MT_ML], ev->used[MT_ML],
                   ev->net[MT_MWP], ev->used[MT_MWP], ev->net[MT_MB], ev->used[MT_MB],
                   ev->net[MT_MS], ev->used[MT_MS]);
        } else {
            printf("ARC: sin fases resueltas\n");
        }
        free(buf);
        wave_close(&c.wave);
        return 0;
    }

    if (argc >= 3 && strcmp(argv[2], "--pipe") == 0) {
        int ai;
        memset(&c, 0, sizeof(c));
        if (mag_config_load(argv[1], &c.cfg) != 0) {
            fprintf(stderr, "csnmags: error leyendo %s\n", argv[1]);
            return 1;
        }
        for (ai = 3; ai < argc; ai++) {
            if (strcmp(argv[ai], "--gate") == 0 && ai + 3 < argc) {
                int kind = atoi(argv[++ai]);
                double lo = atof(argv[++ai]);
                double hi = atof(argv[++ai]);
                if (kind == MT_ML) {
                    c.cfg.ml.min_delta = lo;
                    c.cfg.ml.max_delta = hi;
                    if (hi > 0.0) c.cfg.ml_max_dist = hi * 111.195;
                } else if (kind == MT_MWP) {
                    c.cfg.mwp.min_delta = lo;
                    c.cfg.mwp.max_delta = hi;
                } else if (kind == MT_MB) {
                    c.cfg.mb.min_delta = lo;
                    c.cfg.mb.max_delta = hi;
                } else if (kind == MT_MS) {
                    c.cfg.ms.min_delta = lo;
                    c.cfg.ms.max_delta = hi;
                }
            } else {
                fprintf(stderr, "csnmags --pipe: opcion desconocida <%s>\n", argv[ai]);
                return 1;
            }
        }
        if (mag_sta_load(c.cfg.sta_file, &c.stas) < 0)
            fprintf(stderr, "csnmags: advertencia - no cargue %s\n", c.cfg.sta_file);
        mag_sta_apply_corr(&c.stas, c.cfg.sta_corr_file);
        mag_calib_load(&c.cfg, &c.calib);
        c.offline = 1;
        c.off = stdout;
        return pipe_run(&c);
    }

    if (argc != 2 && argc < 4) {
        fprintf(stderr, "Uso: csnmags <csnmags.d>\n");
        fprintf(stderr, "     csnmags <csnmags.d> <hypos.jsonl> <traces> [--out F]\n");
        fprintf(stderr, "     csnmags <csnmags.d> <hypos.jsonl> --store <root> [--out F]\n");
        return 1;
    }

    memset(&c, 0, sizeof(c));
    if (mag_config_load(argv[1], &c.cfg) != 0) {
        fprintf(stderr, "csnmags: error leyendo %s\n", argv[1]);
        return 1;
    }

    if (mag_sta_load(c.cfg.sta_file, &c.stas) < 0)
        fprintf(stderr, "csnmags: advertencia - no cargué %s\n", c.cfg.sta_file);
    mag_sta_apply_corr(&c.stas, c.cfg.sta_corr_file);
    win_ovr_load(c.cfg.win_ovr_file);
    mag_calib_load(&c.cfg, &c.calib);

    /* Aplica las tablas por región a la config global (por ahora el Q global). */
    if (c.calib.q_global.n > 0) { /* usado por compute_mb vía tabla */ }

    if (argc >= 4) {
        FILE *out = stdout;
        int   i = 3;
        const char *trace = NULL;
        if (strcmp(argv[i], "--store") == 0 && i + 1 < argc) {
            snprintf(c.cfg.store_root, sizeof(c.cfg.store_root), "%s", argv[i + 1]);
            i += 2;
        } else {
            trace = argv[i++];
        }
        for (; i < argc; i++) {
            if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out = fopen(argv[++i], "w");
        }
        c.offline = 1; c.off = out;
        WaveSource *w = &c.wave;
        if (wave_open(w, &c.cfg, trace) != 0) {
            fprintf(stderr, "csnmags: no abro la fuente de onda\n");
            return 1;
        }
        offline_run(&c, argv[2], trace, out);
        wave_close(w);
        if (out != stdout) fclose(out);
        return 0;
    }

    /* Modo anillo: requiere claves EarthWorm */
    lookup(&c);
    logit_init(argv[1], c.MyModId, 256, c.cfg.logfile);
    if (wave_open(&c.wave, &c.cfg, NULL) != 0) { logit("e", "csnmags: no abro la fuente de ondas\n"); return 1; }
    ring_run(&c);
    wave_close(&c.wave);
    if (c.out_ring_attached) tport_detach(&c.out_region);
    tport_detach(&c.region);
    return 0;
}
