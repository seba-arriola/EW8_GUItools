/* Lectura y sincronizacion viva desde PostgreSQL (unica fuente de eventos y
 * magnitudes para csnrvQT, via LISTEN/NOTIFY + watermark + reconexion).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ewgui/db_ids.h"
#include "crv_internal.h"

int crv_db_open(CrvDb *d, const char *envfile)
{
    EwGuiDbConfig dc;

    if (!d)
        return -1;
    memset(d, 0, sizeof(*d));
    if (!envfile || !*envfile)
        return 0;   /* sin BD configurada */

    if (ewguidb_config_load(envfile, &dc) != 0) {
        snprintf(d->error, sizeof(d->error), "no se pudo leer <%s>", envfile);
        return -1;
    }
    d->dc = dc;
    d->have_cfg = 1;
    if (ewguidb_open(&dc, &d->db) != 0) {
        snprintf(d->error, sizeof(d->error), "%s", ewguidb_last_error(d->db));
        ewguidb_close(d->db);
        d->db = NULL;
        return -1;
    }
    if (ewguidb_listen_events(d->db) == 0)
        d->listening = 1;
    d->ok = 1;
    return 1;
}

void crv_db_close(CrvDb *d)
{
    if (!d)
        return;
    if (d->db)
        ewguidb_close(d->db);
    d->db = NULL;
    d->ok = 0;
    d->listening = 0;
}

static void apply_mag_row(CrvMagState *st, int *prio_slot, int prio,
                          const EwGuiMagRow *m)
{
    int idx = -1;
    if (strcasecmp(m->magnitude_type, "ML") == 0) idx = 0;
    else if (strcasecmp(m->magnitude_type, "Mwp") == 0) idx = 1;
    else if (strcasecmp(m->magnitude_type, "Mb") == 0) idx = 2;
    else if (strcasecmp(m->magnitude_type, "Ms") == 0) idx = 3;
    if (idx < 0 || prio < prio_slot[idx])
        return;
    prio_slot[idx] = prio;
    switch (idx) {
    case 0: st->ml  = m->magnitude_value; st->n_ml  = m->station_count; break;
    case 1: st->mwp = m->magnitude_value; st->n_mwp = m->station_count; break;
    case 2: st->mb  = m->magnitude_value; st->n_mb  = m->station_count; break;
    case 3: st->ms  = m->magnitude_value; st->n_ms  = m->station_count; break;
    }
}

static int load_latest_from_db(CrvDb *d, int hours, CrvSnapshot *snap,
                               char *eid_out, size_t eid_n)
{
    EwGuiMapEvent *evs = NULL;
    EwGuiOriginRow *ors = NULL;
    EwGuiMagRow *mgs = NULL;
    int n = 0, nor = 0, nm = 0, i, j, qid;
    unsigned ver = 0;
    int prio_slot[4] = { -1, -1, -1, -1 };
    double ot, lon;

    if (eid_out && eid_n) eid_out[0] = '\0';
    if (!d || !d->db || !snap)
        return 0;

    if (ewguidb_query_map_events(d->db, hours, &evs, &n) < 0 || n < 1 || !evs) {
        ewguidb_rows_free(evs);
        return 0;
    }

    ot = crv_iso_epoch(evs[0].origin_time);
    if (!(ot > 0.0)) {
        ewguidb_rows_free(evs);
        return 0;
    }

    lon = evs[0].longitude;
    while (lon > 180.0)
        lon -= 360.0;

    memset(snap, 0, sizeof(*snap));
    snap->lat = evs[0].latitude;
    snap->lon = lon;
    if (isfinite(evs[0].depth)) {
        snap->depth_km = evs[0].depth;
        snap->has_depth = 1;
    } else {
        snap->depth_km = 0.0;
        snap->has_depth = 0;
    }
    snap->origin_time = ot;
    qid = atoi(evs[0].event_id[0] == 'E' ? evs[0].event_id + 1
                                         : evs[0].event_id);
    (void)ewgui_origin_id_parse(evs[0].origin_id, NULL, 0, NULL, &ver, NULL);
    crv_mag_reset(&snap->mag, qid);

    /* Proyectar las 4 magnitudes sobre todos los origenes del evento, dando
     * prioridad a las del origen preferido y a las manuales (CSNMan). */
    if (ewguidb_query_origins(d->db, evs[0].event_id, &ors, &nor) > 0 && ors) {
        for (i = 0; i < nor; i++) {
            int on_pref = (strcmp(ors[i].origin_id, evs[0].origin_id) == 0) ? 4 : 0;
            nm = 0;
            mgs = NULL;
            if (ewguidb_query_magnitudes(d->db, ors[i].origin_id, &mgs, &nm) > 0 &&
                mgs) {
                for (j = 0; j < nm; j++) {
                    int is_man = (strcmp(mgs[j].calculation_method, "CSNMan") == 0)
                                     ? 2 : 0;
                    apply_mag_row(&snap->mag, prio_slot, on_pref + is_man + 1,
                                  &mgs[j]);
                }
            }
            ewguidb_rows_free(mgs);
        }
        ewguidb_rows_free(ors);
    } else {
        ewguidb_rows_free(ors);
        if (ewguidb_query_magnitudes(d->db, evs[0].origin_id, &mgs, &nm) > 0 &&
            mgs) {
            for (i = 0; i < nm; i++)
                apply_mag_row(&snap->mag, prio_slot, 1, &mgs[i]);
        }
        ewguidb_rows_free(mgs);
    }

    snap->has_data = 1;
    snap->qid = qid;
    snap->version = (int)ver;
    if (eid_out && eid_n)
        snprintf(eid_out, eid_n, "%s", evs[0].event_id);
    ewguidb_rows_free(evs);
    return 1;
}

