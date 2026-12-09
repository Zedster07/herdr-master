#include "away.h"

#include <QSet>

Away::Away(QObject *parent) : QObject(parent) {
    m_lastInput = m_lastTick = QDateTime::currentMSecsSinceEpoch();
    m_tick.setInterval(30000);
    connect(&m_tick, &QTimer::timeout, this, &Away::check);
    m_tick.start();
}

void Away::record(const QString &agent, const QString &kind, const QString &what) {
    m_events.append({QDateTime::currentMSecsSinceEpoch(), agent, kind, what});
    // A day of events is plenty; older ones can't be in any digest.
    const qint64 old = QDateTime::currentMSecsSinceEpoch() - 24 * 3600 * 1000LL;
    while (!m_events.isEmpty() && (m_events.first().at < old || m_events.size() > 2000))
        m_events.removeFirst();
}

void Away::check() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // The timer stood still much longer than its interval: suspended.
    const bool slept = now - m_lastTick > m_tick.interval() * 3 + 60000;
    if (!m_away && slept) {
        m_away = true;
        m_awaySince = qMin(m_lastInput, m_lastTick);
    } else if (!m_away && now - m_lastInput >= m_idleMs) {
        m_away = true;
        m_awaySince = m_lastInput;
    }
    m_lastTick = now;
}

void Away::touched() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // Back from a suspend the timer may not have ticked yet.
    if (now - m_lastTick > m_tick.interval() * 3 + 60000 || now - m_lastInput >= m_idleMs)
        check();
    m_lastInput = now;
    if (!m_away)
        return;
    m_away = false;
    // A digest still showing: the new one covers both absences.
    if (!m_digest.isEmpty())
        m_awaySince = qMin(m_awaySince, m_digest.value("since").toLongLong());
    QStringList finished;
    QVariantList failed;
    QSet<QString> failedSeen;
    for (const Event &e : std::as_const(m_events)) {
        if (e.at <= m_awaySince)  // before or with the last input
            continue;
        if (e.kind == "finished" && !finished.contains(e.agent))
            finished << e.agent;
        if (e.kind == "failed" && !failedSeen.contains(e.agent + e.what)) {
            failedSeen.insert(e.agent + e.what);
            failed.append(QVariantMap{{"agent", e.agent}, {"what", e.what}});
        }
    }
    const QVariantList waiting = waitingNow ? waitingNow() : QVariantList();
    if (finished.isEmpty() && failed.isEmpty() && waiting.isEmpty())
        return;
    m_digest = {{"since", m_awaySince},
                {"until", now},
                {"minutes", int((now - m_awaySince) / 60000)},
                {"finished", finished},
                {"waiting", waiting},
                {"failed", failed}};
    emit digestChanged();
}

void Away::dismiss(qint64 until) {
    if (m_digest.isEmpty())
        return;
    // The press of this click made a new digest: keep it (it covers the
    // old one too, see touched()). QML may pass the new value already, so
    // a digest only a moment old isn't dismissed either.
    const qint64 shown = m_digest.value("until").toLongLong();
    if (until != 0 && (until != shown || QDateTime::currentMSecsSinceEpoch() - shown < 400))
        return;
    m_digest.clear();
    emit digestChanged();
}
