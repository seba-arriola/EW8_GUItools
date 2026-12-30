/*
 * bpq_db.c - Historial y busqueda en la base hipocentral (PostgreSQL).
 *
 * Reutiliza el nucleo puro de `common` (`ewgui/db.c` + `ewgui_db_ids.c`): nada
 * de SQL propio. El recorrido es el de la GUI GTK (csnhypodbp_ws.c:678-830):
 *
 *   eventos  -> ewguidb_query_recent_events / ewguidb_search_events
 *   origenes -> ewguidb_query_origins(event_id)   -> CsnhypodbpSolution
 *   picadas  -> ewguidb_query_picks(origin_id)    -> CsnhypodbpPick
 *   store    -> bpq_events_feed_arc_event()  (identidad por event_id y la
 *               misma agrupacion/preferencia que el vivo)
 *
 * `EWGuiDb` envuelve un unico `PGconn`, que NO es thread-safe: todo el acceso va
 * por el hilo de la GUI, igual que en la version GTK.
 */
#include "bpq_capi.h"
#include "csnhypodbp_magcfg.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ewgui/db.h"
#include "ewgui/db_ids.h"

struct BpqDb {
    EwGuiDb      *db;
    EwGuiDbConfig dc;
    int           have_cfg;
    int           listening;
    char          watermark[64];
    double        last_wm_check;
};

/* --- utilidades ---------------------------------------------------------- */

/* "YYYY-MM-DD HH:MM:SS[.ffffff]" o ISO con 'T' (UTC) -> epoch con fraccion. */
static double iso_epoch(const char *iso)
{
    int Y = 0, M = 0, D = 0, h = 0, m = 0;
    double sec = 0.0;
    int n, isec;
    struct tm tmv;

    if (!iso || !iso[0]) return 0.0;
    n = sscanf(iso, "%d-%d-%d%*[T ]%d:%d:%lf", &Y, &M, &D, &h, &m, &sec);
    if (n < 3) return 0.0;
    if (M < 1 || M > 12 || D < 1 || D > 31) return 0.0;
    if (h < 0 || h > 23 || m < 0 || m > 59 || sec < 0.0 || sec >= 61.0)
        return 0.0;

    isec = (int)floor(sec);
    memset(&tmv, 0, sizeof(tmv));
    tmv.tm_year = Y - 1900;
    tmv.tm_mon = M - 1;
    tmv.tm_mday = D;
    tmv.tm_hour = h;
    tmv.tm_min = m;
    tmv.tm_sec = isec;
    return (double)timegm(&tmv) + (sec - (double)isec);
}

int bpq_db_parse_utc(const char *txt, double *epoch)
{
    double t;

    if (!txt || !epoch) return -1;
    while (*txt == ' ' || *txt == '\t') txt++;
    t = iso_epoch(txt);
    if (!(t > 0.0)) return -1;
    *epoch = t;
    return 0;
}

int bpq_db_fmt_utc(double epoch, char *out, size_t n)
{
    if (!out || n == 0) return -1;
    out[0] = '\0';
    if (!(epoch > 0.0)) return -1;
    ewgui_epoch_to_iso(epoch, out, n);
    return (out[0] != '\0') ? 0 : -1;
}

/* Canal "NET.STA.LOC.CHAN" -> p->net, p->sta, p->loc ("--" -> ""), p->chan. */
static void nslco_parse(const char *nslco, CsnhypodbpPick *p)
{
    const char *d1, *d2, *d3, *d4;
    size_t len;

    if (!nslco || !p) return;
    d1 = strchr(nslco, '.');
    if (!d1) {
        snprintf(p->sta, sizeof(p->sta), "%.*s", (int)sizeof(p->sta) - 1, nslco);
        return;
    }
    len = (size_t)(d1 - nslco);
    if (len >= sizeof(p->net)) len = sizeof(p->net) - 1;
    memcpy(p->net, nslco, len);
    p->net[len] = '\0';

    d2 = strchr(d1 + 1, '.');
    if (!d2) {
        snprintf(p->sta, sizeof(p->sta), "%.*s", (int)sizeof(p->sta) - 1, d1 + 1);
        return;
    }
    len = (size_t)(d2 - (d1 + 1));
    if (len >= sizeof(p->sta)) len = sizeof(p->sta) - 1;
    memcpy(p->sta, d1 + 1, len);
    p->sta[len] = '\0';

    d3 = strchr(d2 + 1, '.');
    if (!d3) return;
    len = (size_t)(d3 - (d2 + 1));
    if (len >= sizeof(p->loc)) len = sizeof(p->loc) - 1;
    memcpy(p->loc, d2 + 1, len);
    p->loc[len] = '\0';
    if (strcmp(p->loc, "--") == 0) p->loc[0] = '\0';

    d4 = strchr(d3 + 1, '.');
    len = d4 ? (size_t)(d4 - (d3 + 1)) : strlen(d3 + 1);
    if (len >= sizeof(p->chan)) len = sizeof(p->chan) - 1;
    memcpy(p->chan, d3 + 1, len);
    p->chan[len] = '\0';
}

/* --- ciclo de vida ------------------------------------------------------- */

