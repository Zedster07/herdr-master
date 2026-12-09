#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <functional>

// Where notifications go: the desktop's notification server over D-Bus in
// the app, a fake in the tests.
class NotifySink : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    // actions: key, label, key, label… ("default" is a click on the body).
    // done gets the server's id, or 0 and why not.
    virtual void notify(const QString &summary, const QString &body, const QStringList &actions,
                        std::function<void(uint id, const QString &error)> done) = 0;
    virtual void close(uint id) = 0;
    // Whether Do Not Disturb is on (false if that can't be told).
    virtual void doNotDisturb(std::function<void(bool on)> done) = 0;
signals:
    void actionInvoked(uint id, const QString &action);
    void closed(uint id);
    // The notification server went away or restarted: its ids start over.
    void serverRestarted();
    // Something about notifications the user should know (once per kind).
    void problem(const QString &message);
};

// org.freedesktop.Notifications (Omarchy's shell serves it, with action
// buttons); Do Not Disturb from `omarchy-shell notifications isDnd`.
class DBusNotifySink : public NotifySink {
    Q_OBJECT
public:
    explicit DBusNotifySink(QObject *parent = nullptr);
    void notify(const QString &summary, const QString &body, const QStringList &actions,
                std::function<void(uint, const QString &)> done) override;
    void close(uint id) override;
    void doNotDisturb(std::function<void(bool)> done) override;
private slots:
    void onAction(uint id, const QString &action);
    void onClosed(uint id, uint reason);
    void onOwner(const QString &name, const QString &oldOwner, const QString &newOwner);
private:
    QString m_dndProblem;
};

// One thing that may deserve a notification: a card that needs the user, or
// an agent blocked in herdr. key says which, and stays the same while it's
// the same thing (so it's notified once, also across restarts).
struct NotifyItem {
    QString key;
    QString agent;
    QString summary;
    QString body;
    // Up to three answers offered as buttons: {question, option, label, full}.
    QList<QVariantMap> options;
    bool herdrButton = false;  // "Open in herdr" (blocked agents)
};

// Sends a notification when something new needs the user, never twice for
// the same thing; groups what arrives together, waits between
// notifications, stays quiet while the window has the focus or Do Not
// Disturb is on, and takes the notification back when it's dealt with.
class Notifier : public QObject {
    Q_OBJECT
public:
    // sink may be null: nothing is ever shown.
    Notifier(NotifySink *sink, const QString &stateFile, QObject *parent = nullptr);

    void setEnabled(bool on) { m_enabled = on; }
    // The window has the focus: the user sees it there already.
    void setSuppressed(bool on) { m_suppressed = on; }
    void setTiming(int burstMs, int gapMs, int recheckMs = 60000, int retryMs = 30000) {
        m_burstMs = burstMs;
        m_gap = gapMs;
        m_dndPoll.setInterval(recheckMs);
        m_retryMs = retryMs;
    }
    // Everything that needs the user now. blockedKnown false (herdr down):
    // blocked agents seen before are kept, not forgotten.
    void update(const QList<NotifyItem> &items, bool blockedKnown);
    QString loadError() const { return m_loadError; }

signals:
    // label: the option's words when it was shown (a rewritten card is caught).
    void answer(const QString &agent, const QString &question, const QString &option, const QString &label);
    void show(const QString &agent);
    void openInHerdr(const QString &agent);
    void notice(const QString &message);

private:
    void flush();
    void sendNow(bool dnd);
    void retryLater(const QList<NotifyItem> &items);
    void forget(uint id);
    void load();
    void save();

    NotifySink *m_sink;
    QString m_stateFile;
    QString m_loadError;
    QString m_saveError;
    bool m_enabled = true;
    bool m_suppressed = false;
    QSet<QString> m_notified;          // keys already told about
    QList<NotifyItem> m_queue;          // waiting for the burst to end
    QTimer m_burst;
    int m_burstMs = 2000;
    int m_gap = 20000;
    qint64 m_lastSent = 0;
    bool m_flushing = false;
    // Held while Do Not Disturb is on; looked at again every minute.
    QList<NotifyItem> m_held;
    QTimer m_dndPoll;
    // Not shown (the server didn't answer): tried again, a few times.
    QTimer m_retry;
    int m_failures = 0;
    int m_retryMs = 30000;
    // Shown notifications: id -> {keys: [...], actions: {action: {...}}},
    // saved so a click still works after a restart.
    QHash<uint, QVariantMap> m_shown;
};
