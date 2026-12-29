/*
 * bpq_mag_model.h - Tabla de la sub-pestana `magnitudes` (fase 6.1).
 *
 * Una fila por estacion. Las celdas llegan YA formateadas por el nucleo puro
 * `csnhypodbp_magrow_*` (la misma fuente que la GUI GTK), asi que este modelo no
 * recalcula nada: solo mapea fila/columna a texto y alinea a la derecha lo que
 * es numerico.
 */
#ifndef BPQ_MAG_MODEL_H
#define BPQ_MAG_MODEL_H

#include <QAbstractTableModel>
#include <QSet>
#include <QStringList>
#include <QVector>

#include "bpq_capi.h"

class BpqMagModel : public QAbstractTableModel
{
    Q_OBJECT
public:
    enum {
        ColSta = 0, ColDist, ColAnchor, ColT0, ColT1, ColMag, ColRes, ColStat,
        ColCount
    };

    explicit BpqMagModel(QObject *parent = nullptr);

    /* true si las filas cambiaron (emite reset); false = mismo contenido, sin
     * reset (la seleccion de la tabla sobrevive a los refrescos de trazas). */
    bool setRows(const QVector<CsnhypodbpMagRow> &rows);
    const QVector<CsnhypodbpMagRow> &rows() const { return m_rows; }
    const CsnhypodbpMagRow *row(int r) const;
    /* Valor numerico para el proxy de ordenacion (NaN = columna de texto). */
    double sortValue(int row, int col) const;

    /* Casilla de la columna `station`: por defecto marcada. Desmarcar excluye
     * la estacion SOLO del calculo de magnitud (ver calculateMagnitudes).
     * El estado vive por nombre de estacion y sobrevive a setRows/reset. */
    bool isStationOn(const QString &sta) const;
    void setStationOn(const QString &sta, bool on);
    void clearExcluded();
    bool isChecked(int r) const;
    QStringList offStations() const;   /* ordenadas, para dump/test */

    int      rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int      columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &idx, int role) const override;
    QVariant headerData(int col, Qt::Orientation o, int role) const override;
    Qt::ItemFlags flags(const QModelIndex &idx) const override;
    bool     setData(const QModelIndex &idx, const QVariant &value,
                     int role) override;

private:
    QVector<CsnhypodbpMagRow> m_rows;
    QSet<QString> m_off;   /* estaciones desmarcadas (persiste al reset) */
};

#endif /* BPQ_MAG_MODEL_H */
