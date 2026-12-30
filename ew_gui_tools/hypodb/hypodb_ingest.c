/*
 * hypodb_ingest — escribe la información hipocentral de los anillos en
 * PostgreSQL. Núcleo sin GTK; ver hypodb_ingest.h.
 *
 * Anillos: HYPO_RING (asociador), HYPO_RING_REF (refinadores),
 * HYPO_RING_REF2 (confirmaciones de la GUI, via InRingConf) y PICK_RING (picks
 * manuales). Agrupa soluciones
 * por firma de picadas (reutiliza csnhypodbp_group) para asignar un event_id
 * por sismo físico, aunque cambie el qid.
 */

#include "hypodb_ingest.h"

#include <ctype.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <rw_mag.h>

#include "earthworm.h"      /* logit(): el modulo tiene log propio (ver el main) */
#include <earthworm_simple_funcs.h>   /* GetModId / GetModIdName */

#include "hypodb_ids.h"           /* fachada de ewgui/db_ids.h (ver su .c) */
#include "csnhypodbp_magchan.h"   /* canales del TYPE_MAGNITUDE (compartido) */
#include "csnhypodbp_locator.h"   /* mod -> nombre del locator (sin ids fijos) */

#include "ewgui/arc_layout.h"
#include "ewgui/db_ids.h"         /* metadatos del origen ($EW_VERSION, status) */

#define HYPODB_MAX_GROUPS       128
#define HYPODB_MAX_GROUP_QIDS   8
#define HYPODB_MAX_ORIGINS      8
#define HYPODB_MAX_MAGS         16
#define HYPODB_MAX_PENDING_MAGS 256
#define HYPODB_MAX_MANUAL_PICKS 1024

typedef struct {
    int      mod;
    char     origin_id[64];
    int      manual;
    unsigned version;
    int      nph;
    double   rms;
    double   otime;
} HypodbOriginMeta;

typedef struct {
    char   magnitude_id[64];
    char   type[16];
    double value;
} HypodbMagMeta;

typedef struct {
    CsnhypodbpGroupKey key;   /* PRIMERO: permite pasar &groups[0] como keys */
    char     event_id[64];
    double   otime;           /* hora origen de la 1.ª solución del grupo */
    int      qids[HYPODB_MAX_GROUP_QIDS];
    int      nqids;
    int      norigins;
    HypodbOriginMeta origins[HYPODB_MAX_ORIGINS];
    int      nmags;
    HypodbMagMeta mags[HYPODB_MAX_MAGS];
    char     pref_mag;        /* tipo preferido del ARC (BMTYPI): L/W/B/S */
} HypodbGroup;

typedef struct {
    int           used;
    unsigned long seq;
    int           qid;
    int           mod;
    char          type[16];
    double        value;
    double        error;
    int           nsta;
    char          algorithm[64];
    char         *msg;        /* copia COMPLETA del TYPE_MAGNITUDE (no truncar) */
    int           msg_len;
} HypodbPendingMag;

typedef struct {
    int    used;
    char   sta[8];
    char   phase;
    double t;
} HypodbManualPick;

struct HypodbState {
    HypodbConfig      cfg;
    EwGuiDb          *db;
    int               ingest_local;
    HypodbGroup       groups[HYPODB_MAX_GROUPS];
    int               ngroups;
    HypodbPendingMag  pmag[HYPODB_MAX_PENDING_MAGS];
    unsigned long     pmag_seq;
    HypodbManualPick  mpick[HYPODB_MAX_MANUAL_PICKS];
    int               mpick_next;
};

/* ------------------------------------------------------------------------- */
/* Helpers de tiempo / nombres                                                */
/* ------------------------------------------------------------------------- */

/* `epoch_to_iso` (epoch UTC -> "YYYY-MM-DD HH:MM:SS.mmm+00") también es común:
 * ver ewgui_epoch_to_iso. */

static double iso_to_epoch(const char *s)
{
    int y, mo, d, h, mi, nread = 0;
    double sec, epoch, tz_off = 0.0;
    struct tm tm;
    time_t e;

    if (!s || sscanf(s, "%4d-%2d-%2d%*1[ T]%2d:%2d:%lf%n",
                     &y, &mo, &d, &h, &mi, &sec, &nread) != 6)
        return -1.0;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = (int)sec;
    e = timegm(&tm);
    epoch = (double)e + (sec - (double)(int)sec);

    if (nread > 0 && (s[nread] == '+' || s[nread] == '-')) {
        int sign = (s[nread] == '-') ? -1 : 1;
        int tzh = 0, tzm = 0;
        const char *tz = s + nread + 1;

        if (strchr(tz, ':')) {
            if (sscanf(tz, "%2d:%2d", &tzh, &tzm) >= 1)
                tz_off = (double)sign * (tzh * 3600.0 + tzm * 60.0);
        } else if (sscanf(tz, "%2d%2d", &tzh, &tzm) >= 1) {
            tz_off = (double)sign * (tzh * 3600.0 + tzm * 60.0);
        }
        epoch -= tz_off;
    }
    return epoch;
}

static double pick_time_to_epoch(const char *s)
{
    int y, mo, d, h, mi;
    double ss;
    struct tm tm;
    time_t e;

    if (sscanf(s, "%4d%2d%2d%2d%2d%lf", &y, &mo, &d, &h, &mi, &ss) != 6)
        return -1.0;
    memset(&tm, 0, sizeof tm);
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = (int)ss;
    e = timegm(&tm);
    return (double)e + (ss - (int)ss);
}

/* `origin.software`: la version del framework, de $EW_VERSION (la exporta
   ew8_unix.sh) con fallback para tests y ejecuciones fuera de startstop.
   Unificada en common (ewgui_software): la GUI que confirma una solucion escribe
   la misma cadena. */

/* `origin.location_algorithm` y `origin.status`: tambien comunes (ewgui_mod_*),
   para que el origen que crea la GUI sea indistinguible del que crea el ingester. */

static const char *amplitude_type_for(const char *magtype)
{
    if (strcmp(magtype, "ML") == 0) return "AML";
    if (strcmp(magtype, "Mb") == 0) return "AMb";
    if (strcmp(magtype, "Ms") == 0) return "AMS";
    return "AMP";
}

/* "NET.STA.LOC.CHAN" -> campos (los que no aparezcan quedan vacíos). */
static void parse_nslco(const char *ch, char *net, size_t nn, char *sta,
                        size_t ns, char *loc, size_t nl, char *chan, size_t nc)
{
    char work[128];
    char *fields[4] = { NULL, NULL, NULL, NULL };
    char *p, *dot;
    int   nf = 0;

    net[0] = sta[0] = loc[0] = chan[0] = '\0';
    if (!ch)
        return;
    snprintf(work, sizeof work, "%s", ch);
    p = work;
    while (p && nf < 4) {
        fields[nf++] = p;
        dot = strchr(p, '.');
        if (!dot)
            break;
        *dot = '\0';
        p = dot + 1;
    }
    if (nf >= 1) snprintf(net, nn, "%s", fields[0]);
    if (nf >= 2) snprintf(sta, ns, "%s", fields[1]);
    if (nf >= 3) snprintf(loc, nl, "%s", fields[2]);
    if (nf >= 4) snprintf(chan, nc, "%s", fields[3]);
}

