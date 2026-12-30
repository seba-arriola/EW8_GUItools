/* Historial de sismos desde PostgreSQL: port de `LoadQuakeHistory`
 * (csnstaevdisp.c:361-382).
 *
 * La consulta (`ewguidb_query_map_events`) ya llega ordenada
 * `origin_time DESC, event_id`, es decir el sismo mas nuevo primero; el mapa
 * pinta del ultimo al primero para dejar el mas nuevo encima.
 *
 * Paridad: un fallo de consulta deja la lista VACIA y no loguea (el GTK hace
 * `NumQuakes=0` y `return`).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ewgui/db.h"

#include "sev_capi.h"
#include "sev_internal.h"

struct SevDb {
    EwGuiDb *db;
    int      listening;
    char     watermark[64];
    time_t   last_wm_check;
    int      loaded_once;
    SevEvent cached[SEV_MAX_EVENTS];
    size_t   cached_n;
};

size_t sev_events_from_rows(const void *rows_, int n,
                            SevEvent *out, size_t max)
{
    const EwGuiMapEvent *rows = (const EwGuiMapEvent *)rows_;
    size_t k = 0;
    int i;

    if (!rows || !out || n <= 0 || max == 0)
        return 0;

    for (i = 0; i < n && k < max; i++) {
        double lon = rows[i].longitude;

        if (lon > 180.0)
            lon -= 360.0;   /* -180..180 */

        out[k].lat = rows[i].latitude;
        out[k].lon = lon;
        out[k].mag = rows[i].magnitude;
        out[k].qid = atoi(rows[i].event_id[0] == 'E'
                              ? rows[i].event_id + 1
                              : rows[i].event_id);
        k++;
    }
    return k;
}

SevDb *sev_db_open(const SevConfig *cfg, char *err, size_t errlen)
{
    EwGuiDbConfig dbcfg;
    EwGuiDb *db = NULL;
    SevDb *d;

    if (err && errlen)
        err[0] = '\0';
    if (!cfg || !cfg->db_env_file[0]) {
        if (err)
            snprintf(err, errlen, "sin DbEnvFile");
        return NULL;
    }
    if (ewguidb_config_load(cfg->db_env_file, &dbcfg) != 0) {
        if (err)
            snprintf(err, errlen, "no se pudo leer %s", cfg->db_env_file);
        return NULL;
    }
    if (ewguidb_open(&dbcfg, &db) != 0) {
        if (err)
            snprintf(err, errlen, "%s", ewguidb_last_error(db));
        ewguidb_close(db);
        return NULL;
    }

    d = calloc(1, sizeof(*d));
    if (!d) {
        if (err)
            snprintf(err, errlen, "sin memoria");
        ewguidb_close(db);
        return NULL;
    }
    d->db = db;
    if (ewguidb_listen_events(d->db) == 0)
        d->listening = 1;
    return d;
}

void sev_db_free(SevDb *db)
{
    if (!db)
        return;
    ewguidb_close(db->db);
    free(db);
}

int sev_db_refresh(SevDb *d, int hours,
                   SevEvent *out, size_t max, size_t *n)
{
    EwGuiMapEvent *evs = NULL;
    int cnt = 0, need_query = 0, nrc;
    time_t now = time(NULL);

    if (n)
        *n = 0;
    if (!d || !d->db || !out || max == 0)
        return -1;
    if (hours <= 0)
        hours = 24;

    if (!d->listening && ewguidb_listen_events(d->db) == 0)
        d->listening = 1;

    if (!d->loaded_once) {
        need_query = 1;
    } else {
        nrc = ewguidb_poll_notifications(d->db);
        if (nrc > 0) {
            need_query = 1;
        } else if (nrc < 0) {
            if (ewguidb_ping_or_reset(d->db) == 0) {
                d->listening = 1;
                need_query = 1;
            } else {
                d->loaded_once = 0;
                d->cached_n = 0;
                return -1;
            }
        } else if (d->last_wm_check <= 0 || (now - d->last_wm_check) >= 2) {
            char wm[64] = "";
            d->last_wm_check = now;
            if (ewguidb_query_watermark(d->db, hours, wm, sizeof(wm)) == 0 &&
                wm[0]) {
                if (strcmp(wm, d->watermark) != 0) {
                    snprintf(d->watermark, sizeof(d->watermark), "%s", wm);
                    need_query = 1;
                }
            } else {
                need_query = 1;
            }
        }
    }

    if (!need_query) {
        size_t copy_n = (d->cached_n < max) ? d->cached_n : max;
        if (copy_n > 0)
            memcpy(out, d->cached, copy_n * sizeof(out[0]));
        if (n)
            *n = copy_n;
        return 0;
    }

    if (ewguidb_query_map_events(d->db, hours, &evs, &cnt) < 0) {
        d->loaded_once = 0;
        d->cached_n = 0;
        return -1;   /* paridad: la lista queda vacia */
    }

    d->cached_n = sev_events_from_rows(evs, cnt, d->cached, SEV_MAX_EVENTS);
    ewguidb_rows_free(evs);
    d->loaded_once = 1;
    d->last_wm_check = now;
    (void)ewguidb_query_watermark(d->db, hours, d->watermark,
                                  sizeof(d->watermark));

    {
        size_t copy_n = (d->cached_n < max) ? d->cached_n : max;
        if (copy_n > 0)
            memcpy(out, d->cached, copy_n * sizeof(out[0]));
        if (n)
            *n = copy_n;
    }
    return 0;
}