int crv_db_seed(CrvDb *d, int hours, CrvSnapshot *snap)
{
    char eid[64] = "";
    int got;

    if (!d || !d->db || !snap)
        return 0;
    got = load_latest_from_db(d, hours, snap, eid, sizeof(eid));
    if (got)
        snprintf(d->last_event_id, sizeof(d->last_event_id), "%s", eid);
    (void)ewguidb_query_watermark(d->db, hours > 0 ? hours : 24,
                                  d->watermark, sizeof(d->watermark));
    return got;
}

static int mag_equal(const CrvMagState *a, const CrvMagState *b)
{
    return a->ml == b->ml && a->n_ml == b->n_ml &&
           a->mwp == b->mwp && a->n_mwp == b->n_mwp &&
           a->mb == b->mb && a->n_mb == b->n_mb &&
           a->ms == b->ms && a->n_ms == b->n_ms;
}

int crv_db_poll_and_sync(CrvDb *d, int hours, time_t now, CrvSnapshot *snap)
{
    int changed = 0, nrc;
    CrvSnapshot next;
    char eid[64] = "";
    int flags = 0;

    if (!d || !d->have_cfg || !snap)
        return 0;
    if (hours <= 0)
        hours = 24;

    if (!d->db) {
        if (d->last_wm_check > 0 && (now - d->last_wm_check) < 2)
            return 0;
        d->last_wm_check = now;
        if (ewguidb_open(&d->dc, &d->db) != 0) {
            if (d->db) {
                ewguidb_close(d->db);
                d->db = NULL;
            }
            d->ok = 0;
            return 0;
        }
        d->ok = 1;
        d->error[0] = '\0';
        if (ewguidb_listen_events(d->db) == 0)
            d->listening = 1;
        d->watermark[0] = '\0';
        changed = 1;
    } else {
        if (!d->listening && ewguidb_listen_events(d->db) == 0)
            d->listening = 1;
        nrc = ewguidb_poll_notifications(d->db);
        if (nrc > 0) {
            d->last_wm_check = now;
            (void)ewguidb_query_watermark(d->db, hours, d->watermark,
                                          sizeof(d->watermark));
            changed = 1;
        } else if (nrc < 0) {
            if (d->last_wm_check <= 0 || (now - d->last_wm_check) >= 2) {
                d->last_wm_check = now;
                if (ewguidb_ping_or_reset(d->db) == 0) {
                    d->listening = 1;
                    d->ok = 1;
                    changed = 1;
                } else {
                    d->ok = 0;
                }
            }
            if (!changed) return 0;
        } else if (d->last_wm_check <= 0 || (now - d->last_wm_check) >= 2) {
            char wm[64] = "";
            d->last_wm_check = now;
            if (ewguidb_query_watermark(d->db, hours, wm, sizeof(wm)) == 0 &&
                wm[0] && strcmp(wm, d->watermark) != 0) {
                snprintf(d->watermark, sizeof(d->watermark), "%s", wm);
                changed = 1;
            }
        }
    }

    if (!changed)
        return 0;
    if (!load_latest_from_db(d, hours, &next, eid, sizeof(eid)))
        return 0;

    if (!snap->has_data ||
        (eid[0] && strcmp(eid, d->last_event_id) != 0) ||
        (!eid[0] && (next.qid != snap->qid ||
                     fabs(next.origin_time - snap->origin_time) >
                         CRV_EVENT_MATCH_SEC))) {
        *snap = next;
        snprintf(d->last_event_id, sizeof(d->last_event_id), "%s", eid);
        return CRV_CHANGED_SUMMARY | CRV_CHANGED_MAG | CRV_CHANGED_EVENT;
    }

    if (next.origin_time != snap->origin_time ||
        next.lat != snap->lat ||
        next.lon != snap->lon ||
        next.depth_km != snap->depth_km ||
        next.has_depth != snap->has_depth ||
        next.version != snap->version)
        flags |= CRV_CHANGED_SUMMARY;
    if (!mag_equal(&next.mag, &snap->mag))
        flags |= CRV_CHANGED_MAG;
    *snap = next;
    return flags;
}
