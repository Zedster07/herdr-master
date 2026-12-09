#include "activelinks.h"

#include <QLockFile>
#include <QRegularExpression>
#include <QScopeGuard>
#include <algorithm>
#include <functional>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTcpSocket>
#include <QUrl>

namespace {
bool isLoopback(const QString &a) {
    return a.startsWith("127.") || a == "::1" || a == "localhost";
}
bool isAny(const QString &a) {
    return a == "0.0.0.0" || a == "::" || a == "*";
}
QString text(const QJsonValue &v, int max) {
    return v.isString() ? v.toString().simplified().left(max) : QString();
}
// Processes whose ports are their own plumbing, not services to open:
// Claude Code's local helpers (a random port per session).
const QSet<QString> &plumbing() {
    static const QSet<QString> names{"claude"};
    return names;
}
}  // namespace

QList<ActiveLinks::Listener> ActiveLinks::parseSs(const QString &output) {
    QList<Listener> out;
    static const QRegularExpression proc("\\(\\(\"([^\"]+)\",pid=(\\d+)");
    for (const QString &raw : output.split('\n', Qt::SkipEmptyParts)) {
        const QStringList f = raw.simplified().split(' ');
        if (f.size() < 5 || f[0] != "LISTEN")
            continue;
        const QString local = f[3];
        const int colon = local.lastIndexOf(':');
        if (colon <= 0)
            continue;
        Listener l;
        bool ok = false;
        l.port = local.mid(colon + 1).toInt(&ok);
        if (!ok || l.port <= 0)
            continue;
        QString addr = local.left(colon);
        const int pct = addr.indexOf('%');
        if (pct >= 0) {
            l.iface = addr.mid(pct + 1);
            addr = addr.left(pct);
        }
        if (addr.startsWith('[') && addr.endsWith(']'))
            addr = addr.mid(1, addr.size() - 2);
        l.address = addr;
        const auto m = proc.match(raw);
        if (m.hasMatch()) {
            l.process = m.captured(1);
            l.pid = m.captured(2).toInt();
        }
        out << l;
    }
    return out;
}

QVariantMap ActiveLinks::parseStatus(const QByteArray &json) {
    QJsonParseError pe;
    const QJsonObject o = QJsonDocument::fromJson(json, &pe).object();
    if (pe.error != QJsonParseError::NoError || o.isEmpty())
        return {{"ok", false}, {"error", QObject::tr("tailscale status gave something that isn't JSON")}};
    const auto dns = [](const QJsonValue &v) {
        QString s = text(v, 253);
        if (s.endsWith('.'))
            s.chop(1);
        return s;
    };
    const auto ips = [](const QJsonValue &v) {
        QStringList list;
        for (const auto &x : v.toArray())
            if (x.isString())
                list << x.toString();
        return list;
    };
    const QJsonObject self = o["Self"].toObject();
    QVariantMap selfMap{{"name", text(self["HostName"], 100)}, {"dns", dns(self["DNSName"])},
                        {"ips", ips(self["TailscaleIPs"])}, {"online", self["Online"].toBool()},
                        {"os", text(self["OS"], 40)}};
    QVariantList peers;
    const QJsonObject peerMap = o["Peer"].toObject();
    for (auto it = peerMap.begin(); it != peerMap.end(); ++it) {
        const QJsonObject p = it.value().toObject();
        const QStringList pips = ips(p["TailscaleIPs"]);
        peers << QVariantMap{{"name", text(p["HostName"], 100)}, {"dns", dns(p["DNSName"])},
                             {"ip", pips.value(0)}, {"online", p["Online"].toBool()}, {"os", text(p["OS"], 40)},
                             {"lastSeen", text(p["LastSeen"], 40)}, {"active", p["Active"].toBool()}};
    }
    std::sort(peers.begin(), peers.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value("name").toString().compare(b.toMap().value("name").toString(), Qt::CaseInsensitive) < 0;
    });
    const QString state = text(o["BackendState"], 40);
    return {{"ok", true}, {"state", state}, {"self", selfMap}, {"peers", peers},
            {"suffix", text(o["MagicDNSSuffix"], 253)}};
}

