/*
 * bpq_events.c - Store de eventos del prototipo.
 *
 * Port de la parte de datos de csnhypodbp_ws.c (EventSol/EventGroup y
 * procesar_mensaje_sismo/rebuild_event_store) SIN GTK y sin globales:
 *
 *   - agrupacion: `csnhypodbp_group_matches` (mismo qid **o** firma de picadas
 *     compatible, >= GroupMinMatchPicks dentro de GroupPickTolSec); las filas
 *     de la BD llevan `event_id` y ese manda cuando el id no codifica el qid;
 *   - deduplicacion de soluciones por (qid, mod, version);
 *   - solucion preferida: `csnhypodbp_preferred_index` (confirmada > manual >
 *     mas fases y menor RMS);
 *   - magnitudes por origen y proyectadas a nivel de evento (ML/Mwp/Mb/Ms/Mww),
 *     con prioridad `CSNMan` y match exacto por `origin_id` o `(qid,mod,ver)`;
 *   - punteros `const BpqEvent *` estables ante crecimiento (`BpqGroup **`);
 *   - celdas con los MISMOS formatos que la tabla GTK (ws.c:509-526).
 */
#include "bpq_capi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define BPQ_MAX_GROUPS      128  /* capacidad inicial (crece hasta BPQ_EVENTS_MAX_GROUPS) */
#define BPQ_SOL_CAP_HARD    512  /* techo razonable respetando GroupMaxSolutions */
#define BPQ_GROUP_MAG_SLOTS   5  /* 0=ML, 1=Mwp, 2=Mb, 3=Ms, 4=Mww */

typedef char BpqEventId[64];

typedef struct {
    CsnhypodbpSolution *sols;
    CsnhypodbpSolMeta  *meta;
    char (*mag)[BPQ_GROUP_MAG_SLOTS][32];             /* [sol][slot][32] */
    unsigned char (*mag_manual)[BPQ_GROUP_MAG_SLOTS]; /* [sol][slot] */
    char ev_mag[BPQ_GROUP_MAG_SLOTS][32];             /* proyeccion a nivel de evento */
    unsigned char ev_mag_manual[BPQ_GROUP_MAG_SLOTS];
    int nsols, cap;
    const BpqEvents *owner;   /* back-pointer: etiquetas de modulo en las celdas */
} BpqGroup;

struct BpqEvents {
    BpqConfig           cfg;
    CsnhypodbpGroupKey *keys;       /* [cap]: clave/union por grupo */
    BpqGroup          **groups;     /* [cap]: punteros estables por grupo */
    BpqEventId         *event_ids;  /* [cap]: event_id de la BD ("" = vivo) */
    int                *match_idx;  /* [cap]: candidatos de feed_arc_impl */
    int                 cap;        /* capacidad vigente */
    int                 fixed_cap;  /* 1 tras bpq_events_reserve (tope de busqueda) */
    int                 ngroups;
    CsnhypodbpMagStore  pending;    /* magnitudes que llegan antes del ARC */
    int                 sol_cap_max;
};

/* --- utilidades ----------------------------------------------------------- */

static int is_manual_alg(const char *alg)
{
    return (alg && strcmp(alg, "CSNMan") == 0) ? 1 : 0;
}

const char *bpq_events_mod_label(const BpqEvents *e, int mod, char *buf, size_t n)
{
    int i;
    const char *lbl;

    if (!buf || n == 0) return "";
    buf[0] = '\0';
    if (e) {
        for (i = 0; i < e->cfg.n_modlabels; i++) {
            if (e->cfg.modlabels[i].id == mod && e->cfg.modlabels[i].label[0]) {
                snprintf(buf, n, "%s", e->cfg.modlabels[i].label);
                return buf;
            }
        }
        lbl = csnhypodbp_mod_label(mod, e->cfg.get_mod_name, buf, n);
        if (lbl[0]) return lbl;
    }
    snprintf(buf, n, "mod %d", mod);
    return buf;
}

static const char *mod_label(const BpqEvents *e, int mod)
{
    static char buf[64];
    return bpq_events_mod_label(e, mod, buf, sizeof(buf));
}

static int mag_slot_of(const char *type)
{
    if (!type) return -1;
    if (!strcmp(type, "ML") || !strcmp(type, "Ml"))     return 0;
    if (!strcmp(type, "Mwp") || !strcmp(type, "MWP"))   return 1;
    if (!strcmp(type, "Mb") || !strcmp(type, "MB"))     return 2;
    if (!strcmp(type, "Ms") || !strcmp(type, "MS"))     return 3;
    if (!strcmp(type, "Mww") || !strcmp(type, "MWW"))   return 4;
    return -1;
}

static void mag_text(const BpqMagMsg *m, char *out, size_t n)
{
    /* Mismo texto que ws.c:1131: "%.1f-%d". */
    snprintf(out, n, "%.1f-%d", m->value, m->nsta);
}

