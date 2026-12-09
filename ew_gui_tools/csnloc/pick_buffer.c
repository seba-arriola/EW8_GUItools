/******************************************************************************
 * pick_buffer.c                                                              *
 *                                                                            *
 * Buffer dinamico de picks con semantica de re-pick: un TYPE_PICK_SCNL del   *
 * mismo SCNL dentro de repick_window_sec reemplaza al anterior (correccion   *
 * manual). Los picks mas viejos que ttl_sec se descartan.                    *
 ******************************************************************************/
#include "csnloc.h"

static int same_scnl(const Pick *a, const Pick *b)
{
    return strcmp(a->sta, b->sta) == 0 &&
           strcmp(a->net, b->net) == 0 &&
           strcmp(a->chan, b->chan) == 0 &&
           strcmp(a->loc, b->loc) == 0 &&
           a->phase == b->phase;   /* P y S del mismo SCNL no se pisan */
}

void PickBuffer_Init(PickBuffer *b, int cap, double repick_window_sec)
{
    if (!b) return;
    if (cap <= 0) cap = CSLOC_MAX_PICKS;
    b->items = (Pick *)calloc((size_t)cap, sizeof(Pick));
    b->n = 0;
    b->cap = b->items ? cap : 0;
    b->repick_window_sec = repick_window_sec;
    b->n_inserted = 0;
    b->n_replaced = 0;
}

void PickBuffer_Free(PickBuffer *b)
{
    if (!b) return;
    free(b->items);
    b->items = NULL;
    b->n = b->cap = 0;
}

#define CSLOC_MAX_FUTURE_SEC 10.0

/* Devuelve 1 si inserto (desalojando el mas antiguo si estaba lleno),
   2 si reemplazo, 0 solo si argumentos invalidos. */
int PickBuffer_AddOrReplace(PickBuffer *b, const Pick *p)
{
    int i;

    if (!b || !b->items || b->cap <= 0 || !p) return 0;

    /* Re-pick del mismo SCNL dentro de la ventana -> reemplaza. */
    for (i = b->n - 1; i >= 0; i--) {
        if (same_scnl(&b->items[i], p)) {
            if (fabs(b->items[i].t_epoch - p->t_epoch) <= b->repick_window_sec) {
                b->items[i] = *p;
                b->items[i].used = 0;
                b->n_replaced++;
                return 2;
            }
        }
    }

    if (b->n >= b->cap) {
        int oldest = 0;
        for (i = 1; i < b->n; i++) {
            if (b->items[i].t_epoch < b->items[oldest].t_epoch)
                oldest = i;
        }
        if (oldest < b->n - 1) {
            memmove(&b->items[oldest], &b->items[oldest + 1],
                    (size_t)(b->n - oldest - 1) * sizeof(Pick));
        }
        b->n = b->cap - 1;
    }
    b->items[b->n++] = *p;
    b->n_inserted++;
    return 1;
}

/* Elimina picks mas viejos que ttl_sec o con timestamp corrupto en el futuro. */
int PickBuffer_Prune(PickBuffer *b, double now_epoch, double ttl_sec)
{
    int i, k = 0, removed = 0;

    if (!b || !b->items) return 0;

    for (i = 0; i < b->n; i++) {
        double age = now_epoch - b->items[i].t_epoch;
        if (age > ttl_sec || age < -CSLOC_MAX_FUTURE_SEC) {
            removed++;
            continue;
        }
        b->items[k++] = b->items[i];
    }
    b->n = k;
    return removed;
}

/* Copia los picks dentro de la ventana temporal (descartando timestamps
   corruptos en el futuro y priorizando los mas recientes si superan max_out). */
int PickBuffer_Snapshot(PickBuffer *b, double now_epoch, double window_sec,
                        Pick *out, int max_out)
{
    int i, k = 0, elig = 0, skip = 0;

    if (!b || !b->items || !out || max_out <= 0) return 0;
    for (i = 0; i < b->n; i++) {
        double age = now_epoch - b->items[i].t_epoch;
        if (age <= window_sec && age >= -CSLOC_MAX_FUTURE_SEC)
            elig++;
    }
    if (elig > max_out) skip = elig - max_out;

    for (i = 0; i < b->n && k < max_out; i++) {
        double age = now_epoch - b->items[i].t_epoch;
        if (age <= window_sec && age >= -CSLOC_MAX_FUTURE_SEC) {
            if (skip > 0) { skip--; continue; }
            out[k++] = b->items[i];
        }
    }
    return k;
}

int PickBuffer_MarkUsed(PickBuffer *b, const int *idx, int n, int used)
{
    int i;
    if (!b || !b->items || !idx) return 0;
    for (i = 0; i < n; i++) {
        if (idx[i] >= 0 && idx[i] < b->n)
            b->items[idx[i]].used = used;
    }
    return 0;
}