QVariantList ActiveLinks::parseServe(const QByteArray &json, QStringList *problems) {
    QVariantList out;
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    // `tailscale serve status --json` prints nothing (or {}) when nothing is served.
    if (!json.trimmed().isEmpty() && !doc.isObject()) {
        if (problems)
            *problems << QObject::tr("What Tailscale serves can't be read (%1).").arg(pe.errorString());
        return out;
    }
    const QJsonObject o = doc.object();
    if (problems && !o["TCP"].toObject().isEmpty() && o["Web"].toObject().isEmpty())
        *problems << QObject::tr("Tailscale forwards plain TCP ports; only web (https) serves are listed here.");
    const QJsonObject web = o["Web"].toObject();
    for (auto it = web.begin(); it != web.end(); ++it) {
        const QString hostPort = it.key();
        const int colon = hostPort.lastIndexOf(':');
        const int port = colon > 0 ? hostPort.mid(colon + 1).toInt() : 443;
        const QJsonObject handlers = it.value().toObject()["Handlers"].toObject();
        for (auto h = handlers.begin(); h != handlers.end(); ++h) {
            const QString proxy = h.value().toObject()["Proxy"].toString();
            if (proxy.isEmpty()) {
                if (problems)
                    *problems << QObject::tr("Tailscale serves %1 from files or text, not a port; not checked here.").arg("https://" + hostPort + h.key());
                continue;
            }
            QVariantMap entry{{"url", "https://" + hostPort + h.key()}, {"port", port}, {"target", proxy}};
            const QUrl target(proxy);
            if (target.isValid() && isLoopback(target.host()) && target.port() > 0)
                entry["localPort"] = target.port();
            else if (target.isValid() && isLoopback(target.host()))
                entry["localPort"] = target.scheme() == "https" ? 443 : 80;
            out << entry;
        }
    }
    return out;
}

QString ActiveLinks::nameFor(int port, const QString &process, const QString &cmdline) {
    const QString c = cmdline.toLower();
    static const QList<QPair<QString, QString>> words{
        {"herdr-master", "Herdr Master phone page"}, {"whisper", "Whisper (speech to text)"},
        {"vite", "Vite dev server"}, {"next dev", "Next.js dev server"}, {"next-server", "Next.js server"},
        {"ollama", "Ollama"}, {"jupyter", "Jupyter"}, {"uvicorn", "Uvicorn (Python)"},
        {"gunicorn", "Gunicorn (Python)"}, {"runserver", "Django dev server"}, {"flask", "Flask dev server"},
        {"http.server", "Python file server"}, {"storybook", "Storybook"}, {"webpack", "webpack dev server"},
        {"astro", "Astro dev server"}, {"expo", "Expo"}, {"metro", "Metro bundler"}, {"flutter", "Flutter"},
        {"remote-debugging-port", "Chromium DevTools"}};
    // Whole words only: "vite" isn't "invite", "metro" isn't "metropolis".
    for (const auto &w : words) {
        const QRegularExpression word("(^|[^a-z0-9])" + QRegularExpression::escape(w.first) + "($|[^a-z0-9])");
        if (word.match(c).hasMatch() || process.toLower() == w.first)
            return w.second;
    }
    static const QHash<int, QString> ports{
        {8090, "Whisper (speech to text)"}, {11434, "Ollama"}, {5173, "Vite dev server"}, {3000, "Dev server"},
        {4200, "Angular dev server"}, {8000, "Web server"}, {8080, "Web server"}, {5432, "PostgreSQL"},
        {5433, "PostgreSQL"}, {6379, "Redis"}, {27017, "MongoDB"}, {3306, "MySQL"},
        {5037, "Android Debug Bridge"}, {8888, "Jupyter"}, {6006, "Storybook"}, {4321, "Astro dev server"},
        {8081, "Metro bundler"}, {9222, "Chromium DevTools"}};
    if (ports.contains(port))
        return ports.value(port);
    return process.isEmpty() ? QObject::tr("Port %1").arg(port) : process;
}

