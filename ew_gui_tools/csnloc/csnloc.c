/******************************************************************************
 * csnloc.c                                                                   *
 *                                                                            *
 * Módulo Earthworm nativo de asociación de fases + localización hipocentral   *
 * rápida. Asociador + localizador local (sin asociador externo).      *
 *                                                                            *
 * Pipeline:                                                                  *
 *   PICK_RING -> buffer de picks -> back-projection 4D + DBSCAN ->           *
 *   refinamiento local -> TYPE_HYP2000ARC -> HYPO_RING                       *
 *                                                                            *
 * Uso: csnloc <csnloc.d>                  (modo anillo, produccion)          *
 *      csnloc <csnloc.d> <picksfile>      (modo offline, reloj virtual)     *
 *                                                                             *
 * Modo offline: lee picks TYPE_PICK_SCNL de un fichero (los que produce      *
 * pick_FP offline) y los procesa con un reloj VIRTUAL (now = t_epoch del     *
 * pick) en vez de time(). Emite un JSON por evento a stdout. No toca rings.  *
 ******************************************************************************/

#include <signal.h>
#include <unistd.h>
#include <pthread.h>

#include "csnloc.h"
#include "csnhypodbp_locator.h"
#include <kom.h>
#include <earthworm.h>

#ifndef INST_WILDCARD
#define INST_WILDCARD 0
#endif
#ifndef MOD_WILDCARD
#define MOD_WILDCARD 0
#endif

/* Valores por defecto (todos sobreescribibles desde csnloc.d). */
static void set_defaults(CSLocParams *c)
{
    memset(c, 0, sizeof(*c));
    strcpy(c->MyModName, "MOD_CSNLOC");
    strcpy(c->InRingName, "PICK_RING");
    strcpy(c->OutRingName, "HYPO_RING");
    c->InKey = 0;
    c->OutKey = 0;
    c->HeartbeatInt = 30;
    c->LogFile = 1;
    c->Debug = 0;
    c->DumpHypo = 0;

    strcpy(c->StaFile, "estaciones_107.txt");
    strcpy(c->TauModel, "iasp91");

    c->n_gridfiles = 0;
    c->GridActivationMinPicks = 3;
    c->GridActivationMarginDeg = 1.0;

    c->EventMatchTimeSec = 60.0;
    c->EventMatchDistKm  = 100.0;
    c->EventMatchVelocityKmS = 0.0;   /* 0 = ventana fija */
    c->EventPickTolSec = 0.1;
    c->EventMatchSharedPicks = 3;     /* 0 = solo geometria */
    c->MinPPhases = 1;
    c->MaxAssocDistKm = 1000.0;
    c->MaxGapDeg = 360.0;
    c->MinEmitPhases = 5;         /* 1 grado de libertad */
    c->EmitImproveMinPicks = 3;   /* correccion solo si +3 fases */

    c->AssocWindowSec = 120.0;
    c->RePickWindowSec = 10.0;
    c->PickTTLSec = 300.0;
    c->T0ToleranceSec = 2.0;
    c->DBSCAN_Eps = 60.0;
    c->DBSCAN_MinPts = 3;
    c->BackProjThreshold = 0.0;   /* 0 -> automatico (50% del maximo) */
    c->MaxEventsPerWindow = 5;
    c->MinPhasesPerEvent = 3;
    c->MaxRMS = 2.0;
    c->PhaseWeightP = 1.0;
    c->PhaseWeightS = 0.8;

    c->NumThreads = 4;
    c->RefineIterations = 3;
    c->RefineNodeKm = 5.0;
    c->RefineDepthKm = 2.0 * c->RefineNodeKm;   /* auto: escapa del nodo */
    c->FixedDepthOn = 0;                        /* apagado por defecto   */
    c->FixedDepthKm = -1.0;
    c->DepthPriorKm = 0.0;                      /* 0 = sin prior         */
    c->DepthPriorSigmaKm = 0.0;

    strcpy(c->AgencyID, "CL");
    strcpy(c->Author, "csnloc");
    c->EventTTLSec = 300.0;
    c->AssociateOnly = 1;   /* asociador: una sola solucion por evento */

    c->MaxRMSDegrade = 0.10;
    c->MaxGapDegradeDeg = 10.0;
    c->PhaseAssocTolSec = 2.0;
    c->PhaseAssocTolSecS = 4.0;
    c->PhaseResidualMaxSec = 3.0;
    c->PhaseResidualMaxSecS = 5.0;
    c->RenucleateMinNewPhases = 3;
}

/* Registra un archivo de grilla con su nivel (GRID_LEVEL_*). */
static void add_gridfile(CSLocParams *c, const char *path, int level)
{
    if (!c || !path || !path[0]) return;
    if (c->n_gridfiles >= CSLOC_MAX_GRIDS) {
        fprintf(stderr, "csnloc: demasiadas grillas (max %d), ignoro <%s>\n",
                CSLOC_MAX_GRIDS, path);
        return;
    }
    strncpy(c->GridFiles[c->n_gridfiles], path, CSLOC_STR - 1);
    c->GridFiles[c->n_gridfiles][CSLOC_STR - 1] = '\0';
    c->GridFileLevel[c->n_gridfiles] = level;
    c->n_gridfiles++;
}

