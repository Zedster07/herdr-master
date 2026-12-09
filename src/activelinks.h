#pragma once

#include <QDateTime>
#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

// Active links (v0.18, PROTOCOL.md section 25): the services listening on
// this laptop, the tailnet (this machine, its peers, what `tailscale serve`
// publishes), and a hand-kept registry of other links (staging sites,
// dashboards), each with a live up/down dot.
//
// Read-only toward the system: it runs `ss -ltnpH`, `tailscale status
// --json` and `tailscale serve status --json`, and checks health with a TCP
// connect or a GET (short timeouts) to local and tailnet addresses and to
// the registry's links only. It never runs tailscale serve/funnel/up, opens
// a port, or starts or stops anything. It refreshes only while someone looks
// (the Links view, or a phone on its Links tab).
class ActiveLinks : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList services READ services NOTIFY changed)
    Q_PROPERTY(QVariantMap tailnet READ tailnet NOTIFY changed)
    Q_PROPERTY(QVariantList links READ links NOTIFY changed)
    Q_PROPERTY(QStringList problems READ problems NOTIFY changed)
    Q_PROPERTY(bool refreshing READ refreshing NOTIFY changed)
    Q_PROPERTY(QString checkedAt READ checkedAt NOTIFY changed)
    Q_PROPERTY(QString registry READ registry CONSTANT)
    Q_PROPERTY(bool watching READ watching WRITE setWatching NOTIFY watchingChanged)

public:
    struct Config {
        QString ss = "ss";
        QString tailscale = "tailscale";
        QString registry;  // ~/.local/state/herdr-master/links.json ("": none)
        int refreshMs = 60000;
        int probeMs = 1500;     // TCP connect / local GET
        int remoteMs = 5000;    // a registry link's GET
    };

    // One `ss -ltnpH` line.
    struct Listener {
        QString address;  // without brackets or %interface
        QString iface;    // after %, if any
        int port = 0;
        QString process;  // "" when ss can't tell (another user's, root's)
        int pid = 0;
    };
    static QList<Listener> parseSs(const QString &output);
    // {ok, error, state, self {name, dns, ips, online, os}, peers [{name,
    // dns, ip, online, os, lastSeen, active}], suffix}.
    static QVariantMap parseStatus(const QByteArray &json);
    // [{url (https://host:port/path), port (the tailnet one), target (the
    // proxy URL), localPort (when the target is 127.0.0.1/localhost)}].
    static QVariantList parseServe(const QByteArray &json, QStringList *problems = nullptr);
    // A name for what listens: from known ports and words in its command
    // line (which is never shown, since it can hold secrets).
    static QString nameFor(int port, const QString &process, const QString &cmdline);
    // Ports that don't speak HTTP: checked with a TCP connect only.
    static bool notHttp(int port);
    // Builds the service list from the listeners and what tailscale says.
    // cmdlines/projects: pid -> command line / working folder's name.
    static QVariantList services(const QList<Listener> &listeners, const QVariantMap &status, const QVariantList &serves,
                                 const QHash<int, QString> &cmdlines, const QHash<int, QString> &projects);
    // The registry: {v, links: [{label, url, group, note}]} or a bare list.
    // Entries without a label or an http(s) url are left out and named.
    static QVariantList readRegistry(const QString &path, QStringList *problems, bool *bareList = nullptr);

    explicit ActiveLinks(const Config &config, QObject *parent = nullptr);
    ~ActiveLinks() override;

    QVariantList services() const;
    QVariantMap tailnet() const { return m_tailnet; }
    QVariantList links() const;
    QStringList problems() const { return m_problems; }
    bool refreshing() const { return m_running > 0 || m_probing > 0; }
    QString checkedAt() const { return m_checkedAt.isValid() ? m_checkedAt.toString("HH:mm:ss") : QString(); }
    QString registry() const { return m_config.registry; }
    bool watching() const { return m_watching; }
    void setWatching(bool on);
    // A phone looked at the links: keep them fresh for two minutes.
    void touch();

    Q_INVOKABLE void refresh();
    // Adds to (or removes from) links.json, re-read first so what master
    // or an agent added meanwhile is kept. False with lastError.
    Q_INVOKABLE bool addLink(const QString &label, const QString &url, const QString &group, const QString &note);
    Q_INVOKABLE bool removeLink(const QString &url, const QString &label);
    Q_INVOKABLE QString lastError() const { return m_lastError; }

signals:
    void changed();
    void watchingChanged();

private:
    void run(const QString &program, const QStringList &args, std::function<void(bool, const QByteArray &, const QString &)> done);
    void finish();
    void probeAll();
    void probeTcp(const QString &key, const QString &host, int port);
    void probeHttp(const QString &key, const QString &url, int timeoutMs);
    void setState(const QString &key, const QString &state, const QString &detail = {});
    void loadRegistry();
    void updateTimer();

    Config m_config;
    QNetworkAccessManager m_net;
    QTimer m_timer;
    bool m_watching = false;
    qint64 m_touchedUntil = 0;
    int m_running = 0;
    int m_probing = 0;  // checks still out
    void probesDone();
    void probeEnded();
    QDateTime m_checkedAt;
    // Results of the last refresh, being gathered.
    QString m_ssOut, m_ssError;
    QByteArray m_statusOut, m_serveOut;
    QString m_statusError, m_serveError;
    QVariantList m_services;
    QVariantMap m_tailnet;
    QVariantList m_links;
    bool m_bareList = false;
    QStringList m_registryProblems;
    QStringList m_problems;
    // Health: key -> "up" | "down" | "" (not checked yet), and why.
    QHash<QString, QString> m_state;
    QHash<QString, QString> m_detail;
    QHash<QString, bool> m_http;  // local port key -> answered HTTP
    QString m_lastError;
};
