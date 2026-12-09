/******************************************************************************
 * event_registry.c                                                           *
 *                                                                            *
 * Registro de eventos activos con versionado dinamico.                       *
 *                                                                            *
 * Modelo: la ventana deslizante solo DESCUBRE eventos nuevos. Una vez creado *
 * un evento, este ACUMULA sus fases (nunca las pierde por el avance de la    *
 * ventana) y las optimiza: incorpora re-picks y fases nuevas, y poda las que *
 * no se ajustan a la solucion vigente. Cada mejora emite el MISMO id con     *
 * version incrementada.                                                      *
 ******************************************************************************/
#include "csnloc.h"

/* ------------------------------------------------------------------------- */
/* Trazas de decision (solo con Debug >= 1; no afectan a produccion)          */
/*                                                                            */
/* event_registry.c es logica pura y testeable sin EarthWorm, por eso NO      */
/* llama a logit() directamente: usa un callback que csnloc.c conecta a       */
/* logit(). En los tests el callback es NULL y no se emite nada.              */
/* ------------------------------------------------------------------------- */
static void (*g_log_cb)(const char *msg) = NULL;

void EventRegistry_SetLogCallback(void (*cb)(const char *msg))
{
    g_log_cb = cb;
}

static void log_decision(const CSLocParams *cfg, const char *fmt, ...)
{
    char    buf[512];
    va_list ap;
    if (!cfg || cfg->Debug < 1 || !g_log_cb) return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_log_cb(buf);
}

/* Avisos que NO dependen de Debug: overlap entre eventos y registro lleno. */
static void log_warn(const char *fmt, ...)
{
    char    buf[512];
    va_list ap;
    if (!g_log_cb) return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_log_cb(buf);
}

/* ------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* ------------------------------------------------------------------------- */

#ifndef RAD
#define RAD 0.017453292519943
#endif

static double geoc_to_geo_deg(double lat_geoc)
{
    double g = lat_geoc * RAD;
    return atan(tan(g) / 0.993277) / RAD;
}

/* Mismo SCNL (red/canal/loc incluidos). */
static int same_scnl(const Pick *a, const Pick *b)
{
    return strcmp(a->sta, b->sta) == 0 &&
           strcmp(a->net, b->net) == 0 &&
           strcmp(a->chan, b->chan) == 0 &&
           strcmp(a->loc, b->loc) == 0;
}

/* Misma estacion+fase (csnloc asocia por nombre de estacion). */
static int same_sta_phase(const Pick *a, const Pick *b)
{
    return strcmp(a->sta, b->sta) == 0 && a->phase == b->phase;
}

/* Umbral de residual para podar una fase de la solucion. */
static double prune_tol(const CSLocParams *cfg, int phase)
{
    return (phase == CSLOC_PHASE_S) ? cfg->PhaseResidualMaxSecS
                                    : cfg->PhaseResidualMaxSec;
}

/* ------------------------------------------------------------------------- */
/* Ciclo de vida                                                              */
/* ------------------------------------------------------------------------- */
void EventRegistry_Init(EventRegistry *r)
{
    if (!r) return;
    memset(r, 0, sizeof(*r));
    r->n = 0;
}

/* Criterio unico de "mismo evento". El ancla es la primera solucion del
   evento (e->t0/lat/lon); NO se usa el t0 de la ultima deteccion. */
int CSLoc_EventMatch(const CSLocParams *cfg,
                     double t0a, double lata, double lona,
                     double t0b, double latb, double lonb,
                     double *dt_out, double *d_km_out)
{
    double dt, d_km, tmax;

    if (!cfg) return 0;
    dt   = fabs(t0a - t0b);
    d_km = TT_GreatCircleDeg(lata, lona, latb, lonb) * 111.195;

    if (dt_out)   *dt_out = dt;
    if (d_km_out) *d_km_out = d_km;

    /* Distancia 0 se interpreta como "sin ventana espacial": nunca marca
       el mismo evento. El .d siempre debe declarar un valor > 0. */
    if (cfg->EventMatchDistKm <= 0.0) return 0;

    tmax = cfg->EventMatchTimeSec;
    if (cfg->EventMatchVelocityKmS > 0.0)
        tmax += d_km / cfg->EventMatchVelocityKmS;

    return (dt <= tmax && d_km <= cfg->EventMatchDistKm) ? 1 : 0;
}

