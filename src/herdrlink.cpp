#include "herdrlink.h"

#include <algorithm>
#include <string>

// Anything that adds or removes panes, tabs or workspaces: take a new
// snapshot. A whole workspace closing doesn't report each pane.
static const std::string kTopologyEvents[] = {
    "pane.created", "pane.closed", "pane.exited", "pane.agent_detected",
    "tab.created", "tab.closed", "workspace.created", "workspace.closed", "workspace.renamed",
};

#include "herdrrun.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

HerdrLink::HerdrLink(const QString &socketPath, const QString &program, QObject *parent)
    : QObject(parent), m_socketPath(socketPath), m_program(program) {
    m_reconnect.setSingleShot(true);
    connect(&m_reconnect, &QTimer::timeout, this, &HerdrLink::start);
    m_reconcile.setInterval(30000);
    connect(&m_reconcile, &QTimer::timeout, this, &HerdrLink::checkNames);
    m_lateNames.setSingleShot(true);
    connect(&m_lateNames, &QTimer::timeout, this, [this] {
        checkNames();
        // Two looks: 2 s and 8 s after the snapshot.
        if (++m_lateChecks < 2)
            m_lateNames.start(6000);
    });
    connect(&m_socket, &QLocalSocket::connected, this, &HerdrLink::snapshot);
    connect(&m_socket, &QLocalSocket::readyRead, this, &HerdrLink::readSocket);
    connect(&m_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError e) {
        if (m_restarting)
            return;
        const bool down = e == QLocalSocket::ServerNotFoundError || e == QLocalSocket::ConnectionRefusedError;
        if (down != m_serverDown) {
            m_serverDown = down;
            m_error.clear();  // make fail() report the change
        }
        fail(down ? tr("herdr server not running (%1)").arg(m_socket.errorString())
                  : tr("Can't talk to herdr's server (%1)").arg(m_socket.errorString()));
    });
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        if (m_available && !m_restarting)
            fail(tr("Lost the connection to herdr"));
    });

    // The two list calls run one after the other on one QProcess.
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            fail(tr("Could not run %1: %2").arg(m_program, m_process.errorString()));
    });
    connect(&m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        // Stopped by fail(): the error that stopped it is the one to show.
        if (m_step == 0)
            return;
        const QByteArray out = m_process.readAllStandardOutput();
        // The workspace list only adds labels: without it the rest still works.
        if ((status != QProcess::NormalExit || code != 0) && m_step != 3) {
            fail(tr("herdr %1 failed").arg(m_step == 1 ? QStringLiteral("pane list") : QStringLiteral("agent list")));
            return;
        }
        if (m_step == 1) {
            m_paneList = out;
            m_step = 2;
            m_process.start(m_program, {"agent", "list"});
            return;
        }
        if (m_step == 2) {
            m_agentList = out;
            m_step = 3;
            m_process.start(m_program, {"workspace", "list"});
            return;
        }
        m_step = 0;
        m_workspaces = QJsonDocument::fromJson(out).object()["result"].toObject()["workspaces"].toArray();
        m_paneStatus.clear();
        m_paneName.clear();
        const auto panes = QJsonDocument::fromJson(m_paneList).object()["result"].toObject()["panes"].toArray();
        m_panes = panes;
        for (const auto &p : panes) {
            const auto o = p.toObject();
            m_paneStatus.insert(o["pane_id"].toString(), o["agent_status"].toString());
        }
        const auto agents = QJsonDocument::fromJson(m_agentList).object()["result"].toObject()["agents"].toArray();
        for (const auto &a : agents) {
            const auto o = a.toObject();
            const QString pane = o["pane_id"].toString();
            if (!o["name"].toString().isEmpty())
                m_paneName.insert(pane, o["name"].toString());
            if (!m_paneStatus.contains(pane))
                m_paneStatus.insert(pane, o["agent_status"].toString());
        }
        subscribe();
    });
}

HerdrLink::~HerdrLink() {
    // Shutting down is not a lost connection: stop listening first, so
    // nothing is reported to owners already being destroyed.
    m_reconnect.stop();
    m_reconcile.stop();
    m_lateNames.stop();
    disconnect(&m_socket, nullptr, this, nullptr);
    disconnect(&m_process, nullptr, this, nullptr);
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished(1000);
    }
    m_socket.abort();
}

