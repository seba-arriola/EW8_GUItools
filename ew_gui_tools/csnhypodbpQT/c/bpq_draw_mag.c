/*
 * bpq_draw_mag.c - Lienzo de la sub-pestana `magnitudes` (fase 6.1).
 *
 * Dibuja la TRAZA PROCESADA de una estacion para la magnitud activa —el trabajo
 * de procesado lo hace el nucleo `csnhypodbp_magview` (Wood-Anderson para ML,
 * integracion/diezmado para Mwp, pasa-banda para Mb/Ms)— y encima la FRANJA de
 * la ventana elegida, con su handle de arrastre arriba (misma regla que la GTK:
 * solo desde el handle se mueve o redimensiona; el resto del canvas es zoom).
 *
 * La geometria vive en `mag_geo()`, compartida por el dibujo y el hit-test, para
 * que lo que se ve y lo que se agarra sean lo mismo.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "ewgui/wave.h"          /* EwGuiTrace (lo pide el nucleo magview) */
#include "csnhypodbp_view.h"
#include "csnhypodbp_magview.h"

#include "bpq_internal.h"

#define MAG_LEFT   72.0
#define MAG_RIGHT  10.0
#define MAG_TITLE  20.0
#define MAG_BOTTOM  8.0
#define MAG_HANDLE 16.0   /* = CSNHYPODBP_MAG_HANDLE_H */

/* Cache ligera de CsnhypodbpMagView procesados para que el arrastre de t0..t1
 * (que conserva view_t0/view_span, traza y tipo) haga 0 ms de DSP por frame. */
#define MAGVIEW_CACHE_SLOTS 8

typedef struct {
    int                     valid;
    unsigned                stamp;
    const BpqTrace         *tr;
    long                    tr_n;
    double                  tr_t0;
    double                  tr_rate;
    int32_t                 s_first, s_mid, s_last;
    int                     kind;
    CsnhypodbpMagCfg        cfg_val;
    double                  a, span;
    CsnhypodbpMagView       view;
} MagViewCacheSlot;

static MagViewCacheSlot g_mv_cache[MAGVIEW_CACHE_SLOTS];
static unsigned         g_mv_stamp = 0;

static const CsnhypodbpMagView *magview_cached(const BpqTrace *btr, int kind,
                                               const CsnhypodbpMagCfg *cfg,
                                               double a, double span)
{
    EwGuiTrace *ew;
    const int32_t *raw = NULL;
    long n = 0;
    double t0, rate;
    int32_t s0 = 0, sm = 0, sl = 0;
    int i, victim = 0;
    unsigned oldest = 0xffffffffu;

    if (!btr || !cfg) return NULL;
    ew = (EwGuiTrace *)bpq_trace_ew(btr);
    if (!ew) return NULL;
    n = 0;
    t0 = 0.0;
    rate = 0.0;
    if (bpq_trace_data(btr, &raw, &n, &t0, &rate) && raw && n > 0) {
        s0 = raw[0];
        sm = raw[n / 2];
        sl = raw[n - 1];
    } else {
        n = bpq_trace_n(btr);
        t0 = bpq_trace_t0(btr);
        rate = bpq_trace_rate(btr);
    }

    for (i = 0; i < MAGVIEW_CACHE_SLOTS; i++) {
        MagViewCacheSlot *s = &g_mv_cache[i];
        if (!s->valid) continue;
        if (s->tr == btr && s->tr_n == n &&
            fabs(s->tr_t0 - t0) <= 1e-6 && fabs(s->tr_rate - rate) <= 1e-6 &&
            s->s_first == s0 && s->s_mid == sm && s->s_last == sl &&
            s->kind == kind && memcmp(&s->cfg_val, cfg, sizeof(*cfg)) == 0 &&
            fabs(s->a - a) <= 1e-6 && fabs(s->span - span) <= 1e-6) {
            s->stamp = ++g_mv_stamp;
            return &s->view;
        }
    }

    for (i = 0; i < MAGVIEW_CACHE_SLOTS; i++) {
        if (!g_mv_cache[i].valid) { victim = i; break; }
        if (g_mv_cache[i].stamp < oldest) {
            oldest = g_mv_cache[i].stamp;
            victim = i;
        }
    }
    if (g_mv_cache[victim].valid) {
        csnhypodbp_magview_free(&g_mv_cache[victim].view);
        g_mv_cache[victim].valid = 0;
    }
    csnhypodbp_magview_init(&g_mv_cache[victim].view);
    if (csnhypodbp_magview_build(&g_mv_cache[victim].view, ew, kind, cfg,
                                 a, a + span) != 0) {
        csnhypodbp_magview_free(&g_mv_cache[victim].view);
        return NULL;
    }
    g_mv_cache[victim].valid = 1;
    g_mv_cache[victim].stamp = ++g_mv_stamp;
    g_mv_cache[victim].tr = btr;
    g_mv_cache[victim].tr_n = n;
    g_mv_cache[victim].tr_t0 = t0;
    g_mv_cache[victim].tr_rate = rate;
    g_mv_cache[victim].s_first = s0;
    g_mv_cache[victim].s_mid = sm;
    g_mv_cache[victim].s_last = sl;
    g_mv_cache[victim].kind = kind;
    g_mv_cache[victim].cfg_val = *cfg;
    g_mv_cache[victim].a = a;
    g_mv_cache[victim].span = span;
    return &g_mv_cache[victim].view;
}