static void group_set_slot(BpqGroup *g, int j, int slot, const char *txt,
                           int is_manual)
{
    if (!g || slot < 0 || slot >= BPQ_GROUP_MAG_SLOTS || !txt || !txt[0])
        return;
    if (j >= 0 && j < g->nsols) {
        if (!g->mag_manual[j][slot] || is_manual) {
            snprintf(g->mag[j][slot], sizeof(g->mag[j][slot]), "%s", txt);
            if (is_manual) g->mag_manual[j][slot] = 1;
        }
    }
    if (!g->ev_mag_manual[slot] || is_manual) {
        snprintf(g->ev_mag[slot], sizeof(g->ev_mag[slot]), "%s", txt);
        if (is_manual) g->ev_mag_manual[slot] = 1;
    }
}

/* Copia la magnitud al slot indicado de las soluciones de `g` que casen. */
static int group_apply_mag(BpqGroup *g, int qid, int mod, unsigned version,
                           int has_version, int slot, const char *txt,
                           int is_manual)
{
    int j, applied = 0;

    if (!g || slot < 0 || slot >= BPQ_GROUP_MAG_SLOTS) return 0;
    for (j = 0; j < g->nsols; j++) {
        if (!csnhypodbp_mag_match(qid, mod, g->sols[j].qid, g->sols[j].mod))
            continue;
        if (has_version && g->sols[j].version != version)
            continue;
        group_set_slot(g, j, slot, txt, is_manual);
        applied = 1;
    }
    /* Si la magnitud tiene version especifica y no caso por version (p.ej.
     * confirmada con version recien llegada), no pisar otras versiones. */
    if (!applied && slot == 4 && g->nsols > 0) {
        /* Mww es a nivel de evento aunque venga sin match de mod. */
        group_set_slot(g, -1, slot, txt, is_manual);
        applied = 1;
    }
    return applied;
}

static int group_ensure_cap(BpqGroup *g, int want)
{
    int   newcap;
    void *p;

    if (want <= g->cap) return 0;
    newcap = g->cap ? g->cap * 2 : 2;
    if (newcap < want) newcap = want;

    p = realloc(g->sols, (size_t)newcap * sizeof(*g->sols));
    if (!p) return -1;
    g->sols = (CsnhypodbpSolution *)p;

    p = realloc(g->meta, (size_t)newcap * sizeof(*g->meta));
    if (!p) return -1;
    g->meta = (CsnhypodbpSolMeta *)p;

    p = realloc(g->mag, (size_t)newcap * sizeof(*g->mag));
    if (!p) return -1;
    g->mag = (char (*)[BPQ_GROUP_MAG_SLOTS][32])p;

    p = realloc(g->mag_manual, (size_t)newcap * sizeof(*g->mag_manual));
    if (!p) return -1;
    g->mag_manual = (unsigned char (*)[BPQ_GROUP_MAG_SLOTS])p;

    g->cap = newcap;
    return 0;
}

static void group_free(BpqGroup *g)
{
    if (!g) return;
    free(g->sols);
    free(g->meta);
    free(g->mag);
    free(g->mag_manual);
    free(g);
}

/* --- ciclo de vida -------------------------------------------------------- */

static int store_arrays_new(int cap, CsnhypodbpGroupKey **keys,
                            BpqGroup ***groups, BpqEventId **ids, int **idx)
{
    *keys   = (CsnhypodbpGroupKey *)calloc((size_t)cap, sizeof(**keys));
    *groups = (BpqGroup **)calloc((size_t)cap, sizeof(**groups));
    *ids    = (BpqEventId *)calloc((size_t)cap, sizeof(**ids));
    *idx    = (int *)calloc((size_t)cap, sizeof(**idx));
    if (!*keys || !*groups || !*ids || !*idx) {
        free(*keys);
        free(*groups);
        free(*ids);
        free(*idx);
        *keys = NULL;
        *groups = NULL;
        *ids = NULL;
        *idx = NULL;
        return -1;
    }
    return 0;
}

static int store_grow(BpqEvents *e, int cap)
{
    CsnhypodbpGroupKey *keys = NULL;
    BpqGroup          **groups = NULL;
    BpqEventId         *ids = NULL;
    int                *idx = NULL;
    int                 i;

    if (!e || cap <= 0) return -1;
    if (cap > BPQ_EVENTS_MAX_GROUPS) cap = BPQ_EVENTS_MAX_GROUPS;
    if (cap <= e->cap) return 0;

    if (store_arrays_new(cap, &keys, &groups, &ids, &idx) != 0) return -1;
    for (i = 0; i < e->ngroups; i++) {
        keys[i]   = e->keys[i];
        groups[i] = e->groups[i];   /* puntero estable: no se mueven los BpqGroup */
        memcpy(ids[i], e->event_ids[i], sizeof(ids[i]));
    }
    free(e->keys);
    free(e->groups);
    free(e->event_ids);
    free(e->match_idx);
    e->keys = keys;
    e->groups = groups;
    e->event_ids = ids;
    e->match_idx = idx;
    e->cap = cap;
    return 0;
}