/* Cuenta picadas del candidato que ya estan en el evento por estacion+fase
   y |dt| <= tol_sec. No compara red/canal/loc (el ARC puede traer otro canal
   para la misma estacion). */
int EventRegistry_SharedPicks(const EventRecord *e, const Pick *window,
                              int nwin, const int *phase_idx, int nph,
                              double tol_sec)
{
    int i, j, n = 0;

    if (!e || !window || !phase_idx || nph <= 0) return 0;
    for (i = 0; i < nph; i++) {
        int pi = phase_idx[i];
        const Pick *p;

        if (pi < 0 || pi >= nwin) continue;
        p = &window[pi];
        for (j = 0; j < e->nphases_stored; j++) {
            if (same_sta_phase(&e->phases[j], p) &&
                fabs(e->phases[j].t_epoch - p->t_epoch) <= tol_sec) {
                n++;
                break;
            }
        }
    }
    return n;
}

/* Picadas comunes entre DOS candidatos de la misma ventana. Se usa en el
   dedup entre grillas: dos hipotesis del mismo sismo comparten picadas
   aunque la grilla gruesa y la fina den hipocentros separados. */
int CSLoc_SharedPicks(const HypoCandidate *a, const HypoCandidate *b,
                      const Pick *window, int nwin, double tol_sec)
{
    int i, j, n = 0;

    if (!a || !b || !window || nwin <= 0) return 0;
    for (i = 0; i < a->nphases; i++) {
        int pi = a->phase_idx[i];
        const Pick *p;

        if (pi < 0 || pi >= nwin) continue;
        p = &window[pi];
        for (j = 0; j < b->nphases; j++) {
            int pj = b->phase_idx[j];

            if (pj < 0 || pj >= nwin) continue;
            if (same_sta_phase(&window[pj], p) &&
                fabs(window[pj].t_epoch - p->t_epoch) <= tol_sec) {
                n++;
                break;
            }
        }
    }
    return n;
}

/* Una solucion es publicable si tiene fases suficientes y no viola los topes
   de RMS/gap. Las puertas de gatillo de csnloc.c ya filtran antes; esto es la
   ultima palabra antes de escribir en el anillo, y es lo que permite RETENER
   una primera deteccion pobre en vez de publicarla. */
int CSLoc_Emittable(const HypoCandidate *c, const CSLocParams *cfg)
{
    if (!c || !cfg) return 0;
    if (c->nphases <= 0) return 0;
    if (cfg->MinEmitPhases > 0 && c->nphases < cfg->MinEmitPhases) return 0;
    if (cfg->MaxRMS > 0.0 && c->rms_sec > cfg->MaxRMS) return 0;
    if (cfg->MaxGapDeg > 0.0 && c->gap_deg > cfg->MaxGapDeg) return 0;
    return 1;
}

/* Para el log de overlap: maximo de picadas compartidas contra CUALQUIER
   evento (aunque no matchee en tiempo/distancia). Devuelve el conteo y el
   indice del evento con mas coincidencias. */
static int max_shared_any(const EventRegistry *r, const HypoCandidate *c,
                          const Pick *window, int nwin,
                          const CSLocParams *cfg, int *idx_out)
{
    int i, best = 0, best_i = -1;

    if (!r || !c || !window || nwin <= 0) return 0;
    for (i = 0; i < r->n; i++) {
        int n = EventRegistry_SharedPicks(&r->ev[i], window, nwin,
                                          c->phase_idx, c->nphases,
                                          cfg->EventPickTolSec);
        if (n > best) { best = n; best_i = i; }
    }
    if (idx_out) *idx_out = best_i;
    return best;
}

/* Busca el evento activo que corresponde al candidato. Es el mismo evento si
   la geometria cae en la ventana (CSLoc_EventMatch) O si comparte al menos
   EventMatchSharedPicks picadas. El criterio geometrico siempre gana al de
   picadas: el score de un match por picadas se suma a SHARED_SCORE_PENALTY
   para que nunca desplace a uno geometrico.
   Devuelve 1 y el indice. shared_out recibe las picadas compartidas. */
