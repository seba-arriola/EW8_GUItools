/* Lienzo de trazas: cairo -> BGRA (sin GTK ni Qt).
 *
 * Desvio CONSCIENTE del GTK (csntvp_gui.c:333-428): el lienzo es del tamano del
 * viewport y se pinta desplazado `scroll_y`, en vez de crear un canvas de
 * n_estaciones * alto_pista (141 pistas x 66 px = 9300 px de alto, 44 MB de
 * BGRA re-pintados a ~2 Hz). El resultado visual es el mismo y el coste es el
 * del viewport.
 */
#include <math.h>
#include <stdio.h>

#include <cairo.h>

#include "tvq_capi.h"
#include "tvq_internal.h"

int tvq_core_track_height(const TvqCore *c, int viewport_h)
{
    int sps;
    int th;

    if (!c)
        return 2;

    sps = c->stations_per_screen;
    if (sps < 1)
        sps = 1;
    if (viewport_h <= 0)
        viewport_h = 600;

    th = viewport_h / sps;
    if (th < 2)
        th = 2;
    return th;
}

int tvq_core_canvas_height(const TvqCore *c, int viewport_h)
{
    int n_vis;

    if (!c)
        return 0;
    n_vis = tvq_visible_stations(c, NULL, 0);
    return n_vis * tvq_core_track_height(c, viewport_h);
}

int tvq_core_hit(TvqCore *c, double x, double y, int w, int h, int scroll_y,
                 int *row, double *t)
{
    int th, area_w, n_vis;
    int vis_rows[TVQ_MAX_STATIONS];
    int v_idx;
    double y_canvas;
    double t_left = 0.0, t_right = 0.0;
    double window_secs;

    if (!c)
        return 0;
    if (x <= (double)TVQ_PANEL_WIDTH || x >= (double)w)
        return 0;
    if (y < 0.0 || y >= (double)h)
        return 0;

    area_w = w - TVQ_PANEL_WIDTH;
    if (area_w <= 0)
        return 0;

    n_vis = tvq_visible_stations(c, vis_rows, TVQ_MAX_STATIONS);
    if (n_vis <= 0)
        return 0;

    th = tvq_core_track_height(c, h);
    y_canvas = y + (double)scroll_y;
    v_idx = (int)(y_canvas / (double)th);
    if (v_idx < 0 || v_idx >= n_vis)
        return 0;

    tvq_core_view_range(c, &t_left, &t_right);
    window_secs = (double)c->time_window_min * 60.0;

    if (row)
        *row = vis_rows[v_idx];
    if (t)
        *t = t_left + ((x - (double)TVQ_PANEL_WIDTH) / (double)area_w) * window_secs;
    return 1;
}

