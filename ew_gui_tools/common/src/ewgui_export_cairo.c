/*
 * Exportacion pura cairo (sin GTK) a SVG/PDF/PNG/PS.
 * Ver ewgui/export_cairo.h.
 */
#include "ewgui/export_cairo.h"

#include <cairo-pdf.h>
#include <cairo-ps.h>
#include <cairo-svg.h>
#include <string.h>
#include <strings.h>

EwExportCairoFormat ewgui_export_cairo_format_from_path(const char *path)
{
    const char *dot;

    if (!path)
        return EW_EXPORT_CAIRO_UNKNOWN;
    dot = strrchr(path, '.');
    if (!dot)
        return EW_EXPORT_CAIRO_UNKNOWN;
    if (!strcasecmp(dot, ".svg")) return EW_EXPORT_CAIRO_SVG;
    if (!strcasecmp(dot, ".pdf")) return EW_EXPORT_CAIRO_PDF;
    if (!strcasecmp(dot, ".png")) return EW_EXPORT_CAIRO_PNG;
    if (!strcasecmp(dot, ".ps"))  return EW_EXPORT_CAIRO_PS;
    return EW_EXPORT_CAIRO_UNKNOWN;
}

int ewgui_export_cairo_render(EwCairoDrawFn fn, void *user_data,
                              const char *path, EwExportCairoFormat fmt,
                              int width, int height, double scale)
{
    cairo_surface_t *surface = NULL;
    cairo_t *cr;
    int ok = 0;

    if (!fn || !path || path[0] == '\0' || width <= 0 || height <= 0)
        return -1;
    if (!(scale > 0.0))
        scale = 1.0;

    switch (fmt) {
    case EW_EXPORT_CAIRO_SVG:
        surface = cairo_svg_surface_create(path, width, height);
        break;
    case EW_EXPORT_CAIRO_PDF:
        surface = cairo_pdf_surface_create(path, width, height);
        break;
    case EW_EXPORT_CAIRO_PS:
        surface = cairo_ps_surface_create(path, width, height);
        break;
    case EW_EXPORT_CAIRO_PNG:
        surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                             (int)(width  * scale + 0.5),
                                             (int)(height * scale + 0.5));
        break;
    default:
        return -1;
    }
    if (!surface)
        return -1;
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        return -1;
    }

    cr = cairo_create(surface);
    if (cairo_status(cr) != CAIRO_STATUS_SUCCESS) {
        cairo_destroy(cr);
        cairo_surface_destroy(surface);
        return -1;
    }

    if (fmt == EW_EXPORT_CAIRO_PNG && scale != 1.0)
        cairo_scale(cr, scale, scale);

    fn(cr, width, height, user_data);

    if (fmt != EW_EXPORT_CAIRO_PNG)
        cairo_show_page(cr);
    cairo_destroy(cr);

    if (fmt == EW_EXPORT_CAIRO_PNG) {
        ok = (cairo_surface_write_to_png(surface, path) == CAIRO_STATUS_SUCCESS);
    } else {
        cairo_surface_finish(surface);
        ok = (cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
    }
    cairo_surface_destroy(surface);

    return ok ? 0 : -1;
}
