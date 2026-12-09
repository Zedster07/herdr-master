#include "tailscalecheck.h"

#include "herdrrun.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>

TailscaleCheck::TailscaleCheck(const QString &program, QObject *parent)
    : QObject(parent), m_program(program) {
    connect(&m_timer, &QTimer::timeout, this, &TailscaleCheck::check);
}

void TailscaleCheck::setPorts(int localPort, int httpsPort) {
    m_localPort = localPort;
    m_httpsPort = httpsPort;
}

void TailscaleCheck::start(int intervalMs) {
    m_timer.start(intervalMs);
    check();
}

void TailscaleCheck::stop() {
    m_timer.stop();
    ++m_generation;  // a check in flight no longer counts
    m_checking = false;
    m_result = {};
    emit changed();
}

static bool proxiesTo(const QString &proxy, int port) {
    // tailscale writes "http://127.0.0.1:47615"; older configs may hold
    // "localhost:47615" or a bare port.
    QString p = proxy.trimmed();
    if (p == QString::number(port))
        return true;
    if (!p.contains("://"))
        p = "http://" + p;
    const QUrl url(p);
    const QString host = url.host();
    return url.port() == port && (host == "127.0.0.1" || host == "localhost" || host == "::1");
}

// Walks a ServeConfig and its Foreground sessions.
static void walkServe(const QJsonObject &config, int localPort, int httpsPort, bool *served, bool *funnel) {
    const QJsonObject web = config["Web"].toObject();
    const QJsonObject allowFunnel = config["AllowFunnel"].toObject();
    for (auto it = web.begin(); it != web.end(); ++it) {
        const QString hostPort = it.key();
        const bool ours = hostPort.endsWith(":" + QString::number(httpsPort));
        bool toUs = false;
        const QJsonObject handlers = it.value().toObject()["Handlers"].toObject();
        for (auto h = handlers.begin(); h != handlers.end(); ++h)
            toUs |= proxiesTo(h.value().toObject()["Proxy"].toString(), localPort);
        if (toUs && ours)
            *served = true;
        // Funnel on anything that reaches our port, or on our https port.
        if ((toUs || ours) && allowFunnel.value(hostPort).toBool())
            *funnel = true;
    }
    const QJsonObject foreground = config["Foreground"].toObject();
    for (auto it = foreground.begin(); it != foreground.end(); ++it)
        walkServe(it.value().toObject(), localPort, httpsPort, served, funnel);
}

TailscaleCheck::Result TailscaleCheck::parse(const QByteArray &status, const QByteArray &serve, int localPort,
                                             int httpsPort) {
    Result r;
    r.checked = true;
    QJsonParseError e;
    const QJsonDocument s = QJsonDocument::fromJson(status, &e);
    if (e.error != QJsonParseError::NoError || !s.isObject()) {
        r.error = QObject::tr("tailscale status isn't JSON (%1)").arg(e.errorString());
        return r;
    }
    const QJsonObject st = s.object();
    r.state = st["BackendState"].toString();
    r.loggedIn = r.state == "Running";
    const QJsonObject self = st["Self"].toObject();
    r.host = self["DNSName"].toString();
    if (r.host.endsWith('.'))
        r.host.chop(1);
    const QString uid = QString::number(self["UserID"].toVariant().toLongLong());
    r.login = st["User"].toObject()[uid].toObject()["LoginName"].toString();

    const QJsonDocument v = QJsonDocument::fromJson(serve.trimmed().isEmpty() ? QByteArray("{}") : serve, &e);
    if (e.error != QJsonParseError::NoError || !v.isObject()) {
        r.error = QObject::tr("tailscale serve status isn't JSON (%1)").arg(e.errorString());
        return r;
    }
    walkServe(v.object(), localPort, httpsPort, &r.served, &r.funnel);
    return r;
}

void TailscaleCheck::check() {
    if (m_checking)
        return;
    m_checking = true;
    const int generation = m_generation;
    HerdrRun::run(this, m_program, {"status", "--json"}, 10000,
                  [=](bool, const QJsonObject &, const QString &statusError, const QByteArray &status) {
        if (generation != m_generation)
            return;
        // `tailscale status` exits 1 when logged out but still prints JSON,
        // so the output decides, not the exit code.
        HerdrRun::run(this, m_program, {"serve", "status", "--json"}, 10000,
                      [=](bool ok, const QJsonObject &, const QString &error, const QByteArray &serve) {
            if (generation != m_generation)
                return;
            m_checking = false;
            Result r = parse(status, serve, m_localPort, m_httpsPort);
            // `tailscale status` exits 1 when logged out, so its error
            // counts only when it printed nothing usable.
            if (status.trimmed().isEmpty())
                r.error = tr("%1 status: %2").arg(m_program, statusError.isEmpty() ? tr("no output") : statusError);
            else if (!ok && r.error.isEmpty() && serve.trimmed().isEmpty())
                r.error = tr("tailscale serve status failed: %1").arg(error);
            finish(r);
        });
    });
}

void TailscaleCheck::finish(const Result &r) {
    const bool same = r.checked == m_result.checked && r.loggedIn == m_result.loggedIn && r.host == m_result.host
                      && r.login == m_result.login && r.served == m_result.served && r.funnel == m_result.funnel
                      && r.error == m_result.error;
    m_result = r;
    if (!same)
        emit changed();
}

QString TailscaleCheck::serveCommand() const {
    return QString("sudo tailscale serve --bg --https=%1 http://127.0.0.1:%2").arg(m_httpsPort).arg(m_localPort);
}

QString TailscaleCheck::problem() const {
    const Result &r = m_result;
    if (!r.checked)
        return tr("checking Tailscale…");
    if (!r.error.isEmpty())
        return tr("Tailscale couldn't be checked: %1").arg(r.error);
    if (r.funnel)
        return tr("Funnel is on for this port, so the page would be public: phone access refuses everything. Turn it off with: tailscale funnel --https=%1 off").arg(m_httpsPort);
    if (!r.loggedIn)
        return r.state == "Stopped"
                   ? tr("Tailscale is stopped on this machine. Run sudo tailscale up first, then the serve command.")
                   : tr("Tailscale is logged out on this machine. Run sudo tailscale up first, then the serve command.");
    if (r.host.isEmpty())
        return tr("Tailscale gives this machine no tailnet name (MagicDNS off?), so the page has no address.");
    if (!r.served)
        return tr("The page isn't served on your tailnet yet. Run once: %1").arg(serveCommand());
    return {};
}

QString TailscaleCheck::url() const {
    if (!m_result.ok() || m_result.host.isEmpty())
        return {};
    return QString("https://%1:%2").arg(m_result.host).arg(m_httpsPort);
}