/* ------------------------------------------------------------------------- */
/* Estado                                                                     */
/* ------------------------------------------------------------------------- */

HypodbState *hypodb_state_new(const HypodbConfig *cfg)
{
    HypodbState *st;

    if (!cfg)
        return NULL;
    setlocale(LC_NUMERIC, "C");
    st = calloc(1, sizeof(*st));
    if (!st)
        return NULL;
    st->cfg = *cfg;
    st->ingest_local = cfg->ingest_local_configured
                           ? (cfg->ingest_local_solutions != 0)
                           : 1;
    return st;
}

void hypodb_state_set_ingest_local(HypodbState *st, int enable)
{
    if (st)
        st->ingest_local = enable ? 1 : 0;
}

int hypodb_state_ingest_local(const HypodbState *st)
{
    return st ? st->ingest_local : 0;
}

void hypodb_state_free(HypodbState *st)
{
    if (!st)
        return;
    for (int i = 0; i < HYPODB_MAX_PENDING_MAGS; i++)
        free(st->pmag[i].msg);
    free(st);
}

void hypodb_state_set_db(HypodbState *st, EwGuiDb *db)
{
    if (st)
        st->db = db;
}

static void group_add_qid(HypodbGroup *g, int qid)
{
    if (!g || qid <= 0)
        return;
    for (int i = 0; i < g->nqids; i++)
        if (g->qids[i] == qid)
            return;
    if (g->nqids < HYPODB_MAX_GROUP_QIDS)
        g->qids[g->nqids++] = qid;
    else
        g->qids[HYPODB_MAX_GROUP_QIDS - 1] = qid;
}

static int group_has_qid(const HypodbGroup *g, int qid)
{
    if (!g || qid <= 0)
        return 0;
    if (g->key.qid == qid)
        return 1;
    for (int i = 0; i < g->nqids; i++)
        if (g->qids[i] == qid)
            return 1;
    return 0;
}

static HypodbGroup *find_group_by_event(HypodbState *st, const char *event_id)
{
    for (int i = 0; i < st->ngroups; i++)
        if (strcmp(st->groups[i].event_id, event_id) == 0)
            return &st->groups[i];
    return NULL;
}

static HypodbGroup *find_group_by_qid(HypodbState *st, int qid)
{
    /* Del mas reciente al mas antiguo: si csnloc reutiliza un qid en otra
       sesion, la magnitud que acaba de llegar pertenece al evento vigente. */
    for (int i = st->ngroups - 1; i >= 0; i--)
        if (group_has_qid(&st->groups[i], qid))
            return &st->groups[i];
    return NULL;
}

static HypodbOriginMeta *find_origin_meta(HypodbGroup *g, int mod)
{
    for (int i = 0; i < g->norigins; i++)
        if (g->origins[i].mod == mod)
            return &g->origins[i];
    return NULL;
}

static void update_origin_meta(HypodbGroup *g, const char *origin_id, int mod,
                               int manual, unsigned version, int nph,
                               double rms, double otime)
{
    HypodbOriginMeta *om = find_origin_meta(g, mod);

    if (!om) {
        if (g->norigins >= HYPODB_MAX_ORIGINS)
            return;
        om = &g->origins[g->norigins++];
        memset(om, 0, sizeof(*om));
        om->mod = mod;
    }
    /* La meta es la guarda de la fila viva y el ancla de las magnitudes: al
       recargar de la BD (creation_time DESC) una iteracion vieja no debe
       robarle el sitio a la vigente. Se queda la version mas alta. */
    if (om->origin_id[0] && version < om->version)
        return;
    snprintf(om->origin_id, sizeof om->origin_id, "%s", origin_id);
    om->manual = manual;
    om->version = version;
    om->nph = nph;
    om->rms = rms;
    om->otime = otime;
}

static void update_mag_meta(HypodbGroup *g, const char *magnitude_id,
                            const char *type, double value)
{
    for (int i = 0; i < g->nmags; i++) {
        if (strcmp(g->mags[i].magnitude_id, magnitude_id) == 0) {
            g->mags[i].value = value;
            return;
        }
    }
    if (g->nmags >= HYPODB_MAX_MAGS)
        return;
    snprintf(g->mags[g->nmags].magnitude_id,
             sizeof g->mags[g->nmags].magnitude_id, "%s", magnitude_id);
    snprintf(g->mags[g->nmags].type, sizeof g->mags[g->nmags].type, "%s", type);
    g->mags[g->nmags].value = value;
    g->nmags++;
}

/* ------------------------------------------------------------------------- */
/* Núcleo puro: agrupación                                                    */
/* ------------------------------------------------------------------------- */

/* El atajo de agrupación por qid (`csnhypodbp_group_matches`) no comprueba la
   firma de picadas, así que dos sismos de sesiones distintas de csnloc con el
   mismo qid se fusionarían en un solo evento (el rango de qid se repite cada
   ~27,7 h). Se exige además que la hora origen del grupo esté dentro de
   `EventMaxDtSec`. Sin horas conocidas o con la guarda desactivada (<= 0), el
   comportamiento es el previo. */
static int same_event_in_time(const HypodbGroup *g, double otime, double max_dt)
{
    if (!(max_dt > 0.0) || !(otime > 0.0) || !(g->otime > 0.0))
        return 1;
    return (fabs(g->otime - otime) <= max_dt) ? 1 : 0;
}

