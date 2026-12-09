#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

#include "phoneauth.h"

// The phone page's HTTP API (v0.10), apart from any HTTP server so it can be
// tested request by request. A fixed list of routes and nothing else: no
// route runs a command, shows a terminal or starts, closes or resumes agents.
// See docs/phone-over-tailscale.md for the threat model.

struct PhoneRequest {
    QByteArray method;                       // "GET", "POST"
    QString path;                            // "/api/state" (no query)
    QHash<QByteArray, QByteArray> headers;   // names in lower case
    QByteArray body;
    bool fromLoopback = false;               // the peer is 127.0.0.1 / ::1
    bool repeatedHeader = false;             // Host, Cookie, Origin, a login… sent twice
};

struct PhoneResponse {
    int status = 200;
    QByteArray type = "application/json";
    QByteArray body;
    QList<QPair<QByteArray, QByteArray>> headers;  // added to the security headers
};

// One question's answer as the phone drafted it: option ids with the words
// the phone showed for them, and a note.
struct PhoneAnswer {
    QString question;
    QStringList options;
    QStringList labels;
    QString text;
};

// What the API asks of the app. Each answer returns "" when it was done,
// else what to tell the phone.
class PhoneHost {
public:
    virtual ~PhoneHost() = default;
    virtual QJsonObject phoneState(bool withReply, bool withPrompts) = 0;
    virtual QString phoneSubmit(const QString &device, const QString &card, const QList<PhoneAnswer> &answers) = 0;
    virtual QString phoneMessage(const QString &device, const QString &text) = 0;
    virtual QString phonePrompt(const QString &device, const QString &agent, const QString &fingerprint,
                                bool approve) = 0;
    // Tech Approve / Decline or Scout triage (v0.19), as the desktop's buttons.
    virtual QString phoneDecide(const QString &device, const QString &kind, const QString &id, const QString &decision,
                                const QString &note, const QString &version) = 0;
    virtual void phonePaired(const QString &device) = 0;
    virtual void phoneUnpaired(const QString &device) = 0;
};

struct PhoneScope {
    bool freeText = false;  // messages to master (opt-in)
    bool reply = false;     // master's last reply
    bool approve = false;   // Approve / Deny of permission prompts (opt-in)
    bool decide = false;    // Tech Approve / Decline and Scout triage (opt-in, v0.19)
    QStringList logins;     // Tailscale logins allowed (lower case)
};

class PhoneApi {
public:
    // A whole Submit must fit: 30 answers with 4000-character notes (UTF-8).
    static constexpr int kMaxBody = 400 * 1024;
    static constexpr int kMaxText = 4000;
    static constexpr int kMaxAnswers = 30;  // questions in one Submit
    static constexpr int kPostsPerMinute = 10;
    static constexpr int kGetsPerMinute = 60;
    static constexpr qint64 kReplayMs = 10 * 60 * 1000;
    static inline const QByteArray kCookie = "__Host-hm_device";

    PhoneApi(PhoneAuth *auth, PhoneHost *host);

    void setScope(const PhoneScope &scope) { m_scope = scope; }
    const PhoneScope &scope() const { return m_scope; }
    // Open only while Tailscale checks out; host is the tailnet name
    // ("box.tail1234.ts.net") the page is served at on httpsPort.
    void setGate(bool open, const QString &host, int httpsPort, int localPort);
    bool open() const { return m_open; }

    PhoneResponse handle(const PhoneRequest &request);
    // For tests: the clock.
    void setClock(qint64 (*now)()) { m_now = now; }

    static QByteArray staticFile(const QString &path, QByteArray *type);

private:
    qint64 now() const;
    PhoneResponse json(int status, const QJsonObject &body) const;
    PhoneResponse error(int status, const QString &message) const;
    bool limited(const QString &key, int perMinute);
    QString checkPost(const PhoneRequest &r) const;  // "" when Origin and the custom header are right
    PhoneAuth::Device *device(const PhoneRequest &r);

    PhoneAuth *m_auth;
    PhoneHost *m_host;
    PhoneScope m_scope;
    bool m_open = false;
    QString m_host_;
    int m_httpsPort = 8443, m_localPort = 47615;
    QHash<QString, QList<qint64>> m_hits;
    struct Done { qint64 at; PhoneResponse response; };
    QHash<QString, Done> m_done;  // device/requestId -> the answer it got
    qint64 (*m_now)() = nullptr;
};
