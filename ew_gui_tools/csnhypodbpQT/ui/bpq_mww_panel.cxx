/*
 * bpq_mww_panel.cxx - Panel `Mww` (fase 6.3). Ver bpq_mww_panel.h.
 */
#include "bpq_mww_panel.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSplitter>
#include <QTextCursor>
#include <QTimer>
#include <QVBoxLayout>

#include "bpq_canvas_widget.h"
#include "ewguiqt/theme.h"

BpqMwwPanel::BpqMwwPanel(QWidget *parent) : QWidget(parent)
{
    QVBoxLayout *v = new QVBoxLayout(this);
    v->setContentsMargins(2, 2, 2, 2);
    v->setSpacing(3);

    m_status = new QLabel(QStringLiteral("Selecciona una solucion para calcular Mww"),
                          this);
    m_status->setObjectName("mww_status");
    m_status->setWordWrap(true);
    v->addWidget(m_status);

    /* Izquierda: formulario de parametros y botones al pie. Derecha: dos
     * paneles verticales (resultado de la fase W y salida completa del motor). */
    QSplitter *sh = new QSplitter(Qt::Horizontal, this);
    sh->setObjectName("split_mww");

    {
        QWidget *left = new QWidget(sh);
        QVBoxLayout *lv = new QVBoxLayout(left);
        lv->setContentsMargins(0, 0, 0, 0);
        lv->setSpacing(3);

        /* Formulario: SOLO los campos editables llevan caja de texto. Los fijos
         * y los derivados de la magnitud son etiquetas, asi se ve de un golpe
         * que se puede cambiar antes de ejecutar y que no. */
        m_paramsScroll = new QScrollArea(left);
        m_paramsScroll->setObjectName("mww_params_scroll");
        m_paramsScroll->setWidgetResizable(true);
        m_paramsScroll->setFrameShape(QFrame::NoFrame);
        m_paramsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        m_paramsScroll->setMinimumHeight(150);

        m_paramsBody = new QWidget(m_paramsScroll);
        m_paramsBody->setObjectName("mww_params_body");

        m_paramsForm = new QFormLayout(m_paramsBody);
        m_paramsForm->setObjectName("mww_params_form");
        m_paramsForm->setContentsMargins(2, 2, 2, 2);
        m_paramsForm->setHorizontalSpacing(8);
        m_paramsForm->setVerticalSpacing(2);
        m_paramsForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        m_paramsForm->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
        m_paramsForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        m_paramsScroll->setWidget(m_paramsBody);
        lv->addWidget(m_paramsScroll, 1);

        QLabel *hint = new QLabel(
            QStringLiteral("Solo las cajas de texto son editables (Enter o "
                           "salir del campo las aplica); el resto es fijo. Los "
                           "derivados siguen a la magnitud semilla."),
            left);
        hint->setObjectName("mww_hint");
        hint->setWordWrap(true);
        lv->addWidget(hint, 0);

        QHBoxLayout *bh = new QHBoxLayout;
        bh->setContentsMargins(0, 0, 0, 0);
        m_calc = new QPushButton(QStringLiteral("Calculate"), left);
        m_cancel = new QPushButton(QStringLiteral("Cancel"), left);
        m_calc->setObjectName("mww_calculate");
        m_cancel->setObjectName("mww_cancel");
        m_cancel->setEnabled(false);
        connect(m_calc, &QPushButton::clicked, this,
                &BpqMwwPanel::calculateRequested);
        connect(m_cancel, &QPushButton::clicked, this,
                &BpqMwwPanel::cancelRequested);
        bh->addStretch(1);
        bh->addWidget(m_calc);
        bh->addWidget(m_cancel);
        lv->addLayout(bh, 0);
        left->setMinimumWidth(360);   /* nombre + valor de t0 sin scroll H */
        sh->addWidget(left);
    }
    {
        QWidget *right = new QWidget(sh);
        QVBoxLayout *rv = new QVBoxLayout(right);
        rv->setContentsMargins(0, 0, 0, 0);
        rv->setSpacing(3);

        QSplitter *res = new QSplitter(Qt::Vertical, right);
        res->setObjectName("split_mww_result");

        m_resultPanel = new QGroupBox(QStringLiteral("Resultado de la fase W"), res);
        m_resultPanel->setObjectName("mww_result_panel");
        m_resultPanel->setMinimumHeight(BPQ_MWW_ROW_H);
        {
            QHBoxLayout *th = new QHBoxLayout(m_resultPanel);
            th->setContentsMargins(6, 6, 6, 6);
            th->setSpacing(6);

            m_ball = new BpqCanvasWidget(BPQ_SCENE_MWW_BALL, m_resultPanel);
            m_ball->setObjectName("canvas_mww_ball");
            m_ball->setFixedSize(220, 220);
            th->addWidget(m_ball, 0, Qt::AlignTop);

            QScrollArea *sa = new QScrollArea(m_resultPanel);
            sa->setObjectName("mww_result_scroll");
            sa->setWidgetResizable(true);
            sa->setFrameShape(QFrame::NoFrame);
            sa->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
            {
                QWidget *body = new QWidget(sa);
                body->setObjectName("mww_result_body");

                m_resultGrid = new QGridLayout(body);
                m_resultGrid->setObjectName("mww_result_grid");
                m_resultGrid->setContentsMargins(0, 0, 0, 0);
                m_resultGrid->setHorizontalSpacing(10);
                m_resultGrid->setVerticalSpacing(2);
                m_resultGrid->setColumnStretch(1, 1);
                sa->setWidget(body);
            }
            th->addWidget(sa, 1);
        }
        res->addWidget(m_resultPanel);

        m_outputPanel = new QGroupBox(QStringLiteral("Salida del motor"), res);
        m_outputPanel->setObjectName("mww_output_panel");
        m_outputPanel->setMinimumHeight(BPQ_MWW_ROW_H);
        {
            QVBoxLayout *ov = new QVBoxLayout(m_outputPanel);
            ov->setContentsMargins(4, 4, 4, 4);

            m_output = new QPlainTextEdit(m_outputPanel);
            m_output->setObjectName("mww_output");
            m_output->setReadOnly(true);
            m_output->setUndoRedoEnabled(false);
            m_output->setLineWrapMode(QPlainTextEdit::NoWrap);
            m_output->setPlaceholderText(QStringLiteral("sin salida"));
            m_output->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            m_output->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                              Qt::TextSelectableByKeyboard);
            ov->addWidget(m_output);
        }
        res->addWidget(m_outputPanel);

        res->setSizes(QList<int>() << 320 << 400);
        rv->addWidget(res, 1);
        sh->addWidget(right);
    }
    sh->setSizes(QList<int>() << 360 << 900);
    v->addWidget(sh, 1);

    /* Contador de la corrida: la GTK mostraba "Corriendo… N s" cada segundo. */
    m_tick = new QTimer(this);
    m_tick->setInterval(1000);
    connect(m_tick, &QTimer::timeout, this, &BpqMwwPanel::tick);
}