#define SHARED_SCORE_PENALTY 1000.0

int EventRegistry_FindMatch(const EventRegistry *r, const HypoCandidate *c,
                            const Pick *window, int nwin,
                            const CSLocParams *cfg, int *idx_out,
                            int *shared_out)
{
    double best = 1e18;
    int    i, best_i = -1, best_shared = 0;

    if (!r || !c || !cfg) return 0;
    for (i = 0; i < r->n; i++) {
        const EventRecord *e = &r->ev[i];
        double dt = 0.0, d = 0.0, tmax, score;
        int    shared, geo;

        geo = CSLoc_EventMatch(cfg, c->t0, c->lat, c->lon,
                               e->t0, e->lat, e->lon, &dt, &d);

        shared = (window && nwin > 0)
                     ? EventRegistry_SharedPicks(e, window, nwin,
                                                 c->phase_idx, c->nphases,
                                                 cfg->EventPickTolSec)
                     : 0;

        if (!geo && !(cfg->EventMatchSharedPicks > 0 &&
                      shared >= cfg->EventMatchSharedPicks))
            continue;

        if (geo) {
            tmax = cfg->EventMatchTimeSec;
            if (cfg->EventMatchVelocityKmS > 0.0)
                tmax += d / cfg->EventMatchVelocityKmS;

            score = (tmax > 0.0) ? (dt / tmax) : 0.0;
            score *= score;
            if (cfg->EventMatchDistKm > 0.0) {
                double dd = d / cfg->EventMatchDistKm;
                score += dd * dd;
            }
        } else {
            /* Solo picadas: penalizado para ceder ante cualquier geometrico;
               entre estos gana el que mas picadas comparte. */
            score = SHARED_SCORE_PENALTY + (double)(c->nphases - shared);
            if (score < SHARED_SCORE_PENALTY) score = SHARED_SCORE_PENALTY;
        }

        if (score < best - 1e-9 ||
            (fabs(score - best) <= 1e-9 && shared > best_shared)) {
            best = score;
            best_shared = shared;
            best_i = i;
        }
    }
    if (best_i < 0) return 0;
    if (idx_out)    *idx_out = best_i;
    if (shared_out) *shared_out = best_shared;
    return 1;
}

/* Politica de aceptacion: 1 si la solucion nueva mejora o no empeora mas alla
   de los umbrales configurados. */
int EventRegistry_Accept(const EventRecord *prev, const HypoCandidate *c,
                         const CSLocParams *cfg)
{
    if (!prev || !c) return 0;

    /* Mas fases siempre es mejora. */
    if (c->nphases > prev->nphases) return 1;

    /* Menos fases: solo si el RMS mejora claramente. */
    if (c->nphases < prev->nphases) {
        return c->rms_sec < prev->rms_sec;
    }

    /* Mismas fases: aceptar si RMS y gap no empeoran mas alla del umbral. */
    if (c->rms_sec <= prev->rms_sec * (1.0 + cfg->MaxRMSDegrade) &&
        c->gap_deg <= prev->gap_deg + cfg->MaxGapDegradeDeg)
        return 1;

    return 0;
}

/* ------------------------------------------------------------------------- */
/* Fases del evento                                                           */
/* ------------------------------------------------------------------------- */

/* Incorpora un pick al evento. Devuelve 1 si hubo cambio (fase nueva o
   re-pick), 0 si no. No re-incorpora fases podadas identicas. */
int EventRegistry_AddPhase(EventRecord *e, const Pick *p,
                           const CSLocParams *cfg)
{
    int i;

    if (!e || !p) return 0;

    /* Fase podada identica -> no re-incorporar. */
    for (i = 0; i < e->npruned; i++) {
        if (same_scnl(&e->pruned[i], p) &&
            fabs(e->pruned[i].t_epoch - p->t_epoch) < 0.001)
            return 0;
    }

    /* Misma estacion+fase ya presente -> re-pick: reemplaza. */
    for (i = 0; i < e->nphases_stored; i++) {
        if (same_sta_phase(&e->phases[i], p)) {
            if (fabs(e->phases[i].t_epoch - p->t_epoch) < 0.001) {
                /* Mismo tiempo: solo cuenta como cambio si pasa a manual. */
                if (p->manual && !e->phases[i].manual) {
                    e->phases[i].manual = 1;
                    e->has_manual = 1;
                    return 1;
                }
                return 0;   /* identico: sin cambio */
            }
            e->phases[i] = *p;
            if (p->manual) e->has_manual = 1;
            return 1;
        }
    }

    /* Fase nueva: solo si hay espacio. */
    if (e->nphases_stored >= CSLOC_MAX_PHASES) return 0;
    e->phases[e->nphases_stored++] = *p;
    if (p->manual) e->has_manual = 1;
    return 1;
}