int hypodb_assign_event(HypodbState *st, const CsnhypodbpSolution *sol,
                        char *event_id_out, size_t n)
{
    int idx[HYPODB_MAX_GROUPS];
    /* `csnhypodbp_group_matches` indexa `groups[i]` con `sizeof(CsnhypodbpGroupKey)`,
       pero `st->groups` es un array de `HypodbGroup` (mas grande): pasarlo
       casteado hacia que comparase contra bytes desplazados dentro de otro grupo
       y luego se escribia la solucion en el grupo equivocado (contaminacion
       entre eventos). Hay que darle una copia real de las claves. */
    CsnhypodbpGroupKey keys[HYPODB_MAX_GROUPS];
    int nm;
    HypodbGroup *g;
    char qb[16];

    if (!st || !sol || !event_id_out || n == 0)
        return -1;

    for (int i = 0; i < st->ngroups; i++)
        keys[i] = st->groups[i].key;
    nm = csnhypodbp_group_matches(keys,
                                  st->ngroups, sol->qid, sol->picks, sol->npicks,
                                  st->cfg.group_pick_tol_sec,
                                  st->cfg.group_min_match_picks,
                                  idx, HYPODB_MAX_GROUPS);

    /* Mismo qid pero otro sismo (sesiones distintas de csnloc): evaluar TODOS
       los candidatos compatibles (del mas reciente al mas antiguo), no solo
       idx[0], para que la 2.a iteracion del sismo nuevo encuentre su grupo. */
    g = NULL;
    for (int k = nm - 1; k >= 0; k--) {
        if (same_event_in_time(&st->groups[idx[k]], sol->otime,
                               st->cfg.event_max_dt_sec)) {
            g = &st->groups[idx[k]];
            break;
        }
    }

    if (!g) {
        if (st->ngroups >= HYPODB_MAX_GROUPS) {
            /* recicla el grupo más antiguo */
            memmove(&st->groups[0], &st->groups[1],
                    sizeof(HypodbGroup) * (HYPODB_MAX_GROUPS - 1));
            st->ngroups--;
        }
        g = &st->groups[st->ngroups++];
        memset(g, 0, sizeof(*g));
        g->key.qid = sol->qid;
        g->otime = sol->otime;
        snprintf(qb, sizeof qb, "%d", sol->qid);
        if (hypodb_event_id(g->event_id, sizeof g->event_id, qb,
                            sol->otime) != 0)
            return -1;
    }

    group_add_qid(g, sol->qid);
    csnhypodbp_group_union(&g->key, sol->picks, sol->npicks,
                           st->cfg.group_pick_tol_sec);
    snprintf(event_id_out, n, "%s", g->event_id);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Escritura                                                                  */
/* ------------------------------------------------------------------------- */

/* El parseo de canales de un TYPE_MAGNITUDE lo hace el helper compartido con
   csnhypodbp (`csnhypodbp_magchan.c`): `rd_chan_mag` no acota sus escrituras,
   destruye el mensaje y no se puede llamar dos veces sobre el mismo buffer. */

static int write_station_magnitudes_ch(HypodbState *st,
                                       const char *magnitude_id,
                                       const char *type,
                                       const MAG_CHAN_INFO *ch,
                                       int nchan)
{
    int n = 0, rc = 0;
    EwGuiStaMagRow *rows;

    if (!st || !magnitude_id || !type)
        return -1;
    if (nchan <= 0 || !ch)
        return 0;

    rows = calloc((size_t)nchan, sizeof(*rows));
    if (!rows)
        return -1;

    for (int i = 0; i < nchan; i++) {
        char chan[64], smid[64];
        int dst;

        if (hypodb_channel_nslco(chan, sizeof chan, ch[i].net, ch[i].sta,
                                 ch[i].loc, ch[i].comp) != 0)
            continue;
        if (hypodb_station_magnitude_id(smid, sizeof smid,
                                        magnitude_id, chan) != 0) {
            logit("e", "hypodb_ingest: station_magnitude_id > 63 chars (%s/%s), omitida\n",
                  magnitude_id, chan);
            continue;
        }
        /* Deduplicar por station_magnitude_id: gana la ultima entrada del mensaje. */
        dst = -1;
        for (int j = 0; j < n; j++) {
            if (strcmp(rows[j].station_magnitude_id, smid) == 0) {
                dst = j;
                break;
            }
        }
        if (dst < 0)
            dst = n++;

        snprintf(rows[dst].station_magnitude_id,
                 sizeof rows[dst].station_magnitude_id, "%s", smid);
        snprintf(rows[dst].magnitude_id, sizeof rows[dst].magnitude_id, "%s",
                 magnitude_id);
        snprintf(rows[dst].channel, sizeof rows[dst].channel, "%s", chan);
        rows[dst].read_amplitude = ch[i].Amp1;
        rows[dst].calculated_magnitude = ch[i].mag;
        snprintf(rows[dst].amplitude_type, sizeof rows[dst].amplitude_type,
                 "%s", amplitude_type_for(type));
    }

    if (n > 0 && st->db) {
        if (ewguidb_replace_station_magnitudes(st->db, magnitude_id, rows, n) != 0) {
            logit("e", "hypodb_ingest: error escribiendo station_magnitude (%s): %s\n",
                  magnitude_id, ewguidb_last_error(st->db));
            rc = -1;
        }
    }

    free(rows);
    return rc;
}

int hypodb_write_station_magnitudes(HypodbState *st, const char *magnitude_id,
                                    const char *type, const char *msg,
                                    size_t len)
{
    int nchan, rc;
    MAG_CHAN_INFO *ch = NULL;

    if (!st || !msg || len == 0)
        return -1;
    /* Dimensionado y parseo en el helper compartido con csnhypodbp: `rd_chan_mag`
       NO acota sus escrituras contra el tamano que se le pasa y ademas destruye el
       mensaje (parsea in-place), asi que el array tiene que cubrir exactamente lo
       que escribe. Ver csnhypodbp_magchan.c. */
    nchan = csnhypodbp_magchan_parse(msg, len, &ch);
    if (nchan <= 0)
        return 0;

    rc = write_station_magnitudes_ch(st, magnitude_id, type, ch, nchan);
    free(ch);
    return rc;
}

static int write_magnitude_ch(HypodbState *st, const char *origin_id,
                              const char *type, double value, double error,
                              int nsta, const char *algorithm,
                              const MAG_CHAN_INFO *ch, int nchan,
                              char *mid_out, size_t midn)
{
    char mid[64];
    EwGuiMagRow m;

    if (hypodb_magnitude_id(mid, sizeof mid, origin_id, type) != 0) {
        logit("e", "hypodb_ingest: magnitude_id > 63 chars (%s/%s)\n",
              origin_id, type);
        return -1;
    }
    if (st->db) {
        memset(&m, 0, sizeof m);
        snprintf(m.magnitude_id, sizeof m.magnitude_id, "%s", mid);
        snprintf(m.origin_id, sizeof m.origin_id, "%s", origin_id);
        m.magnitude_value = value;
        snprintf(m.magnitude_type, sizeof m.magnitude_type, "%s", type);
        m.mag_uncertainty = (error >= 0.0) ? error : NAN;
        /* El metodo viaja en el mensaje: "CSNNet" (automatica) o "CSNMan"
           (ajustada a mano en csnhypodbp). Antes se escribia "CSNNet" fijo y la
           marca manual se perdia al releer de la BD. */
        if (algorithm && algorithm[0])
            snprintf(m.calculation_method, sizeof m.calculation_method, "%s",
                     algorithm);
        m.station_count = nsta;
        if (ewguidb_upsert_magnitude(st->db, &m) != 0)
            return -1;
        if (write_station_magnitudes_ch(st, mid, type, ch, nchan) != 0)
            return -1;
    }
    if (mid_out && midn)
        snprintf(mid_out, midn, "%s", mid);
    return 0;
}

static int apply_magnitude(HypodbState *st, HypodbGroup *g, int mod,
                           const char *type, double value, double error,
                           int nsta, const char *algorithm,
                           const char *msg, size_t len)
{
    EwGuiOriginRow *ors = NULL;
    HypodbOriginMeta *om = find_origin_meta(g, mod);
    MAG_CHAN_INFO *ch = NULL;
    int nchan = 0;
    char primary[64] = "";
    int nor = 0;

    if (st->db && msg && len > 0)
        nchan = csnhypodbp_magchan_parse(msg, len, &ch);

    /* La magnitud es del EVENTO+MOD, no de una iteracion concreta: se escribe
       en todas las filas de ese mod (la viva del asociador y cada iteracion del
       refinador) para que cualquier solucion del historial la muestre y para
       que el origen preferido que consulta csnrv siempre la encuentre. Los
       snapshots confirmados quedan fuera. */
    if (st->db &&
        ewguidb_query_origins(st->db, g->event_id, &ors, &nor) > 0) {
        for (int i = 0; i < nor; i++) {
            int omod = 0, oconf = 0;
            unsigned over = 0;
            char mid[64];

            if (ewgui_origin_id_parse(ors[i].origin_id, NULL, 0, &omod, &over,
                                      &oconf) != 0)
                continue;
            if (omod != mod || oconf)
                continue;
            if (write_magnitude_ch(st, ors[i].origin_id, type, value, error,
                                   nsta, algorithm, ch, nchan,
                                   mid, sizeof mid) == 0 &&
                !primary[0])
                snprintf(primary, sizeof primary, "%s", mid);
        }
    }
    ewguidb_rows_free(ors);

    /* Grupo recien creado (sin filas que consultar) o sin BD: se ancla a la
       meta (ultima pasada) y, si no, a la fila viva del asociador. */
    if (!primary[0]) {
        char origin_id[64], mid[64];

        if (om && om->origin_id[0])
            snprintf(origin_id, sizeof origin_id, "%s", om->origin_id);
        else if (hypodb_origin_id(origin_id, sizeof origin_id, g->event_id, mod) != 0) {
            free(ch);
            return -1;
        }
        if (write_magnitude_ch(st, origin_id, type, value, error, nsta,
                               algorithm, ch, nchan, mid, sizeof mid) != 0) {
            free(ch);
            return -1;
        }
        snprintf(primary, sizeof primary, "%s", mid);
    }

    free(ch);
    update_mag_meta(g, primary, type, value);
    return 0;
}

static int mag_type_rank(const char *mtype, const char *from_arc)
{
    if (!mtype || !mtype[0])
        return 0;
    if (from_arc && strcmp(mtype, from_arc) == 0)
        return 100;
    if (strcmp(mtype, "Mww") == 0) return 50;
    if (strcmp(mtype, "Mwp") == 0) return 40;
    if (strcmp(mtype, "Ms") == 0)  return 30;
    if (strcmp(mtype, "Mb") == 0)  return 20;
    if (strcmp(mtype, "ML") == 0)  return 10;
    return 5;
}

static int update_preferred(HypodbState *st, HypodbGroup *g)
{
    EwGuiOriginRow *ors = NULL;
    CsnhypodbpSolMeta *metas = NULL;
    char best_mag[64] = "";
    const char *pref_mag = NULL;
    char pref_origin[64] = "";
    int pref_mod = 0;
    int nor = 0, pi, rc;

    if (!st->db)
        return 0;

    /* La preferida se calcula sobre TODAS las filas `origin` del evento, no
       sobre la memoria del proceso: asi un reinicio no pierde la confirmada y
       los historicos entran en la regla. */
    if (ewguidb_query_origins(st->db, g->event_id, &ors, &nor) <= 0 || nor <= 0) {
        ewguidb_rows_free(ors);
        logit("e", "hypodb_ingest: no se pudieron leer los origenes de %s: preferida sin tocar\n",
              g->event_id);
        return 0;
    }
    metas = calloc((size_t)nor, sizeof(*metas));
    if (!metas) {
        ewguidb_rows_free(ors);
        return -1;
    }
    for (int i = 0; i < nor; i++) {
        int mod = 0, confirmed = 0;
        unsigned version = 0;

        if (ewgui_origin_id_parse(ors[i].origin_id, NULL, 0, &mod, &version,
                                  &confirmed) != 0) {
            mod = 0;
            version = 0;
            confirmed = 0;
        }
        metas[i].manual = strcmp(ors[i].status, "MANUAL") == 0;
        metas[i].confirmed = confirmed;
        metas[i].version = version;
        metas[i].nph = ors[i].station_count;
        metas[i].rms = isnan(ors[i].standard_error) ? 9999.0
                                                    : ors[i].standard_error;
        metas[i].otime = iso_to_epoch(ors[i].origin_time);
        metas[i].created = iso_to_epoch(ors[i].creation_time);
    }
    pi = csnhypodbp_preferred_index(metas, nor);
    if (pi >= 0) {
        snprintf(pref_origin, sizeof pref_origin, "%s", ors[pi].origin_id);
        (void)ewgui_origin_id_parse(pref_origin, NULL, 0, &pref_mod, NULL, NULL);
    }
    free(metas);

    /* Magnitud preferida calculada desde las filas `magnitude` de la BD (no
       desde `g->mags[]` en RAM): respeta BMTYPI del ARC, conserva Mww/Mwp tras
       reinicios y, a igualdad de tipo, prefiere la magnitud del origen
       preferido, luego CSNMan (manual) y luego el mismo mod mas reciente. */
    {
        const char *from_arc = NULL;
        int best_tr = 0, best_on_orig = -1, best_man = -1, best_on_mod = -1;
        unsigned best_ver = 0;

        switch (g->pref_mag) {
            case 'L': case 'l': from_arc = "ML";  break;
            case 'W': case 'w': from_arc = "Mwp"; break;
            case 'B': case 'b': from_arc = "Mb";  break;
            case 'S': case 's': from_arc = "Ms";  break;
            case 'M': case 'm': from_arc = "Mww"; break;
            default: break;
        }

        for (int i = 0; i < nor; i++) {
            EwGuiMagRow *mgs = NULL;
            int nmg = 0, omod = 0;
            unsigned over = 0;

            (void)ewgui_origin_id_parse(ors[i].origin_id, NULL, 0, &omod,
                                        &over, NULL);
            if (ewguidb_query_magnitudes(st->db, ors[i].origin_id, &mgs, &nmg) <= 0) {
                ewguidb_rows_free(mgs);
                continue;
            }
            for (int j = 0; j < nmg; j++) {
                int tr = mag_type_rank(mgs[j].magnitude_type, from_arc);
                int on_orig = (pref_origin[0] &&
                               strcmp(ors[i].origin_id, pref_origin) == 0) ? 1 : 0;
                int is_man = (strcmp(mgs[j].calculation_method, "CSNMan") == 0) ? 1 : 0;
                int on_mod = (pref_mod > 0 && omod == pref_mod) ? 1 : 0;

                if (tr <= 0)
                    continue;
                if (tr > best_tr ||
                    (tr == best_tr &&
                     (on_orig > best_on_orig ||
                      (on_orig == best_on_orig &&
                       (is_man > best_man ||
                        (is_man == best_man &&
                         (on_mod > best_on_mod ||
                          (on_mod == best_on_mod && over > best_ver)))))))) {
                    best_tr = tr;
                    best_on_orig = on_orig;
                    best_man = is_man;
                    best_on_mod = on_mod;
                    best_ver = over;
                    snprintf(best_mag, sizeof best_mag, "%s",
                             mgs[j].magnitude_id);
                }
            }
            ewguidb_rows_free(mgs);
        }
        if (best_mag[0])
            pref_mag = best_mag;
    }

    /* Sin candidata de magnitud NO se borra la que ya habia (el reinicio deja
       `mags[]` vacio y antes se ponia NULL). */
    if (pref_mag)
        rc = ewguidb_set_preferred(st->db, g->event_id,
                                   pref_origin[0] ? pref_origin : NULL,
                                   pref_mag);
    else
        rc = ewguidb_set_preferred_origin(st->db, g->event_id,
                                          pref_origin[0] ? pref_origin : NULL);
    if (rc != 0)
        logit("e", "hypodb_ingest: error actualizando preferida de %s: %s\n",
              g->event_id, ewguidb_last_error(st->db));
    ewguidb_rows_free(ors);
    return rc;
}

static int is_manual_pick(HypodbState *st, const CsnhypodbpPick *pk)
{
    for (int i = 0; i < HYPODB_MAX_MANUAL_PICKS; i++) {
        if (!st->mpick[i].used)
            continue;
        if (strcmp(st->mpick[i].sta, pk->sta) != 0)
            continue;
        if (st->mpick[i].phase != pk->phase)
            continue;
        if (fabs(st->mpick[i].t - pk->t_pick) <= st->cfg.pick_match_tol_sec)
            return 1;
    }
    return 0;
}

static void record_manual_pick(HypodbState *st, const char *sta, char phase,
                               double t)
{
    if (!st || !sta || !sta[0] || !(t > 0.0))
        return;
    for (int i = 0; i < HYPODB_MAX_MANUAL_PICKS; i++) {
        if (!st->mpick[i].used)
            continue;
        if (strcmp(st->mpick[i].sta, sta) == 0 &&
            st->mpick[i].phase == phase &&
            fabs(st->mpick[i].t - t) <= st->cfg.pick_match_tol_sec) {
            st->mpick[i].t = t;
            return;
        }
    }
    {
        HypodbManualPick *mp = &st->mpick[st->mpick_next];
        st->mpick_next = (st->mpick_next + 1) % HYPODB_MAX_MANUAL_PICKS;
        mp->used = 1;
        snprintf(mp->sta, sizeof mp->sta, "%s", sta);
        mp->phase = phase;
        mp->t = t;
    }
}

static size_t arc_line1_len(const char *msg, size_t len)
{
    const char *nl;
    size_t l1;

    if (!msg || len == 0)
        return 0;
    nl = memchr(msg, '\n', len);
    l1 = nl ? (size_t)(nl - msg) : len;
    if (l1 > 0 && msg[l1 - 1] == '\r')
        l1--;
    return l1;
}

static int arc_field_has_digit(const char *msg, size_t l1, size_t off, size_t w)
{
    if (!msg || off + w > l1)
        return 0;
    for (size_t i = 0; i < w; i++)
        if (msg[off + i] >= '0' && msg[off + i] <= '9')
            return 1;
    return 0;
}

/* Modelo de velocidades del ARC (linea 1, offsets 182..194). */
static void arc_vmodel(const char *msg, size_t len, char *out, size_t n)
{
    size_t l1 = arc_line1_len(msg, len);
    char raw[EWGUI_ARC_VMODEL_LEN + 1];
    const char *s;
    size_t rl;

    if (!out || n == 0)
        return;
    out[0] = '\0';
    if (l1 < (size_t)(EWGUI_ARC_VMODEL_OFF + EWGUI_ARC_VMODEL_LEN))
        return;
    memcpy(raw, msg + EWGUI_ARC_VMODEL_OFF, EWGUI_ARC_VMODEL_LEN);
    raw[EWGUI_ARC_VMODEL_LEN] = '\0';
    s = raw;
    while (*s == ' ' || *s == '\t')
        s++;
    rl = strlen(s);
    while (rl > 0 && (s[rl - 1] == ' ' || s[rl - 1] == '\t' ||
                      (unsigned char)s[rl - 1] < 0x20))
        rl--;
    if (rl >= n)
        rl = n - 1;
    memcpy(out, s, rl);
    out[rl] = '\0';
}

static int write_origin(HypodbState *st, HypodbGroup *g,
                        const CsnhypodbpSolution *sol, int mod,
                        const char *vmodel, int has_gap, int has_rms,
                        int confirmed, int history)
{
    char origin_id[64];
    EwGuiEventRow ev;
    EwGuiOriginRow o;
    EwGuiPickRow *rows;
    int nrows = 0;

    /* Tres tipos de fila distintos:
       - confirmacion manual: snapshot inmutable "<event>:<mod>:<version>";
       - iteracion de un refinador vivo (live_usage=1): "<event>:<mod>:<version>:I",
         para conservar cada pasada en el historial;
       - fila viva del pipeline (csnloc): "<event>:<mod>", que se actualiza.
       El marcador `I` evita que un Confirm pise la iteracion de la misma
       version y que el parse la confunda con un snapshot. */
    if (history && !confirmed) {
        /* Una iteracion SIEMPRE lleva version (1..9999): sin ella no se puede
           construir la fila propia y, sobre todo, no debe caer en la fila viva
           del asociador. */
        if (sol->version == 0 || sol->version > 9999u) {
            logit("e", "hypodb_ingest: iteracion sin version valida (qid=%d mod=%d version=%u): descartada\n",
                  sol->qid, mod, sol->version);
            return -1;
        }
        if (ewgui_origin_id_build_iter(origin_id, sizeof origin_id, g->event_id,
                                       mod, sol->version) != 0)
            return -1;
    } else if (ewgui_origin_id_build(origin_id, sizeof origin_id, g->event_id,
                                     mod, confirmed ? sol->version : 0) != 0) {
        return -1;
    }

    /* event */
    memset(&ev, 0, sizeof ev);
    snprintf(ev.event_id, sizeof ev.event_id, "%s", g->event_id);
    snprintf(ev.event_type, sizeof ev.event_type, "EARTHQUAKE");
    if (ewguidb_upsert_event(st->db, &ev) != 0) {
        logit("e", "hypodb_ingest: error upsert event %s: %s\n",
              g->event_id, ewguidb_last_error(st->db));
        return -1;
    }

    /* origin */
    memset(&o, 0, sizeof o);
    snprintf(o.origin_id, sizeof o.origin_id, "%s", origin_id);
    snprintf(o.event_id, sizeof o.event_id, "%s", g->event_id);
    ewgui_epoch_to_iso(sol->otime, o.origin_time, sizeof o.origin_time);
    o.latitude = sol->lat;
    o.longitude = sol->lon;
    o.depth = sol->depth;
    /* `author` = modulo que revisa/produce el registro (constante); el
       localizador real viaja en `location_algorithm`. */
    snprintf(o.author, sizeof o.author, "csnhypodbp");
    snprintf(o.software, sizeof o.software, "%s", ewgui_software());
    {
        char label[64];
        const char *alg = csnhypodbp_mod_label(mod, GetModIdName,
                                               label, sizeof label);

        /* Nombre visible UNIFORME: earthworm.d (GetModIdName) normalizado,
           nunca la tabla de locators (csnloc no esta en ella). */
        snprintf(o.location_algorithm, sizeof o.location_algorithm, "%s", alg);
    }
    if (vmodel && vmodel[0])
        snprintf(o.velocity_model, sizeof o.velocity_model, "%s", vmodel);
    o.azimuthal_gap = (has_gap && sol->gap >= 0) ? (double)sol->gap : NAN;
    o.station_count = sol->nph;
    o.standard_error = (has_rms && sol->rms >= 0.0) ? sol->rms : NAN;
    /* MANUAL solo para una confirmacion desde la GUI (`InRingConf`). Una
       solucion con picadas manuales del pipeline sigue siendo AUTOMATIC. */
    snprintf(o.status, sizeof o.status, "%s", ewgui_origin_status(confirmed));
    if (ewguidb_upsert_origin(st->db, &o) != 0) {
        logit("e", "hypodb_ingest: error upsert origin %s: %s\n",
              origin_id, ewguidb_last_error(st->db));
        return -1;
    }

    /* picks */
    rows = calloc(CSNHYPODBP_MAX_PICKS, sizeof(*rows));
    if (!rows)
        return -1;
    for (int i = 0; i < sol->npicks && nrows < CSNHYPODBP_MAX_PICKS; i++) {
        const CsnhypodbpPick *pk = &sol->picks[i];
        const char *ph = (pk->phase == 'S') ? "S" : "P";
        char pid[64];
        int is_man = is_manual_pick(st, pk);
        int dst = -1;

        if (hypodb_pick_id(pid, sizeof pid, origin_id, pk->sta, ph) != 0) {
            logit("e", "hypodb_ingest: pick_id > 63 chars (%s/%s.%s), omitida\n",
                  origin_id, pk->sta, ph);
            continue;
        }
        /* Deduplicar por pick_id (<origin>/pick/<STA>.<FASE>): si la estacion
           trae dos sensores (p. ej. HHZ+HNZ), gana la manual o la de mayor peso. */
        for (int j = 0; j < nrows; j++) {
            if (strcmp(rows[j].pick_id, pid) == 0) {
                dst = j;
                break;
            }
        }
        if (dst >= 0) {
            int cur_man = strcmp(rows[dst].pick_status, "manual") == 0;
            if (!((is_man && !cur_man) ||
                  (is_man == cur_man && pk->weight > rows[dst].weight)))
                continue;
        } else {
            dst = nrows++;
        }

        snprintf(rows[dst].pick_id, sizeof rows[dst].pick_id, "%s", pid);
        snprintf(rows[dst].origin_id, sizeof rows[dst].origin_id, "%s",
                 origin_id);
        hypodb_channel_nslco(rows[dst].channel, sizeof rows[dst].channel,
                             pk->net, pk->sta, pk->loc, pk->chan);
        ewgui_epoch_to_iso(pk->t_pick, rows[dst].pick_time,
                           sizeof rows[dst].pick_time);
        snprintf(rows[dst].phase, sizeof rows[dst].phase, "%s", ph);
        rows[dst].weight = pk->weight;
        /* El residual del localizador viaja en `uncertainty`. */
        rows[dst].residual = pk->residual;
        snprintf(rows[dst].pick_status, sizeof rows[dst].pick_status, "%s",
                 is_man ? "manual" : "automatic");
    }
    if (ewguidb_replace_picks(st->db, origin_id, rows, nrows) != 0) {
        logit("e", "hypodb_ingest: error escribiendo picks de %s: %s\n",
              origin_id, ewguidb_last_error(st->db));
        free(rows);
        return -1;
    }
    free(rows);

    /* La meta del grupo es la guarda de version (solo para la fila viva) y el
       ancla de las magnitudes. Un snapshot confirmado no participa: sus
       magnitudes no se guardan (el snapshot es inmutable). Una iteracion de un
       refinador vivo SI actualiza la meta, para que las magnitudes se anclen a
       la ultima pasada; la guarda no la usa porque `history` la salta. */
    if (!confirmed)
        update_origin_meta(g, origin_id, mod, sol->manual, sol->version,
                           sol->nph, sol->rms, sol->otime);
    return 0;
}

static void flush_pending_mags(HypodbState *st, HypodbGroup *g, int mod)
{
    for (int i = 0; i < HYPODB_MAX_PENDING_MAGS; i++) {
        HypodbPendingMag *pm = &st->pmag[i];
        if (!pm->used || !group_has_qid(g, pm->qid) || pm->mod != mod)
            continue;
        if (apply_magnitude(st, g, pm->mod, pm->type, pm->value, pm->error,
                            pm->nsta, pm->algorithm, pm->msg,
                            (size_t)pm->msg_len) != 0) {
            const char *err = st->db ? ewguidb_last_error(st->db) : NULL;
            logit("e", "hypodb_ingest: magnitud pendiente no aplicada (qid=%d mod=%d tipo=%s): %s\n",
                  pm->qid, pm->mod, pm->type,
                  (err && err[0]) ? err : "sin detalle");
        }
        free(pm->msg);
        pm->msg = NULL;
        pm->used = 0;
    }
}

static void store_pending_mag(HypodbState *st, int qid, int mod,
                              const char *type, double value, double error,
                              int nsta, const char *algorithm,
                              const char *msg, size_t len)
{
    HypodbPendingMag *pm = NULL;
    char *copy;

    /* 1) Deduplicar en sitio si ya habia una pendiente de (qid, mod, type). */
    for (int i = 0; i < HYPODB_MAX_PENDING_MAGS; i++) {
        if (st->pmag[i].used && st->pmag[i].qid == qid &&
            st->pmag[i].mod == mod &&
            strcmp(st->pmag[i].type, type) == 0) {
            pm = &st->pmag[i];
            break;
        }
    }
    /* 2) Si no, primer slot libre. */
    if (!pm) {
        for (int i = 0; i < HYPODB_MAX_PENDING_MAGS; i++) {
            if (!st->pmag[i].used) {
                pm = &st->pmag[i];
                break;
            }
        }
    }
    /* 3) Si los 256 estan llenos, reciclar el mas antiguo (menor seq). */
    if (!pm) {
        pm = &st->pmag[0];
        for (int i = 1; i < HYPODB_MAX_PENDING_MAGS; i++) {
            if (st->pmag[i].seq < pm->seq)
                pm = &st->pmag[i];
        }
    }

    /* Copia COMPLETA: truncar el mensaje hacia que `rd_chan_mag` escribiera
       menos entradas de las que hay (y antes, directamente fuera del array).
       El tamano lo fija el mensaje, no un buffer fijo. */
    copy = malloc(len + 1);
    if (!copy)
        return;
    memcpy(copy, msg, len);
    copy[len] = '\0';

    free(pm->msg);
    pm->used = 1;
    pm->seq = ++st->pmag_seq;
    pm->qid = qid;
    pm->mod = mod;
    snprintf(pm->type, sizeof pm->type, "%s", type);
    pm->value = value;
    pm->error = error;
    pm->nsta = nsta;
    snprintf(pm->algorithm, sizeof pm->algorithm, "%s",
             (algorithm && algorithm[0]) ? algorithm : "");
    pm->msg = copy;
    pm->msg_len = (int)len;
}

/* ------------------------------------------------------------------------- */
/* Entradas                                                                   */
/* ------------------------------------------------------------------------- */

int hypodb_feed_arc(HypodbState *st, const char *msg, size_t len, int mod,
                    int history)
{
    CsnhypodbpSolution sol;
    HypodbGroup *g;
    HypodbOriginMeta *om;
    char eid[64];

    if (!st || !msg)
        return -1;
    if (!st->ingest_local)
        return 0;
    if (csnhypodbp_parse_solution(msg, len, mod, &sol) != 0) {
        if (st->cfg.debug)
            logit("et", "hypodb_ingest: ARC ilegible, descartado (len=%zu, mod=%d)\n",
                  len, mod);
        return -1;
    }
    if (hypodb_assign_event(st, &sol, eid, sizeof eid) != 0)
        return -1;

    g = find_group_by_event(st, eid);
    if (!g)
        return -1;

    /* La guarda de version es de la fila VIVA (csnloc): una correccion vieja
       no debe pisar la ultima. Las iteraciones de un refinador vivo NO pasan
       por ella: su identidad es (evento, mod, version) y el upsert es
       idempotente, asi que una version menor (reinicio del refinador) no se
       pierde ni borra el historial. */
    if (!history) {
        om = find_origin_meta(g, mod);
        if (om && sol.version <= om->version)
            return 0;   /* versión vieja o repetida: la última manda */
    }

    if (st->db) {
        char vmodel[64];
        size_t l1 = arc_line1_len(msg, len);
        int has_gap = arc_field_has_digit(msg, l1, 42, 3);
        int has_rms = arc_field_has_digit(msg, l1, 48, 4);

        arc_vmodel(msg, len, vmodel, sizeof vmodel);
        if (write_origin(st, g, &sol, mod, vmodel, has_gap, has_rms,
                         0, history) != 0)
            return -1;
        flush_pending_mags(st, g, mod);
        if (sol.pref_mag) g->pref_mag = sol.pref_mag;
        update_preferred(st, g);
        (void)ewguidb_notify_event(st->db, g->event_id);
    } else if (!history) {
        char origin_id[64];
        if (hypodb_origin_id(origin_id, sizeof origin_id, g->event_id, mod) == 0)
            update_origin_meta(g, origin_id, mod, sol.manual, sol.version,
                               sol.nph, sol.rms, sol.otime);
    }
    return 0;
}

/*
 * Confirmacion manual (ARC publicado por `csnhypodbp` en el anillo de
 * confirmaciones). A diferencia de `hypodb_feed_arc`:
 *   - NO pasa por la guarda de version (la version del candidato suele ser <=
 *     la ultima del pipeline; la confirmacion es un snapshot, no una version);
 *   - escribe con `origin_id` versionado, asi que cada confirmacion es una fila
 *     propia e inmutable;
 *   - no toca la meta de version del grupo; si el ARC trae BMTYPI lo honra.
 */
int hypodb_feed_confirmed(HypodbState *st, const char *msg, size_t len, int mod)
{
    CsnhypodbpSolution sol;
    HypodbGroup *g;
    char eid[64];

    if (!st || !msg)
        return -1;
    if (csnhypodbp_parse_solution(msg, len, mod, &sol) != 0) {
        if (st->cfg.debug)
            logit("et", "hypodb_ingest: confirmacion ilegible, descartada (len=%zu, mod=%d)\n",
                  len, mod);
        return -1;
    }
    if (sol.version == 0 || sol.version > 9999u) {
        logit("e", "hypodb_ingest: confirmacion sin version valida (qid=%d version=%u): descartada\n",
              sol.qid, sol.version);
        return -1;
    }
    if (hypodb_assign_event(st, &sol, eid, sizeof eid) != 0)
        return -1;
    g = find_group_by_event(st, eid);
    if (!g)
        return -1;
    if (sol.pref_mag)
        g->pref_mag = sol.pref_mag;
    if (!st->db)
        return 0;

    {
        char vmodel[64];
        size_t l1 = arc_line1_len(msg, len);
        int has_gap = arc_field_has_digit(msg, l1, 42, 3);
        int has_rms = arc_field_has_digit(msg, l1, 48, 4);

        arc_vmodel(msg, len, vmodel, sizeof vmodel);
        if (write_origin(st, g, &sol, mod, vmodel, has_gap, has_rms, 1, 0) != 0)
            return -1;
    }
    logit("t", "hypodb_ingest: confirmacion %s:%d:%u guardada (qid=%d, %d picks)\n",
          eid, mod, sol.version, sol.qid, sol.npicks);
    if (update_preferred(st, g) != 0)
        return -1;
    (void)ewguidb_notify_event(st->db, g->event_id);
    return 0;
}

int hypodb_feed_mag(HypodbState *st, const char *msg, size_t len)
{
    MAG_INFO mag;
    HypodbGroup *g;
    int qid, mod;
    const char *type;

    if (!st || !msg || len == 0)
        return -1;
    if (!st->ingest_local)
        return 0;

    setlocale(LC_NUMERIC, "C");
    memset(&mag, 0, sizeof mag);
    if (rd_mag((char *)msg, (int)len, &mag) != 0) {
        if (st->cfg.debug)
            logit("et", "hypodb_ingest: TYPE_MAGNITUDE ilegible, descartado (len=%zu)\n",
                  len);
        return -1;
    }

    qid = atoi(mag.qid);
    mod = (int)mag.origin_version;
    type = mag.szmagtype;
    if (!type[0]) {
        if (st->cfg.debug)
            logit("et", "hypodb_ingest: TYPE_MAGNITUDE sin tipo, descartado (qid=%d)\n",
                  qid);
        return -1;
    }

    g = find_group_by_qid(st, qid);
    if (g && find_origin_meta(g, mod)) {
        if (apply_magnitude(st, g, mod, type, mag.mag, mag.error, mag.nstations,
                            mag.algorithm, msg, len) != 0) {
            const char *err = st->db ? ewguidb_last_error(st->db) : NULL;

            logit("e", "hypodb_ingest: magnitud no aplicada (qid=%d mod=%d tipo=%s): %s\n",
                  qid, mod, type, (err && err[0]) ? err : "sin detalle");
        }
        if (st->db) {
            update_preferred(st, g);
            (void)ewguidb_notify_event(st->db, g->event_id);
        }
    } else {
        store_pending_mag(st, qid, mod, type, mag.mag, mag.error,
                          mag.nstations, mag.algorithm, msg, len);
    }
    return 0;
}

int hypodb_feed_pick(HypodbState *st, const char *msg, size_t len)
{
    char line[512];
    char *tok[14];
    int ntok = 0;
    size_t cplen;
    char *p, *dot, *endp;
    char sta[8] = "";
    char ph;
    double t;

    if (!st || !msg || len == 0)
        return -1;

    cplen = (len < sizeof(line) - 1) ? len : (sizeof(line) - 1);
    memcpy(line, msg, cplen);
    line[cplen] = '\0';

    p = line;
    while (*p && ntok < 14) {
        while (*p && isspace((unsigned char)*p))
            p++;
        if (!*p)
            break;
        tok[ntok++] = p;
        while (*p && !isspace((unsigned char)*p))
            p++;
        if (*p)
            *p++ = '\0';
    }
    /* TYPE_PICK_SCNL: type mod inst seq scnl fmwt tstr [amp1 amp2 amp3 phase origin] */
    if (ntok < 7)
        return -1;
    for (int i = 0; i < 4; i++) {
        (void)strtol(tok[i], &endp, 10);
        if (endp == tok[i] || *endp != '\0')
            return -1;
    }
    if (ntok < 12 || !(tok[11][0] == 'M' || tok[11][0] == 'm'))
        return 0;   /* solo interesan los manuales */

    dot = strchr(tok[4], '.');
    if (dot) {
        size_t l = (size_t)(dot - tok[4]);
        if (l >= sizeof sta)
            l = sizeof sta - 1;
        memcpy(sta, tok[4], l);
        sta[l] = '\0';
    } else {
        snprintf(sta, sizeof sta, "%s", tok[4]);
    }

    ph = (tok[10][0] == 'S' || tok[10][0] == 's') ? 'S' : 'P';
    t = pick_time_to_epoch(tok[6]);
    if (t <= 0.0)
        return -1;

    record_manual_pick(st, sta, ph, t);
    return 0;
}

int hypodb_load_from_db(HypodbState *st)
{
    EwGuiEventRow *evs = NULL;
    int nev = 0, take;

    if (!st || !st->db)
        return 0;
    if (ewguidb_query_recent_events(st->db, st->cfg.event_load_hours, &evs,
                                    &nev) < 0)
        return -1;

    /* `query_recent_events` viene en ORDER BY creation_time DESC (evs[0] = mas
       reciente). Se toman los `take` mas recientes y se cargan de mas antiguo a
       mas nuevo (i = take - 1 .. 0) para mantener el invariante FIFO de
       `st->groups[]` (groups[0] = mas antiguo al reciclar). */
    take = (nev < HYPODB_MAX_GROUPS) ? nev : HYPODB_MAX_GROUPS;
    for (int i = take - 1; i >= 0; i--) {
        HypodbGroup *g = find_group_by_event(st, evs[i].event_id);
        EwGuiOriginRow *ors = NULL;
        int nor = 0;

        if (!g) {
            if (st->ngroups >= HYPODB_MAX_GROUPS) {
                memmove(&st->groups[0], &st->groups[1],
                        sizeof(HypodbGroup) * (HYPODB_MAX_GROUPS - 1));
                st->ngroups--;
            }
            g = &st->groups[st->ngroups++];
            memset(g, 0, sizeof(*g));
            snprintf(g->event_id, sizeof g->event_id, "%s", evs[i].event_id);
            g->key.qid = atoi(evs[i].event_id[0] == 'E' ? evs[i].event_id + 1
                                                        : evs[i].event_id);
            group_add_qid(g, g->key.qid);
        } else {
            /* Grupo creado en memoria mientras la BD estaba caida: la guarda de
               version debe reflejar solo lo que de verdad esta en PostgreSQL. */
            g->norigins = 0;
            group_add_qid(g, g->key.qid);
        }

        if (ewguidb_query_origins(st->db, evs[i].event_id, &ors, &nor) > 0) {
            for (int j = 0; j < nor; j++) {
                int mod = 0, confirmed = 0;
                unsigned version = 0;
                double otime = iso_to_epoch(ors[j].origin_time);
                EwGuiPickRow *pks = NULL;
                int npk = 0;

                /* El id puede ser "<event>:<mod>" (viva de csnloc),
                   "<event>:<mod>:<version>:I" (iteracion de un refinador vivo)
                   o "<event>:<mod>:<version>" (confirmada): `strrchr(':')` daria
                   la version (o el marcador) como mod. */
                if (ewgui_origin_id_parse(ors[j].origin_id, NULL, 0, &mod,
                                          &version, &confirmed) != 0) {
                    mod = 0;
                    version = 0;
                    confirmed = 0;
                }
                /* La meta es la guarda/ancla de las filas del PIPELINE: un
                   snapshot confirmado no participa (si no, le robaria el ancla
                   de magnitudes a la ultima iteracion). */
                if (!confirmed)
                    update_origin_meta(g, ors[j].origin_id, mod,
                                       strcmp(ors[j].status, "MANUAL") == 0,
                                       version, ors[j].station_count,
                                       isnan(ors[j].standard_error)
                                           ? 9999.0 : ors[j].standard_error,
                                       otime > 0.0 ? otime : 0.0);
                if (!(g->otime > 0.0) && otime > 0.0)
                    g->otime = otime;

                if (ewguidb_query_picks(st->db, ors[j].origin_id, &pks, &npk)
                    > 0) {
                    CsnhypodbpPick tmp[CSNHYPODBP_MAX_PICKS];
                    int nt = 0;

                    for (int k = 0; k < npk && nt < CSNHYPODBP_MAX_PICKS; k++) {
                        char net[4], sta[8], loc[4], chan[8];
                        double t;
                        char ph;

                        parse_nslco(pks[k].channel, net, sizeof net,
                                    sta, sizeof sta, loc, sizeof loc,
                                    chan, sizeof chan);
                        t = iso_to_epoch(pks[k].pick_time);
                        if (t <= 0.0 || !sta[0])
                            continue;
                        ph = (pks[k].phase[0] == 'S') ? 'S' : 'P';
                        if (strcmp(pks[k].pick_status, "manual") == 0)
                            record_manual_pick(st, sta, ph, t);
                        memset(&tmp[nt], 0, sizeof tmp[nt]);
                        snprintf(tmp[nt].sta, sizeof tmp[nt].sta, "%s", sta);
                        tmp[nt].phase = ph;
                        tmp[nt].t_pick = t;
                        nt++;
                    }
                    if (nt > 0)
                        csnhypodbp_group_union(&g->key, tmp, nt,
                                               st->cfg.group_pick_tol_sec);
                    ewguidb_rows_free(pks);
                }
            }
            ewguidb_rows_free(ors);
        }
    }

    ewguidb_rows_free(evs);
    return 0;
}
