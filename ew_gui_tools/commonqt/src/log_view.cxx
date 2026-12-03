/* Ver include/ewguiqt/log_view.h. */
#include "ewguiqt/log_view.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QScrollBar>
#include <QTextCursor>

namespace ewguiqt {

LogView::LogView(QWidget *parent) : QPlainTextEdit(parent)
{
    setReadOnly(true);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    setUndoRedoEnabled(false);
}

bool LogView::loadPath(const QString &path)
{
    const QFileInfo fi(path);
    const qint64 size = fi.exists() ? fi.size() : -1;
    const qint64 mtime = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : -1;

    if (fi.exists() && path == m_lastPath &&
        size == m_lastSize && mtime == m_lastMtimeMs)
        return true;

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        m_lastPath.clear();
        m_lastSize = -1;
        m_lastMtimeMs = -1;
        clear();
        return false;
    }

    const qint64 fsize = f.size();
    const qint64 start = fsize > m_tail ? fsize - m_tail : 0;
    if (!f.seek(start)) {
        m_lastPath.clear();
        m_lastSize = -1;
        m_lastMtimeMs = -1;
        clear();
        return false;
    }
    QByteArray buf = f.readAll();

    /* Empezar en borde de linea: si se recorto el principio, la primera linea
     * esta partida y se descarta entera (igual que tail_file() del GTK). */
    if (start > 0) {
        const int nl = buf.indexOf('\n');
        buf = nl < 0 ? QByteArray() : buf.mid(nl + 1);
    }

    QScrollBar *vs = verticalScrollBar();
    const int prevVal = vs ? vs->value() : 0;
    const bool atBottom = !vs || (prevVal >= vs->maximum() - 2);

    setPlainText(QString::fromUtf8(buf));
    if (atBottom) {
        moveCursor(QTextCursor::End);
        if (vs) vs->setValue(vs->maximum());
    } else if (vs) {
        vs->setValue(qMin(prevVal, vs->maximum()));
    }

    m_lastPath = path;
    m_lastSize = size >= 0 ? size : fsize;
    m_lastMtimeMs = mtime;
    return true;
}

void LogView::setStatus(const QString &message)
{
    m_lastPath.clear();
    m_lastSize = -1;
    m_lastMtimeMs = -1;
    setPlainText(message);
}

} /* namespace ewguiqt */