BpqDb *bpq_db_open(const BpqConfig *cfg, char *err, size_t errn)
{
    BpqDb *out;
    EwGuiDbConfig dc;

    if (err && errn) err[0] = '\0';
    out = (BpqDb *)calloc(1, sizeof(*out));
    if (!out) return NULL;

    if (!cfg || !cfg->db_env_file[0]) {
        if (err) snprintf(err, errn, "sin DbEnvFile; historial deshabilitado");
        return out;
    }
    memset(&dc, 0, sizeof(dc));
    if (ewguidb_config_load(cfg->db_env_file, &dc) != 0) {
        if (err) snprintf(err, errn, "no se pudo leer <%s>", cfg->db_env_file);
        return out;
    }
    out->dc = dc;
    out->have_cfg = 1;
    if (ewguidb_open(&dc, &out->db) != 0) {
        out->db = NULL;
        if (err)
            snprintf(err, errn, "no se pudo conectar a %s:%s/%s",
                     dc.host, dc.port, dc.name);
    }
    return out;
}

void bpq_db_close(BpqDb *db){
    if (!db) return;
    if (db->db) ewguidb_close(db->db);
    free(db);
}

/* Handle crudo: solo lo usa c/bpq_mww.c para colgar el tensor de un origin
 * (ui/ nunca lo ve; la frontera pública sigue siendo BpqDb). */
void *bpq_db_ewguidb(BpqDb *d)
{
    return (d && d->db) ? (void *)d->db : NULL;
}

int bpq_db_available(const BpqDb *db)
{
    return (db && db->db) ? 1 : 0;
}

int bpq_db_configured(const BpqDb *db)
{
    return (db && db->have_cfg) ? 1 : 0;
}

static int ensure_db_connected(BpqDb *d, char *err, size_t errn)
{
    if (!d || !d->have_cfg) {
        if (err && errn) snprintf(err, errn, "sin configuracion de base de datos");
        return 0;
    }
    if (d->db) {
        if (ewguidb_ping_or_reset(d->db) == 0)
            return 1;
        ewguidb_close(d->db);
        d->db = NULL;
        d->listening = 0;
    }
    if (ewguidb_open(&d->dc, &d->db) != 0) {
        if (err && errn)
            snprintf(err, errn, "no se pudo conectar a %s:%s/%s",
                     d->dc.host, d->dc.port, d->dc.name);
        if (d->db) {
            ewguidb_close(d->db);
            d->db = NULL;
        }
        return 0;
    }
    return 1;
}

/* --- origenes -> soluciones ---------------------------------------------- */

/* Convierte filas SQL de picadas a CsnhypodbpPick. */
static int query_origin_picks(EwGuiDb *db, const char *origin_id,
                              CsnhypodbpPick *out, int max)
{
    EwGuiPickRow *pk = NULL;
    int npk = 0, k, count = 0;

    if (!db || !origin_id || !origin_id[0] || !out || max <= 0) return 0;
    if (ewguidb_query_picks(db, origin_id, &pk, &npk) >= 0 && pk) {
        for (k = 0; k < npk && count < max; k++) {
            CsnhypodbpPick *p = &out[count];

            memset(p, 0, sizeof(*p));
            nslco_parse(pk[k].channel, p);
            if (!p->sta[0]) continue;
            p->phase = (pk[k].phase[0] == 'S' || pk[k].phase[0] == 's') ? 'S' : 'P';
            p->t_pick = iso_epoch(pk[k].pick_time);
            p->residual = pk[k].residual;   /* columna uncertainty */
            p->manual = (strncmp(pk[k].pick_status, "manual", 6) == 0) ? 1 : 0;
            count++;
        }
    }
    ewguidb_rows_free(pk);
    return count;
}

/* Rellena `sol` con una fila de `origin`; si `load_picks` es 0 se difiere la
 * consulta de picadas hasta que el analista seleccione ese origen secundario. */
static void sol_from_origin(BpqDb *d, const char *event_id,
                            const EwGuiOriginRow *o, int load_picks,
                            CsnhypodbpSolution *sol)
{
    char ev[64] = "";
    int mod = 0, confirmed = 0;
    unsigned version = 0;

    memset(sol, 0, sizeof(*sol));
    (void)ewgui_origin_id_parse(o->origin_id, ev, sizeof(ev), &mod, &version,
                                &confirmed);
    if (ev[0] == 'E') sol->qid = atoi(ev + 1);
    else if (event_id && event_id[0] == 'E') sol->qid = atoi(event_id + 1);
    sol->mod = mod;
    sol->version = version;
    sol->confirmed = confirmed;
    /* origin.status: MANUAL lo marco un analista (la GUI GTK hace lo mismo). */
    sol->manual = (strcmp(o->status, "MANUAL") == 0) ? 1 : 0;
    sol->otime = iso_epoch(o->origin_time);
    sol->lat = o->latitude;
    sol->lon = o->longitude;
    sol->depth = o->depth;
    sol->nph = o->station_count;
    sol->rms = o->standard_error;
    sol->gap = (int)(o->azimuthal_gap + 0.5);
    snprintf(sol->origin_id, sizeof(sol->origin_id), "%s", o->origin_id);

    if (load_picks && d->db)
        sol->npicks = query_origin_picks(d->db, o->origin_id, sol->picks,
                                         CSNHYPODBP_MAX_PICKS);
}

