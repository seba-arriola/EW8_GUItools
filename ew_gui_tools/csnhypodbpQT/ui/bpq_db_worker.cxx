/*
 * bpq_db_worker.cxx - Worker asincrono de PostgreSQL (Search, Clear y sync vivo).
 */
#include "bpq_db_worker.h"

#include <QTimer>

#include <ctime>

BpqDbWorker::BpqDbWorker(const BpqConfig *cfg, QObject *parent)
    : QObject(parent), m_cfg(cfg)
{
    qRegisterMetaType<BpqEvents *>("BpqEvents*");
    qRegisterMetaType<BpqSearchParams>("BpqSearchParams");
}

BpqDbWorker::~BpqDbWorker()
{
    if (m_pollTimer) {
        m_pollTimer->stop();
        m_pollTimer = nullptr;
    }
    if (m_db) {
        bpq_db_close(m_db);
        m_db = nullptr;
    }
}

bool BpqDbWorker::ensureOpen(QString *err)
{
    if (m_db && bpq_db_available(m_db)) return true;
    if (m_db) {
        bpq_db_close(m_db);
        m_db = nullptr;
    }
    char e[512] = "";
    m_db = bpq_db_open(m_cfg, e, sizeof(e));
    if (!m_db || !bpq_db_available(m_db)) {
        if (err) *err = e[0] ? QString::fromUtf8(e)
                             : QStringLiteral("sin conexion a la base hipocentral");
        return false;
    }
    return true;
}

void BpqDbWorker::runSearch(quint64 job, const BpqSearchParams &params)
{
    QString err;
    if (!ensureOpen(&err)) {
        emit searchFinished(job, nullptr, err);
        return;
    }
    BpqEvents *tmp = bpq_events_new(m_cfg);
    if (!tmp) {
        emit searchFinished(job, nullptr, QStringLiteral("sin memoria para eventos"));
        return;
    }
    char e[512] = "";
    (void)bpq_db_search_ex(m_db, m_cfg, tmp, &params, e, sizeof(e));
    if (e[0]) {
        bpq_events_free(tmp);
        emit searchFinished(job, nullptr, QString::fromUtf8(e));
        return;
    }
    emit searchFinished(job, tmp, QString());
}

void BpqDbWorker::runRecent(quint64 job, int hours)
{
    QString err;
    if (!ensureOpen(&err)) {
        emit recentFinished(job, nullptr, err);
        return;
    }
    BpqEvents *tmp = bpq_events_new(m_cfg);
    if (!tmp) {
        emit recentFinished(job, nullptr, QStringLiteral("sin memoria para eventos"));
        return;
    }
    char e[512] = "";
    (void)bpq_db_load_recent(m_db, m_cfg, tmp, hours, e, sizeof(e));
    emit recentFinished(job, tmp, e[0] ? QString::fromUtf8(e) : QString());
}

void BpqDbWorker::startLiveSync(int hours)
{
    m_hours = (hours > 0) ? hours : 24;
    if (!m_db) {
        char e[512] = "";
        m_db = bpq_db_open(m_cfg, e, sizeof(e));
    }
    /* Sembrar el watermark inicial para no repetir la carga recien hecha en el
     * hilo principal durante el arranque. */
    if (m_db && bpq_db_available(m_db))
        (void)bpq_db_poll_changes(m_db, m_hours, (double)std::time(nullptr));

    if (!m_pollTimer) {
        m_pollTimer = new QTimer(this);
        m_pollTimer->setInterval(400);
        connect(m_pollTimer, &QTimer::timeout, this, &BpqDbWorker::onPollTick);
    }
    m_pollTimer->start();
}

void BpqDbWorker::setLivePaused(bool paused)
{
    m_livePaused = paused;
}

void BpqDbWorker::triggerSyncNow()
{
    if (m_livePaused) return;
    if (!m_db) {
        char e[512] = "";
        m_db = bpq_db_open(m_cfg, e, sizeof(e));
    }
    if (!m_db || !bpq_db_configured(m_db)) return;
    QString err;
    if (!ensureOpen(&err)) return;
    BpqEvents *tmp = bpq_events_new(m_cfg);
    if (!tmp) return;
    char e[512] = "";
    (void)bpq_db_load_recent(m_db, m_cfg, tmp, m_hours, e, sizeof(e));
    if (e[0]) {
        bpq_events_free(tmp);
        return;
    }
    (void)bpq_db_poll_changes(m_db, m_hours, (double)std::time(nullptr));
    emit liveSyncFinished(tmp);
}

void BpqDbWorker::onPollTick()
{
    if (m_livePaused) return;
    if (!m_db) {
        char e[512] = "";
        m_db = bpq_db_open(m_cfg, e, sizeof(e));
    }
    if (!m_db || !bpq_db_configured(m_db)) return;
    if (bpq_db_poll_changes(m_db, m_hours, (double)std::time(nullptr)) <= 0)
        return;

    BpqEvents *tmp = bpq_events_new(m_cfg);
    if (!tmp) return;
    char e[512] = "";
    (void)bpq_db_load_recent(m_db, m_cfg, tmp, m_hours, e, sizeof(e));
    if (e[0]) {
        bpq_events_free(tmp);
        return;
    }
    emit liveSyncFinished(tmp);
}