static int read_config(const char *file, CSLocParams *c)
{
    char *com, *str;

    if (!k_open(file)) {
        fprintf(stderr, "csnloc: no se pudo abrir %s\n", file);
        return -1;
    }

    while (k_rd()) {
        com = k_str();
        if (!com || com[0] == '#') continue;

        if      (k_its("MyModuleId"))   { str = k_str(); if (str) strncpy(c->MyModName, str, sizeof(c->MyModName)-1); }
        else if (k_its("InRing"))       { str = k_str(); if (str) strncpy(c->InRingName, str, sizeof(c->InRingName)-1); }
        else if (k_its("OutRing"))      { str = k_str(); if (str) strncpy(c->OutRingName, str, sizeof(c->OutRingName)-1); }
        else if (k_its("HeartBeatInt")) c->HeartbeatInt = k_int();
        else if (k_its("LogFile"))      c->LogFile = k_int();
        else if (k_its("Debug"))        c->Debug = k_int();
        else if (k_its("DumpHypo"))     c->DumpHypo = k_int();
        else if (k_its("StaFile"))      { str = k_str(); if (str) strncpy(c->StaFile, str, sizeof(c->StaFile)-1); }
        else if (k_its("TauTable"))     { str = k_str(); if (str) {
                                          /* permite "iasp91.tbl" o "iasp91" */
                                          char t[CSLOC_STR];
                                          snprintf(t, sizeof(t), "%s", str);
                                          if (strstr(t, ".tbl")) *strstr(t, ".tbl") = '\0';
                                          snprintf(c->TauModel, sizeof(c->TauModel), "%s", t);
                                          } }
        else if (k_its("GlobalGrid"))   { str = k_str(); add_gridfile(c, str, GRID_LEVEL_GLOBAL); }
        else if (k_its("RegionalGrid")) { str = k_str(); add_gridfile(c, str, GRID_LEVEL_REGIONAL); }
        else if (k_its("LocalGrid"))    { str = k_str(); add_gridfile(c, str, GRID_LEVEL_LOCAL); }
        else if (k_its("GridActivationMinPicks")) c->GridActivationMinPicks = k_int();
        else if (k_its("GridActivationMarginDeg")) c->GridActivationMarginDeg = k_val();
        else if (k_its("EventMatchTimeSec")) c->EventMatchTimeSec = k_val();
        else if (k_its("EventMatchDistKm"))  c->EventMatchDistKm = k_val();
        else if (k_its("EventMatchVelocityKmS")) c->EventMatchVelocityKmS = k_val();
        else if (k_its("EventPickTolSec"))   c->EventPickTolSec = k_val();
        else if (k_its("EventMatchSharedPicks")) c->EventMatchSharedPicks = k_int();
        else if (k_its("MinPPhases"))        c->MinPPhases = k_int();
        else if (k_its("MaxAssocDistKm"))    c->MaxAssocDistKm = k_val();
        else if (k_its("MaxGapDeg"))         c->MaxGapDeg = k_val();
        else if (k_its("MinEmitPhases"))     c->MinEmitPhases = k_int();
        else if (k_its("EmitImproveMinPicks")) c->EmitImproveMinPicks = k_int();
        else if (k_its("AssocWindowSec")) c->AssocWindowSec = k_val();
        else if (k_its("RePickWindowSec")) c->RePickWindowSec = k_val();
        else if (k_its("PickTTLSec"))   c->PickTTLSec = k_val();
        else if (k_its("T0ToleranceSec")) c->T0ToleranceSec = k_val();
        else if (k_its("DBSCAN_Eps"))   c->DBSCAN_Eps = k_val();
        else if (k_its("DBSCAN_MinPts"))c->DBSCAN_MinPts = k_int();
        else if (k_its("BackProjThreshold")) c->BackProjThreshold = k_val();
        else if (k_its("MaxEventsPerWindow")) c->MaxEventsPerWindow = k_int();
        else if (k_its("MinPhasesPerEvent")) c->MinPhasesPerEvent = k_int();
        else if (k_its("MaxRMS"))       c->MaxRMS = k_val();
        else if (k_its("PhaseWeightP")) c->PhaseWeightP = k_val();
        else if (k_its("PhaseWeightS")) c->PhaseWeightS = k_val();
        else if (k_its("NumThreads"))   c->NumThreads = k_int();
        else if (k_its("RefineIterations")) c->RefineIterations = k_int();
        else if (k_its("RefineNodeKm")) c->RefineNodeKm = k_val();
        else if (k_its("RefineDepthKm")) c->RefineDepthKm = k_val();
        else if (k_its("FixedDepthKm")) {
            /* <0 = busqueda libre; >=0 (incluido 0) = profundidad fija. */
            c->FixedDepthKm = k_val();
            c->FixedDepthOn = (c->FixedDepthKm >= 0.0) ? 1 : 0;
        }
        else if (k_its("DepthPriorKm")) c->DepthPriorKm = k_val();
        else if (k_its("DepthPriorSigmaKm")) c->DepthPriorSigmaKm = k_val();
        else if (k_its("AgencyID"))     { str = k_str(); if (str) strncpy(c->AgencyID, str, sizeof(c->AgencyID)-1); }
        else if (k_its("Author"))       { str = k_str(); if (str) strncpy(c->Author, str, sizeof(c->Author)-1); }
        else if (k_its("EventTTLSec"))  c->EventTTLSec = k_val();
        else if (k_its("MaxRMSDegrade")) c->MaxRMSDegrade = k_val();
        else if (k_its("MaxGapDegradeDeg")) c->MaxGapDegradeDeg = k_val();
        else if (k_its("PhaseAssocTolSec")) c->PhaseAssocTolSec = k_val();
        else if (k_its("PhaseAssocTolSecS")) c->PhaseAssocTolSecS = k_val();
        else if (k_its("PhaseResidualMaxSec")) c->PhaseResidualMaxSec = k_val();
        else if (k_its("PhaseResidualMaxSecS")) c->PhaseResidualMaxSecS = k_val();
        else if (k_its("RenucleateMinNewPhases")) c->RenucleateMinNewPhases = k_int();
        else continue;

        if (k_err()) { fprintf(stderr, "csnloc: error de config en '%s'\n", com); k_close(); return -1; }
    }
    k_close();

    /* Resolver claves de anillo. */
    c->InKey = GetKey(c->InRingName);
    if (c->InKey == -1) { fprintf(stderr, "csnloc: anillo invalido <%s>\n", c->InRingName); return -1; }
    c->OutKey = GetKey(c->OutRingName);
    if (c->OutKey == -1) { fprintf(stderr, "csnloc: anillo invalido <%s>\n", c->OutRingName); return -1; }
    return 0;
}

