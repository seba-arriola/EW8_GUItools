#include "ewguiqt/overlay_dialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPixmap>
#include <QScrollArea>
#include <QVBoxLayout>

namespace ewguiqt {

OverlayDialog::OverlayDialog(const QVector<OverlayLayerItem> &layers,
                             const std::function<void(int index, bool visible)> &onToggle,
                             QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Overlay layers"));

    auto *outer = new QVBoxLayout(this);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto *body = new QWidget(scroll);
    auto *v = new QVBoxLayout(body);
    v->setContentsMargins(0, 0, 0, 0);

    if (layers.isEmpty()) {
        v->addWidget(new QLabel(QStringLiteral("(sin capas .lines)"), body));
    } else {
        for (int i = 0; i < layers.size(); ++i) {
            const OverlayLayerItem &li = layers.at(i);

            auto *row = new QHBoxLayout;
            auto *swatch = new QLabel(body);
            QPixmap pm(14, 14);
            pm.fill(li.color);
            swatch->setPixmap(pm);
            row->addWidget(swatch);

            auto *cb = new QCheckBox(li.name, body);
            cb->setChecked(li.visible);
            if (!li.tooltip.isEmpty())
                cb->setToolTip(li.tooltip);
            connect(cb, &QCheckBox::toggled, this, [onToggle, i](bool on) {
                if (onToggle)
                    onToggle(i, on);
            });
            row->addWidget(cb, 1);
            v->addLayout(row);
        }
    }
    v->addStretch(1);

    scroll->setWidget(body);
    outer->addWidget(scroll, 1);

    auto *bb = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    outer->addWidget(bb);

    resize(320, 240);
}

} /* namespace ewguiqt */