/* Poda las fases cuyo residual supera el umbral, siempre que la solucion
   nueva sea mejor. Protege la primera estacion salvo residual grosero.
   Devuelve cuantas podo. */
int EventRegistry_PrunePhases(EventRecord *e, const CSLocParams *cfg)
{
    int i, k = 0, removed = 0;

    if (!e) return 0;

    for (i = 0; i < e->nphases_stored; i++) {
        double tol = prune_tol(cfg, e->phases[i].phase);
        double r   = e->residual[i];
        int    first = (i == 0);

        /* La primera estacion solo se poda con residual grosero (2x). */
        if (first) tol *= 2.0;

        if (fabs(r) > tol) {
            /* Guardar en la lista de podadas para no re-incorporar. */
            if (e->npruned < CSLOC_MAX_PHASES)
                e->pruned[e->npruned++] = e->phases[i];
            log_decision(cfg, "csnloc: [ev %lu] poda %s.%s.%s.%s fase %s "
                              "resid=%.2f tol=%.2f%s\n",
                         e->id, e->phases[i].sta, e->phases[i].net,
                         e->phases[i].chan, e->phases[i].loc,
                         e->phases[i].phase_name, r, tol,
                         first ? " (primera)" : "");
            removed++;
            continue;
        }
        e->phases[k] = e->phases[i];
        e->residual[k] = e->residual[i];
        k++;
    }
    e->nphases_stored = k;
    return removed;
}

/* ------------------------------------------------------------------------- */
/* Expiración                                                                 */
/* ------------------------------------------------------------------------- */
void EventRegistry_Expire(EventRegistry *r, double now, double ttl_sec)
{
    int i, k = 0;

    if (!r) return;
    for (i = 0; i < r->n; i++) {
        if ((now - r->ev[i].last_update_wall) > ttl_sec) continue;
        r->ev[k++] = r->ev[i];
    }
    r->n = k;
}