struct mag_geo {
    double l, r, t, b;    /* area de dibujo (px de dispositivo) */
    double a, span;       /* ventana dibujada: epoch y segundos */
    double xa, xb;        /* franja de la ventana (px) */
    int    ok;
};

static double time_at(const struct mag_geo *g, double x)
{
    const double w = g->r - g->l;

    if (w <= 1.0) return g->a;
    return g->a + (x - g->l) / w * g->span;
}

static double x_at(const struct mag_geo *g, double t)
{
    const double w = g->r - g->l;

    if (g->span <= 0.0) return g->l;
    return g->l + (t - g->a) / g->span * w;
}

/* Encuadre unico: zoom si lo hay; si no [anchor+t0-m, anchor+t1+m]. */
static void mag_geo(const BpqMagCtx *c, int w, int h, struct mag_geo *g)
{
    const double dpr = (c && c->dpr > 0.0) ? c->dpr : 1.0;
    double m = 0.0, a0, a1;

    memset(g, 0, sizeof(*g));
    g->l = bpq_mag_left_margin(dpr);
    g->r = (double)w - MAG_RIGHT * dpr;
    g->t = (MAG_TITLE + MAG_HANDLE) * dpr;
    g->b = (double)h - MAG_BOTTOM * dpr;
    if (!c || !c->magcfg || g->r - g->l < 8.0 || g->b - g->t < 8.0) return;

    if (c->view_span > 0.0) {
        a0 = c->view_t0;
        a1 = c->view_t0 + c->view_span;
    } else if (isfinite(c->t0) && isfinite(c->t1) && c->t1 > c->t0) {
        m = csnhypodbp_magview_margin(c->t0, c->t1);
        a0 = c->anchor + c->t0 - m;
        a1 = c->anchor + c->t1 + m;
    } else {
        return;
    }
    if (!isfinite(a0) || !isfinite(a1) || a1 <= a0) return;

    g->a = a0;
    g->span = a1 - a0;
    g->xa = x_at(g, c->anchor + c->t0);
    g->xb = x_at(g, c->anchor + c->t1);
    g->ok = 1;
}

static void label(cairo_t *cr, double x, double y, const char *txt, double size)
{
    cairo_set_font_size(cr, size);
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, txt);
}

double bpq_mag_left_margin(double dpr) { return MAG_LEFT * dpr; }