static int load_event_ids(BpqDb *d, const char *const *ids,
                          const char *const *pref_oids, int nids,
                          BpqEvents *store)
{
    int i, added = 0;

    if (!d || !d->db || !store || !ids) return 0;

    for (i = 0; i < nids; i++) {
        EwGuiOriginRow *ors = NULL;
        int no = 0, j, pref_j = -1;
        const char *poid = (pref_oids && pref_oids[i]) ? pref_oids[i] : "";

        if (ewguidb_query_origins(d->db, ids[i], &ors, &no) < 0 || !ors) {
            ewguidb_rows_free(ors);
            continue;
        }
        /* Solo el origen preferido (o el primero si no viene preferred_origin_id)
         * descarga sus picadas en la carga masiva; el resto se carga bajo
         * demanda al seleccionarlo (bpq_db_ensure_origin_picks). */
        if (poid[0]) {
            for (j = 0; j < no; j++) {
                if (strcmp(ors[j].origin_id, poid) == 0) {
                    pref_j = j;
                    break;
                }
            }
        }
        if (pref_j < 0 && no > 0) pref_j = 0;

        for (j = 0; j < no; j++) {
            CsnhypodbpSolution sol;
            EwGuiMagRow *mg = NULL;
            int nm = 0, k;
            double created;

            sol_from_origin(d, ids[i], &ors[j], (j == pref_j) ? 1 : 0, &sol);
            /* La hora de creacion vive en `origin`, no en el ARC: sin esto la
             * GUI sellaba time(NULL) y todas las filas de una carga coincidian. */
            created = iso_epoch(ors[j].creation_time);

            /* Magnitudes del origen (una fila por tipo). Se publican al store por
             * el mismo camino que las del anillo, para que la maestra y el
             * detalle las vean igual. */
            if (ewguidb_query_magnitudes(d->db, ors[j].origin_id, &mg, &nm) < 0 ||
                !mg)
                nm = 0;
            if (nm > 0) sol.pref_mag = mg[0].magnitude_type[0];

            if (sol.otime > 0.0 &&
                /* La identidad del historial es el event_id, no el qid: los ids
                 * de otra fuente ("csn2024mpmd") no lo codifican y darian 0. */
                bpq_events_feed_arc_event(store, &sol, created, ids[i]) == 0) {
                added++;
                for (k = 0; k < nm; k++) {
                    BpqMagMsg m;

                    memset(&m, 0, sizeof(m));
                    m.qid = sol.qid;
                    m.mod = sol.mod;
                    m.version = sol.version;
                    m.has_version = 1;
                    m.value = mg[k].magnitude_value;
                    m.nsta = mg[k].station_count;
                    snprintf(m.type, sizeof(m.type), "%.*s",
                             (int)sizeof(m.type) - 1, mg[k].magnitude_type);
                    snprintf(m.algorithm, sizeof(m.algorithm), "%.*s",
                             (int)sizeof(m.algorithm) - 1,
                             mg[k].calculation_method);
                    (void)bpq_events_feed_origin_mag(store, ids[i],
                                                     ors[j].origin_id, &m);
                }
            }
            ewguidb_rows_free(mg);
        }
        ewguidb_rows_free(ors);
    }
    return added;
}

int bpq_db_ensure_origin_picks(BpqDb *db, BpqEvents *store,
                               const BpqEvent *ev, int sol_idx)
{
    const CsnhypodbpSolution *sol;
    CsnhypodbpPick tmp[CSNHYPODBP_MAX_PICKS];
    int n;

    if (!db || !db->db || !store || !ev || sol_idx < 0) return 0;
    sol = bpq_event_sol(ev, sol_idx);
    if (!sol || sol->npicks > 0 || !sol->origin_id[0]) return 0;
    n = query_origin_picks(db->db, sol->origin_id, tmp, CSNHYPODBP_MAX_PICKS);
    if (n > 0) {
        if (bpq_events_set_sol_picks(store, ev, sol_idx, tmp, n) != 0)
            return -1;
    }
    return n;
}

/* --- historial y busqueda ------------------------------------------------ */

int bpq_db_load_recent(BpqDb *db, const BpqConfig *cfg, BpqEvents *store,
                       int hours, char *err, size_t errn)
{
    EwGuiEventRow *ev = NULL;
    const char **ids = NULL;
    const char **prefs = NULL;
    int n = 0, i, added = 0;

    (void)cfg;
    if (err && errn) err[0] = '\0';
    if (!db || !db->db) {
        if (err) snprintf(err, errn, "sin conexion a la base");
        return 0;
    }
    if (ewguidb_query_recent_events(db->db, hours, &ev, &n) < 0) {
        if (err) snprintf(err, errn, "historial: %s", ewguidb_last_error(db->db));
        ewguidb_rows_free(ev);
        return 0;
    }
    if (!ev || n <= 0) {
        ewguidb_rows_free(ev);
        return 0;
    }
    {
        int max_ev = (cfg && cfg->search_max_events > 0)
                         ? cfg->search_max_events
                         : 200;
        if (max_ev < 60) max_ev = 60;
        if (n > max_ev) n = max_ev;
    }
    if (store && n > 128)
        (void)bpq_events_reserve(store, n);

    ids = (const char **)calloc((size_t)n, sizeof(*ids));
    prefs = (const char **)calloc((size_t)n, sizeof(*prefs));
    if (!ids || !prefs) {
        free(ids);
        free(prefs);
        ewguidb_rows_free(ev);
        return 0;
    }
    for (i = 0; i < n; i++) {
        ids[i] = ev[i].event_id;
        prefs[i] = ev[i].preferred_origin_id;
    }
    added = load_event_ids(db, ids, prefs, n, store);
    free(ids);
    free(prefs);
    ewguidb_rows_free(ev);
    return added;
}