/* ------------------------------------------------------------------------- */
/* Re-nucleo con back-projection restringido a la region del evento.          */
/*                                                                            */
/* Se usa cuando el conjunto de fases cambio mucho (se podo una fase o        */
/* entraron varias nuevas): RefineHypo podria quedar en un minimo local. Se   */
/* re-nuclea sobre la grilla mas fina disponible y se elige el candidato mas  */
/* cercano al hipocentro vigente.                                             */
/* ------------------------------------------------------------------------- */
static int renucleate(EventRecord *e, const StationList *st, TTModel *tt,
                      const GridSet *grids, const CSLocParams *cfg)
{
    const Grid *best = NULL;
    HypoCandidate cand[CSLOC_MAX_EVENTS];
    int    nev, i, best_i = -1;
    double best_d = 1e18;

    if (!grids || grids->n <= 0) return 0;

    /* Elegir la grilla mas fina (mayor nivel) que cubra el evento en lat/lon
       (geografica) Y en profundidad (usando el eje construido g->depth[]). */
    for (i = 0; i < grids->n; i++) {
        const Grid *g = &grids->g[i];
        double lat_geo = geoc_to_geo_deg(e->lat);
        double dmin = (g->nz > 0 && g->depth) ? g->depth[0] : g->depth_min;
        double dmax = (g->nz > 0 && g->depth) ? g->depth[g->nz - 1] : g->depth_max;
        if (!Grid_ContainsLL(g, lat_geo, e->lon, 2.0)) continue;
        if (e->depth_km < dmin - 5.0 ||
            e->depth_km > dmax + 5.0) continue;
        if (!best || g->level > best->level) best = g;
    }
    if (!best) return 0;

    nev = BackProject(best, st, e->phases, e->nphases_stored, tt, cfg,
                      cand, CSLOC_MAX_EVENTS, cfg->NumThreads);
    if (nev <= 0) return 0;

    /* Candidato mas cercano al hipocentro vigente. */
    for (i = 0; i < nev; i++) {
        double d = TT_GreatCircleDeg(e->lat, e->lon, cand[i].lat, cand[i].lon);
        if (d < best_d) { best_d = d; best_i = i; }
    }
    if (best_i < 0) return 0;

    /* Refinar sobre TODAS las fases acumuladas del evento partiendo de la
       semilla re-nucleada, manteniendo residual[] alineado con e->phases[]. */
    {
        HypoCandidate h_all;
        memset(&h_all, 0, sizeof(h_all));
        h_all.lat = cand[best_i].lat;
        h_all.lon = cand[best_i].lon;
        h_all.depth_km = cand[best_i].depth_km;
        h_all.t0 = cand[best_i].t0;
        h_all.score = cand[best_i].score;
        h_all.grid_level = best->level;
        h_all.nphases = e->nphases_stored;
        for (i = 0; i < e->nphases_stored; i++) h_all.phase_idx[i] = i;

        if (RefineHypo(&h_all, st, e->phases, tt, cfg) != 0) return 0;

        e->lat = h_all.lat;
        e->lon = h_all.lon;
        e->depth_km = h_all.depth_km;
        e->t0 = h_all.t0;
        e->nphases = h_all.nphases;
        e->rms_sec = h_all.rms_sec;
        e->gap_deg = h_all.gap_deg;
        e->dmin_km = h_all.dmin_km;
        e->score = cand[best_i].score;
        e->grid_level = best->level;
        for (i = 0; i < e->nphases_stored; i++)
            e->residual[i] = (i < h_all.nphases) ? h_all.residual[i] : 0.0;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Fusion de un candidato con el registro                                     */
/* ------------------------------------------------------------------------- */

/* Copia las fases del candidato (indices sobre la ventana) al evento. */
static void seed_phases(EventRecord *e, const HypoCandidate *c,
                        const Pick *window, int nwin)
{
    int i;

    e->nphases_stored = 0;
    for (i = 0; i < c->nphases && e->nphases_stored < CSLOC_MAX_PHASES; i++) {
        int idx = c->phase_idx[i];
        if (idx < 0 || idx >= nwin) continue;
        e->phases[e->nphases_stored] = window[idx];
        e->residual[e->nphases_stored] = c->residual[i];
        if (window[idx].manual) e->has_manual = 1;
        e->nphases_stored++;
    }
}

/* Vuelca el hipocentro del candidato al registro. */
static void store_hypo(EventRecord *e, const HypoCandidate *c)
{
    e->t0 = c->t0;
    e->lat = c->lat;
    e->lon = c->lon;
    e->depth_km = c->depth_km;
    e->nphases = c->nphases;
    e->rms_sec = c->rms_sec;
    e->gap_deg = c->gap_deg;
    e->dmin_km = c->dmin_km;
    e->score = c->score;
    e->grid_level = c->grid_level;
}

int EventRegistry_Upsert(EventRegistry *r, const HypoCandidate *c,
                         const Pick *window, int nwin, const CSLocParams *cfg,
                         const StationList *st, TTModel *tt,
                         const GridSet *grids,
                         unsigned long id_base, double now_epoch,
                         unsigned long *id_out,
                         unsigned int *ver_out, int *manual_out)
{
    int idx = -1, shared = 0;

    if (!r || !c) return 0;

    if (!EventRegistry_FindMatch(r, c, window, nwin, cfg, &idx, &shared)) {
        /* Evento nuevo: crear con las fases del candidato. */
        EventRecord *e;
        int ov_idx = -1, ov_shared;

        if (r->n >= CSLOC_MAX_EVENTS) {
            log_warn("csnloc: registro lleno (%d); evento descartado\n",
                     CSLOC_MAX_EVENTS);
            return 0;
        }

        /* El overlap se mide contra los eventos YA existentes: el nuevo aun
           no esta en el registro (si no, se compararia consigo mismo). */
        ov_shared = max_shared_any(r, c, window, nwin, cfg, &ov_idx);

        e = &r->ev[r->n++];
        memset(e, 0, sizeof(*e));
        e->id = id_base;
        e->version = 0;
        e->emitted = 0;
        e->last_update_wall = now_epoch;
        e->t0_detect = c->t0;       /* legado; no se usa para el match */
        seed_phases(e, c, window, nwin);
        store_hypo(e, c);

        /* Retencion: el evento existe para el dedup/TTL desde ya, pero solo se
           publica cuando la solucion es publicable. Un trigger de 3-4 fases
           con gap 280 espera a madurar en la ventana siguiente en vez de
           convertirse en la solucion definitiva del sismo. */
        if (CSLoc_Emittable(c, cfg)) {
            e->version = 1;
            e->emitted = 1;
        }

        /* Comparte picadas con un evento lejano: se permite el evento nuevo
           (caso "muy distinto"), pero se deja rastro para diagnostico. */
        if (ov_shared > 0 && ov_idx >= 0)
            log_warn("csnloc: [ev %lu] overlap=%d con ev %lu "
                     "(dt=%.1f s d=%.0f km); evento nuevo\n",
                     e->id, ov_shared, r->ev[ov_idx].id,
                     fabs(c->t0 - r->ev[ov_idx].t0),
                     TT_GreatCircleDeg(c->lat, c->lon,
                                       r->ev[ov_idx].lat,
                                       r->ev[ov_idx].lon) * 111.195);

        if (!e->emitted) {
            log_decision(cfg, "csnloc: [ev %lu] NUEVO retenido lat=%.3f "
                              "lon=%.3f z=%.1f nph=%d rms=%.2f gap=%.0f "
                              "(no publicable: MinEmitPhases=%d)\n",
                         e->id, e->lat, e->lon, e->depth_km,
                         e->nphases, e->rms_sec, e->gap_deg,
                         cfg->MinEmitPhases);
            return 0;
        }

        log_decision(cfg, "csnloc: [ev %lu] nuevo v1 lat=%.3f lon=%.3f z=%.1f "
                          "nph=%d rms=%.2f gap=%.0f\n",
                     e->id, e->lat, e->lon, e->depth_km,
                     e->nphases, e->rms_sec, e->gap_deg);
        if (id_out)  *id_out = e->id;
        if (ver_out) *ver_out = e->version;
        if (manual_out) *manual_out = e->has_manual;
        return 1;
    }

    /* Evento existente: incorporar fases nuevas / re-picks. */
    {
        EventRecord *e = &r->ev[idx];
        EventRecord  prev_ev;
        int changed = 0, i, nnew = 0, npruned_before, got_manual = 0;

        /* Asociador ya emitido: no se refina ni se poda incrementalmente; solo
           se corrige con el MISMO id si el candidato completo trae claramente
           mas fases (EmitImproveMinPicks) y es publicable. */
        if (cfg->AssociateOnly && e->emitted) {
            e->last_update_wall = now_epoch;
            if (cfg->EmitImproveMinPicks < 1) return 0;
            if (CSLoc_Emittable(c, cfg) &&
                c->nphases >= e->nphases + cfg->EmitImproveMinPicks) {
                log_warn("csnloc: [ev %lu] correccion v%u -> v%u "
                         "(nph %d -> %d, gap %.0f -> %.0f)\n",
                         e->id, e->version, e->version + 1,
                         e->nphases, c->nphases, e->gap_deg, c->gap_deg);
                e->version++;
                seed_phases(e, c, window, nwin);
                store_hypo(e, c);
                if (id_out)  *id_out = e->id;
                if (ver_out) *ver_out = e->version;
                if (manual_out) *manual_out = e->has_manual;
                return 1;
            }
            return 0;
        }

        prev_ev = *e;

        for (i = 0; i < c->nphases; i++) {
            int pi = c->phase_idx[i];
            if (pi < 0 || pi >= nwin) continue;
            if (EventRegistry_AddPhase(e, &window[pi], cfg)) {
                changed = 1;
                nnew++;
                if (window[pi].manual) got_manual = 1;
                log_decision(cfg, "csnloc: [ev %lu] fase nueva %s.%s.%s.%s %s "
                                  "t=%.3f\n",
                             e->id, window[pi].sta, window[pi].net,
                             window[pi].chan, window[pi].loc,
                             window[pi].phase_name, window[pi].t_epoch);
            }
        }

        e->last_update_wall = now_epoch;

        if (shared > 0)
            log_decision(cfg, "csnloc: [ev %lu] match shared=%d "
                              "(dt=%.1f s d=%.0f km)\n",
                         e->id, shared, fabs(c->t0 - e->t0),
                         TT_GreatCircleDeg(c->lat, c->lon,
                                           e->lat, e->lon) * 111.195);

        if (!changed) return 0;   /* sin picks nuevos: no hacer nada */

        /* Re-localizar con el conjunto acumulado, podar outliers y re-refinar. */
        {
            HypoCandidate h;
            int rc, nrem;

            memset(&h, 0, sizeof(h));
            h.lat = e->lat; h.lon = e->lon; h.depth_km = e->depth_km;
            h.t0 = e->t0;
            h.grid_level = e->grid_level;
            for (i = 0; i < e->nphases_stored; i++)
                h.phase_idx[i] = i;
            h.nphases = e->nphases_stored;

            rc = RefineHypo(&h, st, e->phases, tt, cfg);
            if (rc != 0) {
                *e = prev_ev;
                e->last_update_wall = now_epoch;
                return 0;
            }

            for (i = 0; i < e->nphases_stored; i++)
                e->residual[i] = (i < h.nphases) ? h.residual[i] : 0.0;

            npruned_before = e->npruned;
            nrem = EventRegistry_PrunePhases(e, cfg);
            if (nrem > 0) {
                if ((cfg->MinPhasesPerEvent > 0 &&
                     e->nphases_stored < cfg->MinPhasesPerEvent) ||
                    e->nphases_stored <= 0) {
                    Pick saved_pruned[CSLOC_MAX_PHASES];
                    int  saved_npruned = e->npruned;
                    memcpy(saved_pruned, e->pruned, sizeof(saved_pruned));
                    *e = prev_ev;
                    memcpy(e->pruned, saved_pruned, sizeof(saved_pruned));
                    e->npruned = saved_npruned;
                    e->last_update_wall = now_epoch;
                    return 0;
                }
                /* Recalcular hipocentro, RMS y gap sin las fases podadas. */
                memset(&h, 0, sizeof(h));
                h.lat = e->lat; h.lon = e->lon; h.depth_km = e->depth_km;
                h.t0 = e->t0;
                h.grid_level = e->grid_level;
                for (i = 0; i < e->nphases_stored; i++)
                    h.phase_idx[i] = i;
                h.nphases = e->nphases_stored;
                if (RefineHypo(&h, st, e->phases, tt, cfg) != 0) {
                    *e = prev_ev;
                    e->last_update_wall = now_epoch;
                    return 0;
                }
                for (i = 0; i < e->nphases_stored; i++)
                    e->residual[i] = (i < h.nphases) ? h.residual[i] : 0.0;

                /* Si solo entro un outlier que se podo de inmediato y el
                   conjunto sobreviviente es identico al previo, no re-emitir. */
                if (!got_manual && e->nphases_stored == prev_ev.nphases_stored) {
                    int same_all = 1;
                    for (i = 0; i < e->nphases_stored; i++) {
                        if (!same_sta_phase(&e->phases[i], &prev_ev.phases[i]) ||
                            fabs(e->phases[i].t_epoch - prev_ev.phases[i].t_epoch) >= 0.001 ||
                            e->phases[i].manual != prev_ev.phases[i].manual) {
                            same_all = 0;
                            break;
                        }
                    }
                    if (same_all) {
                        Pick saved_pruned[CSLOC_MAX_PHASES];
                        int  saved_npruned = e->npruned;
                        memcpy(saved_pruned, e->pruned, sizeof(saved_pruned));
                        *e = prev_ev;
                        memcpy(e->pruned, saved_pruned, sizeof(saved_pruned));
                        e->npruned = saved_npruned;
                        e->last_update_wall = now_epoch;
                        return 0;
                    }
                }
            }

            /* Politica de aceptacion contra la solucion previa vigente. */
            if (!got_manual && prev_ev.emitted &&
                !EventRegistry_Accept(&prev_ev, &h, cfg)) {
                Pick saved_pruned[CSLOC_MAX_PHASES];
                int  saved_npruned = e->npruned;
                log_decision(cfg, "csnloc: [ev %lu] version RECHAZADA "
                                  "(nph=%d rms=%.2f gap=%.0f vs nph=%d "
                                  "rms=%.2f gap=%.0f)\n",
                             e->id, h.nphases, h.rms_sec, h.gap_deg,
                             prev_ev.nphases, prev_ev.rms_sec, prev_ev.gap_deg);
                memcpy(saved_pruned, e->pruned, sizeof(saved_pruned));
                *e = prev_ev;
                memcpy(e->pruned, saved_pruned, sizeof(saved_pruned));
                e->npruned = saved_npruned;
                e->last_update_wall = now_epoch;
                return 0;
            }

            /* Hipocentro vigente = refinado con las fases que sobrevivieron. */
            h.nphases = e->nphases_stored;
            store_hypo(e, &h);

            /* Re-nucleo si el cambio de fases fue grande: se podo alguna fase
               o entraron varias nuevas. RefineHypo podria estar en un minimo
               local. renucleate() sobreescribe el hipocentro del evento. */
            if ((e->npruned > npruned_before) ||
                (nnew >= cfg->RenucleateMinNewPhases)) {
                log_decision(cfg, "csnloc: [ev %lu] re-nucleo (podadas=%d "
                                  "nuevas=%d)\n",
                             e->id, e->npruned - npruned_before, nnew);
                renucleate(e, st, tt, grids, cfg);
            }

            /* Evaluar publicabilidad sobre el estado FINAL de `e` (post-poda y
               post-renucleate), no sobre `h` previo. */
            {
                HypoCandidate cur;
                memset(&cur, 0, sizeof(cur));
                cur.nphases = e->nphases;
                cur.rms_sec = e->rms_sec;
                cur.gap_deg = e->gap_deg;
                if (!e->emitted && !CSLoc_Emittable(&cur, cfg)) {
                    log_decision(cfg, "csnloc: [ev %lu] sigue retenido (nph=%d "
                                      "rms=%.2f gap=%.0f)\n",
                                 e->id, e->nphases, e->rms_sec, e->gap_deg);
                    return 0;
                }
            }

            e->version++;
            e->emitted = 1;
            log_decision(cfg, "csnloc: [ev %lu] v%u lat=%.3f lon=%.3f z=%.1f "
                              "nph=%d rms=%.2f gap=%.0f\n",
                         e->id, e->version, e->lat, e->lon, e->depth_km,
                         e->nphases, e->rms_sec, e->gap_deg);
            if (id_out)  *id_out = e->id;
            if (ver_out) *ver_out = e->version;
            if (manual_out) *manual_out = e->has_manual;
            return 1;
        }
    }
}

int EventRegistry_GetById(const EventRegistry *r, unsigned long id,
                          HypoCandidate *cand_out, Pick *picks_out,
                          int max_picks)
{
    int i, k, n;

    if (!r || !cand_out || !picks_out || max_picks <= 0) return -1;
    for (i = 0; i < r->n; i++) {
        const EventRecord *e = &r->ev[i];
        if (e->id != id) continue;
        memset(cand_out, 0, sizeof(*cand_out));
        cand_out->id         = e->id;
        cand_out->t0         = e->t0;
        cand_out->lat        = e->lat;
        cand_out->lon        = e->lon;
        cand_out->depth_km   = e->depth_km;
        cand_out->rms_sec    = e->rms_sec;
        cand_out->gap_deg    = e->gap_deg;
        cand_out->dmin_km    = e->dmin_km;
        cand_out->score      = e->score;
        cand_out->grid_level = e->grid_level;
        n = e->nphases_stored;
        if (n > CSLOC_MAX_PHASES) n = CSLOC_MAX_PHASES;
        if (n > max_picks) n = max_picks;
        for (k = 0; k < n; k++) {
            picks_out[k] = e->phases[k];
            cand_out->phase_idx[k] = k;
            cand_out->residual[k]  = e->residual[k];
        }
        cand_out->nphases = n;
        return 0;
    }
    return -1;
}