int bpq_mag_band_label(const BpqMagCtx *c, int i, char *out, size_t n)
{
    const char *ch;

    if (!out || n == 0) return 0;
    out[0] = '\0';
    if (!c || !c->trs || i < 0 || i >= c->ntr) return 0;
    ch = c->trs[i].chan;
    if (!ch || !ch[0]) return 0;
    snprintf(out, n, "%s", ch);
    return 1;
}

static void plot_trace(cairo_t *cr, const struct mag_geo *g,
                       const BpqMagCtx *c, const CsnhypodbpMagView *v,
                       double top, double bot)
{
    const double dpr = (c->dpr > 0.0) ? c->dpr : 1.0;
    const double mid = (top + bot) * 0.5, half = (bot - top) * 0.5;
    long i, n = v->n;
    double maxv = 0.0, gain = (c->y_gain > 0.0) ? c->y_gain : 1.0, sc;
    long first, last;
    int ncol = (int)(g->r - g->l);

    if (ncol < 1) ncol = 1;

    /* Escala: maximo |muestra| de la ventana visible (los NaN son gaps). */
    first = (long)floor((g->a - v->oldest) * v->rate);
    last = (long)ceil((g->a + g->span - v->oldest) * v->rate);
    if (first < 0) first = 0;
    if (last >= n) last = n - 1;
    for (i = first; i <= last; i++) {
        const double val = csnhypodbp_magview_at(v, i);

        if (isfinite(val) && fabs(val) > maxv) maxv = fabs(val);
    }
    if (!(maxv > 0.0)) maxv = 1.0;
    sc = (gain / maxv) * half * 0.85;

    cairo_set_source_rgb(cr, 0.05, 0.05, 0.15);
    if (csnhypodbp_view_use_polyline(g->span, ncol, v->rate)) {
        int started = 0;

        cairo_set_line_width(cr, 1.0 * dpr);
        cairo_new_path(cr);
        for (i = first; i <= last; i++) {
            const double val = csnhypodbp_magview_at(v, i);
            double x, y;

            if (!isfinite(val)) {
                started = 0;
                continue;
            }
            x = x_at(g, v->oldest + (double)i / v->rate);
            y = mid - val * sc;
            if (!started) {
                cairo_move_to(cr, x, y);
                started = 1;
            } else {
                cairo_line_to(cr, x, y);
            }
        }
        cairo_stroke(cr);
    } else {
        /* Envolvente vertical min/max por columna de pixel (spp >= 2): evita
         * dibujar >70k segmentos en Ms/Mb sin perder ningun pico. */
        const double min_half = csnhypodbp_view_min_half(sc, 0.8 * dpr);
        int col;

        cairo_new_path(cr);
        for (col = 0; col < ncol; col++) {
            const double ta = g->a + ((double)col / (double)ncol) * g->span;
            const double tb = g->a + ((double)(col + 1) / (double)ncol) * g->span;
            long ka = (long)floor((ta - v->oldest) * v->rate);
            long kb = (long)ceil((tb - v->oldest) * v->rate);
            double vmin = 0.0, vmax = 0.0, ytop, ybot;
            int any = 0;

            if (kb < 0 || ka >= n) continue;
            if (ka < 0) ka = 0;
            if (kb >= n) kb = n - 1;
            if (kb < ka) kb = ka;
            for (i = ka; i <= kb; i++) {
                const double val = csnhypodbp_magview_at(v, i);
                if (!isfinite(val)) continue;
                if (!any) {
                    vmin = vmax = val;
                    any = 1;
                } else {
                    if (val < vmin) vmin = val;
                    if (val > vmax) vmax = val;
                }
            }
            if (!any) continue;
            ytop = mid - (vmax + min_half) * sc;
            ybot = mid - (vmin - min_half) * sc;
            if (ybot <= ytop) continue;
            cairo_rectangle(cr, g->l + (double)col, ytop, 1.0, ybot - ytop);
        }
        cairo_fill(cr);
    }

    /* Linea de cero. */
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.25);
    cairo_set_line_width(cr, 1.0 * dpr);
    cairo_move_to(cr, g->l, mid);
    cairo_line_to(cr, g->r, mid);
    cairo_stroke(cr);
}