bool ActiveLinks::notHttp(int port) {
    static const QSet<int> tcpOnly{5432, 5433, 6379, 27017, 3306, 5037, 22, 53};
    return tcpOnly.contains(port);
}

QVariantList ActiveLinks::services(const QList<Listener> &listeners, const QVariantMap &status, const QVariantList &serves,
                                   const QHash<int, QString> &cmdlines, const QHash<int, QString> &projects) {
    const QVariantMap self = status.value("self").toMap();
    const QStringList tailnetIps = self.value("ips").toStringList();
    const QString dns = self.value("dns").toString();
    QString ip4;
    for (const QString &ip : tailnetIps)
        if (!ip.contains(':') && ip4.isEmpty())
            ip4 = ip;
    QMap<int, QList<Listener>> byPort;
    for (const Listener &l : listeners)
        byPort[l.port] << l;
    QHash<int, QVariantMap> servedBy;  // local port -> serve entry
    for (const auto &s : serves) {
        const QVariantMap m = s.toMap();
        if (m.contains("localPort") && !servedBy.contains(m.value("localPort").toInt()))
            servedBy.insert(m.value("localPort").toInt(), m);
    }
    QVariantList out;
    QSet<int> listed;
    for (auto it = byPort.begin(); it != byPort.end(); ++it) {
        const int port = it.key();
        QString process;
        int pid = 0;
        QStringList scopes, addresses;
        for (const Listener &l : it.value()) {
            if (process.isEmpty() && !l.process.isEmpty()) {
                process = l.process;
                pid = l.pid;
            }
            const QString scope = isLoopback(l.address) ? "local"
                                  : isAny(l.address)     ? "all"
                                  : (tailnetIps.contains(l.address) || l.iface == "tailscale0") ? "tailnet"
                                                                                                  : "lan";
            if (!scopes.contains(scope))
                scopes << scope;
            if (!addresses.contains(l.address))
                addresses << l.address;
        }
        // System ports: low ports with no owner we can see (DNS, printing,
        // ssh), and tailscaled's own (its peer API, the front of what
        // `tailscale serve` publishes, shown with the service it serves).
        if (process.isEmpty() && port < 1024)
            continue;
        if (process.isEmpty() && scopes == QStringList{"tailnet"})
            continue;
        if (plumbing().contains(process))
            continue;
        const QString scope = scopes.contains("all") ? "all" : scopes.contains("tailnet") ? "tailnet"
                              : scopes.contains("local") ? "local" : "lan";
        // Probed where it listens: a service only on ::1 refuses 127.0.0.1.
        const bool v4Loopback = std::any_of(addresses.begin(), addresses.end(), [](const QString &a) {
            return a.startsWith("127.") || a == "0.0.0.0" || a == "*" || a == "::" || a.isEmpty(); });
        const QString host = scopes.contains("all") || scopes.contains("local")
                                 ? (v4Loopback || !addresses.contains("::1") ? QStringLiteral("127.0.0.1") : QStringLiteral("::1"))
                                 : addresses.value(0);
        const QString hostUrl = host.contains(':') ? "[" + host + "]" : host;
        QVariantMap s{{"key", QString::number(port)},
                      {"port", port},
                      {"name", nameFor(port, process, cmdlines.value(pid))},
                      {"process", process},
                      {"project", projects.value(pid)},
                      {"otherUser", process.isEmpty()},
                      {"scope", scope},
                      {"addresses", addresses},
                      {"probeHost", host},
                      {"url", "http://" + hostUrl + ":" + QString::number(port) + "/"},
                      {"tcpOnly", notHttp(port)}};
        if ((scope == "all" || scope == "tailnet") && !dns.isEmpty()) {
            s["tailnetUrl"] = "http://" + dns + ":" + QString::number(port) + "/";
            s["tailnetHost"] = ip4;
        }
        if (servedBy.contains(port))
            s["servedUrl"] = servedBy.value(port).value("url");
        out << s;
        listed.insert(port);
    }
    // Published by `tailscale serve` with nothing behind it (or not local).
    for (const auto &v : serves) {
        const QVariantMap m = v.toMap();
        const int local = m.value("localPort").toInt();
        if (local > 0 && listed.contains(local))
            continue;
        out << QVariantMap{{"key", "serve:" + m.value("url").toString()},
                           {"port", local},
                           {"name", QObject::tr("Served by Tailscale")},
                           {"process", QString()},
                           {"project", QString()},
                           {"otherUser", false},
                           {"scope", "served"},
                           {"addresses", QStringList()},
                           {"target", m.value("target")},
                           {"missing", local > 0},
                           {"url", QString()},
                           {"servedUrl", m.value("url")},
                           {"tcpOnly", false}};
    }
    return out;
}

