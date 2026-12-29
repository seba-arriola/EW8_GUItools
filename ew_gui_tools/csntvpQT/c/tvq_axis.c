/* Eje de tiempo UTC (paridad con csntvp_gui.c:430-447). */
#include <math.h>
#include <stdio.h>
#include <time.h>

#include <cairo.h>

#include "tvq_capi.h"
#include "tvq_internal.h"

int tvq_paint_axis(TvqCore *c, unsigned char *bgra, int pw, int ph, int stride,
                   double scale)
{
    cairo_surface_t *surf;
    cairo_t *cr;
    int w, h, area_w;
    double eff_bg[3], bg_lum;
    double t_left = 0.0, t_right = 0.0;
    time_t tr, tl, tc;
    char sl[32], sc[32], sr[32];
    struct tm tmv;

    if (!c || !bgra || pw <= 0 || ph <= 0)
        return 0;
    if (scale <= 0.0)
        scale = 1.0;

    w = (int)((double)pw / scale + 0.5);
    h = (int)((double)ph / scale + 0.5);
    if (w <= 0 || h <= 0)
        return 0;

    surf = cairo_image_surface_create_for_data(bgra, CAIRO_FORMAT_ARGB32, pw, ph,
                                               stride);
    cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);

    tvq_core_get_effective_colour(c, TVQ_COLOUR_BG, eff_bg);
    bg_lum = 0.299 * eff_bg[0] + 0.587 * eff_bg[1] + 0.114 * eff_bg[2];

    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    if (c->dark_mode && eff_bg[0] < 0.15 && eff_bg[1] < 0.15 && eff_bg[2] < 0.15)
        cairo_set_source_rgb(cr, 0.17, 0.17, 0.17);
    else if (bg_lum <= 0.5)
        cairo_set_source_rgb(cr, fmin(1.0, eff_bg[0] + 0.05),
                             fmin(1.0, eff_bg[1] + 0.05),
                             fmin(1.0, eff_bg[2] + 0.05));
    else
        cairo_set_source_rgb(cr, eff_bg[0], eff_bg[1], eff_bg[2]);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    if (bg_lum <= 0.5)
        cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
    else
        cairo_set_source_rgb(cr, 0.7, 0.7, 0.7);
    cairo_set_line_width(cr, 2.0);
    cairo_move_to(cr, 0, 0);
    cairo_line_to(cr, w, 0);
    cairo_stroke(cr);

    area_w = w - TVQ_PANEL_WIDTH;
    tvq_core_view_range(c, &t_left, &t_right);
    if (t_right > 0.0) {
        tr = (time_t)llround(t_right);
        tl = (time_t)llround(t_left);
        tc = (time_t)llround(0.5 * (t_left + t_right));

        gmtime_r(&tl, &tmv);
        strftime(sl, sizeof sl, "%H:%M:%S", &tmv);
        gmtime_r(&tc, &tmv);
        strftime(sc, sizeof sc, "%H:%M:%S", &tmv);
        gmtime_r(&tr, &tmv);
        strftime(sr, sizeof sr, "%H:%M:%S UTC", &tmv);

        if (bg_lum <= 0.5)
            cairo_set_source_rgb(cr, 0.90, 0.90, 0.90);
        else
            cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
        cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_BOLD);
        if (c->stale) {
            cairo_set_font_size(cr, 10);
            cairo_move_to(cr, 10, h - 5);
            cairo_show_text(cr, "UTC TIME");
        } else {
            cairo_set_font_size(cr, 13);
            cairo_move_to(cr, 10, h - 10);
            cairo_show_text(cr, "UTC TIME");
        }
        cairo_set_font_size(cr, 13);
        if (area_w >= 180) {
            cairo_move_to(cr, TVQ_PANEL_WIDTH + 10, h - 10);
            cairo_show_text(cr, sl);
        }
        if (area_w >= 280) {
            cairo_move_to(cr, TVQ_PANEL_WIDTH + area_w / 2 - 30, h - 10);
            cairo_show_text(cr, sc);
        }
        if (w >= TVQ_PANEL_WIDTH + 115) {
            cairo_move_to(cr, w - 110, h - 10);
            cairo_show_text(cr, sr);
        }
    }

    if (c->stale) {
        if (bg_lum <= 0.5)
            cairo_set_source_rgb(cr, 1.0, 0.45, 0.45);
        else
            cairo_set_source_rgb(cr, 1.0, 0.0, 0.0);
        cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 10);
        cairo_move_to(cr, 10, 12);
        cairo_show_text(cr, "STALE DATA");
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    return 1;
}
