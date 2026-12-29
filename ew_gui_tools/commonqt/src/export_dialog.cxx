#include "ewguiqt/export_dialog.h"

#include <QFileDialog>
#include <QFileInfo>

namespace ewguiqt {

ExportChoice resolveExportChoice(const QString &rawPath,
                                 const QString &selectedFilter,
                                 bool vectorFormats)
{
    ExportChoice out;
    QString path = rawPath;
    if (path.isEmpty())
        return out;

    const QString fileName = QFileInfo(path).fileName();

    if (vectorFormats && path.endsWith(QStringLiteral(".svg"), Qt::CaseInsensitive)) {
        out.format = ExportFormat::Svg;
    } else if (vectorFormats && path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive)) {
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
        if (!vectorFormats || !fileName.contains(QLatin1Char('.')))
            path += QStringLiteral(".png");
    }

    out.path = path;
    return out;
}

ExportChoice pickExportPath(QWidget *parent, const QString &defaultName,
                            bool vectorFormats)
{
    const QString filters = vectorFormats
        ? QStringLiteral("PNG (*.png);;SVG (*.svg);;PDF (*.pdf)")
        : QStringLiteral("Images (*.png)");

    QString selectedFilter;
    if (vectorFormats) {
        if (defaultName.endsWith(QStringLiteral(".svg"), Qt::CaseInsensitive))
            selectedFilter = QStringLiteral("SVG (*.svg)");
        else if (defaultName.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive))
            selectedFilter = QStringLiteral("PDF (*.pdf)");
        else
            selectedFilter = QStringLiteral("PNG (*.png)");
    } else {
        selectedFilter = QStringLiteral("Images (*.png)");
    }

    const QString path = QFileDialog::getSaveFileName(
        parent, QStringLiteral("Export view"), defaultName,
        filters, &selectedFilter);
    return resolveExportChoice(path, selectedFilter, vectorFormats);
}

} /* namespace ewguiqt */
