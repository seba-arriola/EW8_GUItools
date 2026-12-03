#include "ewguiqt/export_dialog.h"

#include <QFileDialog>

namespace ewguiqt {

ExportChoice pickExportPath(QWidget *parent, const QString &defaultName,
                            bool vectorFormats)
{
    ExportChoice out;
    const QString filters = vectorFormats
        ? QStringLiteral("PNG (*.png);;SVG (*.svg);;PDF (*.pdf)")
        : QStringLiteral("Images (*.png)");

    QString selectedFilter;
    QString path = QFileDialog::getSaveFileName(
        parent, QStringLiteral("Export view"), defaultName,
        filters, &selectedFilter);
    if (path.isEmpty())
        return out;

    if (path.endsWith(QStringLiteral(".svg"), Qt::CaseInsensitive)) {
        out.format = ExportFormat::Svg;
    } else if (path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) {
        out.format = ExportFormat::Pdf;
    } else if (path.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive)) {
        out.format = ExportFormat::Png;
    } else if (vectorFormats && selectedFilter.startsWith(QStringLiteral("SVG"))) {
        out.format = ExportFormat::Svg;
        path += QStringLiteral(".svg");
    } else if (vectorFormats && selectedFilter.startsWith(QStringLiteral("PDF"))) {
        out.format = ExportFormat::Pdf;
        path += QStringLiteral(".pdf");
    } else {
        out.format = ExportFormat::Png;
        if (!path.contains(QLatin1Char('.')))
            path += QStringLiteral(".png");
    }

    out.path = path;
    return out;
}

} /* namespace ewguiqt */