static void lookup(CSLocCtx *ctx)
{
    if (GetLocalInst(&ctx->MyInstId) != 0) { fprintf(stderr, "csnloc: GetLocalInst fallo\n"); exit(1); }
    if (GetModId(ctx->cfg.MyModName, &ctx->MyModId) != 0) { fprintf(stderr, "csnloc: modulo invalido <%s>\n", ctx->cfg.MyModName); exit(1); }
    if (GetType("TYPE_HEARTBEAT", &ctx->TypeHeartBeat) != 0) { fprintf(stderr, "csnloc: TYPE_HEARTBEAT invalido\n"); exit(1); }
    if (GetType("TYPE_ERROR", &ctx->TypeError) != 0) { fprintf(stderr, "csnloc: TYPE_ERROR invalido\n"); exit(1); }
    if (GetType("TYPE_PICK_SCNL", &ctx->TypePickSCNL) != 0) { fprintf(stderr, "csnloc: TYPE_PICK_SCNL invalido\n"); exit(1); }
    if (GetType("TYPE_HYP2000ARC", &ctx->TypeHyp2000Arc) != 0) { fprintf(stderr, "csnloc: TYPE_HYP2000ARC invalido\n"); exit(1); }
}

static void status(CSLocCtx *ctx, unsigned char type, short ierr, const char *note)
{
    MSG_LOGO logo;
    char     msg[512];
    time_t   t;

    logo.instid = ctx->MyInstId;
    logo.mod    = ctx->MyModId;
    logo.type   = type;

    time(&t);
    if (type == ctx->TypeHeartBeat) {
        snprintf(msg, sizeof(msg), "%ld %d\n", (long)t, (int)ctx->MyPid);
    } else {
        snprintf(msg, sizeof(msg), "%ld %hd %s\n", (long)t, ierr, note ? note : "");
        logit("et", "csnloc: error: %s\n", note ? note : "");
    }
    tport_putmsg(&ctx->OutRegion, &logo, (long)strlen(msg), msg);
}

static volatile sig_atomic_t g_sig_terminate = 0;

static void sig_handler(int sig)
{
    (void)sig;
    /* Async-signal-safe: deja que el loop principal guarde estado y cierre limpio. */
    g_sig_terminate = 1;
}

/* ------------------------------------------------------------------------- */
/* Epoch (segundos, UTC) -> "YYYY-MM-DDTHH:MM:SS.mmmZ".                       */
/* ------------------------------------------------------------------------- */
static void Epoch_ToISO(double t, char *buf, int buflen)
{
    time_t    sec = (time_t)t;
    struct tm tm;
    double    frac = t - (double)sec;
    char      base[24];
    int       ms;

    if (frac < 0.0) { frac += 1.0; sec -= 1; }
    ms = (int)(frac * 1000.0 + 0.5);
    if (ms >= 1000) { ms -= 1000; sec += 1; }
    if (ms < 0)   ms = 0;
    if (ms > 999) ms = 999;
    gmtime_r(&sec, &tm);

    /* strftime da ancho fijo "YYYY-MM-DDTHH:MM:SS" (19 chars). */
    if (strftime(base, sizeof(base), "%Y-%m-%dT%H:%M:%S", &tm) == 0) {
        snprintf(buf, buflen, "?");
        return;
    }
    snprintf(buf, buflen, "%s.%03dZ", base, ms);
}

/* ------------------------------------------------------------------------- */
/* Emision de un evento: JSON a stdout (offline) o HYP2000ARC al anillo.      */
/* ------------------------------------------------------------------------- */
static void csnloc_log_cb(const char *msg)
{
    logit("t", "%s", msg);
}

/* ------------------------------------------------------------------------- */
/* Clase cualitativa de control de profundidad (gap, nph, dmin vs z).         */
/*                                                                           */
/* La profundidad es el parametro peor resuelto: se declara "sin_control"     */
/* cuando la geometria no la constrine y "pobre" cuando la estacion mas       */
/* cercana esta a mas de ~1.5*z (Koper et al.), condicion necesaria para      */
/* resolverla.                                                               */
/* ------------------------------------------------------------------------- */
static const char *depth_control(const HypoCandidate *h)
{
    if (h->nphases < 4 || h->gap_deg > 300.0) return "sin_control";
    if (h->depth_km > 0.0 && h->dmin_km > 1.5 * h->depth_km) return "pobre";
    if (h->gap_deg > 180.0 || h->nphases < 6) return "pobre";
    if (h->gap_deg > 120.0 || h->nphases < 8) return "aceptable";
    return "bien";
}

static void emit_hypo(CSLocCtx *ctx, const HypoCandidate *h,
                      const Pick *window, int nwin, unsigned int version,
                      char *arc)
{
    if (ctx->Offline) {
        char t0iso[32];
        int  i;

        Epoch_ToISO(h->t0, t0iso, sizeof(t0iso));
        fprintf(ctx->OfflineOut,
                "{\"event\":%lu,\"id\":%lu,\"version\":%u,"
                "\"t0\":%.3f,\"t0_utc\":\"%s\","
                "\"lat\":%.4f,\"lon\":%.4f,\"depth_km\":%.1f,"
                "\"nphases\":%d,\"rms_sec\":%.3f,\"gap_deg\":%.1f,"
                "\"dmin_km\":%.1f,\"score\":%.3f,\"grid_level\":%d,"
                "\"depth_ctrl\":\"%s\","
                "\"nwin\":%d,\"phases\":[",
                h->id, h->id, version, h->t0, t0iso,
                h->lat, h->lon, h->depth_km,
                h->nphases, h->rms_sec, h->gap_deg,
                h->dmin_km, h->score, h->grid_level, depth_control(h), nwin);

        for (i = 0; i < h->nphases; i++) {
            int idx = h->phase_idx[i];
            const Pick *p;
            char piso[32];

            if (idx < 0 || idx >= nwin) continue;
            p = &window[idx];
            Epoch_ToISO(p->t_epoch, piso, sizeof(piso));
            fprintf(ctx->OfflineOut,
                    "%s{\"sta\":\"%s\",\"net\":\"%s\",\"chan\":\"%s\","
                    "\"loc\":\"%s\",\"phase\":\"%s\",\"t_epoch\":%.3f,"
                    "\"t_utc\":\"%s\",\"residual\":%.3f,\"weight\":%d}",
                    (i ? "," : ""), p->sta, p->net, p->chan, p->loc,
                    p->phase_name[0] ? p->phase_name : Phase_Name(p->phase),
                    p->t_epoch, piso, h->residual[i], p->weight);
        }
        fprintf(ctx->OfflineOut, "]}\n");
        if (ctx->OfflineEmitArc && arc && arc[0]) {
            fprintf(ctx->OfflineOut,
                    "csnloc: --- HYP2000ARC evento %lu-%u ---\n%s"
                    "csnloc: --- fin HYP2000ARC evento %lu-%u ---\n",
                    h->id, version, arc, h->id, version);
        }
        fflush(ctx->OfflineOut);
        return;
    }

    {
        MSG_LOGO logo;

        logo.instid = ctx->MyInstId;
        logo.mod    = ctx->MyModId;
        logo.type   = ctx->TypeHyp2000Arc;

        if (tport_putmsg(&ctx->OutRegion, &logo, (long)strlen(arc), arc) == PUT_OK) {
            logit("t", "csnloc: evento %lu lat=%.3f lon=%.3f z=%.1f km "
                       "nph=%d rms=%.2f gap=%d ctrl=%s\n",
                  h->id, h->lat, h->lon, h->depth_km,
                  h->nphases, h->rms_sec, (int)(h->gap_deg + 0.5),
                  depth_control(h));
        } else {
            logit("et", "csnloc: fallo escribiendo HYP2000ARC al anillo\n");
        }
    }
}

