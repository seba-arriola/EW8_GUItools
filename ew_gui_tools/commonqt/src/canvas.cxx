/* Ver include/ewguiqt/canvas.h.
 *
 * Port de bpq_canvas_widget.cxx sin el `BpqScene`: aqui el dibujo es un
 * std::function que recibe el buffer. El QImage se reserva por tamano de
 * dispositivo y se reutiliza entre paints; solo cambia de tamano al
 * redimensionar (o en el primer paint), nunca en medio de un paint.
 */
#include "ewguiqt/canvas.h"

#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace ewguiqt {

CanvasWidget::CanvasWidget(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(m_minW, m_minH);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setFocusPolicy(Qt::StrongFocus);
    /* Sin boton tambien llegan los moves: la guia vertical del picking sigue
     * al puntero. Los modulos que no conectan `hovered` no cambian. */
    setMouseTracking(true);
}

CanvasWidget::~CanvasWidget() = default;

void CanvasWidget::setPaintFn(PaintFn fn)
{
    m_fn = std::move(fn);
    requestRepaint();
}

void CanvasWidget::setMinSizeHint(int width, int height)
{
    m_minW = std::max(1, width);
    m_minH = std::max(1, height);
    setMinimumSize(m_minW, m_minH);
}

void CanvasWidget::requestRepaint()
{
    update();
}

void CanvasWidget::setClickSlop(int px)
{
    /* Un slop 0 haria imposible el clic (cualquier temblor lo convierte en
     * arrastre): el piso es el default historico. */
    m_clickSlop = (px > 0) ? px : 2;
}

void CanvasWidget::ensureImage(const QSize &pixels, qreal dpr)
{
    if (m_img.width() != pixels.width() || m_img.height() != pixels.height()) {
        m_img = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
        m_allocs++;
    }
    if (!qFuzzyCompare(m_img.devicePixelRatio(), dpr))
        m_img.setDevicePixelRatio(dpr);
}

QImage CanvasWidget::grabImage() const
{
    CanvasWidget *self = const_cast<CanvasWidget *>(this);
    const qreal dpr = self->devicePixelRatioF();
    const QSize px(std::max(1, qRound(self->width() * dpr)),
                   std::max(1, qRound(self->height() * dpr)));
    self->ensureImage(px, dpr);
    if (self->m_img.isNull())
        return QImage();
    self->m_img.fill(self->palette().color(QPalette::Window));
    if (self->m_fn)
        self->m_fn(self->m_img.bits(), px.width(), px.height(), self->m_img.bytesPerLine());
    self->m_paints++;
    return self->m_img.copy();
}

QSize CanvasWidget::sizeHint() const
{
    return QSize(480, 320);
}

QSize CanvasWidget::minimumSizeHint() const
{
    return QSize(m_minW, m_minH);
}

void CanvasWidget::resizeEvent(QResizeEvent *ev)
{
    const qreal dpr = devicePixelRatioF();
    ensureImage(QSize(std::max(1, qRound(ev->size().width() * dpr)),
                      std::max(1, qRound(ev->size().height() * dpr))),
                dpr);
    QWidget::resizeEvent(ev);
}

void CanvasWidget::paintEvent(QPaintEvent *)
{
    const qreal dpr = devicePixelRatioF();
    const QSize px(std::max(1, qRound(width() * dpr)),
                   std::max(1, qRound(height() * dpr)));
    ensureImage(px, dpr);
    if (m_img.isNull())
        return;

    m_img.fill(palette().color(QPalette::Window));
    if (m_fn)
        m_fn(m_img.bits(), px.width(), px.height(), m_img.bytesPerLine());
    m_paints++;

    QPainter p(this);
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.drawImage(QPoint(0, 0), m_img);
}

void CanvasWidget::mousePressEvent(QMouseEvent *ev)
{
    if (ev->button() == Qt::LeftButton) {
        m_pressed = true;
        m_moved = false;
        m_last = ev->position();
        emit pressed(m_last.x(), m_last.y());
        ev->accept();
        return;
    }
    if (ev->button() == Qt::RightButton) {
        m_rpressed = true;
        ev->accept();
        return;
    }
    QWidget::mousePressEvent(ev);
}

void CanvasWidget::mouseMoveEvent(QMouseEvent *ev)
{
    const QPointF p = ev->position();
    emit hovered(p.x(), p.y());
    if (m_pressed) {
        if (!(ev->buttons() & Qt::LeftButton)) {
            m_pressed = false;
            m_moved = false;
            QWidget::mouseMoveEvent(ev);
            return;
        }
        const QPointF d = p - m_last;
        if (d.manhattanLength() > double(m_clickSlop))
            m_moved = true;
        if (m_moved) {
            emit dragged(d.x(), d.y());
            m_last = p;
            ev->accept();
            return;
        }
    }
    QWidget::mouseMoveEvent(ev);
}

void CanvasWidget::mouseReleaseEvent(QMouseEvent *ev)
{
    if (ev->button() == Qt::LeftButton && m_pressed) {
        m_pressed = false;
        if (!m_moved) {
            const QPointF p = ev->position();
            emit clicked(p.x(), p.y());
        }
        emit released();
        ev->accept();
        return;
    }
    if (ev->button() == Qt::RightButton && m_rpressed) {
        const QPointF p = ev->position();
        m_rpressed = false;
        emit rightClicked(p.x(), p.y());
        ev->accept();
        return;
    }
    QWidget::mouseReleaseEvent(ev);
}

void CanvasWidget::leaveEvent(QEvent *ev)
{
    emit left();
    QWidget::leaveEvent(ev);
}

void CanvasWidget::wheelEvent(QWheelEvent *ev)
{
    const int dy = ev->angleDelta().y();
    if (dy != 0) {
        const QPointF p = ev->position();
        const double factor = std::pow(1.2, double(dy) / 120.0);
        emit zoomed(factor, p.x(), p.y());
        ev->accept();
        return;
    }
    QWidget::wheelEvent(ev);
}

} /* namespace ewguiqt */
