#pragma once

#include <QDateTime>
#include <functional>
#include <QObject>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

// "While you were away": the user counts as away after `idle` with no input
// in the app, or across a suspend (the clock jumps). What happened meanwhile
// is kept as events; on the first input after that, one digest sums it up.
class Away : public QObject {
    Q_OBJECT
    // {since, until, minutes, finished: [agent], waiting: [{agent, what}],
    //  failed: [{agent, what}]}, or {} when there's nothing to show.
    Q_PROPERTY(QVariantMap digest READ digest NOTIFY digestChanged)
public:
    explicit Away(QObject *parent = nullptr);
    void setIdle(int ms) { m_idleMs = ms; }
    void setTick(int ms) { m_tick.setInterval(ms); }

    // Something happened to an agent: "finished", "failed" (with what).
    void record(const QString &agent, const QString &kind, const QString &what = {});
    // Any input in the app.
    void touched();
    bool away() const { return m_away; }
    QVariantMap digest() const { return m_digest; }
    // Removes the digest the user saw (made at `until`): one made by the
    // very press that clicked Dismiss stays. 0: whatever is shown.
    Q_INVOKABLE void dismiss(qint64 until = 0);
    // What waits for the user right now, asked when the digest is made:
    // [{agent, what}].
    std::function<QVariantList()> waitingNow;

signals:
    void digestChanged();

private:
    struct Event {
        qint64 at;
        QString agent, kind, what;
    };
    void check();
    QList<Event> m_events;
    QTimer m_tick;
    qint64 m_lastInput;
    qint64 m_lastTick;
    qint64 m_awaySince = 0;
    bool m_away = false;
    int m_idleMs = 10 * 60 * 1000;
    QVariantMap m_digest;
};