/* ------------------------------------------------------------------------- *
 * Dedup de eventos entre grillas.                                            *
 *                                                                            *
 * Las grillas de distinta resolucion que cubren el mismo sismo producen       *
 * eventos casi coincidentes, y una misma grilla puede dar una hipotesis       *
 * pobre (pocas fases, gap grande) y otra buena del mismo sismo. Se ordenan    *
 * por evidencia y se descarta un evento si ya hay uno aceptado que sea el     *
 * mismo: por geometria (EventMatch*) O por picadas compartidas               *
 * (EventMatchSharedPicks). El criterio de "mejor" prioriza mas fases, luego   *
 * la grilla mas fina.                                                        *
 * ------------------------------------------------------------------------- */
static int event_better(const HypoCandidate *a, const HypoCandidate *b)
{
    if (a->nphases != b->nphases)     return a->nphases > b->nphases;
    if (a->grid_level != b->grid_level) return a->grid_level > b->grid_level;
    return a->score > b->score;
}

static int DedupEvents(const HypoCandidate *in, int n,
                       const Pick *window, int nwin,
                       const CSLocParams *cfg,
                       HypoCandidate *out, int max_out)
{
    int    *order, i, j, nout = 0;

    if (n <= 0 || max_out <= 0) return 0;
    order = (int *)malloc(sizeof(int) * (size_t)n);
    if (!order) return 0;
    for (i = 0; i < n; i++) order[i] = i;

    for (i = 1; i < n; i++) {
        int key = order[i];
        j = i - 1;
        while (j >= 0 && event_better(&in[key], &in[order[j]])) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }

    for (i = 0; i < n && nout < max_out; i++) {
        int idx = order[i];
        int dup = 0;
        for (j = 0; j < nout; j++) {
            if (CSLoc_EventMatch(cfg, in[idx].t0, in[idx].lat, in[idx].lon,
                                 out[j].t0, out[j].lat, out[j].lon,
                                 NULL, NULL)) {
                dup = 1;
                break;
            }
            /* Mismo sismo aunque los hipocentros disten mas de la ventana:
               si comparten suficientes picadas, el segundo es la misma
               deteccion con otra hipotesis (gana la de mas fases, que ya
               se proceso antes por el orden). */
            if (cfg->EventMatchSharedPicks > 0 &&
                CSLoc_SharedPicks(&in[idx], &out[j], window, nwin,
                                  cfg->EventPickTolSec) >=
                    cfg->EventMatchSharedPicks) {
                dup = 1;
                break;
            }
        }
        if (!dup) out[nout++] = in[idx];
    }
    free(order);
    return nout;
}

/* ------------------------------------------------------------------------- */
/* Procesa la ventana actual: back-projection, refinado y emisión.            */
/* ------------------------------------------------------------------------- */
/* ------------------------------------------------------------------------- */
/* Instrumentacion por fases: solo mide tiempos, no altera el resultado.      */
/* Sirve para saber donde se va el tiempo serial antes de paralelizar nada.   */
/* ------------------------------------------------------------------------- */
static double g_t_snap, g_t_bproj, g_t_assemble, g_t_dedup;
static double g_t_refine, g_t_registry, g_t_format;
static long   g_nwin;

static double now_mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}

/* ------------------------------------------------------------------------- */
/* Paralelizacion del bucle de grillas. Las grillas de un mismo nivel son     */
/* independientes (la activacion solo mira niveles mas gruesos, ver           */
/* Grid_IsActive), asi que cada una nuclea y ensambla en su propio slot y     */
/* luego se compacta en orden de grilla: el resultado es identico al serial.  */
/* ------------------------------------------------------------------------- */
typedef struct {
    const Grid        *g;
    const StationList *st;
    const Pick        *win;
    int                nwin;
    TTModel           *tt;
    const CSLocParams *cfg;
    HypoCandidate     *out;
    int                max_out;
    int                nthreads;
    int                ne;
    double             t_bp;      /* tiempos propios (los suma el hilo principal) */
    double             t_as;
} GridJob;

static void *grid_worker(void *arg)
{
    GridJob       *j = (GridJob *)arg;
    HypoCandidate *nuc;
    double         t0;
    int            n;

    nuc = (HypoCandidate *)calloc((size_t)CSLOC_MAX_NUC, sizeof(HypoCandidate));
    if (!nuc) { j->ne = 0; return NULL; }

    t0 = now_mono();
    n = BackProject_Nucleations(j->g, j->st, j->win, j->nwin, j->tt, j->cfg,
                                nuc, CSLOC_MAX_NUC, j->nthreads);
    j->t_bp = now_mono() - t0;

    j->ne = 0;
    j->t_as = 0.0;
    if (n > 0) {
        t0 = now_mono();
        j->ne = AssembleCandidates(nuc, n, j->st, j->win, j->nwin, j->tt,
                                   j->cfg, j->out, j->max_out);
        j->t_as = now_mono() - t0;
    }
    free(nuc);
    return NULL;
}