int bpq_db_search_ex(BpqDb *db, const BpqConfig *cfg, BpqEvents *store,
                     const BpqSearchParams *p, char *err, size_t errn)
{
    EwGuiSearchFilter f;
    EwGuiMapEvent *ev = NULL;
    const char **ids = NULL;
    const char **prefs = NULL;
    char iso_min[40], iso_max[40];
    int n = 0, i, added = 0;

    if (err && errn) err[0] = '\0';
    if (!p) {
        if (err) snprintf(err, errn, "parametros nulos");
        return 0;
    }
    if (!db || !db->db) {
        if (err) snprintf(err, errn, "sin conexion a la base");
        return 0;
    }
    if (!(p->t_min > 0.0) || !(p->t_max > p->t_min)) {
        if (err) snprintf(err, errn, "rango de tiempo invalido");
        return 0;
    }

    memset(&f, 0, sizeof(f));
    ewgui_epoch_to_iso(p->t_min, iso_min, sizeof(iso_min));
    ewgui_epoch_to_iso(p->t_max, iso_max, sizeof(iso_max));
    f.time_min = iso_min;
    f.time_max = iso_max;
    f.have_lat = p->have_lat;     f.lat_min = p->lat_min;     f.lat_max = p->lat_max;
    f.have_lon = p->have_lon;     f.lon_min = p->lon_min;     f.lon_max = p->lon_max;
    f.have_depth = p->have_depth; f.depth_min = p->depth_min; f.depth_max = p->depth_max;
    f.have_mag = p->have_mag;     f.mag_min = p->mag_min;     f.mag_max = p->mag_max;
    f.limit = (p->limit > 0) ? p->limit
                             : ((cfg && cfg->search_max_events > 0)
                                    ? cfg->search_max_events
                                    : 200);

    if (ewguidb_search_events(db->db, &f, &ev, &n) < 0) {
        if (err) snprintf(err, errn, "busqueda: %s", ewguidb_last_error(db->db));
        ewguidb_rows_free(ev);
        return 0;
    }
    if (!ev || n <= 0) {
        ewguidb_rows_free(ev);
        return 0;
    }

    /* La vista admite exactamente lo pedido: la capacidad del store se fija
     * con los eventos que devolvio la consulta (ya acotados por `limit`, que
     * sale del `Max events` del dialogo / SearchMaxEvents). */
    if (bpq_events_reserve(store, n) != 0) {
        if (err) snprintf(err, errn, "sin memoria para %d eventos", n);
        ewguidb_rows_free(ev);
        return 0;
    }

    ids = (const char **)calloc((size_t)n, sizeof(*ids));
    prefs = (const char **)calloc((size_t)n, sizeof(*prefs));
    if (!ids || !prefs) {
        free(ids);
        free(prefs);
        ewguidb_rows_free(ev);
        return 0;
    }
    for (i = 0; i < n; i++) {
        ids[i] = ev[i].event_id;
        prefs[i] = ev[i].origin_id;
    }
    added = load_event_ids(db, ids, prefs, n, store);
    free(ids);
    free(prefs);
    ewguidb_rows_free(ev);
    return added;
}

int bpq_db_search(BpqDb *db, const BpqConfig *cfg, BpqEvents *store,
                  double t_min, double t_max, int limit,
                  char *err, size_t errn)
{
    BpqSearchParams p;

    memset(&p, 0, sizeof(p));
    p.t_min = t_min;
    p.t_max = t_max;
    p.limit = limit;
    return bpq_db_search_ex(db, cfg, store, &p, err, errn);
}

/* Magnitudes por estacion de un origen concreto. Prefiere la magnitud manual
 * (CSNMan) del mismo tipo; si no, la automatica. La conversion de filas la
 * hace el mismo nucleo puro que la GTK. */