static void draw_strip(cairo_t *cr, const struct mag_geo *g,
                       const BpqMagCtx *c)
{
    const double dpr = (c->dpr > 0.0) ? c->dpr : 1.0;
    const double hy = MAG_TITLE * dpr;
    const double hh = MAG_HANDLE * dpr;
    double x0 = g->xa, x1 = g->xb;
    char txt[64];

    if (x1 < x0) { double s = x0; x0 = x1; x1 = s; }

    /* Sombra suave de la ventana sobre la traza (da contexto sin taparla). */
    if (x1 > g->l && x0 < g->r) {
        cairo_set_source_rgba(cr, 0.95, 0.72, 0.15, 0.10);
        cairo_rectangle(cr, x0 < g->l ? g->l : x0, g->t,
                        (x1 > g->r ? g->r : x1) - (x0 < g->l ? g->l : x0),
                        g->b - g->t);
        cairo_fill(cr);
    }

    /* Recortar handle, bordes, ancla y etiquetas al area de trazas [g->l, g->r]
     * para que nunca invadan el margen izquierdo de canales al hacer zoom. */
    cairo_save(cr);
    cairo_rectangle(cr, g->l, hy, g->r - g->l, g->b - hy);
    cairo_clip(cr);

    /* Handle relleno debajo del titulo: ambar (.d) o naranja (manual). */
    cairo_set_source_rgb(cr, c->touched ? 0.93 : 0.87,
                         c->touched ? 0.62 : 0.80,
                         c->touched ? 0.20 : 0.35);
    cairo_rectangle(cr, x0, hy, x1 - x0 > 0.0 ? x1 - x0 : 1.0, hh);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 0.25, 0.18, 0.05, 0.85);
    cairo_set_line_width(cr, 1.0 * dpr);
    cairo_rectangle(cr, x0 + 0.5, hy + 0.5,
                    (x1 - x0 > 1.0 ? x1 - x0 : 1.0) - 1.0,
                    hh - 1.0);
    cairo_stroke(cr);

    /* Bordes de la ventana: lineas verticales debajo del handle. */
    cairo_set_source_rgba(cr, c->touched ? 0.85 : 0.62,
                          c->touched ? 0.35 : 0.55, 0.05, 0.9);
    cairo_set_line_width(cr, 1.5 * dpr);
    cairo_move_to(cr, x0, hy + hh);
    cairo_line_to(cr, x0, g->b);
    cairo_move_to(cr, x1, hy + hh);
    cairo_line_to(cr, x1, g->b);
    cairo_stroke(cr);

    /* Ancla (la P): discontinua. */
    cairo_set_source_rgba(cr, 0.20, 0.20, 0.20, 0.55);
    cairo_set_line_width(cr, 1.0 * dpr);
    cairo_set_dash(cr, (const double[]){ 4.0 * dpr, 3.0 * dpr }, 2, 0.0);
    cairo_move_to(cr, x_at(g, c->anchor), g->t);
    cairo_line_to(cr, x_at(g, c->anchor), g->b);
    cairo_stroke(cr);
    cairo_set_dash(cr, NULL, 0, 0.0);

    /* Rotulos de los bordes sobre el handle. */
    cairo_set_source_rgb(cr, 0.15, 0.10, 0.02);
    snprintf(txt, sizeof(txt), "%+.0f", c->t0);
    label(cr, x0 + 2.0 * dpr, hy + hh - 4.0 * dpr, txt, 9.0 * dpr);
    snprintf(txt, sizeof(txt), "%+.0f", c->t1);
    label(cr, x1 - 22.0 * dpr, hy + hh - 4.0 * dpr, txt, 9.0 * dpr);
    cairo_restore(cr);
}

