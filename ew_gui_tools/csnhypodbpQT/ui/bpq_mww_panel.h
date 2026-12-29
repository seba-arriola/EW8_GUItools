/*
 * bpq_mww_panel.h - Panel `Mww` (fase 6.3): inversion de fase W on-demand.
 *
 * Layout: a la IZQUIERDA, el formulario de parametros (SOLO los campos
 * editables llevan caja de texto; fijos y derivados son etiquetas, para que se
 * vea de un golpe que se puede cambiar antes de la corrida) y al pie
 * `Calculate`/`Cancel`; a la DERECHA, dos paneles verticales: `Resultado de la
 * fase W` (playera + filas ordenadas) y `Salida del motor` (`full_output.txt`
 * completo; `run.log` si no hay).
 *
 * Todo el estado y los textos vienen de la fachada C (`BpqMww`): el panel no
 * conoce csnwphase, solo `BpqMwwParamRow`/`BpqMwwResultRow` y cadenas ya
 * formateadas.
 */
#ifndef BPQ_MWW_PANEL_H
#define BPQ_MWW_PANEL_H

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QVector>
#include <QWidget>

#include "bpq_capi.h"

class QFormLayout;
class QGridLayout;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QTimer;
class BpqCanvasWidget;

/* Alto comun de los cuadros de resultado (el de la GTK, +50 %). */
#define BPQ_MWW_ROW_H 160

class BpqMwwPanel : public QWidget
{
    Q_OBJECT
public:
    explicit BpqMwwPanel(QWidget *parent = nullptr);

    /* Estado del panel (lo posee la ventana: vive lo que la ventana). */
    void setMww(BpqMww *m);
    /* Rearma formulario + filas del resultado + playera + salida (fachada). */
    void refresh();

    void setBusy(bool on);
    bool busy() const { return m_busy; }
    void setStatus(const QString &txt, bool error);
    void applyTheme();

    /* Resumen para `--dump` (formulario, filas del resultado y salida). */
    QString dumpState() const;

signals:
    void calculateRequested();
    void cancelRequested();

private:
    void rebuildParams();              /* formulario (cajas solo en los editables) */
    void refreshParamsInPlace();       /* valores canonicos sin recrear el form    */
    void applyParamEdit(int row);      /* editingFinished de la caja de esa fila    */
    void rebuildResultRows();          /* filas del resultado en el QGridLayout    */
    void tick();                       /* "corriendo csnwphase… N s" */

    BpqMww         *m_mww = nullptr;
    BpqMwwBallCtx   m_ballCtx{};
    bool            m_busy = false;
    bool            m_statusError = false;
    QVector<BpqMwwParamRow> m_rows;

    QLabel          *m_status = nullptr;
    QGroupBox       *m_resultPanel = nullptr;
    QGroupBox       *m_outputPanel = nullptr;
    QGridLayout     *m_resultGrid = nullptr;
    QPlainTextEdit  *m_output = nullptr;
    BpqCanvasWidget *m_ball = nullptr;
    QScrollArea     *m_paramsScroll = nullptr;
    QWidget         *m_paramsBody = nullptr;
    QFormLayout     *m_paramsForm = nullptr;
    QVector<QLineEdit *> m_edit;       /* indexado como m_rows; nullptr = fijo    */
    QVector<QLabel *>    m_value;      /* indexado como m_rows; nullptr = editable */
    QPushButton     *m_calc = nullptr;
    QPushButton     *m_cancel = nullptr;
    QTimer          *m_tick = nullptr;
    QElapsedTimer    m_elapsed;
};

/* Corre `bpq_mww_run` FUERA del hilo de la GUI (el motor tarda minutos). */
class BpqMwwWorker : public QObject
{
    Q_OBJECT
public:
    explicit BpqMwwWorker(QObject *parent = nullptr);

public slots:
    void runJob(quint64 id, BpqMww *m, int dryRun);

signals:
    void finished(quint64 id, bool ok, const QString &err, double secs);
};

#endif /* BPQ_MWW_PANEL_H */