int bpq_events_reserve(BpqEvents *e, int cap)
{
    int rc;

    if (!e || cap <= 0) return -1;
    rc = store_grow(e, cap);
    if (rc == 0) e->fixed_cap = 1;
    return rc;
}

BpqEvents *bpq_events_new(const BpqConfig *cfg)
{
    BpqEvents *e;

    if (!cfg) return NULL;
    e = (BpqEvents *)calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->cfg = *cfg;
    if (store_arrays_new(BPQ_MAX_GROUPS, &e->keys, &e->groups,
                         &e->event_ids, &e->match_idx) != 0) {
        free(e);
        return NULL;
    }
    e->cap = BPQ_MAX_GROUPS;
    e->fixed_cap = 0;
    csnhypodbp_mag_store_init(&e->pending);
    e->sol_cap_max = e->cfg.group_max_solutions > 0 ? e->cfg.group_max_solutions : 100;
    if (e->sol_cap_max > BPQ_SOL_CAP_HARD) e->sol_cap_max = BPQ_SOL_CAP_HARD;
    return e;
}

void bpq_events_free(BpqEvents *e)
{
    int i;
    if (!e) return;
    for (i = 0; i < e->ngroups; i++)
        group_free(e->groups[i]);
    free(e->groups);
    free(e->keys);
    free(e->event_ids);
    free(e->match_idx);
    free(e);
}

int bpq_events_count(const BpqEvents *e)
{
    return e ? e->ngroups : 0;
}

const BpqEvent *bpq_events_at(const BpqEvents *e, int i)
{
    if (!e || i < 0 || i >= e->ngroups) return NULL;
    return (const BpqEvent *)e->groups[i];
}

/* --- ingesta -------------------------------------------------------------- */

void bpq_events_clear(BpqEvents *e)
{
    int i;

    if (!e) return;
    for (i = 0; i < e->ngroups; i++) {
        group_free(e->groups[i]);
        e->groups[i] = NULL;
        memset(&e->keys[i], 0, sizeof(e->keys[i]));
        memset(e->event_ids[i], 0, sizeof(e->event_ids[i]));
    }
    e->ngroups = 0;
    e->fixed_cap = 0;
    csnhypodbp_mag_store_init(&e->pending);
}

static int find_event_group(const BpqEvents *e, const char *event_id)
{
    int i;

    if (!e || !event_id || !event_id[0]) return -1;
    for (i = 0; i < e->ngroups; i++)
        if (e->event_ids[i][0] && strcmp(e->event_ids[i], event_id) == 0)
            return i;
    return -1;
}

/* Desaloja la iteracion automatica mas antigua (no confirmada, no manual y
 * distinta de la preferida) cuando un grupo llega a sol_cap_max. */
static int group_evict_slot(BpqGroup *g)
{
    int pref, j, victim = -1;
    double oldest = 0.0;

    if (!g || g->nsols <= 0) return -1;
    pref = csnhypodbp_preferred_index(g->meta, g->nsols);
    for (j = 0; j < g->nsols; j++) {
        if (j == pref) continue;
        if (g->sols[j].confirmed || g->sols[j].manual || g->meta[j].manual)
            continue;
        if (victim < 0 || g->meta[j].created < oldest) {
            victim = j;
            oldest = g->meta[j].created;
        }
    }
    if (victim < 0) {
        /* Segundo pase: cualquier no-confirmada distinta de la preferida. */
        for (j = 0; j < g->nsols; j++) {
            if (j == pref || g->sols[j].confirmed) continue;
            if (victim < 0 || g->meta[j].created < oldest) {
                victim = j;
                oldest = g->meta[j].created;
            }
        }
    }
    return victim;
}