void BpqMwwPanel::setMww(BpqMww *m)
{
    m_mww = m;
    refresh();
}

void BpqMwwPanel::setStatus(const QString &txt, bool error)
{
    if (!m_status) return;
    m_statusError = error;
    const bool dark = qApp && ewguiqt::dark_mode(*qApp);
    m_status->setText(txt);
    if (error)
        m_status->setStyleSheet(dark ? QStringLiteral("color: #ff6b6b;")
                                     : QStringLiteral("color: #b00020;"));
    else
        m_status->setStyleSheet(dark ? QStringLiteral("color: #81c784;")
                                     : QStringLiteral("color: #1b5e20;"));
}

void BpqMwwPanel::applyTheme()
{
    if (m_status)
        setStatus(m_status->text(), m_statusError);
    if (m_ball) {
        m_ballCtx.dpr = m_ball->devicePixelRatioF();
        m_ball->requestRepaint();
    }
}

void BpqMwwPanel::setBusy(bool on)
{
    m_busy = on;
    if (m_tick) {
        if (on) {
            m_elapsed.start();
            m_tick->start();
        } else {
            m_tick->stop();
        }
    }
    if (m_calc) m_calc->setEnabled(!on && m_mww && bpq_mww_seeded(m_mww));
    if (m_cancel) m_cancel->setEnabled(on);
    /* Mientras el motor corre, su hilo escribe sobre `m_mww`: editar el
     * formulario a la vez seria una carrera, asi que se deshabilita. */
    if (m_paramsBody) m_paramsBody->setEnabled(!on);
}

