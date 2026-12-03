#ifndef EWGUI_EXPORT_CAIRO_H
#define EWGUI_EXPORT_CAIRO_H

#include <cairo.h>

/*
 * Exportacion pura cairo (sin GTK) a SVG/PDF/PNG/PS reutilizando un callback
 * de dibujo. Pensada para ser compartida por common/ (GTK4) y los modulos
 * Qt6 (capas C puras).
 */

typedef enum {
    EW_EXPORT_CAIRO_SVG = 0,
    EW_EXPORT_CAIRO_PDF,
    EW_EXPORT_CAIRO_PNG,
    EW_EXPORT_CAIRO_PS,
    EW_EXPORT_CAIRO_UNKNOWN = -1
} EwExportCairoFormat;

typedef void (*EwCairoDrawFn)(cairo_t *cr, int width, int height,
                              void *user_data);

EwExportCairoFormat ewgui_export_cairo_format_from_path(const char *path);

int ewgui_export_cairo_render(EwCairoDrawFn fn, void *user_data,
                              const char *path, EwExportCairoFormat fmt,
                              int width, int height, double scale);

#endif /* EWGUI_EXPORT_CAIRO_H */