QVariantList ActiveLinks::readRegistry(const QString &path, QStringList *problems, bool *bareList) {
    QVariantList out;
    if (bareList)
        *bareList = false;
    if (path.isEmpty())
        return out;
    QFile f(path);
    if (!f.exists())
        return out;
    if (!f.open(QIODevice::ReadOnly)) {
        problems->append(QObject::tr("links.json can't be read: %1").arg(f.errorString()));
        return out;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError) {
        problems->append(QObject::tr("links.json isn't valid JSON (%1); no saved links are shown.").arg(pe.errorString()));
        return out;
    }
    QJsonArray list;
    if (doc.isArray()) {
        list = doc.array();
        if (bareList)
            *bareList = true;
    } else if (doc.object()["links"].isArray()) {
        list = doc.object()["links"].toArray();
    } else {
        problems->append(QObject::tr("links.json has no \"links\" list; no saved links are shown."));
        return out;
    }
    int n = 0;
    for (const auto &v : list) {
        ++n;
        const QJsonObject o = v.toObject();
        const QString label = text(o["label"], 100);
        const QString url = o["url"].isString() ? o["url"].toString().trimmed() : QString();
        const QUrl u(url, QUrl::StrictMode);
        if (label.isEmpty() || !u.isValid() || (u.scheme() != "http" && u.scheme() != "https") || u.host().isEmpty()) {
            problems->append(QObject::tr("links.json entry %1 is left out: it needs a label and an http(s) url.").arg(n));
            continue;
        }
        out << QVariantMap{{"label", label}, {"url", url}, {"group", text(o["group"], 40)}, {"note", text(o["note"], 300)}};
    }
    return out;
}

ActiveLinks::ActiveLinks(const Config &config, QObject *parent) : QObject(parent), m_config(config) {
    m_timer.setInterval(m_config.refreshMs);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        if (!m_watching && QDateTime::currentMSecsSinceEpoch() > m_touchedUntil) {
            m_timer.stop();
            return;
        }
        refresh();
    });
    loadRegistry();
}

ActiveLinks::~ActiveLinks() {
    // Checks still running when the app quits: stopped, not left behind.
    for (QProcess *p : findChildren<QProcess *>()) {
        p->disconnect();
        p->kill();
        p->waitForFinished(500);
    }
}

void ActiveLinks::setWatching(bool on) {
    if (m_watching == on)
        return;
    m_watching = on;
    emit watchingChanged();
    if (on)
        refresh();
    updateTimer();
}

void ActiveLinks::touch() {
    const bool fresh = m_checkedAt.isValid() && m_checkedAt.msecsTo(QDateTime::currentDateTime()) < m_config.refreshMs;
    m_touchedUntil = QDateTime::currentMSecsSinceEpoch() + 120000;
    if (!fresh && m_running == 0)
        refresh();
    updateTimer();
}

void ActiveLinks::updateTimer() {
    const bool want = m_watching || QDateTime::currentMSecsSinceEpoch() <= m_touchedUntil;
    if (want && !m_timer.isActive())
        m_timer.start();
}

