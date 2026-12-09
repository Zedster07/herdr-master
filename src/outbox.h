#pragma once

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QTimer>
#include <QVariantList>

#include "protocol.h"

struct OutboxEntry {
    QString id;
    QString at;
    QString card;                     // empty for general messages
    QList<Protocol::Answer> answers;  // a card batch (5.1); a v1 line loads as one
    QString text;                     // the general message text
    QStringList images;               // every image path the message carries (5.2)
    QString message;                  // the exact text sent
    bool delivered = false;
    QString error;                    // last delivery error, in memory only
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

    const QList<OutboxEntry> &entries() const { return m_entries; }
    int pendingCount() const;
    QString lastError() const { return m_lastError; }
    QString appendError() const { return m_appendError; }
    bool sending() const { return m_process.state() != QProcess::NotRunning; }
    // Held: messages wait in the queue (e.g. the agent named master isn't
    // Herdr Master's own). Released, they go out in order.
    void setHeld(bool held) {
        m_held = held;
        if (!held)
            retryNow();
    }
    int retryInterval() const { return m_retry.interval(); }
    void setRetryInterval(int ms) { m_retry.setInterval(ms); }
    void setTimeout(int ms) { m_timeout.setInterval(ms); }

    // Latest entry for a card question: "pending", "sent", or "".
    QString questionState(const QString &card, const QString &question) const;
    // The latest answer sent for a card question, and whether it arrived.
    bool latestAnswer(const QString &card, const QString &question, Protocol::Answer *answer = nullptr,
                      bool *delivered = nullptr) const;

signals:
    void changed();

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
    QString m_appendError;
    QProcess m_process;
    QTimer m_retry;
    QTimer m_timeout;
    bool m_held = false;
};