void BpqMwwPanel::tick()
{
    if (!m_busy) {
        if (m_tick) m_tick->stop();
        return;
    }
    setStatus(QStringLiteral("corriendo csnwphase… %1 s")
                  .arg(m_elapsed.elapsed() / 1000),
              false);
}

void BpqMwwPanel::rebuildParams()
{
    int i, n = 0;

    if (!m_paramsForm) return;
    /* `removeRow` borra los widgets de la fila: los punteros se limpian ANTES
     * de vaciar el formulario (nunca quedan colgando). */
    m_edit.clear();
    m_value.clear();
    while (m_paramsForm->rowCount() > 0)
        m_paramsForm->removeRow(0);

    m_rows.resize(BPQ_MWW_MAX_ROWS);
    if (m_mww) n = bpq_mww_rows(m_mww, m_rows.data(), m_rows.size());
    m_rows.resize(n);
    m_edit.resize(n);    /* nullptr en las filas no editables */
    m_value.resize(n);

    for (i = 0; i < n; i++) {
        QLabel *name = new QLabel(
            QString::fromUtf8(m_rows[i].name) +
                (m_rows[i].derived ? QStringLiteral(" (derivado)") : QString()),
            m_paramsBody);

        name->setObjectName("mww_param_name");
        name->setTextFormat(Qt::PlainText);

        if (m_rows[i].field != 0) {
            /* Editable: caja de texto, con el rango del nucleo en el tooltip. */
            double lo = 0.0, hi = 0.0;
            QLineEdit *le = new QLineEdit(QString::fromUtf8(m_rows[i].value),
                                          m_paramsBody);

            le->setObjectName(QStringLiteral("mww_edit_%1")
                                  .arg(m_rows[i].field));
            if (bpq_mww_field_limits(m_rows[i].field, &lo, &hi) == 0)
                le->setToolTip(QStringLiteral("editable: rango [%1, %2]")
                                   .arg(lo, 0, 'g', 6)
                                   .arg(hi, 0, 'g', 6));
            else
                le->setToolTip(QStringLiteral("editable: fecha UTC "
                                              "YYYY-MM-DD HH:MM:SS"));
            connect(le, &QLineEdit::editingFinished, this,
                    [this, i]() { applyParamEdit(i); });
            m_edit[i] = le;
            m_paramsForm->addRow(name, le);
        } else {
            /* Fijo (o derivado de la magnitud): texto plano, seleccionable. */
            QLabel *val = new QLabel(QString::fromUtf8(m_rows[i].value),
                                     m_paramsBody);

            val->setObjectName(m_rows[i].derived ? "mww_param_derived"
                                                 : "mww_param_value");
            val->setTextFormat(Qt::PlainText);
            val->setWordWrap(false);
            val->setTextInteractionFlags(Qt::TextSelectableByMouse);
            if (m_rows[i].derived) {
                QFont f = val->font();

                f.setItalic(true);
                val->setFont(f);
                val->setToolTip(QStringLiteral("derivado de la magnitud semilla: "
                                               "se recalcula al editarla"));
            } else if (m_rows[i].source[0]) {
                val->setToolTip(QString::fromUtf8(m_rows[i].source));
            }
            m_value[i] = val;
            m_paramsForm->addRow(name, val);
        }
    }
}