static int feed_arc_impl(BpqEvents *e, const CsnhypodbpSolution *sol,
                         double created, const char *event_id)
{
    int nmatch = 0, gi = -1, j, k, found = -1;
    int history;
    BpqGroup *g;

    if (!e || !sol) return -1;
    history = csnhypodbp_locator_is_live_mod(e->cfg.locators, e->cfg.n_locators,
                                             sol->mod);

    /* 1) ¿A que grupo pertenece? */
    if (event_id && event_id[0]) {
        gi = find_event_group(e, event_id);
        if (gi < 0) {
            nmatch = csnhypodbp_group_matches(e->keys, e->ngroups, sol->qid,
                                              sol->picks, sol->npicks,
                                              e->cfg.group_pick_tol_s,
                                              e->cfg.group_min_match_picks,
                                              e->match_idx, e->cap);
            for (k = 0; k < nmatch; k++)
                if (!e->event_ids[e->match_idx[k]][0]) {
                    gi = e->match_idx[k];
                    snprintf(e->event_ids[gi], sizeof(e->event_ids[gi]), "%s",
                             event_id);
                    break;
                }
        }
    } else {
        nmatch = csnhypodbp_group_matches(e->keys, e->ngroups, sol->qid,
                                          sol->picks, sol->npicks,
                                          e->cfg.group_pick_tol_s,
                                          e->cfg.group_min_match_picks,
                                          e->match_idx, e->cap);
        if (nmatch > 0) gi = e->match_idx[0];
    }

    if (gi < 0) {
        if (e->ngroups >= e->cap) {
            if (!e->fixed_cap && e->cap < BPQ_EVENTS_MAX_GROUPS) {
                int next_cap = e->cap * 2;
                if (next_cap > BPQ_EVENTS_MAX_GROUPS)
                    next_cap = BPQ_EVENTS_MAX_GROUPS;
                if (store_grow(e, next_cap) != 0) return -2;
            } else {
                return -2;
            }
        }
        g = (BpqGroup *)calloc(1, sizeof(*g));
        if (!g) return -2;
        gi = e->ngroups++;
        memset(&e->keys[gi], 0, sizeof(e->keys[gi]));
        e->keys[gi].qid = sol->qid;
        g->owner = e;
        e->groups[gi] = g;
        memset(e->event_ids[gi], 0, sizeof(e->event_ids[gi]));
        if (event_id && event_id[0])
            snprintf(e->event_ids[gi], sizeof(e->event_ids[gi]), "%s", event_id);
    }
    g = e->groups[gi];

    /* 2) Deduplicar con csnhypodbp_sol_same_row. */
    for (j = 0; j < g->nsols; j++) {
        const CsnhypodbpSolution *s = &g->sols[j];
        if (csnhypodbp_sol_same_row(s->qid, s->mod, s->confirmed,
                                    s->version, sol, history)) {
            found = j;
            break;
        }
    }

    if (found < 0) {
        if (g->nsols >= e->sol_cap_max) {
            int victim = group_evict_slot(g);
            if (victim < 0) return -2;
            found = victim;
        } else {
            if (group_ensure_cap(g, g->nsols + 1) != 0) return -2;
            found = g->nsols++;
        }
        g->sols[found] = *sol;
        memset(&g->meta[found], 0, sizeof(g->meta[found]));
        memset(g->mag[found], 0, sizeof(g->mag[found]));
        memset(g->mag_manual[found], 0, sizeof(g->mag_manual[found]));
        /* "created" ordena el detalle por defecto (Created DESC). La BD manda
         * su origin.creation_time; el camino vivo sella la recepcion. */
        g->meta[found].created = (created > 0.0) ? created : (double)time(NULL);
    } else {
        if (sol->version < g->sols[found].version)
            return 0;
        g->sols[found] = *sol;
        if (created > 0.0) g->meta[found].created = created;
    }

    /* 3) Metadatos de la preferida. */
    g->meta[found].manual    = sol->manual;
    g->meta[found].confirmed = sol->confirmed;
    g->meta[found].version   = sol->version;
    g->meta[found].nph       = sol->nph;
    g->meta[found].rms       = sol->rms;
    g->meta[found].otime     = sol->otime;
    snprintf(g->meta[found].origin_id, sizeof(g->meta[found].origin_id), "%s",
             sol->origin_id);

    /* 4) La clave del grupo acumula la union de picadas. */
    csnhypodbp_group_union(&e->keys[gi], sol->picks, sol->npicks,
                           e->cfg.group_pick_tol_s);

    /* 5) Magnitudes que habian llegado antes que este ARC. */
    {
        char out[CSNHYPODBP_MAG_SLOTS][32];
        if (csnhypodbp_mag_store_take(&e->pending, sol->qid, sol->mod, out)) {
            for (j = 0; j < CSNHYPODBP_MAG_SLOTS; j++) {
                if (!out[j][0]) continue;
                group_set_slot(g, found, j, out[j], 0);
            }
        }
    }
    return 0;
}

int bpq_events_feed_arc(BpqEvents *e, const CsnhypodbpSolution *sol)
{
    return feed_arc_impl(e, sol, 0.0, NULL);
}

int bpq_events_feed_arc_at(BpqEvents *e, const CsnhypodbpSolution *sol,
                           double created)
{
    return feed_arc_impl(e, sol, created, NULL);
}

int bpq_events_feed_arc_event(BpqEvents *e, const CsnhypodbpSolution *sol,
                              double created, const char *event_id)
{
    return feed_arc_impl(e, sol, created, event_id);
}