void HerdrLink::start() {
    m_buffer.clear();
    m_restarting = true;
    m_socket.abort();
    m_restarting = false;
    if (!QFileInfo::exists(m_socketPath)) {
        if (!m_serverDown) {
            m_serverDown = true;
            m_error.clear();
        }
        fail(tr("herdr server not running (no socket at %1)").arg(m_socketPath));
        return;
    }
    m_socket.connectToServer(m_socketPath);
}

void HerdrLink::refresh() {
    if (m_available)
        reconnect(0);
}

void HerdrLink::reconnect(int delay) {
    // Dropping the socket on purpose is not a lost connection.
    m_restarting = true;
    m_socket.abort();
    m_restarting = false;
    m_reconnect.start(delay);
}

void HerdrLink::fail(const QString &error) {
    const bool was = m_available;
    m_available = false;
    if (error != m_error || was) {
        m_error = error;
        emit changed();
    }
    if (m_process.state() != QProcess::NotRunning)
        m_process.kill();
    m_step = 0;
    m_reconcile.stop();
    m_lateNames.stop();
    reconnect(5000);
}

void HerdrLink::snapshot() {
    if (m_process.state() != QProcess::NotRunning)
        return;
    m_step = 1;
    m_process.start(m_program, {"pane", "list"});
}

void HerdrLink::subscribe() {
    QJsonArray subs;
    for (const std::string &type : kTopologyEvents)
        subs.append(QJsonObject{{"type", QString::fromStdString(type)}});
    for (auto it = m_paneStatus.begin(); it != m_paneStatus.end(); ++it)
        subs.append(QJsonObject{{"type", "pane.agent_status_changed"}, {"pane_id", it.key()}});
    const QJsonObject request{{"id", "dash"}, {"method", "events.subscribe"},
                              {"params", QJsonObject{{"subscriptions", subs}}}};
    m_socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    m_socket.flush();
    m_serverDown = false;
    m_available = true;
    m_error.clear();
    m_reconcile.start();
    m_lateChecks = 0;
    m_lateNames.start(2000);
    emit changed();
}

void HerdrLink::checkNames() {
    if (!m_available || m_checking || m_step != 0)
        return;
    m_checking = true;
    HerdrRun::run(this, m_program, {"agent", "list"}, 10000,
                  [this](bool ok, const QJsonObject &result, const QString &, const QByteArray &) {
        m_checking = false;
        if (!ok || !m_available || m_step != 0)
            return;
        QHash<QString, QString> names;
        for (const auto &a : result["agents"].toArray()) {
            const auto o = a.toObject();
            if (!o["name"].toString().isEmpty())
                names.insert(o["pane_id"].toString(), o["name"].toString());
        }
        if (names != m_paneName)
            reconnect(0);
    });
}

void HerdrLink::readSocket() {
    m_buffer += m_socket.readAll();
    bool dirty = false;
    int newline;
    while ((newline = m_buffer.indexOf('\n')) >= 0) {
        const QByteArray line = m_buffer.left(newline).trimmed();
        m_buffer.remove(0, newline + 1);
        if (line.isEmpty())
            continue;
        const QJsonObject msg = QJsonDocument::fromJson(line).object();
        const QString event = msg["event"].toString();
        const QJsonObject data = msg["data"].toObject();
        if (msg.contains("error") && msg["id"].toString() == "dash") {
            fail(tr("herdr refused the subscription: %1")
                     .arg(msg["error"].toObject()["message"].toString()));
            return;
        }
        if (std::find(std::begin(kTopologyEvents), std::end(kTopologyEvents), event.toStdString())
            != std::end(kTopologyEvents)) {
            // Panes changed: take a fresh snapshot and subscribe again, on a
            // new connection, like herdr-watch does.
            reconnect(300);
            return;
        }
        if (event == "pane.agent_status_changed") {
            const QString pane = data["pane_id"].toString();
            const QString status = data["agent_status"].toString();
            // A named agent going to "unknown" is usually its process exiting
            // (Claude's /exit): look again so the name is dropped.
            if (status == "unknown" && m_paneName.contains(pane)) {
                reconnect(300);
                return;
            }
            if (m_paneStatus.value(pane) != status) {
                m_paneStatus.insert(pane, status);
                dirty = true;
            }
        }
    }
    if (dirty)
        emit changed();
}

QHash<QString, QString> HerdrLink::agents() const {
    QHash<QString, QString> result;
    for (auto it = m_paneName.begin(); it != m_paneName.end(); ++it)
        result.insert(it.value(), m_paneStatus.value(it.key(), "unknown"));
    return result;
}