void bpq_mag_draw(cairo_t *cr, int w, int h, const BpqMagCtx *c)
{
    const double dpr = (c && c->dpr > 0.0) ? c->dpr : 1.0;
    struct mag_geo g;
    char txt[128];
    int ntr, i;

    if (!cr || w <= 0 || h <= 0) return;

    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);

    /* Sin P efectiva no hay ancla: una ventana desde epoch 0 solo produciria
     * "sin traza" y ocultaria el motivo real (paridad GTK). */
    if (!c || !(c->anchor > 0.0)) {
        cairo_set_source_rgb(cr, 0.96, 0.96, 0.96);
        cairo_paint(cr);
        cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
        label(cr, 8.0 * dpr, h * 0.5,
              "sin P (ni observada ni teorica): no hay ancla", 11.0 * dpr);
        return;
    }

    mag_geo(c, w, h, &g);
    if (!g.ok) {
        /* Sin geometria (sin ventana): fondo neutro, sin inventar datos. */
        cairo_set_source_rgb(cr, 0.96, 0.96, 0.96);
        cairo_paint(cr);
        return;
    }

    /* Marco. */
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.35);
    cairo_set_line_width(cr, 1.0 * dpr);
    cairo_rectangle(cr, g.l, g.t, g.r - g.l, g.b - g.t);
    cairo_stroke(cr);

    /* Titulo: estacion, magnitud y ventana. */
    {
        const char *kname = csnhypodbp_magcfg_name(c->kind);

        snprintf(txt, sizeof(txt), "%s  %s  win %+.0f..%+.0f s%s",
                 c->sta ? c->sta : "-", kname ? kname : "?", c->t0, c->t1,
                 c->touched ? " (M)" : "");
        cairo_set_source_rgb(cr, 0.10, 0.10, 0.10);
        label(cr, 4.0 * dpr, 13.0 * dpr, txt, 11.0 * dpr);
    }

    ntr = c->trs ? c->ntr : 0;
    if (ntr < 0) ntr = 0;
    if (ntr > BPQ_MAG_MAX_TRACES) ntr = BPQ_MAG_MAX_TRACES;
    if (ntr <= 0) {
        cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
        label(cr, g.l + 8.0 * dpr, (g.t + g.b) * 0.5,
              "sin canales para esa estacion (revisa StaFile)", 11.0 * dpr);
        draw_strip(cr, &g, c);
        return;
    }

    /* Una banda por canal, en el orden de las filas del picking. */
    {
        const double row_h = (g.b - g.t) / (double)ntr;

        for (i = 0; i < ntr; i++) {
            const BpqMagTrace *mt = &c->trs[i];
            const double top = g.t + i * row_h;
            const double bot = top + row_h;
            const double yc = (top + bot) * 0.5;
            const CsnhypodbpMagView *v;

            if (i > 0) {
                cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.12);
                cairo_set_line_width(cr, 1.0 * dpr);
                cairo_move_to(cr, g.l, top);
                cairo_line_to(cr, g.r, top);
                cairo_stroke(cr);
            }

            /* Rotulo en el margen: SOLO el canal, negro, negrita y 27 px. */
            {
                char ch[16];

                if (bpq_mag_band_label(c, i, ch, sizeof(ch))) {
                    cairo_text_extents_t ext;

                    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                                           CAIRO_FONT_WEIGHT_BOLD);
                    cairo_set_font_size(cr, 27.0 * dpr);
                    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
                    cairo_text_extents(cr, ch, &ext);
                    cairo_move_to(cr, 3.0 * dpr,
                                  yc - (ext.y_bearing + ext.height / 2.0));
                    cairo_show_text(cr, ch);
                }
            }

            v = magview_cached(mt ? mt->tr : NULL, c->kind, c->magcfg, g.a,
                               g.span);
            if (!v) {
                cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
                label(cr, g.l + 8.0 * dpr, yc, "sin traza", 10.0 * dpr);
                continue;
            }
            cairo_save(cr);
            cairo_rectangle(cr, g.l, top, g.r - g.l, row_h);
            cairo_clip(cr);
            plot_trace(cr, &g, c, v, top, bot);
            cairo_restore(cr);
        }
    }

    draw_strip(cr, &g, c);
}