int bpq_db_mag_stations(BpqDb *db, const char *origin_id, int kind,
                        CsnhypodbpMagIn *out, int max)
{
    EwGuiMagRow *mg = NULL;
    int nm = 0, i, best = -1, n = 0;
    const char *want;

    if (!db || !db->db || !origin_id || !origin_id[0] || !out || max <= 0)
        return 0;
    want = csnhypodbp_magcfg_name(kind);
    if (!want || !want[0]) return 0;
    if (ewguidb_query_magnitudes(db->db, origin_id, &mg, &nm) < 0 || !mg) {
        ewguidb_rows_free(mg);
        return 0;
    }
    for (i = 0; i < nm; i++) {
        if (strcmp(mg[i].magnitude_type, want) != 0) continue;
        if (best < 0 || strcmp(mg[i].calculation_method, "CSNMan") == 0) {
            best = i;
            if (strcmp(mg[i].calculation_method, "CSNMan") == 0) break;
        }
    }
    if (best >= 0) {
        EwGuiStaMagRow *st = NULL;
        int ns = 0;

        if (ewguidb_query_station_magnitudes(db->db, mg[best].magnitude_id,
                                             &st, &ns) >= 0 && st && ns > 0) {
            CsnhypodbpMagDbRow *rows =
                (CsnhypodbpMagDbRow *)calloc((size_t)ns, sizeof(*rows));

            if (rows) {
                for (i = 0; i < ns; i++) {
                    rows[i].channel = st[i].channel;
                    rows[i].read_amplitude = st[i].read_amplitude;
                    rows[i].calculated_magnitude = st[i].calculated_magnitude;
                }
                n = csnhypodbp_magrow_from_db(out, max, rows, ns);
                free(rows);
            }
        }
        ewguidb_rows_free(st);
    }
    ewguidb_rows_free(mg);
    return n;
}

/* --- confirmacion directa y sincronizacion en vivo ----------------------- */

static double parse_event_id_epoch(const char *eid)
{
    const char *dash;
    int Y = 0, M = 0, D = 0, h = 0, m = 0, s = 0;
    struct tm tmv;

    if (!eid) return 0.0;
    dash = strrchr(eid, '-');
    if (!dash || strlen(dash + 1) != 14) return 0.0;
    if (sscanf(dash + 1, "%4d%2d%2d%2d%2d%2d", &Y, &M, &D, &h, &m, &s) != 6)
        return 0.0;
    memset(&tmv, 0, sizeof(tmv));
    tmv.tm_year = Y - 1900;
    tmv.tm_mon  = M - 1;
    tmv.tm_mday = D;
    tmv.tm_hour = h;
    tmv.tm_min  = m;
    tmv.tm_sec  = s;
    return (double)timegm(&tmv);
}

static int find_recent_event_for_qid(EwGuiDb *d, int qid, double otime,
                                     char *eid_out, size_t n)
{
    EwGuiEventRow *rows = NULL;
    char prefix[32];
    int nr = 0, i, found = 0;

    if (!d || qid <= 0 || !eid_out || n == 0) return 0;
    snprintf(prefix, sizeof(prefix), "E%d-", qid);
    if (ewguidb_query_recent_events(d, 168, &rows, &nr) < 0 || !rows) {
        ewguidb_rows_free(rows);
        return 0;
    }
    for (i = 0; i < nr; i++) {
        double ot;
        if (strncmp(rows[i].event_id, prefix, strlen(prefix)) != 0)
            continue;
        ot = parse_event_id_epoch(rows[i].event_id);
        if (ot > 0.0 && fabs(ot - otime) <= 300.0) {
            snprintf(eid_out, n, "%s", rows[i].event_id);
            found = 1;
            break;
        }
    }
    ewguidb_rows_free(rows);
    return found;
}

static int parse_mag_cell(const char *txt, double *val_out, int *nst_out)
{
    char *end = NULL;
    double v;
    int nst = 0;

    if (!txt || !txt[0] || strcmp(txt, "-") == 0) return 0;
    v = strtod(txt, &end);
    if (end == txt || !isfinite(v) || v <= 0.0) return 0;
    if (*end == '-') nst = atoi(end + 1);
    if (val_out) *val_out = v;
    if (nst_out) *nst_out = (nst > 0) ? nst : 0;
    return 1;
}

static int mag_rank_for(const char *mtype, const char *preferred_type)
{
    if (!mtype || !mtype[0]) return 0;
    if (preferred_type && preferred_type[0] &&
        strcmp(mtype, preferred_type) == 0)
        return 100;
    if (strcmp(mtype, "Mww") == 0) return 50;
    if (strcmp(mtype, "Mwp") == 0) return 40;
    if (strcmp(mtype, "Ms") == 0)  return 30;
    if (strcmp(mtype, "Mb") == 0)  return 20;
    if (strcmp(mtype, "ML") == 0)  return 10;
    return 5;
}

static int choose_and_set_preferred(EwGuiDb *d, const char *eid,
                                    const char *oid, int pref_mag_slot)
{
    static const char *const kSlotNames[5] = {
        "ML", "Mwp", "Mb", "Ms", "Mww"
    };
    const char *want = (pref_mag_slot >= 0 && pref_mag_slot < 5)
                           ? kSlotNames[pref_mag_slot]
                           : NULL;
    EwGuiOriginRow *ors = NULL;
    int nor = 0, i, j;
    int best_tr = 0, best_on_oid = -1, best_man = -1;
    unsigned best_ver = 0;
    char best_mid[64] = "";

    if (ewguidb_query_origins(d, eid, &ors, &nor) > 0 && ors) {
        for (i = 0; i < nor; i++) {
            EwGuiMagRow *mgs = NULL;
            int nmg = 0, omod = 0;
            unsigned over = 0;

            (void)ewgui_origin_id_parse(ors[i].origin_id, NULL, 0, &omod,
                                        &over, NULL);
            if (ewguidb_query_magnitudes(d, ors[i].origin_id, &mgs, &nmg) > 0 &&
                mgs) {
                for (j = 0; j < nmg; j++) {
                    int tr = mag_rank_for(mgs[j].magnitude_type, want);
                    int on_oid = (strcmp(ors[i].origin_id, oid) == 0) ? 1 : 0;
                    int is_man = (strcmp(mgs[j].calculation_method, "CSNMan") == 0 ||
                                  strcmp(mgs[j].calculation_method, "WPHASE") == 0)
                                     ? 1 : 0;
                    if (tr <= 0) continue;
                    if (tr > best_tr ||
                        (tr == best_tr &&
                         (on_oid > best_on_oid ||
                          (on_oid == best_on_oid &&
                           (is_man > best_man ||
                            (is_man == best_man && over >= best_ver)))))) {
                        best_tr = tr;
                        best_on_oid = on_oid;
                        best_man = is_man;
                        best_ver = over;
                        snprintf(best_mid, sizeof(best_mid), "%s",
                                 mgs[j].magnitude_id);
                    }
                }
            }
            ewguidb_rows_free(mgs);
        }
    }
    ewguidb_rows_free(ors);

    if (best_mid[0])
        return ewguidb_set_preferred(d, eid, oid, best_mid);
    return ewguidb_set_preferred_origin(d, eid, oid);
}

