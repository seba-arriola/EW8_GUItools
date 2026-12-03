#ifndef EWGUIQT_OVERLAY_DIALOG_H
#define EWGUIQT_OVERLAY_DIALOG_H

/* Dialogo compartido para activar/desactivar capas vectoriales `.lines`.
 *
 * No incluye cairo ni headers de common/: recibe una lista pura de Qt
 * (`OverlayLayerItem`) y un callback `onToggle(index, visible)`.
 */

#include <functional>

#include <QColor>
#include <QDialog>
#include <QString>
#include <QVector>

namespace ewguiqt {

struct OverlayLayerItem {
    QString name;
    QColor color;
    bool visible = true;
    QString tooltip;
};

class OverlayDialog : public QDialog
{
public:
    explicit OverlayDialog(const QVector<OverlayLayerItem> &layers,
                           const std::function<void(int index, bool visible)> &onToggle,
                           QWidget *parent = nullptr);
};

} /* namespace ewguiqt */

#endif /* EWGUIQT_OVERLAY_DIALOG_H */
