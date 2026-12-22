#pragma once

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <functional>

#include "protocol.h"

struct OutboxEntry {
    QString id;
    QString at;
    QString card;                     // empty for general messages
    QString target;                   // the agent it goes to ("": the outbox's own)
    QList<Protocol::Answer> answers;  // a card batch (5.1); a v1 line loads as one
    QString text;                     // the general message text
    QStringList images;               // every image path the message carries (5.2)
    QString message;                  // the exact text sent
    bool delivered = false;
    QString error;                    // last delivery error, in memory only
    // HQ plugin: an app event for HQ. In memory only, never
    // written to the outbox line.
    QString hqEvent;                  // closed, started, resumed, dismissed, restored
    QString hqSession;
    QString hqWorkspace;
};

// The append-only outbox (PROTOCOL.md section 2). Every input is appended to
// outbox.jsonl before anything is sent, then delivered in order with
// `herdr agent prompt <target> <message>`, retrying every 10 seconds until it
// goes through. Undelivered lines found on start are replayed.
class Outbox : public QObject {
    Q_OBJECT

public:
    Outbox(const QString &path, const QString &program, const QString &target, QObject *parent = nullptr);
    ~Outbox() override;

    // Reads the file and starts delivering whatever is still pending.
    void load();

    // Appends the line, then queues it. Returns the new id, or an empty
    // string (with lastError set) if the line could not be written: then
    // nothing is sent and the caller keeps the user's input.
    // The entry's id, at, delivered and error are filled in here.
    QString enqueue(OutboxEntry entry);

    void retryNow();

    // Which agent a card's messages go to (the master of its project): asked
    // when an entry has no target of its own. Empty answer: the default.
    void setCardTarget(std::function<QString(const QString &card)> resolve) { m_resolve = std::move(resolve); }

    const QList<OutboxEntry> &entries() const { return m_entries; }
    int pendingCount() const;
    QString lastError() const { return m_lastError; }
    // Who the failed delivery was for.
    QString lastErrorTarget() const { return m_lastError.isEmpty() ? QString() : m_lastErrorTarget; }
    QString appendError() const { return m_appendError; }
    bool sending() const { return m_process.state() != QProcess::NotRunning; }
    // Held: messages for the default target wait in the queue (e.g. the
    // agent named master isn't Herdr Master's own). Released, they go out in
    // order.
    void setHeld(bool held) {
        m_held = held;
        if (!held)
            retryNow();
    }
    int retryInterval() const { return m_retry.interval(); }
    void setRetryInterval(int ms) { m_retry.setInterval(ms); }
    void setTimeout(int ms) { m_timeout.setInterval(ms); }

    // Latest entry for a card question: "pending", "sent", or "".
    // Only entries from minIndex on count: a question id master has reused
    // after dropping the old question isn't answered by the old answer.
    QString questionState(const QString &card, const QString &question, int minIndex = 0) const;
    // The latest answer sent for a card question, and whether it arrived.
    bool latestAnswer(const QString &card, const QString &question, Protocol::Answer *answer = nullptr,
                      bool *delivered = nullptr, int minIndex = 0) const;

signals:
    void changed();
    // Lines of the file that couldn't be read (a partly written one): said
    // once per load, so an answer never goes missing without a word.
    void problem(const QString &message);
    // The line is on disk and delivery has been started (not on replay at
    // load()): for the HQ plugin, which only mirrors it.
    void appended(const OutboxEntry &entry);

private:
    bool appendLine(const QJsonObject &object);
    void deliverNext();
    void finish(bool ok, const QString &error);

    QString m_path;
    QString m_program;
    QString m_target;
    QList<OutboxEntry> m_entries;
    QString m_inFlight;
    QString m_lastError;
    QString m_lastErrorTarget;
    QString targetOf(const OutboxEntry &e) const;
    QHash<QString, QString> m_errors;  // target -> its last failure, until one gets through
    QString m_appendError;
    QProcess m_process;
    QTimer m_retry;
    QTimer m_timeout;
    bool m_held = false;
    std::function<QString(const QString &)> m_resolve;
    // Targets whose last delivery failed: skipped until the retry, so one
    // master that isn't running doesn't hold back the messages for the others.
    QSet<QString> m_blocked;
};