void ActiveLinks::run(const QString &program, const QStringList &args,
                      std::function<void(bool, const QByteArray &, const QString &)> done) {
    auto *p = new QProcess(this);
    auto *timer = new QTimer(p);
    timer->setSingleShot(true);
    auto finished = std::make_shared<bool>(false);
    const auto end = [p, finished, done](bool ok, const QString &error) {
        if (*finished)
            return;
        *finished = true;
        done(ok, ok ? p->readAllStandardOutput() : QByteArray(), error);
        p->deleteLater();
    };
    connect(timer, &QTimer::timeout, p, [p, end, program] {
        p->kill();
        end(false, QObject::tr("%1 didn't answer within 5 seconds").arg(QFileInfo(program).fileName()));
    });
    connect(p, &QProcess::errorOccurred, p, [p, end, program](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            end(false, QObject::tr("%1 isn't installed or can't be started").arg(QFileInfo(program).fileName()));
        else if (e != QProcess::Timedout)
            end(false, p->errorString());
    });
    connect(p, &QProcess::finished, p, [p, end](int code, QProcess::ExitStatus st) {
        if (st != QProcess::NormalExit || code != 0) {
            const QString err = QString::fromUtf8(p->readAllStandardError()).simplified().left(300);
            end(false, err.isEmpty() ? QObject::tr("exit %1").arg(code) : err);
        } else {
            end(true, {});
        }
    });
    p->start(program, args);
    timer->start(5000);
}

void ActiveLinks::refresh() {
    if (m_running > 0 || m_probing > 0)
        return;
    m_running = 3;
    emit changed();
    run(m_config.ss, {"-ltnpH"}, [this](bool ok, const QByteArray &out, const QString &error) {
        m_ssOut = ok ? QString::fromUtf8(out) : QString();
        m_ssError = ok ? QString() : error;
        if (--m_running == 0)
            finish();
    });
    run(m_config.tailscale, {"status", "--json"}, [this](bool ok, const QByteArray &out, const QString &error) {
        m_statusOut = out;
        m_statusError = ok ? QString() : error;
        if (--m_running == 0)
            finish();
    });
    run(m_config.tailscale, {"serve", "status", "--json"}, [this](bool ok, const QByteArray &out, const QString &error) {
        m_serveOut = out;
        m_serveError = ok ? QString() : error;
        if (--m_running == 0)
            finish();
    });
}

void ActiveLinks::finish() {
    QStringList problems;
    if (!m_ssError.isEmpty())
        problems << tr("The listening ports can't be read (ss): %1").arg(m_ssError);
    const QList<Listener> listeners = parseSs(m_ssOut);
    QVariantMap status;
    if (!m_statusError.isEmpty())
        status = {{"ok", false}, {"error", m_statusError}};
    else
        status = parseStatus(m_statusOut);
    if (status.value("ok").toBool() && status.value("state").toString() != "Running")
        status["error"] = tr("Tailscale is %1, not running.").arg(status.value("state").toString().isEmpty()
                                                                       ? tr("in an unknown state") : status.value("state").toString());
    QVariantList serves;
    if (m_serveError.isEmpty())
        serves = parseServe(m_serveOut, &problems);
    else if (status.value("ok").toBool())
        problems << tr("What Tailscale serves can't be read: %1").arg(m_serveError);
    QHash<int, QString> cmdlines, projects;
    for (const Listener &l : listeners) {
        if (l.pid <= 0 || cmdlines.contains(l.pid))
            continue;
        QFile f(QString("/proc/%1/cmdline").arg(l.pid));
        cmdlines.insert(l.pid, f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(4096)).replace(QChar(0), ' ') : QString());
        const QString cwd = QFileInfo(QString("/proc/%1/cwd").arg(l.pid)).symLinkTarget();
        projects.insert(l.pid, cwd.isEmpty() || cwd == QDir::homePath() || cwd == "/" ? QString() : QFileInfo(cwd).fileName());
    }
    m_services = services(listeners, status, serves, cmdlines, projects);
    QVariantMap tailnet = status;
    tailnet["serves"] = serves;
    m_tailnet = tailnet;
    loadRegistry();
    m_problems = problems + m_registryProblems;
    // What isn't listed any more has no dot to keep.
    QSet<QString> keep;
    for (const auto &v : std::as_const(m_services)) {
        const QVariantMap s = v.toMap();
        keep << "svc:" + s.value("key").toString() << "tn:" + s.value("key").toString()
             << "srv:" + s.value("servedUrl").toString();
    }
    for (const auto &v : std::as_const(m_links))
        keep << "link:" + v.toMap().value("url").toString();
    for (const QString &k : m_state.keys())
        if (!keep.contains(k)) {
            m_state.remove(k);
            m_detail.remove(k);
        }
    emit changed();
    probeAll();
    if (m_probing == 0)
        probesDone();
}