static void process_window(CSLocCtx *ctx, double now_epoch)
{
    Pick          window[CSLOC_MAX_PICKS];
    int           pick_sidx[CSLOC_MAX_PICKS];
    HypoCandidate cand[CSLOC_MAX_EVENTS];
    HypoCandidate *events;
    int           nwin, nev, nall = 0, i, gi, lev;
    double        t0;

    /* Expirar ANTES de asociar: libera slots del registro (16) para que un
       evento nuevo no se descarte cuando el registro esta lleno. */
    EventRegistry_Expire(&ctx->events, now_epoch, ctx->cfg.EventTTLSec);

    /* El DBSCAN reparte sus filas entre hilos; el resultado no depende del
       numero (cada celda de la matriz es una funcion pura de los datos). */
    DBSCAN_SetThreads(ctx->cfg.NumThreads);

    t0 = now_mono();
    nwin = PickBuffer_Snapshot(&ctx->picks, now_epoch,
                               ctx->cfg.AssocWindowSec, window, CSLOC_MAX_PICKS);
    if (nwin < ctx->cfg.MinPhasesPerEvent) return;

    for (i = 0; i < nwin; i++)
        pick_sidx[i] = Stations_Find(&ctx->stations, window[i].sta);
    g_t_snap += now_mono() - t0;

    /* Buffer acumulado de candidatos en todas las grillas. */
    {
        int max_all = (ctx->grids.n > 0 ? ctx->grids.n : 1) * CSLOC_MAX_EVENTS;
        events = (HypoCandidate *)calloc((size_t)max_all, sizeof(HypoCandidate));
        if (!events) return;

        /* Cascada de gruesa a fina. Cada nivel usa un buffer temporal propio
           (`level_out`) por worker y luego anexa a `events[nall..]`, evitando
           pisar eventos de niveles mas gruesos sin importar el orden en .d. */
        for (lev = GRID_LEVEL_GLOBAL; lev <= GRID_LEVEL_LOCAL; lev++) {
            GridJob        jobs[CSLOC_MAX_GRIDS];
            pthread_t      tids[CSLOC_MAX_GRIDS];
            int            gidx[CSLOC_MAX_GRIDS];
            int            ng = 0, k, npar;
            HypoCandidate *level_out;

            for (gi = 0; gi < ctx->grids.n && ng < CSLOC_MAX_GRIDS; gi++) {
                Grid *g = &ctx->grids.g[gi];
                if (g->level != lev) continue;
                if (!Grid_IsActive(g, window, pick_sidx, nwin, &ctx->stations,
                                   &ctx->cfg, events, nall))
                    continue;
                gidx[ng++] = gi;
            }
            if (ng <= 0) continue;

            level_out = (HypoCandidate *)calloc(
                            (size_t)ng * CSLOC_MAX_EVENTS, sizeof(HypoCandidate));
            if (!level_out) continue;

            npar = (ng < ctx->cfg.NumThreads) ? ng : ctx->cfg.NumThreads;
            if (npar < 1) npar = 1;
            for (k = 0; k < ng; k++) {
                GridJob *j = &jobs[k];
                j->g        = &ctx->grids.g[gidx[k]];
                j->st       = &ctx->stations;
                j->win      = window;
                j->nwin     = nwin;
                j->tt       = &ctx->tt;
                j->cfg      = &ctx->cfg;
                j->out      = level_out + (size_t)k * CSLOC_MAX_EVENTS;
                j->max_out  = CSLOC_MAX_EVENTS;
                j->nthreads = ctx->cfg.NumThreads / npar;
                if (j->nthreads < 1) j->nthreads = 1;
                j->ne       = 0;
                j->t_bp     = 0.0;
                j->t_as     = 0.0;
            }
            if (npar <= 1) {
                for (k = 0; k < ng; k++) grid_worker(&jobs[k]);
            } else {
                for (k = 0; k < ng; k++)
                    pthread_create(&tids[k], NULL, grid_worker, &jobs[k]);
                for (k = 0; k < ng; k++)
                    pthread_join(tids[k], NULL);
            }
            for (k = 0; k < ng; k++) {
                g_t_bproj    += jobs[k].t_bp;
                g_t_assemble += jobs[k].t_as;
            }

            /* Anexar en orden de grilla al acumulador global. */
            for (k = 0; k < ng; k++) {
                int ncopy = jobs[k].ne;
                if (ncopy <= 0) continue;
                if (nall + ncopy > max_all) ncopy = max_all - nall;
                if (ncopy <= 0) break;
                memcpy(events + nall, jobs[k].out,
                       (size_t)ncopy * sizeof(HypoCandidate));
                nall += ncopy;
            }
            free(level_out);
        }
    }

    if (getenv("CSNLOC_DEBUG"))
        fprintf(stderr, "[dbg] pw nwin=%d grids=%d nall=%d\n",
                nwin, ctx->grids.n, nall);
    if (nall <= 0) { free(events); return; }

    t0 = now_mono();
    nev = DedupEvents(events, nall, window, nwin, &ctx->cfg, cand,
                      CSLOC_MAX_EVENTS);
    g_t_dedup += now_mono() - t0;
    free(events);
    if (nev <= 0) return;
    if (nev > ctx->cfg.MaxEventsPerWindow) nev = ctx->cfg.MaxEventsPerWindow;

    for (i = 0; i < nev; i++) {
        char          arc[65536];
        unsigned long id_out = 0;
        unsigned int  ver_out = 0;
        int           manual_out = 0;

        /* El índice de fase se refiere a la ventana; el refinado usa esa
           misma copia, por lo que es consistente. */
        t0 = now_mono();
        if (RefineHypo(&cand[i], &ctx->stations, window, &ctx->tt,
                       &ctx->cfg) != 0) {
            g_t_refine += now_mono() - t0;
            continue;
        }
        g_t_refine += now_mono() - t0;
        if (cand[i].nphases < ctx->cfg.MinPhasesPerEvent) continue;
        if (ctx->cfg.MaxRMS > 0.0 && cand[i].rms_sec > ctx->cfg.MaxRMS) continue;

        /* Gatillo: P minima y gap maximo aqui; MaxAssocDistKm se aplica al
           reclamar picks en AssembleCandidates. 0 desactiva cada puerta. */
        if (ctx->cfg.MinPPhases > 0) {
            int k, np = 0;

            for (k = 0; k < cand[i].nphases; k++) {
                int pi = cand[i].phase_idx[k];

                if (pi >= 0 && pi < nwin && window[pi].phase == CSLOC_PHASE_P)
                    np++;
            }
            if (np < ctx->cfg.MinPPhases) {
                logit("t", "csnloc: candidato descartado nP=%d < %d "
                           "(lat=%.3f lon=%.3f z=%.1f)\n",
                      np, ctx->cfg.MinPPhases, cand[i].lat, cand[i].lon,
                      cand[i].depth_km);
                continue;
            }
        }
        if (ctx->cfg.MaxGapDeg > 0.0 && cand[i].gap_deg > ctx->cfg.MaxGapDeg) {
            logit("t", "csnloc: candidato descartado gap=%.0f > %.0f "
                       "(lat=%.3f lon=%.3f z=%.1f nph=%d)\n",
                  cand[i].gap_deg, ctx->cfg.MaxGapDeg,
                  cand[i].lat, cand[i].lon, cand[i].depth_km,
                  cand[i].nphases);
            continue;
        }

        /* El registro decide si es un evento nuevo o una actualizacion de uno
           existente, y si hay que emitir (fases nuevas que mejoran). El ID de
           un evento nuevo es id_base + seq (seq no se reutiliza). */
        t0 = now_mono();
        if (!EventRegistry_Upsert(&ctx->events, &cand[i], window, nwin,
                                  &ctx->cfg, &ctx->stations, &ctx->tt,
                                  &ctx->grids,
                                  ctx->id_base + ctx->seq, now_epoch,
                                  &id_out, &ver_out, &manual_out)) {
            g_t_registry += now_mono() - t0;
            continue;
        }
        g_t_registry += now_mono() - t0;
        if (id_out >= ctx->id_base + ctx->seq) ctx->seq++;

        {
            HypoCandidate emit_cand;
            Pick          emit_picks[CSLOC_MAX_PHASES];
            const HypoCandidate *hc = &cand[i];
            const Pick          *hp = window;
            int                  nhp = nwin;

            cand[i].id = id_out;
            if (EventRegistry_GetById(&ctx->events, id_out, &emit_cand,
                                      emit_picks, CSLOC_MAX_PHASES) == 0) {
                hc  = &emit_cand;
                hp  = emit_picks;
                nhp = emit_cand.nphases;
            }

            t0 = now_mono();
            if (FormatHYP2000ARC(hc, &ctx->stations, hp, &ctx->cfg,
                                 id_out, ver_out, manual_out, arc, sizeof(arc)) != 0) {
                g_t_format += now_mono() - t0;
                continue;
            }
            g_t_format += now_mono() - t0;

            if (ctx->cfg.DumpHypo)
                logit("t", "csnloc: --- HYP2000ARC evento %lu-%u ---\n%s"
                           "csnloc: --- fin HYP2000ARC evento %lu-%u ---\n",
                      id_out, ver_out, arc, id_out, ver_out);

            emit_hypo(ctx, hc, hp, nhp, ver_out, arc);
        }
    }

    g_nwin++;
    if (ctx->cfg.Debug >= 1) {
        double tot = g_t_snap + g_t_bproj + g_t_assemble + g_t_dedup
                   + g_t_refine + g_t_registry + g_t_format;
        if (tot <= 0.0) tot = 1e-9;
        logit("t", "csnloc: fases ventanas=%ld  snap=%.0fms(%.0f%%)  "
                   "bproj=%.0fms(%.0f%%)  asm=%.0fms(%.0f%%)  dedup=%.0fms(%.0f%%)  "
                   "refine=%.0fms(%.0f%%)  reg=%.0fms(%.0f%%)  fmt=%.0fms(%.0f%%)  "
                   "total=%.0fms\n",
              g_nwin,
              1000 * g_t_snap,     100 * g_t_snap / tot,
              1000 * g_t_bproj,    100 * g_t_bproj / tot,
              1000 * g_t_assemble, 100 * g_t_assemble / tot,
              1000 * g_t_dedup,    100 * g_t_dedup / tot,
              1000 * g_t_refine,   100 * g_t_refine / tot,
              1000 * g_t_registry, 100 * g_t_registry / tot,
              1000 * g_t_format,   100 * g_t_format / tot,
              1000 * tot);
        {
            double d_db, d_av, d_cl;
            long   tt_calls;
            AssembleCandidates_Stats(&d_db, &d_av, &d_cl, &tt_calls);
            logit("t", "csnloc: asm  dbscan=%.0fms  prom+rep=%.0fms  "
                       "reclamo+stats=%.0fms  predict_tt=%ld llamadas\n",
                  1000 * d_db, 1000 * d_av, 1000 * d_cl, tt_calls);
        }
        {
            long      calls, sum_n, max_n, hist[10];
            long long sum_n2, sum_near;
            char      buf[320];
            size_t    off;
            int       k;
            DBSCAN_Stats(&calls, &sum_n, &sum_n2, &sum_near, &max_n, hist, 10);
            off = (size_t)snprintf(buf, sizeof(buf),
                                   "csnloc: dbscan llamadas=%ld sum_n=%ld sum_n2=%lld "
                                   "pares_en_eps=%lld max_n=%ld",
                                   calls, sum_n, sum_n2, sum_near, max_n);
            if (sum_near > 0 && off < sizeof(buf) - 40)
                off += (size_t)snprintf(buf + off, sizeof(buf) - off,
                                        " ratio_n2_near=%.1f",
                                        (double)sum_n2 / (double)sum_near);
            if (off < sizeof(buf) - 60)
                off += (size_t)snprintf(buf + off, sizeof(buf) - off, " hist=");
            for (k = 0; k < 10 && off < sizeof(buf) - 24; k++)
                off += (size_t)snprintf(buf + off, sizeof(buf) - off, "%ld ", hist[k]);
            logit("t", "%s\n", buf);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Modo offline: procesa un fichero de picks con reloj VIRTUAL.               */
/* ------------------------------------------------------------------------- */
static int pick_time_cmp(const void *a, const void *b)
{
    double ta = ((const Pick *)a)->t_epoch;
    double tb = ((const Pick *)b)->t_epoch;
    return (ta < tb) ? -1 : (ta > tb) ? 1 : 0;
}

static int run_offline(CSLocCtx *ctx, const char *picksfile)
{
    FILE  *fp;
    int    is_stdin = (picksfile && strcmp(picksfile, "-") == 0);
    char   line[1024];
    double now = 0.0, timeLastCheck = 0.0;
    double cadence = (double)((int)(ctx->cfg.AssocWindowSec / 2.0) + 1);
    Pick  *arr = NULL;
    int    npick = 0, cap = 0, nbad = 0, i;

    fp = is_stdin ? stdin : fopen(picksfile, "r");
    if (!fp) {
        logit("et", "csnloc: no se pudo abrir picks <%s>\n", picksfile);
        return -1;
    }

    /* 1) Leer y ordenar por tiempo: la ventana deslizante exige orden
       temporal (los picks pueden venir desordenados entre canales). */
    while (fgets(line, sizeof(line), fp)) {
        Pick  p;
        char *nl;

        nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        nl = strchr(line, '\r');
        if (nl) *nl = '\0';
        if (line[0] == '\0' || line[0] == '#') continue;

        if (PickSCNL_Parse(line, (int)strlen(line), &p) != 0) {
            nbad++;
            if (ctx->cfg.Debug)
                logit("t", "csnloc: pick descartado (malformado): %s\n", line);
            continue;
        }

        if (npick >= cap) {
            int ncap = cap ? cap * 2 : 256;
            Pick *tmp = (Pick *)realloc(arr, (size_t)ncap * sizeof(Pick));
            if (!tmp) {
                logit("et", "csnloc: sin memoria para %d picks\n", ncap);
                free(arr);
                if (!is_stdin) fclose(fp);
                return -1;
            }
            arr = tmp;
            cap = ncap;
        }
        arr[npick++] = p;
    }
    if (!is_stdin) fclose(fp);

    if (npick > 1)
        qsort(arr, (size_t)npick, sizeof(Pick), pick_time_cmp);

    /* 2) Procesar con reloj virtual monotono. */
    for (i = 0; i < npick; i++) {
        PickBuffer_AddOrReplace(&ctx->picks, &arr[i]);
        if (arr[i].t_epoch > now) now = arr[i].t_epoch;

        if (now - timeLastCheck >= cadence) {
            timeLastCheck = now;
            PickBuffer_Prune(&ctx->picks, now, ctx->cfg.PickTTLSec);
            if (ctx->picks.n >= ctx->cfg.MinPhasesPerEvent)
                process_window(ctx, now);
        }
    }
    free(arr);

    /* Asentamiento final: replica el SETTLE del replay en vivo para que el
       ultimo sismo alcance a localizarse. */
    if (npick > 0) {
        double end = now + ctx->cfg.AssocWindowSec / 2.0 + 1.0 + 4.0;

        while (now < end) {
            now += cadence;
            PickBuffer_Prune(&ctx->picks, now, ctx->cfg.PickTTLSec);
            if (ctx->picks.n >= ctx->cfg.MinPhasesPerEvent)
                process_window(ctx, now);
        }
    }

    logit("t", "csnloc: offline terminado (%d picks, %d descartados, "
               "insertados=%lu reemplazados=%lu)\n",
          npick, nbad, ctx->picks.n_inserted, ctx->picks.n_replaced);
    return 0;
}

/* ------------------------------------------------------------------------- */
int main(int argc, char **argv)
{
    CSLocCtx     ctx;
    MSG_LOGO     getlogo[1], reclogo;
    SHM_INFO     inRegion;
    char         msg[4096];
    long         recsize;
    time_t       timeNow, timeLastBeat = 0, timeLastCheck = 0;
    int          res, i;

    if (argc < 2) {
        fprintf(stderr, "Uso: csnloc <archivo.d> [archivo_picks|- [--no-log] [--emit-arc] [--fixed-depth <km>]]\n"
                        "     Sin archivo_picks: modo anillo (produccion).\n"
                        "     Con archivo_picks (o '-'): modo offline, reloj virtual,\n"
                        "     emite un JSON por evento a stdout.\n");
        return 1;
    }

    memset(&ctx, 0, sizeof(ctx));
    set_defaults(&ctx.cfg);
    if (read_config(argv[1], &ctx.cfg) < 0) return 1;

    /* La tabla vive SOLO en $EW_PARAMS/csnhypodbpqt.d. El asociador emite una
     * sola solucion por evento; `live_usage=1` habilita ademas el rol de
     * locator (versionado), no el asociador. */
    {
        CsnhypodbpLocator locs[8];
        int nloc = 0;
        if (csnhypodbp_locator_load_default(locs, &nloc, 8) == 0) {
            int k = csnhypodbp_locator_find(locs, nloc, "csnloc");
            if (k >= 0)
                ctx.cfg.AssociateOnly = locs[k].live_usage ? 0 : 1;
        }
    }

    ctx.Offline    = (argc >= 3);
    ctx.OfflineOut = stdout;
    if (ctx.Offline) {
        for (i = 3; i < argc; i++) {
            if (strcmp(argv[i], "--no-log") == 0) {
                ctx.cfg.LogFile = 0;
            } else if (strcmp(argv[i], "--emit-arc") == 0) {
                ctx.OfflineEmitArc = 1;
            } else if (strcmp(argv[i], "--fixed-depth") == 0 && i + 1 < argc) {
                ctx.cfg.FixedDepthKm = atof(argv[++i]);
                ctx.cfg.FixedDepthOn = (ctx.cfg.FixedDepthKm >= 0.0) ? 1 : 0;
            } else {
                fprintf(stderr, "csnloc: opcion offline desconocida <%s>\n", argv[i]);
                return 1;
            }
        }
    }

    lookup(&ctx);
    /* Buffer amplio: DumpHypo puede volcar el HYP2000ARC completo (~KB). */
    logit_init(argv[1], ctx.MyModId, 16384, ctx.cfg.LogFile);
    logit("t", "csnloc: iniciando (in=%s out=%s threads=%d)\n",
          ctx.cfg.InRingName, ctx.cfg.OutRingName, ctx.cfg.NumThreads);

    ctx.MyPid = getpid();
    signal(SIGINT, sig_handler);
    signal(SIGTERM, sig_handler);

    /* --- metadata de estaciones --- */
    if (Stations_Load(ctx.cfg.StaFile, &ctx.stations) != 0) {
        logit("et", "csnloc: no se pudo cargar StaFile <%s>\n", ctx.cfg.StaFile);
        return 1;
    }
    logit("t", "csnloc: %d estaciones cargadas de %s\n",
          ctx.stations.n, ctx.cfg.StaFile);

    /* --- tabla de tiempos de viaje --- */
    if (TTModel_Init(&ctx.tt, ".", ctx.cfg.TauModel,
                     0.0, 180.0, 0.5) != 0) {
        logit("et", "csnloc: fallo inicializando modelo <%s> "
                    "(se esperan %s.tbl/.hed en el cwd)\n",
              ctx.cfg.TauModel, ctx.cfg.TauModel);
        return 1;
    }
    logit("t", "csnloc: tabla TT %s %dx%d lista\n",
          ctx.cfg.TauModel, ctx.tt.nd, ctx.tt.nk);

    /* --- grillas anidadas --- */
    if (ctx.cfg.n_gridfiles <= 0) {
        logit("et", "csnloc: no hay grillas configuradas "
                    "(claves GlobalGrid/RegionalGrid/LocalGrid)\n");
        return 1;
    }
    res = GridSet_Load(&ctx.grids, &ctx.cfg, &ctx.stations);
    if (res != 0) {
        logit("et", "csnloc: fallo cargando grillas (res=%d)\n", res);
        return 1;
    }
    for (i = 0; i < ctx.grids.n; i++) {
        const Grid *g = &ctx.grids.g[i];
        logit("t", "csnloc: grilla '%s' nivel=%d %dx%dx%d = %d nodos "
                   "(%.1f km, %d estaciones, nnz=%d)\n",
              g->name, g->level, g->nx, g->ny, g->nz, g->n_nodes,
              g->node_km, g->n_sta, g->nnz);
    }

    /* --- buffers --- */
    PickBuffer_Init(&ctx.picks, CSLOC_MAX_PICKS * 4, ctx.cfg.RePickWindowSec);
    EventRegistry_Init(&ctx.events);
    EventRegistry_SetLogCallback(csnloc_log_cb);

    /* ID base derivado del epoch de arranque: sin config ni contador en disco.
       Offline usa epoch 0 para que los tests sean deterministas. */
    if (ctx.Offline) {
        ctx.id_base = 0;
    } else {
        ctx.id_base = ((unsigned long)time(NULL) % 100000UL) * 100000UL;
    }
    ctx.seq = 0;
    ctx.next_event_id = ctx.id_base;
    logit("t", "csnloc: id_base=%lu (epoch=%ld offline=%d)\n",
          ctx.id_base, (long)time(NULL), ctx.Offline);

    if (ctx.Offline) {
        int rc = run_offline(&ctx, argv[2]);

        PickBuffer_Free(&ctx.picks);
        GridSet_Free(&ctx.grids);
        TTModel_Free(&ctx.tt);
        return rc == 0 ? 0 : 1;
    }

    /* --- anillos (solo modo produccion) --- */
    tport_attach(&ctx.OutRegion, ctx.cfg.OutKey);
    tport_attach(&inRegion, ctx.cfg.InKey);

    getlogo[0].instid = INST_WILDCARD;
    getlogo[0].mod    = MOD_WILDCARD;
    getlogo[0].type   = ctx.TypePickSCNL;

    while (!ctx.Terminate && !g_sig_terminate &&
           tport_getflag(&ctx.OutRegion) != TERMINATE &&
           tport_getflag(&ctx.OutRegion) != ctx.MyPid &&
           tport_getflag(&inRegion) != TERMINATE &&
           tport_getflag(&inRegion) != ctx.MyPid) {
        int drained = 0;

        time(&timeNow);

        if (timeNow - timeLastBeat >= ctx.cfg.HeartbeatInt) {
            timeLastBeat = timeNow;
            status(&ctx, ctx.TypeHeartBeat, 0, "");
        }

        /* Drenar todos los picks pendientes antes de evaluar la ventana,
           aceptando tambien los codigos de aviso que entregan mensaje valido. */
        while (drained < 1024 && !g_sig_terminate) {
            res = tport_getmsg(&inRegion, getlogo, 1, &reclogo, &recsize,
                               msg, sizeof(msg) - 1);
            if (res == GET_NONE) break;
            drained++;
            if (res == GET_TOOBIG || res == GET_ERR_FIRST_BYTE) {
                logit("et", "csnloc: tport_getmsg error (%d), size=%ld\n",
                      res, recsize);
                continue;
            }
            if (res != GET_OK) {
                logit("t", "csnloc: aviso secuencia tport_getmsg (%d)\n", res);
            }
            if (recsize > 0 && recsize <= (long)sizeof(msg) - 1) {
                Pick p;
                msg[recsize] = '\0';
                if (PickSCNL_Parse(msg, (int)recsize, &p) == 0) {
                    PickBuffer_AddOrReplace(&ctx.picks, &p);
                } else if (ctx.cfg.Debug) {
                    logit("t", "csnloc: pick descartado (malformado)\n");
                }
            }
        }
        if (drained == 0)
            sleep_ew(50);

        /* Cada AssocWindowSec/2 se poda y se intenta localizar. */
        if (timeNow - timeLastCheck >= (int)(ctx.cfg.AssocWindowSec / 2.0) + 1) {
            timeLastCheck = timeNow;
            PickBuffer_Prune(&ctx.picks, (double)timeNow, ctx.cfg.PickTTLSec);
            if (ctx.picks.n >= ctx.cfg.MinPhasesPerEvent)
                process_window(&ctx, (double)timeNow);
        }
    }

    logit("t", "csnloc: terminando (insertados=%lu reemplazados=%lu)\n",
          ctx.picks.n_inserted, ctx.picks.n_replaced);

    tport_detach(&inRegion);
    tport_detach(&ctx.OutRegion);
    PickBuffer_Free(&ctx.picks);
    GridSet_Free(&ctx.grids);
    TTModel_Free(&ctx.tt);

    return 0;
}
