#ifndef EWGUIQT_EXPORT_DIALOG_H
#define EWGUIQT_EXPORT_DIALOG_H

/* Dialogo compartido para elegir archivo y formato de exportacion
 * (PNG/SVG/PDF o solo PNG). Usa `selectedFilter` para que si el usuario omite
 * la extension, se respete el filtro seleccionado.
 */

#include <QString>

class QWidget;

namespace ewguiqt {

enum class ExportFormat {
    Png = 0,
    Svg,
    Pdf,
};

struct ExportChoice {
    QString path;
    ExportFormat format = ExportFormat::Png;
};

/* Resuelve formato y extension sobre la ruta devuelta por QFileDialog
 * (funcion pura testeable sin dialogo). */
ExportChoice resolveExportChoice(const QString &path,
                                 const QString &selectedFilter,
                                 bool vectorFormats = true);

ExportChoice pickExportPath(QWidget *parent,
                            const QString &defaultName = QString(),
                            bool vectorFormats = true);

} /* namespace ewguiqt */

#endif /* EWGUIQT_EXPORT_DIALOG_H */