int bpq_events_feed_mag_event(BpqEvents *e, const BpqMagMsg *m,
                              const char *event_id)
{
    int slot, gi, applied = 0, man;
    char txt[32];

    if (!e || !m) return -1;
    slot = mag_slot_of(m->type);
    if (slot < 0) return 0;      /* tipo que la GUI no muestra: se ignora */
    mag_text(m, txt, sizeof(txt));
    man = is_manual_alg(m->algorithm);

    if (event_id && event_id[0]) {
        gi = find_event_group(e, event_id);
        if (gi >= 0)
            (void)group_apply_mag(e->groups[gi], m->qid, m->mod, m->version,
                                  m->has_version, slot, txt, man);
        return 0;
    }

    for (gi = 0; gi < e->ngroups; gi++) {
        if (group_apply_mag(e->groups[gi], m->qid, m->mod, m->version,
                            m->has_version, slot, txt, man))
            applied = 1;
    }
    if (!applied && slot < CSNHYPODBP_MAG_SLOTS) {
        /* Aun no hay solucion para ese (qid,mod): queda pendiente. */
        csnhypodbp_mag_store_put(&e->pending, m->qid, m->mod, slot, txt);
    }
    return 0;
}

int bpq_events_feed_mag(BpqEvents *e, const BpqMagMsg *m)
{
    return bpq_events_feed_mag_event(e, m, NULL);
}

int bpq_events_feed_origin_mag(BpqEvents *e, const char *event_id,
                               const char *origin_id, const BpqMagMsg *m)
{
    int slot, gi, j, man, hit = 0;
    char txt[32];
    BpqGroup *g;

    if (!e || !m) return -1;
    slot = mag_slot_of(m->type);
    if (slot < 0) return 0;
    mag_text(m, txt, sizeof(txt));
    man = is_manual_alg(m->algorithm);

    gi = (event_id && event_id[0]) ? find_event_group(e, event_id) : -1;
    if (gi < 0) return bpq_events_feed_mag_event(e, m, event_id);
    g = e->groups[gi];

    if (origin_id && origin_id[0]) {
        for (j = 0; j < g->nsols; j++) {
            if (g->sols[j].origin_id[0] &&
                strcmp(g->sols[j].origin_id, origin_id) == 0) {
                group_set_slot(g, j, slot, txt, man);
                hit = 1;
                break;
            }
        }
    }
    if (!hit) {
        (void)group_apply_mag(g, m->qid, m->mod, m->version, m->has_version,
                              slot, txt, man);
    }
    return 0;
}

unsigned bpq_events_next_version(const BpqEvent *ev, int mod, unsigned min_ver)
{
    const BpqGroup *g = (const BpqGroup *)ev;
    unsigned maxv = 0;
    int j;

    if (g) {
        for (j = 0; j < g->nsols; j++) {
            if (mod > 0 && g->sols[j].mod != mod) continue;
            if (g->sols[j].version > maxv) maxv = g->sols[j].version;
        }
    }
    if (min_ver > maxv) maxv = min_ver;
    maxv++;
    if (maxv < 1u) maxv = 1u;
    if (maxv > 9999u) maxv = 9999u;
    return maxv;
}

void bpq_event_mww(const BpqEvent *ev, int j, char *out, size_t n)
{
    const BpqGroup *g = (const BpqGroup *)ev;

    if (!out || n == 0) return;
    out[0] = '\0';
    if (!g) return;
    if (j >= 0 && j < g->nsols && g->mag[j][4][0]) {
        snprintf(out, n, "%s", g->mag[j][4]);
        return;
    }
    if (g->ev_mag[4][0])
        snprintf(out, n, "%s", g->ev_mag[4]);
}

void bpq_events_set_mww(BpqEvents *e, const BpqEvent *ev, int j,
                        double mww, int nsta)
{
    int gi;
    char txt[32];

    if (!e || !ev || !isfinite(mww)) return;
    snprintf(txt, sizeof(txt), "%.1f-%d", mww, nsta > 0 ? nsta : 0);
    for (gi = 0; gi < e->ngroups; gi++) {
        if ((const BpqEvent *)e->groups[gi] != ev) continue;
        group_set_slot(e->groups[gi], j, 4, txt, 1);
        return;
    }
}