int tvq_paint_traces(TvqCore *c, unsigned char *bgra, int pw, int ph, int stride,
                     double scale, int scroll_y)
{
    cairo_surface_t *surf;
    cairo_t *cr;
    double eff_bg[3], eff_fg[3], eff_sep[3], eff_wave[3];
    double bg_lum;
    int vis_rows[TVQ_MAX_STATIONS];
    int n_vis;
    int w, h, area_w, th;
    double t_left = 0.0, t_right = 0.0, window_secs, font;

    if (!c || !bgra || pw <= 0 || ph <= 0)
        return 0;
    if (scale <= 0.0)
        scale = 1.0;

    w = (int)((double)pw / scale + 0.5);
    h = (int)((double)ph / scale + 0.5);
    if (w <= 0 || h <= 0)
        return 0;

    c->view_w = w;
    c->view_h = h;
    c->view_scale = scale;

    surf = cairo_image_surface_create_for_data(bgra, CAIRO_FORMAT_ARGB32, pw, ph,
                                               stride);
    cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);

    tvq_core_get_effective_colour(c, TVQ_COLOUR_BG, eff_bg);
    tvq_core_get_effective_colour(c, TVQ_COLOUR_FONT, eff_fg);
    tvq_core_get_effective_colour(c, TVQ_COLOUR_SEP, eff_sep);
    tvq_core_get_effective_colour(c, TVQ_COLOUR_WAVE, eff_wave);
    bg_lum = 0.299 * eff_bg[0] + 0.587 * eff_bg[1] + 0.114 * eff_bg[2];

    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgb(cr, eff_bg[0], eff_bg[1], eff_bg[2]);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    /* Panel izquierdo (STA CHAN NET): acompana la luminancia de eff_bg para no
     * perder contraste con fondos personalizados oscuros, dando 0.96 exacto en
     * el blanco por defecto y 0.15 en Dark mode. */
    if (bg_lum > 0.5) {
        cairo_set_source_rgb(cr, eff_bg[0] * 0.96, eff_bg[1] * 0.96,
                             eff_bg[2] * 0.96);
    } else {
        cairo_set_source_rgb(cr, fmin(1.0, eff_bg[0] + 0.03),
                             fmin(1.0, eff_bg[1] + 0.03),
                             fmin(1.0, eff_bg[2] + 0.03));
    }
    cairo_rectangle(cr, 0, 0, TVQ_PANEL_WIDTH, h);
    cairo_fill(cr);

    area_w = w - TVQ_PANEL_WIDTH;
    if (area_w <= 0) {
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        return 1;
    }

    {
        int env_w = tvq_env_width(c);

        tvq_env_update(c, env_w, 0);
    }

    n_vis = tvq_visible_stations(c, vis_rows, TVQ_MAX_STATIONS);
    th = tvq_core_track_height(c, h);
    tvq_core_view_range(c, &t_left, &t_right);
    window_secs = (double)c->time_window_min * 60.0;

    font = (double)th * 0.7;
    if (font > 12.0)
        font = 12.0;
    if (font < 4.0)
        font = 4.0;

    if (n_vis <= 0) {
        const char *empty_msg = c->hide_empty && c->n_sta > 0
            ? "No stations with data yet (Display -> Hide stations without data)"
            : "No stations in view (Display -> Reload station list)";
        cairo_text_extents_t mext;

        if (bg_lum > 0.5)
            cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
        else
            cairo_set_source_rgb(cr, 0.65, 0.65, 0.65);
        cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 12.0);
        cairo_text_extents(cr, empty_msg, &mext);
        cairo_move_to(cr,
                      TVQ_PANEL_WIDTH + fmax(12.0, ((double)area_w - mext.width) * 0.5),
                      (double)h * 0.5);
        cairo_show_text(cr, empty_msg);
    }

    for (int v = 0; v < n_vis; v++) {
        TvqStation *s = &c->sta[vis_rows[v]];
        double y_top = (double)v * (double)th - (double)scroll_y;
        double y_center = y_top + (double)th / 2.0;
        char comp_net[48];

        if (y_top + (double)th <= 0.0)
            continue;
        if (y_top >= (double)h)
            break;

        /* etiqueta: STA (negrita) + CHAN NET, auto-ajustada a TVQ_PANEL_WIDTH */
        snprintf(comp_net, sizeof comp_net, "%s %s", s->chan, s->net);
        cairo_save(cr);
        cairo_rectangle(cr, 0.0, y_top, (double)TVQ_PANEL_WIDTH - 2.0, (double)th);
        cairo_clip(cr);
        cairo_set_source_rgb(cr, eff_fg[0], eff_fg[1], eff_fg[2]);
        {
            double fit_font = font;
            cairo_text_extents_t ext_sta, ext_cn;

            cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL,
                                   CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, fit_font);
            cairo_text_extents(cr, s->sta, &ext_sta);

            cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL,
                                   CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, fit_font);
            cairo_text_extents(cr, comp_net, &ext_cn);

            {
                double avail_txt = (double)TVQ_PANEL_WIDTH - 11.0;
                double need_txt  = ext_sta.x_advance + ext_cn.x_advance;
                if (need_txt > avail_txt && need_txt > 1.0) {
                    fit_font *= avail_txt / need_txt;
                    if (fit_font < 4.0)
                        fit_font = 4.0;
                }
            }

            cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL,
                                   CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, fit_font);
            cairo_text_extents(cr, s->sta, &ext_sta);
            cairo_move_to(cr, 4.0, y_center + fit_font * 0.35);
            cairo_show_text(cr, s->sta);

            cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL,
                                   CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, fit_font);
            cairo_move_to(cr, 4.0 + ext_sta.x_advance + 4.0,
                          y_center + fit_font * 0.35);
            cairo_show_text(cr, comp_net);
        }
        cairo_restore(cr);

        /* separador */
        cairo_set_source_rgb(cr, eff_sep[0], eff_sep[1], eff_sep[2]);
        cairo_set_line_width(cr, 1.0);
        cairo_move_to(cr, TVQ_PANEL_WIDTH, y_top);
        cairo_line_to(cr, w, y_top);
        cairo_stroke(cr);

        /* envolvente cacheada */
        {
            int env_w = tvq_env_width(c);
            double col_w = 1.0 / scale;

            if (s->cache.env_valid && s->cache.env_width >= env_w &&
                s->cache.env_found_first) {
                double max_abs = s->cache.env_max_abs;
                double auto_scale;

                if (max_abs < 1.0)
                    max_abs = 1.0;
                auto_scale = ((double)th * 0.425) / max_abs;
                auto_scale *= c->zoom;

                cairo_save(cr);
                cairo_rectangle(cr, TVQ_PANEL_WIDTH, y_top, area_w, th);
                cairo_clip(cr);
                cairo_set_source_rgb(cr, eff_wave[0], eff_wave[1], eff_wave[2]);
                cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);

                for (int px = 0; px < env_w; px++) {
                    double s_max, s_min;

                    if (!s->cache.env_has[px])
                        continue;
                    s_max = s->cache.env_max[px] * auto_scale;
                    s_min = s->cache.env_min[px] * auto_scale;
                    if (s_max - s_min < 2.0) {
                        double avg = (s_max + s_min) / 2.0;

                        s_max = avg + 1.0;
                        s_min = avg - 1.0;
                    }
                    cairo_rectangle(cr, TVQ_PANEL_WIDTH + (double)px * col_w,
                                    y_center - s_max, col_w, s_max - s_min);
                }
                cairo_fill(cr);
                cairo_restore(cr);
            }
        }

        /* picadas con halo de fondo legible y anti-solape de etiquetas */
        cairo_save(cr);
        cairo_rectangle(cr, TVQ_PANEL_WIDTH, y_top, area_w, th);
        cairo_clip(cr);
        cairo_set_line_width(cr, 2.0);
        cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, font);
        {
            double lane_right[2] = { -1e9, -1e9 };

            for (int k = 0; k < TVQ_MAX_PICKS_PER_STA; k++) {
                const TvqPick *p = &s->picks[k];
                double x_pos, y_lbl;
                double pc[3];
                cairo_text_extents_t pext;
                int lane = 0;

                if (p->in_use <= 0 || p->t <= 0.0)
                    continue;
                if (p->t < t_left || p->t > t_right + TVQ_LOOKAHEAD_SECS)
                    continue;

                x_pos = TVQ_PANEL_WIDTH +
                        ((p->t - t_left) / window_secs * (double)area_w);
                if (x_pos <= (double)TVQ_PANEL_WIDTH || x_pos >= (double)w)
                    continue;

                tvq_core_get_effective_colour(
                    c, (p->phase == 'S') ? TVQ_COLOUR_S : TVQ_COLOUR_P, pc);

                cairo_set_source_rgb(cr, pc[0], pc[1], pc[2]);
                cairo_move_to(cr, x_pos, y_top);
                cairo_line_to(cr, x_pos, y_top + (double)th);
                cairo_stroke(cr);

                cairo_text_extents(cr, p->label, &pext);
                if (x_pos + 3.0 < lane_right[0] &&
                    (double)th >= 2.0 * (font + 4.0) &&
                    x_pos + 3.0 >= lane_right[1]) {
                    lane = 1;
                }
                y_lbl = y_top + font + 2.0 + (double)lane * (font + 3.0);
                lane_right[lane] = x_pos + 4.0 + pext.x_advance + 3.0;

                /* Pastilla semitransparente para leer S(A) negra sobre traza negra */
                cairo_set_source_rgba(cr, eff_bg[0], eff_bg[1], eff_bg[2], 0.82);
                cairo_rectangle(cr, x_pos + 2.5, y_lbl - font,
                                pext.x_advance + 3.0, font + 2.5);
                cairo_fill(cr);

                cairo_set_source_rgb(cr, pc[0], pc[1], pc[2]);
                cairo_move_to(cr, x_pos + 4.0, y_lbl);
                cairo_show_text(cr, p->label);
            }
        }
        cairo_restore(cr);
    }

    /* Guia vertical del puntero (solo con fase armada) */
    if (c->pick_phase != '\0' && c->guide_valid &&
        c->guide_x > (double)TVQ_PANEL_WIDTH && c->guide_x < (double)w) {
        const double dash[2] = { 2.0, 4.0 };

        if (bg_lum <= 0.5)
            cairo_set_source_rgb(cr, 0.65, 0.70, 0.85);
        else
            cairo_set_source_rgb(cr, 0.35, 0.35, 0.45);
        cairo_set_line_width(cr, 1.0);
        cairo_set_dash(cr, dash, 2, 0.0);
        cairo_move_to(cr, c->guide_x, 0.0);
        cairo_line_to(cr, c->guide_x, (double)h);
        cairo_stroke(cr);
        cairo_set_dash(cr, NULL, 0, 0.0);
    }

    /* borde del panel */
    if (bg_lum <= 0.5)
        cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
    else
        cairo_set_source_rgb(cr, 0.7, 0.7, 0.7);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, TVQ_PANEL_WIDTH, 0);
    cairo_line_to(cr, TVQ_PANEL_WIDTH, h);
    cairo_stroke(cr);

    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    return 1;
}