int bpq_db_set_preferred_mag(BpqDb *db, const char *event_id,
                             const char *origin_id, int pref_mag_slot)
{
    if (!db || !event_id || !event_id[0] || !origin_id || !origin_id[0])
        return -1;
    if (!ensure_db_connected(db, NULL, 0))
        return -1;
    if (choose_and_set_preferred(db->db, event_id, origin_id,
                                 pref_mag_slot) != 0)
        return -1;
    (void)ewguidb_notify_event(db->db, event_id);
    return 0;
}

int bpq_db_confirm(BpqDb *db, const BpqConfig *cfg,
                   const char *known_event_id,
                   const CsnhypodbpSolution *sol,
                   const char *loc_algorithm,
                   const char *vmodel,
                   const CsnhypodbpMagOut *mag,
                   int pref_mag_slot,
                   char *event_id_out, size_t eid_n,
                   char *origin_id_out, size_t oid_n,
                   char *err, size_t errn)
{
    static const char *const kMagTypes[4] = { "ML", "Mwp", "Mb", "Ms" };
    static const char *const kAmpTypes[4] = { "AML", "AMP", "AMb", "AMS" };
    char eid[64] = "", oid[64] = "", lbl[64] = "", qid_str[24] = "";
    EwGuiEventRow ev;
    EwGuiOriginRow o;
    EwGuiPickRow *pkrows = NULL;
    int npk = 0, i, k;

    if (err && errn) err[0] = '\0';
    if (event_id_out && eid_n) event_id_out[0] = '\0';
    if (origin_id_out && oid_n) origin_id_out[0] = '\0';

    if (!db || !sol) {
        if (err && errn) snprintf(err, errn, "argumentos nulos");
        return -1;
    }
    if (sol->mod <= 0 || sol->version == 0 || sol->version > 9999u ||
        !(sol->otime > 0.0)) {
        if (err && errn)
            snprintf(err, errn, "identidad de origen invalida (mod=%d ver=%u)",
                     sol->mod, sol->version);
        return -1;
    }
    if (!ensure_db_connected(db, err, errn))
        return -1;

    /* 1. Resolver event_id. */
    if (known_event_id && known_event_id[0]) {
        snprintf(eid, sizeof(eid), "%s", known_event_id);
    } else if (sol->origin_id[0]) {
        char oev[64] = "";
        if (ewgui_origin_id_parse(sol->origin_id, oev, sizeof(oev),
                                  NULL, NULL, NULL) == 0 && oev[0])
            snprintf(eid, sizeof(eid), "%s", oev);
    }
    if (!eid[0] && !find_recent_event_for_qid(db->db, sol->qid, sol->otime,
                                              eid, sizeof(eid))) {
        snprintf(qid_str, sizeof(qid_str), "%d", sol->qid);
        if (ewgui_event_id(eid, sizeof(eid), qid_str, sol->otime) != 0) {
            if (err && errn) snprintf(err, errn, "event_id demasiado largo");
            return -1;
        }
    }

    /* 2. Construir origin_id = <event_id>:<mod>:<version>. */
    if (ewgui_origin_id_build(oid, sizeof(oid), eid, sol->mod,
                              sol->version) != 0) {
        if (err && errn) snprintf(err, errn, "origin_id demasiado largo");
        return -1;
    }

    /* 3. Upsert event + origin (MANUAL). */
    memset(&ev, 0, sizeof(ev));
    snprintf(ev.event_id, sizeof(ev.event_id), "%s", eid);
    snprintf(ev.event_type, sizeof(ev.event_type), "EARTHQUAKE");
    if (ewguidb_upsert_event(db->db, &ev) != 0) {
        if (err && errn) snprintf(err, errn, "%s", ewguidb_last_error(db->db));
        return -1;
    }

    memset(&o, 0, sizeof(o));
    snprintf(o.origin_id, sizeof(o.origin_id), "%s", oid);
    snprintf(o.event_id, sizeof(o.event_id), "%s", eid);
    ewgui_epoch_to_iso(sol->otime, o.origin_time, sizeof(o.origin_time));
    o.latitude  = sol->lat;
    o.longitude = sol->lon;
    o.depth     = sol->depth;
    snprintf(o.author, sizeof(o.author), "csnhypodbp");
    snprintf(o.software, sizeof(o.software), "%s", ewgui_software());
    if (loc_algorithm && loc_algorithm[0]) {
        snprintf(o.location_algorithm, sizeof(o.location_algorithm), "%s",
                 loc_algorithm);
    } else {
        const char *alg = csnhypodbp_mod_label(
            sol->mod, cfg ? cfg->get_mod_name : NULL, lbl, sizeof(lbl));
        snprintf(o.location_algorithm, sizeof(o.location_algorithm), "%s", alg);
    }
    if (vmodel && vmodel[0])
        snprintf(o.velocity_model, sizeof(o.velocity_model), "%s", vmodel);
    o.azimuthal_gap  = (sol->gap > 0) ? (double)sol->gap : NAN;
    o.station_count  = sol->nph;
    o.standard_error = (isfinite(sol->rms) && sol->rms >= 0.0) ? sol->rms : NAN;
    snprintf(o.status, sizeof(o.status), "%s", ewgui_origin_status(1));
    if (ewguidb_upsert_origin(db->db, &o) != 0) {
        if (err && errn) snprintf(err, errn, "%s", ewguidb_last_error(db->db));
        return -1;
    }

    /* 4. Picks del origen confirmado. */
    pkrows = (EwGuiPickRow *)calloc(CSNHYPODBP_MAX_PICKS, sizeof(*pkrows));
    if (!pkrows) {
        if (err && errn) snprintf(err, errn, "sin memoria para picks");
        return -1;
    }
    for (i = 0; i < sol->npicks && npk < CSNHYPODBP_MAX_PICKS; i++) {
        const CsnhypodbpPick *pk = &sol->picks[i];
        const char *ph = (pk->phase == 'S' || pk->phase == 's') ? "S" : "P";
        char pid[64];
        int is_man = pk->manual ? 1 : 0;
        int dst = -1, j;

        if (!pk->sta[0] || !(pk->t_pick > 0.0)) continue;
        if (ewgui_pick_id(pid, sizeof(pid), oid, pk->sta, ph) != 0) continue;
        for (j = 0; j < npk; j++) {
            if (strcmp(pkrows[j].pick_id, pid) == 0) {
                dst = j;
                break;
            }
        }
        if (dst >= 0) {
            int cur_man = (strcmp(pkrows[dst].pick_status, "manual") == 0);
            if (!((is_man && !cur_man) ||
                  (is_man == cur_man && pk->weight > pkrows[dst].weight)))
                continue;
        } else {
            dst = npk++;
        }
        snprintf(pkrows[dst].pick_id, sizeof(pkrows[dst].pick_id), "%s", pid);
        snprintf(pkrows[dst].origin_id, sizeof(pkrows[dst].origin_id), "%s", oid);
        (void)ewgui_channel_nslco(pkrows[dst].channel,
                                  sizeof(pkrows[dst].channel),
                                  pk->net, pk->sta, pk->loc, pk->chan);
        ewgui_epoch_to_iso(pk->t_pick, pkrows[dst].pick_time,
                           sizeof(pkrows[dst].pick_time));
        snprintf(pkrows[dst].phase, sizeof(pkrows[dst].phase), "%s", ph);
        pkrows[dst].weight   = pk->weight;
        pkrows[dst].residual = pk->residual;
        snprintf(pkrows[dst].pick_status, sizeof(pkrows[dst].pick_status), "%s",
                 is_man ? "manual" : "automatic");
    }
    if (ewguidb_replace_picks(db->db, oid, pkrows, npk) != 0) {
        if (err && errn) snprintf(err, errn, "%s", ewguidb_last_error(db->db));
        free(pkrows);
        return -1;
    }
    free(pkrows);

    /* 5. Magnitudes (CSNMan) + station_magnitude. */
    if (mag) {
        const char *cells[4] = { mag->ml, mag->mwp, mag->mb, mag->ms };

        for (k = 0; k < 4; k++) {
            double val = 0.0;
            int nst = 0;
            char mid[64];
            EwGuiMagRow mr;
            EwGuiStaMagRow smrows[CSNHYPODBP_MAG_STA_MAX];
            int nsm = 0;

            if (!parse_mag_cell(cells[k], &val, &nst)) continue;
            if (ewgui_magnitude_id(mid, sizeof(mid), oid, kMagTypes[k]) != 0)
                continue;

            memset(&mr, 0, sizeof(mr));
            snprintf(mr.magnitude_id, sizeof(mr.magnitude_id), "%s", mid);
            snprintf(mr.origin_id, sizeof(mr.origin_id), "%s", oid);
            mr.magnitude_value = val;
            snprintf(mr.magnitude_type, sizeof(mr.magnitude_type), "%s",
                     kMagTypes[k]);
            mr.mag_uncertainty = NAN;
            snprintf(mr.calculation_method, sizeof(mr.calculation_method),
                     "CSNMan");
            mr.station_count = nst;
            if (ewguidb_upsert_magnitude(db->db, &mr) != 0) {
                if (err && errn)
                    snprintf(err, errn, "%s", ewguidb_last_error(db->db));
                return -1;
            }

            for (i = 0; i < mag->nsta_readings && nsm < CSNHYPODBP_MAG_STA_MAX;
                 i++) {
                const CsnhypodbpMagStaReading *sr = &mag->sta_readings[i];
                const char *net = sr->net, *loc = sr->loc, *ch = sr->chan;
                char chan[64], smid[64];
                int p, dst = -1;

                if (sr->kind != k || !sr->sta[0] || !isfinite(sr->mag))
                    continue;
                if (!net[0] || !ch[0]) {
                    for (p = 0; p < sol->npicks; p++) {
                        if (strcmp(sol->picks[p].sta, sr->sta) == 0) {
                            if (!net[0]) net = sol->picks[p].net;
                            if (!loc[0]) loc = sol->picks[p].loc;
                            if (!ch[0])  ch  = sol->picks[p].chan;
                            break;
                        }
                    }
                }
                if (ewgui_channel_nslco(chan, sizeof(chan), net, sr->sta,
                                        loc, ch) != 0)
                    continue;
                if (ewgui_station_magnitude_id(smid, sizeof(smid), mid,
                                               chan) != 0)
                    continue;
                for (p = 0; p < nsm; p++) {
                    if (strcmp(smrows[p].station_magnitude_id, smid) == 0) {
                        dst = p;
                        break;
                    }
                }
                if (dst < 0) dst = nsm++;
                memset(&smrows[dst], 0, sizeof(smrows[dst]));
                snprintf(smrows[dst].station_magnitude_id,
                         sizeof(smrows[dst].station_magnitude_id), "%s", smid);
                snprintf(smrows[dst].magnitude_id,
                         sizeof(smrows[dst].magnitude_id), "%s", mid);
                snprintf(smrows[dst].channel,
                         sizeof(smrows[dst].channel), "%s", chan);
                smrows[dst].read_amplitude = sr->amp;
                smrows[dst].calculated_magnitude = sr->mag;
                snprintf(smrows[dst].amplitude_type,
                         sizeof(smrows[dst].amplitude_type), "%s",
                         kAmpTypes[k]);
            }
            if (nsm > 0 &&
                ewguidb_replace_station_magnitudes(db->db, mid, smrows,
                                                   nsm) != 0) {
                if (err && errn)
                    snprintf(err, errn, "%s", ewguidb_last_error(db->db));
                return -1;
            }
        }
    }

    /* 6. Solucion y magnitud preferidas + NOTIFY a todas las estaciones. */
    if (choose_and_set_preferred(db->db, eid, oid, pref_mag_slot) != 0) {
        if (err && errn) snprintf(err, errn, "%s", ewguidb_last_error(db->db));
        return -1;
    }
    (void)ewguidb_notify_event(db->db, eid);

    if (event_id_out && eid_n) snprintf(event_id_out, eid_n, "%s", eid);
    if (origin_id_out && oid_n) snprintf(origin_id_out, oid_n, "%s", oid);
    return 0;
}