void bpq_events_swap(BpqEvents *dst, BpqEvents *src)
{
    CsnhypodbpGroupKey *tk;
    BpqGroup **tg;
    BpqEventId *te;
    int *tm;
    int ti, i;
    CsnhypodbpMagStore tp;

    if (!dst || !src || dst == src) return;
    tk = dst->keys;       dst->keys = src->keys;             src->keys = tk;
    tg = dst->groups;     dst->groups = src->groups;         src->groups = tg;
    te = dst->event_ids;  dst->event_ids = src->event_ids;   src->event_ids = te;
    tm = dst->match_idx;  dst->match_idx = src->match_idx;   src->match_idx = tm;
    ti = dst->ngroups;    dst->ngroups = src->ngroups;       src->ngroups = ti;
    ti = dst->cap;        dst->cap = src->cap;               src->cap = ti;
    ti = dst->fixed_cap;  dst->fixed_cap = src->fixed_cap;   src->fixed_cap = ti;
    tp = dst->pending;    dst->pending = src->pending;       src->pending = tp;

    for (i = 0; i < dst->ngroups; i++)
        if (dst->groups[i]) dst->groups[i]->owner = dst;
    for (i = 0; i < src->ngroups; i++)
        if (src->groups[i]) src->groups[i]->owner = src;
}

const char *bpq_events_event_id(const BpqEvents *e, const BpqEvent *ev)
{
    int gi;

    if (!e || !ev) return "";
    for (gi = 0; gi < e->ngroups; gi++) {
        if ((const BpqEvent *)e->groups[gi] == ev)
            return e->event_ids[gi];
    }
    return "";
}

void bpq_events_preserve_picks(BpqEvents *dst, const BpqEvents *old)
{
    int i, j, oi, oj;

    if (!dst || !old) return;
    for (i = 0; i < dst->ngroups; i++) {
        BpqGroup *dg = dst->groups[i];
        const BpqGroup *og = NULL;

        if (!dg) continue;
        if (dst->event_ids[i][0]) {
            oi = find_event_group(old, dst->event_ids[i]);
            if (oi >= 0) og = old->groups[oi];
        }
        if (!og) continue;
        for (j = 0; j < dg->nsols; j++) {
            CsnhypodbpSolution *ds = &dg->sols[j];

            if (ds->npicks > 0 || !ds->origin_id[0]) continue;
            for (oj = 0; oj < og->nsols; oj++) {
                const CsnhypodbpSolution *os = &og->sols[oj];

                if (os->npicks > 0 && os->origin_id[0] &&
                    strcmp(ds->origin_id, os->origin_id) == 0) {
                    memcpy(ds->picks, os->picks,
                           (size_t)os->npicks * sizeof(os->picks[0]));
                    ds->npicks = os->npicks;
                    break;
                }
            }
        }
    }
}

int bpq_events_set_sol_picks(BpqEvents *e, const BpqEvent *ev, int j,
                             const CsnhypodbpPick *picks, int npicks)
{
    int gi, n;
    BpqGroup *g = NULL;

    if (!e || !ev || j < 0 || (!picks && npicks > 0)) return -1;
    for (gi = 0; gi < e->ngroups; gi++) {
        if ((const BpqEvent *)e->groups[gi] == ev) {
            g = e->groups[gi];
            break;
        }
    }
    if (!g || j >= g->nsols) return -1;
    n = npicks;
    if (n < 0) n = 0;
    if (n > CSNHYPODBP_MAX_PICKS) n = CSNHYPODBP_MAX_PICKS;
    if (n > 0)
        memcpy(g->sols[j].picks, picks, (size_t)n * sizeof(*picks));
    g->sols[j].npicks = n;
    if (g->sols[j].nph <= 0 && n > 0) {
        g->sols[j].nph = n;
        g->meta[j].nph = n;
    }
    if (n > 0)
        csnhypodbp_group_union(&e->keys[gi], g->sols[j].picks, n,
                               e->cfg.group_pick_tol_s);
    return 0;
}

/* --- acceso a soluciones -------------------------------------------------- */

int bpq_event_nsols(const BpqEvent *ev)
{
    const BpqGroup *g = (const BpqGroup *)ev;
    return g ? g->nsols : 0;
}

const CsnhypodbpSolution *bpq_event_sol(const BpqEvent *ev, int j)
{
    const BpqGroup *g = (const BpqGroup *)ev;
    if (!g || j < 0 || j >= g->nsols) return NULL;
    return &g->sols[j];
}

const CsnhypodbpSolMeta *bpq_event_sol_meta(const BpqEvent *ev, int j)
{
    const BpqGroup *g = (const BpqGroup *)ev;
    if (!g || j < 0 || j >= g->nsols) return NULL;
    return &g->meta[j];
}

int bpq_event_preferred(const BpqEvent *ev)
{
    const BpqGroup *g = (const BpqGroup *)ev;
    if (!g || g->nsols <= 0) return -1;
    return csnhypodbp_preferred_index(g->meta, g->nsols);
}

/* --- celdas --------------------------------------------------------------- */

static const char *const kMasterHdr[15] = {
    "Date", "Lat.", "Lon.", "Dep", "Res", "Azm", "#Stn", "ID",
    "Ml", "Mwp", "Mb", "Ms", "Mod", "Ver", "Est."
};
static const char *const kOriginHdr[15] = {
    "Mod", "Ver", "Est.", "Created", "Date", "Lat.", "Lon.", "Dep", "Res",
    "#Stn", "ID", "Ml", "Mwp", "Mb", "Ms"
};