/* Repone los valores canonicos (y los derivados recalculados) SIN recrear el
 * formulario: la caja que acaba de confirmar no se destruye y el foco/scroll se
 * conservan. Si el numero de filas cambiara (no ocurre al editar) el rebuild se
 * difiere: borrar el widget que emitio la senal seria un use-after-free. */
void BpqMwwPanel::refreshParamsInPlace()
{
    int i, n = 0;

    if (!m_mww || !m_paramsForm) return;
    m_rows.resize(BPQ_MWW_MAX_ROWS);
    n = bpq_mww_rows(m_mww, m_rows.data(), m_rows.size());
    m_rows.resize(n);
    if (n != m_edit.size() || n != m_value.size()) {
        QTimer::singleShot(0, this, &BpqMwwPanel::refresh);
        return;
    }

    for (i = 0; i < n; i++) {
        const QString v = QString::fromUtf8(m_rows[i].value);

        if (m_edit[i]) {
            if (m_edit[i]->text() != v) m_edit[i]->setText(v);
        } else if (m_value[i]) {
            m_value[i]->setText(v);
        }
    }
}

void BpqMwwPanel::rebuildResultRows()
{
    BpqMwwResultRow rows[BPQ_MWW_MAX_ROWS];
    int i, n = 0, r;

    if (!m_resultGrid) return;
    for (r = 0; r < m_resultGrid->rowCount(); r++)
        m_resultGrid->setRowStretch(r, 0);
    while (QLayoutItem *it = m_resultGrid->takeAt(0)) {
        if (it->widget()) delete it->widget();
        delete it;
    }

    if (m_mww) n = bpq_mww_result_rows(m_mww, rows, BPQ_MWW_MAX_ROWS);
    if (n <= 0) {
        QLabel *lab = new QLabel(
            m_mww ? QStringLiteral("sin resultado: pulsa `Calculate`")
                  : QStringLiteral("sin configuracion Mww"));
        lab->setObjectName("mww_result_empty");
        lab->setWordWrap(true);
        lab->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        m_resultGrid->addWidget(lab, 0, 0, 1, 2);
        return;
    }

    for (i = 0; i < n; i++) {
        QLabel *lab = new QLabel(QString::fromUtf8(rows[i].label));
        QLabel *val = new QLabel(QString::fromUtf8(rows[i].value));

        lab->setObjectName("mww_result_label");
        val->setObjectName("mww_result_value");
        lab->setTextFormat(Qt::PlainText);
        val->setTextFormat(Qt::PlainText);
        lab->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        val->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        lab->setWordWrap(true);
        val->setWordWrap(true);
        val->setTextInteractionFlags(Qt::TextSelectableByMouse);
        {
            QFont lf = lab->font();

            lf.setBold(true);
            lab->setFont(lf);
        }
        m_resultGrid->addWidget(lab, i, 0);
        m_resultGrid->addWidget(val, i, 1);
    }
    m_resultGrid->setRowStretch(n, 1);   /* empuja las filas hacia arriba */
}

QString BpqMwwPanel::dumpState() const
{
    int editable = 0, derived = 0, entries = 0;
    BpqMwwResultRow rr[BPQ_MWW_MAX_ROWS];
    const char *src = "";
    int results = 0, bytes = 0;

    for (const BpqMwwParamRow &r : m_rows) {
        if (r.field != 0) editable++;
        if (r.derived) derived++;
    }
    for (QLineEdit *le : m_edit)
        if (le) entries++;
    if (m_mww && !m_busy) {
        results = bpq_mww_result_rows(m_mww, rr, BPQ_MWW_MAX_ROWS);
        src = bpq_mww_log_source(m_mww);
        bytes = QString::fromUtf8(bpq_mww_log(m_mww)).size();
    }
    return QStringLiteral("params rows=%1 editable=%2 entries=%3 derived=%4 "
                          "result=%5 output=plaintext bytes=%6 source=%7")
        .arg((int)m_rows.size())
        .arg(editable)
        .arg(entries)
        .arg(derived)
        .arg(results)
        .arg(bytes)
        .arg(src && src[0] ? QString::fromUtf8(src) : QStringLiteral("-"));
}