int bpq_db_poll_changes(BpqDb *d, int hours, double now_epoch)
{
    int nrc;

    if (!d || !d->have_cfg) return 0;
    if (hours <= 0) hours = 24;

    if (!d->db) {
        if (d->last_wm_check > 0.0 && (now_epoch - d->last_wm_check) < 2.0)
            return 0;
        d->last_wm_check = now_epoch;
        if (ewguidb_open(&d->dc, &d->db) != 0) {
            if (d->db) {
                ewguidb_close(d->db);
                d->db = NULL;
            }
            return 0;
        }
        if (ewguidb_listen_events(d->db) == 0)
            d->listening = 1;
        d->watermark[0] = '\0';
        (void)ewguidb_query_watermark(d->db, hours, d->watermark,
                                      sizeof(d->watermark));
        return 1;
    }

    if (!d->listening) {
        if (ewguidb_listen_events(d->db) == 0)
            d->listening = 1;
    }

    nrc = ewguidb_poll_notifications(d->db);
    if (nrc > 0) {
        d->last_wm_check = now_epoch;
        (void)ewguidb_query_watermark(d->db, hours, d->watermark,
                                      sizeof(d->watermark));
        return 1;
    }
    if (nrc < 0) {
        /* Conexion caida: se intenta reconectar cada 2 s. */
        if (d->last_wm_check <= 0.0 || (now_epoch - d->last_wm_check) >= 2.0) {
            d->last_wm_check = now_epoch;
            if (ewguidb_ping_or_reset(d->db) == 0) {
                d->listening = 1;
                d->watermark[0] = '\0';
                (void)ewguidb_query_watermark(d->db, hours, d->watermark,
                                              sizeof(d->watermark));
                return 1;
            }
        }
        return 0;
    }

    if (d->last_wm_check <= 0.0 || (now_epoch - d->last_wm_check) >= 2.0) {
        char wm[64] = "";
        d->last_wm_check = now_epoch;
        if (ewguidb_query_watermark(d->db, hours, wm, sizeof(wm)) == 0 &&
            wm[0]) {
            if (strcmp(wm, d->watermark) != 0) {
                snprintf(d->watermark, sizeof(d->watermark), "%s", wm);
                return 1;
            }
        }
    }
    return 0;
}
