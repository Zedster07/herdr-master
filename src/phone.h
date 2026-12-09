#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <QVariantList>
#include <functional>

#include "phoneapi.h"
#include "phoneauth.h"
#include "phoneserver.h"
#include "tailscalecheck.h"

class Backend;

// Answering from the phone over Tailscale (v0.10, docs/phone-over-tailscale.md),
// exposed to QML as backend.phone. Off by default. Only while this app runs.
// The phone sees the cards and answers their questions through the same
// outbox as the desktop; free-text messages to master and Approve / Deny are
// separate opt-ins, off by default.
class Phone : public QObject, public PhoneHost {
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY changed)
    Q_PROPERTY(bool listening READ listening NOTIFY changed)
    Q_PROPERTY(bool reachable READ reachable NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString url READ url NOTIFY changed)
    Q_PROPERTY(QString serveCommand READ serveCommand NOTIFY changed)
    // A check finished and found Tailscale logged out (or stopped).
    Q_PROPERTY(bool needsLogin READ needsLogin NOTIFY changed)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY changed)
    Q_PROPERTY(bool freeText READ freeText WRITE setFreeText NOTIFY changed)
    Q_PROPERTY(bool showReply READ showReply WRITE setShowReply NOTIFY changed)
    Q_PROPERTY(bool approve READ approve WRITE setApprove NOTIFY changed)
    // Tech Approve / Decline and Scout triage from the phone (v0.19), opt-in.
    Q_PROPERTY(bool decide READ decide WRITE setDecide NOTIFY changed)
    Q_PROPERTY(QStringList logins READ logins NOTIFY changed)
    Q_PROPERTY(QString pairCode READ pairCode NOTIFY pairingChanged)
    Q_PROPERTY(QString pairQr READ pairQr NOTIFY pairingChanged)
    Q_PROPERTY(QString pairUrl READ pairUrl NOTIFY pairingChanged)
    Q_PROPERTY(QString pairError READ pairError NOTIFY pairingChanged)
    Q_PROPERTY(qint64 pairExpires READ pairExpires NOTIFY pairingChanged)

public:
    struct Config {
        QString stateDir;
        QString tailscale = "tailscale";
        QString qrencode = "qrencode";
        int port = 47615;       // 127.0.0.1 only
        int httpsPort = 8443;   // what tailscale serve listens on
    };
    Phone(Backend *backend, const Config &config, QObject *parent = nullptr);
    ~Phone() override;

    // settings.json's "phone" object; saving goes through the backend.
    void load(const QJsonObject &o);
    QJsonObject toJson() const;
    void setSaver(std::function<bool()> save) { m_save = std::move(save); }
    // Turns the server on if the settings say so (after load).
    void start();

    bool available() const { return PhoneServer::available(); }
    bool enabled() const { return m_enabled; }
    void setEnabled(bool on);
    bool listening() const { return m_server.listening(); }
    bool reachable() const { return m_api.open(); }  // open only with an allowed login
    QString status() const;
    QString url() const { return m_ts.url(); }
    QString serveCommand() const { return m_ts.serveCommand(); }
    bool needsLogin() const {
        const auto &r = m_ts.result();
        return m_enabled && r.checked && r.error.isEmpty() && !r.loggedIn;
    }
    QVariantList devices() const { return m_auth.devices(); }
    bool freeText() const { return m_freeText; }
    void setFreeText(bool on);
    bool showReply() const { return m_showReply; }
    void setShowReply(bool on);
    bool approve() const { return m_approve; }
    void setApprove(bool on);
    bool decide() const { return m_decide; }
    void setDecide(bool on);
    QStringList logins() const;

    QString pairCode() const { return m_auth.code(); }
    QString pairQr() const { return m_pairQr; }
    QString pairUrl() const { return m_pairUrl; }
    QString pairError() const { return m_pairError; }
    qint64 pairExpires() const { return m_auth.code().isEmpty() ? 0 : m_auth.codeExpires(); }
    Q_INVOKABLE void pair();
    Q_INVOKABLE void cancelPair();
    Q_INVOKABLE bool revoke(const QString &id);
    Q_INVOKABLE bool forgetAll();
    // Checks Tailscale again, and retries the port if it couldn't be used.
    Q_INVOKABLE void checkNow();

    PhoneApi *api() { return &m_api; }
    TailscaleCheck *tailscale() { return &m_ts; }
    PhoneAuth *auth() { return &m_auth; }

    // PhoneHost
    QJsonObject phoneState(bool withReply, bool withPrompts) override;
    QString phoneSubmit(const QString &device, const QString &card, const QList<PhoneAnswer> &answers) override;
    QString phoneMessage(const QString &device, const QString &text) override;
    QString phonePrompt(const QString &device, const QString &agent, const QString &fingerprint,
                        bool approve) override;
    QString phoneDecide(const QString &device, const QString &kind, const QString &id, const QString &decision,
                        const QString &note, const QString &version) override;
    void phonePaired(const QString &device) override;
    void phoneUnpaired(const QString &device) override;

signals:
    void changed();
    void pairingChanged();
    void notice(const QString &message);

private:
    void updateGate();
    void saveSettings();
    void log(const QJsonObject &entry);
    void makeQr(const QString &text);
    void serverError(const QString &why);

    Backend *m_backend;
    Config m_config;
    PhoneAuth m_auth;
    TailscaleCheck m_ts;
    PhoneApi m_api{&m_auth, this};
    PhoneServer m_server;
    std::function<bool()> m_save;
    bool m_enabled = false;
    bool m_freeText = false;
    bool m_showReply = true;
    bool m_approve = false;
    bool m_decide = false;
    QStringList m_logins;  // from settings; empty: this machine's own login
    QString m_serverError;
    QString m_pairQr, m_pairUrl, m_pairError;
    QTimer m_pairExpiry;
    QHash<QString, QJsonObject> m_promptResults;  // agent -> {at, text}
};
