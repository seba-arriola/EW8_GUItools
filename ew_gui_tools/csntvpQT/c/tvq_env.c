/* Envolvente min/max por columna, cacheada por estacion.
 *
 * Port de csntvp_data.c:414-471 con la misma politica de cadencia (el
 * intervalo sale del ancho de ventana en pixeles, acotado a 0.5..1.5 s) y el
 * filtro SIEMPRE causal (zerophase=0), que es el comportamiento historico de
 * csntvp. El crudo no se toca: ewgui_trace_envelope trabaja sobre su copia.
 */
#include <math.h>
#include <stdio.h>

#include "tvq_capi.h"
#include "tvq_internal.h"

int tvq_env_width(const TvqCore *c)
{
    int area_w;
    double sc;
    int ew;

    if (!c)
        return 0;
    area_w = c->view_w - TVQ_PANEL_WIDTH;
    if (area_w <= 0)
        return 0;
    sc = (c->view_scale > 0.0) ? c->view_scale : 1.0;
    ew = (int)((double)area_w * sc + 0.5);
    return (ew > 0) ? ew : 1;
}

void tvq_env_invalidate(TvqCore *c)
{
    if (!c)
        return;
    for (int i = 0; i < c->n_sta; i++)
        ewgui_trace_cache_invalidate(&c->sta[i].cache);
    c->env_ok = 0;
    c->env_w = 0;
}

void tvq_env_update(TvqCore *c, int width, int force)
{
    double t_right;
    double now;
    int should = 0;
    EwFilterParams fp;

    if (!c || c->n_sta <= 0 || width <= 0)
        return;

    t_right = c->hold ? c->hold_t : c->smooth_t;
    if (t_right <= 0.0)
        return;

    now = tvq_now_epoch();

    /* Un cambio de ancho de ventana o invalidacion explicita SIEMPRE recalcula,
     * incluso durante STALE DATA o HOLD (evita que un resize deje env_width < ew
     * y oculte todas las trazas). */
    if (force || !c->env_ok || c->env_w != width) {
        should = 1;
    } else if (c->hold) {
        if (c->env_dirty && (now - c->env_wall) >= 0.25)
            should = 1;
    } else if (!(fabs(t_right - c->env_t_right) < 0.5 && c->stale)) {
        double window_secs = (double)c->time_window_min * 60.0;
        double interval_ms = (window_secs / (double)width) * 1000.0;

        if (interval_ms < 500.0)
            interval_ms = 500.0;
        if (interval_ms > 1500.0)
            interval_ms = 1500.0;
        if ((now - c->env_wall) * 1000.0 >= interval_ms)
            should = 1;
    }
    if (!should)
        return;

    c->env_w = width;
    c->env_t_right = t_right;
    c->env_wall = now;
    c->env_ok = 1;
    c->env_dirty = 0;
    c->env_repaint = 1;

    fp.filter_type = c->filter_type;
    fp.f1 = c->f1;
    fp.f2 = c->f2;
    fp.order = c->order;
    fp.zerophase = 0;   /* csntvp mantiene el filtro causal historico */

    for (int i = 0; i < c->n_sta; i++) {
        TvqStation *s = &c->sta[i];

        if (!s->circ || s->circ_size <= 0)
            continue;
        (void)ewgui_trace_envelope(s->circ, s->circ_size, s->last_abs, s->rate,
                                   t_right, (double)c->time_window_min * 60.0,
                                   30.0, width, &fp, &s->cache);
    }
}
