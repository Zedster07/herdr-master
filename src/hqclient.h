#pragma once

#include <QByteArray>
#include <QDeadlineTimer>
#include <QJsonObject>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantMap>
#include <memory>

#include "outbox.h"

class QNetworkReply;

// The HQ plugin. Off by default: until configure()
// turns it on there is no network access manager, no active timer, no token
// read and nothing shown.
//
// It only mirrors what the outbox has already appended (outbox.jsonl stays the
// record, master gets every message as before). A failure here is a state and a
// badge, never an error in the app: nothing waits on HQ.
//
// The token (one line, "Authorization: Bearer <token>") is read from its own
// file, held in this object's memory only and sent only as the Authorization
// header of a request to a loopback URL. It is never logged, shown or saved.
class HqClient : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled NOTIFY changed)       // mirroring now (online or offline)
    Q_PROPERTY(bool wanted READ wanted NOTIFY changed)         // what the user asked for (the checkbox)
    Q_PROPERTY(QString state READ state NOTIFY changed)        // "off" | "online" | "offline" | "refused"
    Q_PROPERTY(QString lastError READ lastError NOTIFY changed)
    Q_PROPERTY(QVariantMap badge READ badge NOTIFY changed)    // the last /plugin/v1/status "badge"
    Q_PROPERTY(int pending READ pending NOTIFY changed)        // posts waiting to be retried
    Q_PROPERTY(QString url READ url NOTIFY changed)

public:
    static constexpr int kMaxQueue = 200;

    explicit HqClient(const QString &tokenFile, QObject *parent = nullptr);
    ~HqClient() override;

    // From settings.json. Turning it on (again) re-reads the token.
    void configure(bool enabled, const QString &url);
    // Called for every entry the outbox appended.
    void mirror(const OutboxEntry &entry);
    Q_INVOKABLE void refresh();  // GET status now

    bool enabled() const { return m_active; }
    bool wanted() const { return m_wanted; }
    QString state() const { return m_state; }
    QString lastError() const { return m_lastError; }
    QVariantMap badge() const { return m_badge; }
    int pending() const { return m_queue.size(); }
    QString url() const { return m_url; }

    // True when the plugin has done nothing at all: no network manager, no
    // running timer, no request in flight. (Proof of "off by default".)
    bool idle() const;

    // Tests: the retry/poll interval (60 s) and the 429 pause (1 h).
    void setIntervals(int tickMs, int pauseMs) {
        m_tick.setInterval(tickMs);
        m_pauseMs = pauseMs;
    }

    // The loopback rule for the URL; empty when it is acceptable.
    static QString urlProblem(const QString &url);
    // The token file rules (section 1). On success `header` holds the value
    // of the Authorization header ("Bearer <token>"); otherwise `why` says
    // what is wrong with the file, never what is in it.
    static bool readTokenFile(const QString &path, unsigned expectedUid, QByteArray *header, QString *why);

signals:
    void changed();
    // One short line for the user (at most one per state change).
    void notice(const QString &text);

private:
    struct Job {
        QString route;
        QByteArray body;
        int serverFaults = 0;  // consecutive 5xx / bad replies for this job
    };
    enum class Kind { Ok, Down, Server, Drop, Refused, Limited };
    struct Result {
        Kind kind = Kind::Down;
        int status = 0;
        QString error;
        QJsonObject json;
    };

    void pump();
    void send(const Job &job);
    void onPostFinished(QNetworkReply *reply, quint64 generation, const QString &route);
    void onStatusFinished(QNetworkReply *reply, quint64 generation);
    Result classify(QNetworkReply *reply, const QString &route) const;
    QNetworkRequest request(const QString &route) const;
    void tick();
    void stopAll();
    void pauseAll();
    void setState(const QString &state, const QString &error);
    void say(const QString &key, const QString &text);
    void enqueue(const Job &job);
    bool paused() const { return m_limited && !m_pauseUntil.hasExpired(); }
    void rateLimited();

    QString m_tokenFile;
    bool m_wanted = false;
    bool m_active = false;
    QString m_state = "off";
    QString m_lastError;
    QString m_lastNotice;  // the key of the last notice: one per state change
    QString m_url;
    QString m_base;
    QByteArray m_auth;  // "Bearer <token>": memory only
    QVariantMap m_badge;
    QList<Job> m_queue;  // the front one is the one in flight, when m_busy
    bool m_busy = false;
    bool m_statusBusy = false;
    quint64 m_generation = 0;
    std::unique_ptr<QNetworkAccessManager> m_net;
    QTimer m_tick;
    int m_pauseMs = 3600 * 1000;
    QDeadlineTimer m_pauseUntil;
    bool m_limited = false;
};