void BpqMwwPanel::refresh()
{
    if (m_busy) {
        if (m_ball) {
            m_ball->setContext(m_mww ? &m_ballCtx : nullptr);
            m_ball->requestRepaint();
        }
        return;
    }

    const bool seeded = m_mww && bpq_mww_seeded(m_mww);

    rebuildParams();
    rebuildResultRows();
    bpq_mww_ball_snapshot(m_mww, &m_ballCtx);
    m_ballCtx.dpr = m_ball ? m_ball->devicePixelRatioF() : 1.0;
    if (m_ball) {
        m_ball->setContext(m_mww ? &m_ballCtx : nullptr);
        m_ball->requestRepaint();
    }
    if (m_output) {
        m_output->setPlainText(QString::fromUtf8(m_mww ? bpq_mww_log(m_mww) : ""));
        m_output->moveCursor(QTextCursor::Start);
    }
    if (m_outputPanel) {
        const char *src = m_mww ? bpq_mww_log_source(m_mww) : "";

        m_outputPanel->setTitle(src && src[0]
            ? QStringLiteral("Salida del motor (%1)").arg(QString::fromUtf8(src))
            : QStringLiteral("Salida del motor"));
    }
    if (m_calc) m_calc->setEnabled(!m_busy && seeded);
    if (!seeded && !m_busy)
        setStatus(QStringLiteral("Selecciona una solucion con magnitud para calcular Mww"),
                  false);
}

/* Una caja editada: el texto va al nucleo, que valida rango y formato. Si no
 * vale se descarta el campo (vuelve a la semilla/'.d'), se repone el valor
 * vigente en la MISMA caja y los derivados se recalculan desde el. */
void BpqMwwPanel::applyParamEdit(int row)
{
    QLineEdit *le;
    int field;
    QString name;
    bool ok;

    if (m_busy || !m_mww || row < 0 || row >= m_rows.size() || row >= m_edit.size())
        return;
    le = m_edit[row];
    if (!le) return;

    field = m_rows[row].field;
    name = QString::fromUtf8(m_rows[row].name);
    ok = bpq_mww_edit(m_mww, field, le->text().toUtf8().constData());

    refreshParamsInPlace();
    {
        const bool dark = qApp && ewguiqt::dark_mode(*qApp);
        le->setStyleSheet(ok ? QString()
                             : (dark ? QStringLiteral("border: 1px solid #ff6b6b;")
                                     : QStringLiteral("border: 1px solid #b00020;")));
    }
    if (!ok) {
        setStatus(QStringLiteral("valor invalido para %1 (se descarta y vuelve "
                                 "al de la solucion/'.d')")
                      .arg(name),
                  true);
    } else {
        setStatus(QStringLiteral("parametros listos"), false);
    }
    if (m_calc) m_calc->setEnabled(bpq_mww_seeded(m_mww) && !m_busy);
}

/* ------------------------------------------------------------------------- */

BpqMwwWorker::BpqMwwWorker(QObject *parent) : QObject(parent) {}

void BpqMwwWorker::runJob(quint64 id, BpqMww *m, int dryRun)
{
    QElapsedTimer t;
    char err[512] = "";
    BpqMwwResult *res;
    bool ok;

    t.start();
    res = bpq_mww_run(m, dryRun, err, sizeof(err));
    ok = (res != NULL) && bpq_mww_result_ok(res);
    emit finished(id, ok, QString::fromUtf8(err), t.elapsed() / 1000.0);
}