int bpq_event_ncells(void)  { return 15; }

const char *bpq_event_header(int col)
{
    return (col >= 0 && col < 15) ? kMasterHdr[col] : "";
}

int bpq_origin_ncells(void) { return 15; }

const char *bpq_origin_header(int col)
{
    return (col >= 0 && col < 15) ? kOriginHdr[col] : "";
}

/* Rellena las 15 celdas de la solucion `j`. Cuando `project_ev` != 0 (fila
 * maestra Eventos), si la solucion preferida aun no tiene magnitud propia se
 * proyecta la magnitud a nivel de evento (`g->ev_mag`). */
static void fill_cells(const BpqGroup *g, int j, int project_ev,
                       char cell[15][32])
{
    const CsnhypodbpSolution *s = &g->sols[j];
    char fecha[32];
    int i;
    static const char dash[] = "-";

    for (i = 0; i < 15; i++) snprintf(cell[i], 32, "%s", dash);

    csnhypodbp_search_fmt_utc((time_t)s->otime, fecha, sizeof(fecha));
    snprintf(cell[0], 32, "%s", fecha);
    snprintf(cell[1], 32, "%.2f%c", fabs(s->lat), s->lat < 0 ? 'S' : 'N');
    snprintf(cell[2], 32, "%.2f%c", fabs(s->lon), s->lon < 0 ? 'W' : 'E');
    snprintf(cell[3], 32, "%.0f", s->depth);
    snprintf(cell[4], 32, "%.1f", s->rms);
    snprintf(cell[5], 32, "%.0f", (double)s->gap);
    snprintf(cell[6], 32, "%d", s->nph);
    snprintf(cell[7], 32, "%010d", s->qid);
    for (i = 0; i < CSNHYPODBP_MAG_SLOTS; i++) {
        if (g->mag[j][i][0])
            snprintf(cell[8 + i], 32, "%s", g->mag[j][i]);
        else if (project_ev && g->ev_mag[i][0])
            snprintf(cell[8 + i], 32, "%s", g->ev_mag[i]);
    }
    snprintf(cell[12], 32, "%s", mod_label(g->owner, s->mod));
    snprintf(cell[13], 32, "%u", s->version);
    snprintf(cell[14], 32, "%s",
             s->confirmed ? "C" : (s->manual || g->meta[j].manual) ? "M" : "A");
}

void bpq_event_cell(const BpqEvent *ev, int col, char *out, size_t n)
{
    const BpqGroup *g = (const BpqGroup *)ev;
    char cell[15][32];
    int p;

    if (!out || n == 0) return;
    out[0] = '\0';
    if (!g || col < 0 || col >= 15) return;
    p = bpq_event_preferred(ev);
    if (p < 0) return;
    fill_cells(g, p, 1, cell);
    snprintf(out, n, "%s", cell[col]);
}

void bpq_event_sol_cell(const BpqEvent *ev, int j, int col, char *out, size_t n)
{
    const BpqGroup *g = (const BpqGroup *)ev;
    char cell[15][32];
    if (!out || n == 0) return;
    out[0] = '\0';
    if (!g || j < 0 || j >= g->nsols || col < 0 || col >= 15) return;
    fill_cells(g, j, 0, cell);
    snprintf(out, n, "%s", cell[col]);
}

void bpq_origin_cell(const BpqEvent *ev, int j, int col, char *out, size_t n)
{
    const BpqGroup *g = (const BpqGroup *)ev;
    char c[15][32];
    char created[32];
    int mcol;

    if (!out || n == 0) return;
    out[0] = '\0';
    if (!g || j < 0 || j >= g->nsols) return;
    fill_cells(g, j, 0, c);

    switch (col) {
    case 0:  snprintf(out, n, "%s", c[12]); break;               /* Mod */
    case 1:  snprintf(out, n, "%s", c[13]); break;               /* Ver */
    case 2:  snprintf(out, n, "%s", c[14]); break;               /* Est. */
    case 3:                                                      /* Created */
        csnhypodbp_search_fmt_utc((time_t)g->meta[j].created, created, sizeof(created));
        snprintf(out, n, "%s", created);
        break;
    case 4:  snprintf(out, n, "%s", c[0]); break;                /* Date */
    case 5:  snprintf(out, n, "%s", c[1]); break;                /* Lat. */
    case 6:  snprintf(out, n, "%s", c[2]); break;                /* Lon. */
    case 7:  snprintf(out, n, "%s", c[3]); break;                /* Dep */
    case 8:  snprintf(out, n, "%s", c[4]); break;                /* Res */
    case 9:  snprintf(out, n, "%s", c[6]); break;                /* #Stn */
    case 10: snprintf(out, n, "%s", c[7]); break;                /* ID */
    default:
        mcol = col - 11;                                         /* Ml..Ms */
        if (mcol >= 0 && mcol < CSNHYPODBP_MAG_SLOTS)
            snprintf(out, n, "%s", c[8 + mcol]);
        break;
    }
}