void bpq_mag_draw_axis(cairo_t *cr, int w, int h, const BpqMagCtx *c)
{
    BpqAxisPaint p;
    const double dpr = (c && c->dpr > 0.0) ? c->dpr : 1.0;
    struct mag_geo g;

    if (!cr || w <= 0 || h <= 0) return;
    memset(&p, 0, sizeof(p));
    p.dpr = dpr;
    p.left = bpq_mag_left_margin(dpr);
    p.right = (double)w - MAG_RIGHT * dpr;

    if (c && c->anchor > 0.0) {
        /* `h*4` solo mantiene el area vertical positiva; la escala horizontal
         * sale de `w` (el margen izquierdo es el mismo del canvas). */
        mag_geo(c, w, h * 4, &g);
        if (g.ok) {
            p.t0 = g.a;
            p.span = g.span;
            p.left = g.l;
            p.right = g.r;
        }
    }
    bpq_axis_paint(cr, w, h, &p);
}

int bpq_mag_hit(const BpqMagCtx *c, int w, int h, double mx, double my,
                int *grab, double *t_at)
{
    const double dpr = (c && c->dpr > 0.0) ? c->dpr : 1.0;
    const double my_log = my / dpr;
    struct mag_geo g;
    CsnhypodbpMagGrab gr;

    if (grab) *grab = 0;
    if (t_at) *t_at = 0.0;
    if (!c || !(c->anchor > 0.0)) return 0;
    mag_geo(c, w, h, &g);
    if (!g.ok) return 0;
    gr = csnhypodbp_magmarks_grab(mx, g.xa, g.xb, 5.0 * dpr);
    if (gr == CSNHYPODBP_MAGG_NONE) return 0;
    /* Los bordes verticales se agarran en TODA la altura (es lo que anuncia
     * `bpq_mag_hover` con SizeHor). El interior solo desde el handle (debajo
     * del titulo): por fuera de el no hay accion para no mover sin querer. */
    if (gr == CSNHYPODBP_MAGG_BOTH &&
        !csnhypodbp_magmarks_handle_hit(my_log, MAG_TITLE))
        return 0;
    if (grab) *grab = (int)gr;
    if (t_at) *t_at = time_at(&g, mx);
    return 1;
}

int bpq_mag_hover(const BpqMagCtx *c, int w, int h, double mx, double my)
{
    const double dpr = (c && c->dpr > 0.0) ? c->dpr : 1.0;
    const double my_log = my / dpr;
    struct mag_geo g;
    CsnhypodbpMagGrab gr;

    if (!c || !(c->anchor > 0.0)) return BPQ_MAG_HOVER_NONE;
    mag_geo(c, w, h, &g);
    if (!g.ok) return BPQ_MAG_HOVER_NONE;
    gr = csnhypodbp_magmarks_grab(mx, g.xa, g.xb, 5.0 * dpr);
    if (gr == CSNHYPODBP_MAGG_NONE) return BPQ_MAG_HOVER_NONE;
    /* Prioridad igual a bpq_mag_hit: bordes verticales redimensionan (EDGE),
     * interior del handle mueve la franja (HANDLE). */
    if (gr == CSNHYPODBP_MAGG_T0 || gr == CSNHYPODBP_MAGG_T1)
        return BPQ_MAG_HOVER_EDGE;
    if (csnhypodbp_magmarks_handle_hit(my_log, MAG_TITLE))
        return BPQ_MAG_HOVER_HANDLE;
    return BPQ_MAG_HOVER_NONE;
}

double bpq_mag_time_at(const BpqMagCtx *c, int w, int h, double mx)
{
    struct mag_geo g;

    if (!c || !(c->anchor > 0.0)) return 0.0;
    mag_geo(c, w, h, &g);
    if (!g.ok) return 0.0;
    return time_at(&g, mx);
}

double bpq_mag_margin(double t0, double t1)
{
    return csnhypodbp_magview_margin(t0, t1);
}
