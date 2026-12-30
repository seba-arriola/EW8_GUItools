/*
 * bpq_manual.c - Overlay en memoria de picadas manuales del picking, por evento.
 *
 * Sin archivos de texto en disco: las picadas en borrador viven solo en RAM
 * asociadas a la clave del evento (`<qid>:<otime>`) durante la sesion del
 * analista. Cambiar de Origin dentro del mismo evento o alternar entre eventos
 * conserva cada borrador aislado en memoria. Al pulsar `Confirm`, las picadas
 * definitivas se escriben directamente en PostgreSQL (`pick`) y se emiten a
 * PICK_RING, descartando el borrador en RAM.
 */
#include "bpq_capi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BPQ_MANUAL_MAX        CSNHYPODBP_MANUAL_MAX
#define BPQ_MANUAL_MAX_EVENTS 64

typedef struct {
    int                  used;
    unsigned long        seq;
    char                 key[160];
    int                  npicks;
    CsnhypodbpManualPick picks[BPQ_MANUAL_MAX];
} BpqManualSlot;

static BpqManualSlot g_slots[BPQ_MANUAL_MAX_EVENTS];
static char          g_active_key[160];
static unsigned long g_seq;

/* qid de una clave; -1 si no empieza por un entero seguido de ':' o fin. */
static long long key_qid(const char *key)
{
    char *end = NULL;
    long long q;

    if (!key || !key[0]) return -1;
    q = strtoll(key, &end, 10);
    if (end == key || (*end != ':' && *end != '\0')) return -1;
    return (q > 0) ? q : -1;
}

int bpq_manual_key_matches(const char *slot_key, const char *event_key)
{
    if (!slot_key || !slot_key[0]) return 1;
    if (!event_key || !event_key[0]) return 0;
    if (strcmp(slot_key, event_key) == 0) return 1;
    /* Compatibilidad con formato `<qid>:<mod>:<version>`: coincide por qid si
     * ninguno de los dos lleva un segundo qid distinto. */
    {
        const long long a = key_qid(slot_key), b = key_qid(event_key);
        if (a > 0 && a == b) {
            /* Si ambos son `<qid>:<otime>` (un solo ':') con otime distinto,
             * NO fusionar dos sismos de sesiones distintas con el mismo qid. */
            const char *ca = strchr(slot_key, ':');
            const char *cb = strchr(event_key, ':');
            const int two_a = ca && strchr(ca + 1, ':') != NULL;
            const int two_b = cb && strchr(cb + 1, ':') != NULL;
            if (two_a || two_b)
                return 1;
        }
    }
    return 0;
}

static BpqManualSlot *find_slot(const char *event_key)
{
    int i;

    if (!event_key || !event_key[0]) return NULL;
    for (i = 0; i < BPQ_MANUAL_MAX_EVENTS; i++) {
        if (g_slots[i].used && strcmp(g_slots[i].key, event_key) == 0)
            return &g_slots[i];
    }
    for (i = 0; i < BPQ_MANUAL_MAX_EVENTS; i++) {
        if (g_slots[i].used && bpq_manual_key_matches(g_slots[i].key, event_key))
            return &g_slots[i];
    }
    return NULL;
}

static void sync_active_slot(void)
{
    CsnhypodbpManualPick all[BPQ_MANUAL_MAX];
    BpqManualSlot *s;
    int n, i;

    if (!g_active_key[0]) return;
    n = csnhypodbp_manual_list(all, BPQ_MANUAL_MAX);
    s = find_slot(g_active_key);
    if (n <= 0) {
        if (s) s->used = 0;
        return;
    }
    if (!s) {
        for (i = 0; i < BPQ_MANUAL_MAX_EVENTS; i++) {
            if (!g_slots[i].used) {
                s = &g_slots[i];
                break;
            }
        }
        if (!s) {
            s = &g_slots[0];
            for (i = 1; i < BPQ_MANUAL_MAX_EVENTS; i++) {
                if (g_slots[i].seq < s->seq)
                    s = &g_slots[i];
            }
        }
        memset(s, 0, sizeof(*s));
        snprintf(s->key, sizeof(s->key), "%s", g_active_key);
    }
    s->used = 1;
    s->seq = ++g_seq;
    s->npicks = (n <= BPQ_MANUAL_MAX) ? n : BPQ_MANUAL_MAX;
    memcpy(s->picks, all, (size_t)s->npicks * sizeof(s->picks[0]));
}