void ActiveLinks::probesDone() {
    // "Checked at" once the dots say this round's answers.
    m_checkedAt = QDateTime::currentDateTime();
    emit changed();
}

void ActiveLinks::probeEnded() {
    if (m_probing > 0 && --m_probing == 0)
        probesDone();
}

void ActiveLinks::probeAll() {
    for (const auto &v : m_services) {
        const QVariantMap s = v.toMap();
        const QString key = s.value("key").toString();
        if (s.value("scope").toString() == "served") {
            if (s.value("missing").toBool())
                setState("svc:" + key, "down", tr("nothing listens on %1").arg(s.value("target").toString()));
        } else {
            probeTcp("svc:" + key, s.value("probeHost").toString(), s.value("port").toInt());
            if (!s.value("tcpOnly").toBool())
                probeHttp("http:" + key, s.value("url").toString(), m_config.probeMs);
            if (!s.value("tailnetHost").toString().isEmpty())
                probeTcp("tn:" + key, s.value("tailnetHost").toString(), s.value("port").toInt());
        }
        if (!s.value("servedUrl").toString().isEmpty())
            probeHttp("srv:" + s.value("servedUrl").toString(), s.value("servedUrl").toString(), 3000);
    }
    for (const auto &v : m_links)
        probeHttp("link:" + v.toMap().value("url").toString(), v.toMap().value("url").toString(), m_config.remoteMs);
}

void ActiveLinks::probeTcp(const QString &key, const QString &host, int port) {
    ++m_probing;
    auto *socket = new QTcpSocket(this);
    connect(socket, &QObject::destroyed, this, &ActiveLinks::probeEnded);
    auto *timer = new QTimer(socket);
    timer->setSingleShot(true);
    connect(socket, &QTcpSocket::connected, socket, [this, socket, key] {
        setState(key, "up");
        socket->abort();
        socket->deleteLater();
    });
    connect(socket, &QTcpSocket::errorOccurred, socket, [this, socket, key] {
        setState(key, "down", socket->errorString());
        socket->deleteLater();
    });
    connect(timer, &QTimer::timeout, socket, [this, socket, key] {
        setState(key, "down", tr("no answer within %1 s").arg(m_config.probeMs / 1000.0));
        socket->abort();
        socket->deleteLater();
    });
    socket->connectToHost(host, quint16(port));
    timer->start(m_config.probeMs);
}

void ActiveLinks::probeHttp(const QString &key, const QString &url, int timeoutMs) {
    const QUrl target(url, QUrl::StrictMode);
    if (!target.isValid() || (target.scheme() != "http" && target.scheme() != "https") || target.host().isEmpty()) {
        if (!key.startsWith("http:"))
            setState(key, "down", tr("not an address that can be checked"));
        return;
    }
    ++m_probing;
    QNetworkRequest request{target};
    request.setTransferTimeout(timeoutMs);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setMaximumRedirectsAllowed(5);
    request.setHeader(QNetworkRequest::UserAgentHeader, "herdr-master-links");
    QNetworkReply *reply = m_net.get(request);
    // Only the status matters: stop reading after the first bytes.
    connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > 65536)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, key] {
        reply->deleteLater();
        const auto done = qScopeGuard([this] { probeEnded(); });
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (key.startsWith("http:")) {
            // Web or not: yes on any HTTP answer, no only when it answered
            // something that isn't HTTP; a timeout or refusal says neither.
            const auto e = reply->error();
            if (code > 0)
                m_http.insert(key.mid(5), true);
            else if (e == QNetworkReply::ProtocolFailure || e == QNetworkReply::RemoteHostClosedError
                     || e == QNetworkReply::UnknownNetworkError)
                m_http.insert(key.mid(5), false);
            else
                m_http.remove(key.mid(5));
            emit changed();
            return;
        }
        if (code > 0 && code < 500)
            setState(key, "up", QString::number(code));
        else if (code >= 500)
            setState(key, "down", tr("HTTP %1").arg(code));
        else
            setState(key, "down", reply->errorString());
    });
}

