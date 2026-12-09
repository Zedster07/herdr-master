#pragma once

#include <QObject>
#include <QString>
#include <QTimer>

// Whether the phone page is reachable through Tailscale, and only through it
// (v0.10). Reads `tailscale status --json` and `tailscale serve status --json`
// (read-only: the app never changes Tailscale's config). Phone access answers
// only while the last check found: logged in, this port served on the tailnet,
// and no Funnel (public internet) on it. Until the first check, it doesn't.
class TailscaleCheck : public QObject {
    Q_OBJECT
public:
    struct Result {
        bool checked = false;   // a check has finished
        bool loggedIn = false;  // BackendState "Running"
        QString state;          // BackendState as tailscale says it ("NeedsLogin", "Stopped", …)
        QString host;           // this machine's tailnet name, e.g. "box.tail1234.ts.net"
        QString login;          // the login this machine is signed in as
        bool served = false;    // `tailscale serve` proxies httpsPort to our local port
        bool funnel = false;    // ...and Funnel is on for it: refuse everything
        QString error;          // why the check itself failed
        bool ok() const { return checked && error.isEmpty() && loggedIn && !host.isEmpty() && served && !funnel; }
    };

    TailscaleCheck(const QString &program, QObject *parent = nullptr);

    void setPorts(int localPort, int httpsPort);
    // Checks now, then every `intervalMs` while started.
    void start(int intervalMs = 60000);
    void stop();
    void check();
    const Result &result() const { return m_result; }
    // What to tell the user, "" when all is well.
    QString problem() const;
    // "https://box.tail1234.ts.net:8443", or "" before the first good check.
    QString url() const;
    int httpsPort() const { return m_httpsPort; }
    int localPort() const { return m_localPort; }

    // The parsers, for tests.
    static Result parse(const QByteArray &status, const QByteArray &serve, int localPort, int httpsPort);
    // The command to show the user for serving the page.
    QString serveCommand() const;

signals:
    void changed();

private:
    void finish(const Result &r);
    QString m_program;
    int m_localPort = 47615;
    int m_httpsPort = 8443;
    Result m_result;
    QTimer m_timer;
    bool m_checking = false;
    int m_generation = 0;
};