/* --- orden ---------------------------------------------------------------- */

int bpq_event_sort_kind(int col)
{
    if (col == 0 || col == 3 || col == 4) return 1;   /* fecha/num con formato */
    if (col == 12 || col == 14) return 0;             /* Mod, Est: texto */
    if (col == 13) return 1;                          /* Ver */
    if (col >= 1 && col <= 11) return 1;
    return 0;
}

double bpq_event_sort_num(const BpqEvent *ev, int col)
{
    const BpqGroup *g = (const BpqGroup *)ev;
    const CsnhypodbpSolution *s;
    int p = bpq_event_preferred(ev);
    if (!g || p < 0) return NAN;
    s = &g->sols[p];
    switch (col) {
    case 0:  return s->otime;
    case 1:  return s->lat;
    case 2:  return s->lon;
    case 3:  return s->depth;
    case 4:  return s->rms;
    case 5:  return (double)s->gap;
    case 6:  return (double)s->nph;
    case 7:  return (double)s->qid;
    case 8: case 9: case 10: case 11: {
        const char *t = g->mag[p][col - 8][0] ? g->mag[p][col - 8]
                                              : g->ev_mag[col - 8];
        return t[0] ? atof(t) : NAN;      /* "3.4-5" -> 3.4 */
    }
    case 13: return (double)s->version;
    default: return NAN;
    }
}

double bpq_origin_sort_num(const BpqEvent *ev, int j, int col)
{
    const BpqGroup *g = (const BpqGroup *)ev;
    const CsnhypodbpSolution *s;
    if (!g || j < 0 || j >= g->nsols) return NAN;
    s = &g->sols[j];
    switch (col) {
    case 0:  return (double)s->mod;
    case 1:  return (double)s->version;
    case 3:  return g->meta[j].created;
    case 4:  return s->otime;
    case 5:  return s->lat;
    case 6:  return s->lon;
    case 7:  return s->depth;
    case 8:  return s->rms;
    case 9:  return (double)s->nph;
    case 10: return (double)s->qid;
    case 11: case 12: case 13: case 14: {
        const char *t = g->mag[j][col - 11];
        return t[0] ? atof(t) : NAN;
    }
    default: return NAN;
    }
}

/* --- cache de magnitudes por estacion (128 entradas LRU) ------------------ */

void bpq_magsta_init(BpqMagStaCache *c)
{
    if (c) memset(c, 0, sizeof(*c));
}

void bpq_magsta_store(BpqMagStaCache *c, int qid, int mod, int kind,
                      const CsnhypodbpMagIn *vals, int n)
{
    int i, idx = -1;
    BpqMagStaEntry tmp;

    if (!c || qid <= 0 || kind < 0 || kind >= CSNHYPODBP_MAG_SLOTS || !vals || n <= 0)
        return;
    if (n > CSNHYPODBP_MAGSTA_MAX) n = CSNHYPODBP_MAGSTA_MAX;

    for (i = 0; i < c->n; i++) {
        if (c->entries[i].qid == qid && c->entries[i].mod == mod &&
            c->entries[i].kind == kind) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        if (c->n < BPQ_MAGSTA_CACHE_CAP) {
            idx = c->n++;
        } else {
            idx = BPQ_MAGSTA_CACHE_CAP - 1;  /* desalojar el menos reciente */
        }
    }
    memset(&tmp, 0, sizeof(tmp));
    tmp.qid = qid;
    tmp.mod = mod;
    tmp.kind = kind;
    tmp.n = n;
    memcpy(tmp.vals, vals, (size_t)n * sizeof(*vals));

    /* Mover al frente (MRU en indice 0). */
    if (idx > 0)
        memmove(&c->entries[1], &c->entries[0], (size_t)idx * sizeof(c->entries[0]));
    c->entries[0] = tmp;
}

int bpq_magsta_get(const BpqMagStaCache *c, int qid, int mod, int kind,
                   CsnhypodbpMagIn *out, int max)
{
    int i, n;

    if (!c || !out || max <= 0 || qid <= 0 || kind < 0 || kind >= CSNHYPODBP_MAG_SLOTS)
        return 0;
    for (i = 0; i < c->n; i++) {
        if (c->entries[i].qid != qid || c->entries[i].kind != kind)
            continue;
        if (mod > 0 && c->entries[i].mod != mod) continue;
        n = c->entries[i].n < max ? c->entries[i].n : max;
        memcpy(out, c->entries[i].vals, (size_t)n * sizeof(*out));
        return n;
    }
    return 0;
}