void ActiveLinks::setState(const QString &key, const QString &state, const QString &detail) {
    if (m_state.value(key) == state && m_detail.value(key) == detail)
        return;
    m_state.insert(key, state);
    m_detail.insert(key, detail);
    emit changed();
}

QVariantList ActiveLinks::services() const {
    QVariantList out;
    for (const auto &v : m_services) {
        QVariantMap s = v.toMap();
        const QString key = s.value("key").toString();
        s["up"] = m_state.value("svc:" + key);
        s["detail"] = m_detail.value("svc:" + key);
        s["http"] = m_http.contains(key) ? QVariant(m_http.value(key)) : QVariant();
        if (s.contains("tailnetUrl")) {
            s["tailnetUp"] = m_state.value("tn:" + key);
            s["tailnetDetail"] = m_detail.value("tn:" + key);
        }
        if (s.contains("servedUrl")) {
            const QString k = "srv:" + s.value("servedUrl").toString();
            s["servedUp"] = s.value("missing").toBool() ? QStringLiteral("down") : m_state.value(k);
            s["servedDetail"] = s.value("missing").toBool() ? m_detail.value("svc:" + key) : m_detail.value(k);
        }
        out << s;
    }
    return out;
}

QVariantList ActiveLinks::links() const {
    QVariantList out;
    for (const auto &v : m_links) {
        QVariantMap l = v.toMap();
        l["up"] = m_state.value("link:" + l.value("url").toString());
        l["detail"] = m_detail.value("link:" + l.value("url").toString());
        out << l;
    }
    return out;
}

void ActiveLinks::loadRegistry() {
    m_registryProblems.clear();
    m_links = readRegistry(m_config.registry, &m_registryProblems, &m_bareList);
}

namespace {
// The file as it is now: its list (entries kept whole, unknown fields
// included) and whether it was a bare list. False if it can't be edited.
// The file is kept whole: *top gets the object form's other fields, *bytes
// what was read (to see whether someone wrote meanwhile).
bool rawRegistry(const QString &path, QJsonArray *list, bool *bare, QString *error, QJsonObject *top = nullptr,
                 QByteArray *bytes = nullptr) {
    *bare = false;
    QFile f(path);
    if (!f.exists())
        return true;
    if (!f.open(QIODevice::ReadOnly)) {
        *error = QObject::tr("links.json can't be read: %1").arg(f.errorString());
        return false;
    }
    const QByteArray data = f.readAll();
    if (bytes)
        *bytes = data;
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &pe);
    if (pe.error != QJsonParseError::NoError) {
        *error = QObject::tr("links.json isn't valid JSON (%1); fix it first, nothing was changed.").arg(pe.errorString());
        return false;
    }
    if (doc.isArray()) {
        *list = doc.array();
        *bare = true;
        return true;
    }
    if (doc.object()["links"].isArray() || !doc.object().contains("links")) {
        *list = doc.object()["links"].toArray();
        if (top)
            *top = doc.object();
        return true;
    }
    *error = QObject::tr("links.json's \"links\" isn't a list; nothing was changed.");
    return false;
}

bool saveRegistry(const QString &path, const QJsonArray &list, bool bare, QString *error, QJsonObject top = {}) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        *error = f.errorString();
        return false;
    }
    if (!top.contains("v"))
        top["v"] = 1;
    top["links"] = list;
    const QJsonDocument doc = bare ? QJsonDocument(list) : QJsonDocument(top);
    f.write(doc.toJson(QJsonDocument::Indented));
    if (!f.commit()) {
        *error = f.errorString();
        return false;
    }
    return true;
}