int bpq_manual_set(const char *sta, const char *chan, char phase, double t)
{
    CsnhypodbpManualPick all[BPQ_MANUAL_MAX];
    CsnhypodbpManualPick keep[BPQ_MANUAL_MAX];
    CsnhypodbpManualPick p;
    int n, i, k = 0;

    if (!sta || !sta[0] || (phase != 'P' && phase != 'S')) return -1;
    n = csnhypodbp_manual_list(all, BPQ_MANUAL_MAX);

    for (i = 0; i < n && i < BPQ_MANUAL_MAX; i++) {
        if (strcmp(all[i].sta, sta) == 0 && all[i].phase == phase) continue;
        keep[k++] = all[i];
    }

    memset(&p, 0, sizeof(p));
    snprintf(p.sta, sizeof(p.sta), "%s", sta);
    if (chan) snprintf(p.chan, sizeof(p.chan), "%s", chan);
    p.phase = phase;
    p.t = t;

    csnhypodbp_manual_clear();
    for (i = 0; i < k; i++) csnhypodbp_manual_add(&keep[i]);
    csnhypodbp_manual_add(&p);
    sync_active_slot();
    return 0;
}

int bpq_manual_remove(const char *sta, char phase)
{
    CsnhypodbpManualPick all[BPQ_MANUAL_MAX];
    CsnhypodbpManualPick keep[BPQ_MANUAL_MAX];
    int n, i, k = 0, had = 0;

    if (!sta) return 0;
    n = csnhypodbp_manual_list(all, BPQ_MANUAL_MAX);
    for (i = 0; i < n && i < BPQ_MANUAL_MAX; i++) {
        if (strcmp(all[i].sta, sta) == 0 && all[i].phase == phase) {
            had = 1;
            continue;
        }
        keep[k++] = all[i];
    }
    if (!had) return 0;
    csnhypodbp_manual_clear();
    for (i = 0; i < k; i++) csnhypodbp_manual_add(&keep[i]);
    sync_active_slot();
    return 1;
}

void bpq_manual_clear(void)
{
    csnhypodbp_manual_clear();
    sync_active_slot();
}

int bpq_manual_count(void)
{
    return csnhypodbp_manual_count();
}

int bpq_manual_list(CsnhypodbpManualPick *out, int max)
{
    return csnhypodbp_manual_list(out, max);
}

int bpq_manual_select_event(const char *event_key)
{
    BpqManualSlot *s;
    int i;

    if (!event_key || !event_key[0]) return -2;
    if (g_active_key[0] && strcmp(g_active_key, event_key) == 0)
        return (csnhypodbp_manual_count() > 0) ? 1 : 0;

    sync_active_slot();
    snprintf(g_active_key, sizeof(g_active_key), "%s", event_key);

    csnhypodbp_manual_clear();
    s = find_slot(event_key);
    if (!s || s->npicks <= 0) return 0;

    s->seq = ++g_seq;
    snprintf(s->key, sizeof(s->key), "%s", event_key);
    for (i = 0; i < s->npicks; i++)
        csnhypodbp_manual_add(&s->picks[i]);
    return 1;
}

void bpq_manual_drop_event(const char *event_key)
{
    BpqManualSlot *s;

    if (event_key && event_key[0]) {
        while ((s = find_slot(event_key)) != NULL)
            s->used = 0;
        if (g_active_key[0] && bpq_manual_key_matches(g_active_key, event_key))
            csnhypodbp_manual_clear();
    } else {
        csnhypodbp_manual_clear();
        sync_active_slot();
    }
}

void bpq_manual_reset_all(void)
{
    memset(g_slots, 0, sizeof(g_slots));
    g_active_key[0] = '\0';
    g_seq = 0;
    csnhypodbp_manual_clear();
}
