/*
 * bpq_db_worker.h - Consultas asincronas a PostgreSQL en su propio hilo.
 *
 * `PGconn` (detras de BpqDb) no es thread-safe: este worker abre su propia
 * conexion BpqDb dentro de su QThread, puebla un `BpqEvents *tmp` independiente
 * y lo entrega al hilo GUI, que lo intercambia en O(1) con `bpq_events_swap`.
 */
#ifndef BPQ_DB_WORKER_H
#define BPQ_DB_WORKER_H

#include <QMetaType>
#include <QObject>
#include <QString>

#include "bpq_capi.h"

Q_DECLARE_OPAQUE_POINTER(BpqEvents *)
Q_DECLARE_METATYPE(BpqEvents *)
Q_DECLARE_METATYPE(BpqSearchParams)

class BpqDbWorker : public QObject
{
    Q_OBJECT
public:
    explicit BpqDbWorker(const BpqConfig *cfg, QObject *parent = nullptr);
    ~BpqDbWorker() override;

public slots:
    void runSearch(quint64 job, const BpqSearchParams &params);
    void runRecent(quint64 job, int hours);

signals:
    void searchFinished(quint64 job, BpqEvents *store, const QString &err);
    void recentFinished(quint64 job, BpqEvents *store, const QString &err);

private:
    bool ensureOpen(QString *err);

    const BpqConfig *m_cfg = nullptr;
    BpqDb           *m_db = nullptr;
};

#endif /* BPQ_DB_WORKER_H */