// Read, change, write, with master or an agent possibly writing too: the
// change is made again on what they wrote if the file moved meanwhile, and
// the write itself holds links.json.lock (agents may take it too).
bool editRegistry(const QString &path, const std::function<bool(QJsonArray &, QString *)> &change, QString *error) {
    QLockFile lock(path + ".lock");
    lock.setStaleLockTime(10000);
    if (!lock.tryLock(3000)) {
        *error = QObject::tr("links.json is being changed by someone else; try again.");
        return false;
    }
    for (int attempt = 0; attempt < 3; ++attempt) {
        QJsonArray list;
        bool bare = false;
        QJsonObject top;
        QByteArray before;
        if (!rawRegistry(path, &list, &bare, error, &top, &before))
            return false;
        if (!change(list, error))
            return false;
        QFile again(path);
        const QByteArray now = again.open(QIODevice::ReadOnly) ? again.readAll() : QByteArray();
        if (now != before)
            continue;  // someone wrote meanwhile: on their version
        QString saveError;
        if (!saveRegistry(path, list, bare, &saveError, top)) {
            *error = QObject::tr("links.json couldn't be saved: %1").arg(saveError);
            return false;
        }
        return true;
    }
    *error = QObject::tr("links.json keeps changing; try again.");
    return false;
}
}  // namespace

bool ActiveLinks::addLink(const QString &label, const QString &url, const QString &group, const QString &note) {
    m_lastError.clear();
    const QString l = label.simplified(), u = url.trimmed(), g = group.simplified(), n = note.simplified();
    const QUrl parsed(u, QUrl::StrictMode);
    if (m_config.registry.isEmpty())
        m_lastError = tr("This run has no links.json.");
    else if (l.isEmpty() || l.size() > 100)
        m_lastError = tr("Give the link a name (up to 100 characters).");
    else if (!parsed.isValid() || (parsed.scheme() != "http" && parsed.scheme() != "https") || parsed.host().isEmpty())
        m_lastError = tr("The address must start with http:// or https://.");
    else if (g.size() > 40 || n.size() > 300)
        m_lastError = tr("The group is up to 40 characters, the note up to 300.");
    if (!m_lastError.isEmpty()) {
        emit changed();
        return false;
    }
    const QJsonObject entry{{"label", l}, {"url", u}, {"group", g}, {"note", n},
                            {"added_by", "user"}, {"added_at", QDateTime::currentDateTime().toString(Qt::ISODate)}};
    const bool ok = editRegistry(m_config.registry, [&](QJsonArray &list, QString *error) {
        for (const auto &v : std::as_const(list))
            if (v.toObject()["url"].toString().trimmed() == u) {
                *error = tr("That address is already listed.");
                return false;
            }
        list.append(entry);
        return true;
    }, &m_lastError);
    if (!ok) {
        emit changed();
        return false;
    }
    loadRegistry();
    m_problems.removeIf([](const QString &p) { return p.startsWith("links.json"); });
    m_problems += m_registryProblems;
    emit changed();
    probeHttp("link:" + u, u, m_config.remoteMs);
    return true;
}

bool ActiveLinks::removeLink(const QString &url, const QString &label) {
    m_lastError.clear();
    if (m_config.registry.isEmpty()) {
        m_lastError = tr("This run has no links.json.");
        emit changed();
        return false;
    }
    // By its address (the app refuses a second entry with the same one);
    // the name only picks between hand-made duplicates.
    const QString u = url.trimmed();
    const bool ok = editRegistry(m_config.registry, [&](QJsonArray &list, QString *error) {
        int found = -1;
        for (int i = 0; i < list.size(); ++i) {
            const QJsonObject o = list.at(i).toObject();
            if (o["url"].toString().trimmed() != u)
                continue;
            if (found < 0 || o["label"].toString().simplified().left(100) == label)
                found = i;
        }
        if (found < 0) {
            *error = tr("That link isn't in links.json any more.");
            return false;
        }
        list.removeAt(found);
        return true;
    }, &m_lastError);
    loadRegistry();
    m_problems.removeIf([](const QString &p) { return p.startsWith("links.json"); });
    m_problems += m_registryProblems;
    emit changed();
    return ok;
}
