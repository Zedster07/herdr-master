#include "masterkeeper.h"

#include "herdrrun.h"
#include "sessions.h"
#include "workspaces.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>

MasterKeeper::MasterKeeper(const Config &config, QObject *parent) : QObject(parent), m_config(config) {
    if (m_config.cwd.isEmpty())
        m_config.cwd = QDir::homePath();
    m_grace.setSingleShot(true);
    m_grace.setInterval(10000);
    connect(&m_grace, &QTimer::timeout, this, &MasterKeeper::check);
}

bool MasterKeeper::adopted() const {
    return m_freshCwd.isEmpty() || QFileInfo::exists(freshMarker()) || QFileInfo::exists(m_config.stateFile);
}

void MasterKeeper::setConflict(const QString &cwd) {
    const bool was = conflict();
    const bool held = holdsMessages();
    m_conflictCwd = cwd;
    if (!cwd.isEmpty())
        setState(tr("Your herdr already has an agent named “%1” (in %2) that Herdr Master didn't start, so nothing is "
                    "sent to it and Herdr Master's own master isn't started. Rename yours (herdr agent rename %1 <new name>) "
                    "and it starts by itself.").arg(m_config.agent, cwd));
    else if (was)
        setState({});
    if (was != conflict() || held != holdsMessages())
        emit conflictChanged();
}

void MasterKeeper::adopt() {
    QFile marker(freshMarker());
    if (!marker.open(QIODevice::WriteOnly) || marker.write(QDateTime::currentDateTime().toString(Qt::ISODate).toUtf8()) < 0) {
        emit notice(tr("%1 couldn't be written (%2): after a restart, master may not be recognised as the app's own.")
                        .arg(freshMarker(), marker.errorString()));
        return;
    }
    marker.close();
    emit conflictChanged();  // messages for master may go out now
}

void MasterKeeper::setState(const QString &state) {
    if (state == m_state)
        return;
    m_state = state;
    emit stateChanged();
}

void MasterKeeper::setTopology(bool available, const QHash<QString, QString> &agents, const QJsonArray &workspaces,
                               const QJsonArray &panes) {
    if (!available) {
        if (m_available || m_downSince == 0)
            m_downSince = QDateTime::currentMSecsSinceEpoch();
        m_available = false;
        m_grace.stop();
        // An old failure isn't news while herdr is down (someone else's
        // master still is: messages stay held, so it's still said why).
        if (!m_busy && m_state != "resuming" && m_state != "starting" && !conflict())
            setState({});
        return;
    }
    // Only a real outage counts as a new server, where master may be gone:
    // a hiccup in herdr's lists doesn't earn a second attempt.
    if (!m_available && m_downSince > 0 && QDateTime::currentMSecsSinceEpoch() - m_downSince >= m_outage) {
        m_tried = false;
        m_listFailures = 0;
    }
    m_downSince = 0;
    m_available = true;
    m_agents = agents;
    m_workspaces = workspaces;
    m_panes = panes;
    // Before the app has ever started master, a "master" in herdr may be the
    // user's own agent: look at where it runs before taking it for master.
    if (agents.contains(m_config.agent) && !adopted()) {
        if (m_enabled && !m_busy && !m_grace.isActive())
            m_grace.start();
        return;
    }
    if (agents.contains(m_config.agent)) {
        m_grace.stop();
        if (!m_busy && m_state != "resuming" && m_state != "starting")
            setState({});
        return;
    }
    if (m_enabled && !m_tried && !m_busy && !m_grace.isActive())
        m_grace.start();
}

// ---- remembering master's session ------------------------------------------

void MasterKeeper::remember(const QString &sessionId, const QString &cwd) {
    if (sessionId.isEmpty() || m_config.stateFile.isEmpty())
        return;
    // Before the app has had a master, an agent of that name outside
    // master's folder is the user's own: its session isn't master's.
    if (!adopted() && QDir::cleanPath(cwd) != QDir::cleanPath(m_freshCwd))
        return;
    QFile in(m_config.stateFile);
    if (in.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(in.readAll()).object();
        if (o["session_id"].toString() == sessionId && o["cwd"].toString() == cwd)
            return;
    }
    QSaveFile out(m_config.stateFile);
    const QJsonObject o{{"session_id", sessionId}, {"cwd", cwd},
                        {"seen_at", QDateTime::currentDateTime().toString(Qt::ISODate)}};
    if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(o).toJson()) < 0 || !out.commit()) {
        if (out.errorString() != m_saveError)  // once, not on every look
            emit notice(tr("Master's session id couldn't be saved in %1: %2").arg(m_config.stateFile, out.errorString()));
        m_saveError = out.errorString();
        return;
    }
    m_saveError.clear();
}

qint64 MasterKeeper::runningSession(const QString &sessionId) const {
    QDir dir(m_config.sessionsDir);
    for (const QFileInfo &info : dir.entryInfoList({"*.json"}, QDir::Files)) {
        bool isPid = false;
        const qint64 pid = info.completeBaseName().toLongLong(&isPid);
        if (!isPid || pid <= 0 || !QFileInfo::exists(QString("/proc/%1").arg(pid)))
            continue;
        QString id;
        if (Sessions::readSession(dir.path(), pid, &id, nullptr) && id == sessionId)
            return pid;
    }
    return 0;
}

QString MasterKeeper::lastSession(QString *cwd) const {
    QFile in(m_config.stateFile);
    if (in.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(in.readAll()).object();
        const QString id = o["session_id"].toString();
        const QString where = o["cwd"].toString(m_config.cwd);
        // Only if its conversation is still there to resume.
        if (!id.isEmpty()
            && QFileInfo::exists(m_config.projectsDir + "/" + Workspaces::projectSlug(where) + "/" + id + ".jsonl")) {
            if (cwd)
                *cwd = where;
            return id;
        }
    }
    // A first-run master lives in its own folder (v0.12): the newest
    // conversation there since the app first started master in it (not one
    // from "Set up Claude", which runs claude in the same folder before).
    const QFileInfo started(freshMarker());
    if (!m_freshCwd.isEmpty() && started.exists()) {
        QDir own(m_config.projectsDir + "/" + Workspaces::projectSlug(m_freshCwd));
        const QFileInfoList files = own.entryInfoList({"*.jsonl"}, QDir::Files, QDir::Time);
        if (!files.isEmpty() && files.first().lastModified() >= started.lastModified().addSecs(-5)) {
            if (cwd)
                *cwd = m_freshCwd;
            return files.first().completeBaseName();
        }
    }
    // Not seen yet: the newest conversation in master's folder that is
    // titled like master's (the title is repeated through the file).
    QDir dir(m_config.projectsDir + "/" + Workspaces::projectSlug(m_config.cwd));
    const QFileInfoList files = dir.entryInfoList({"*.jsonl"}, QDir::Files, QDir::Time);
    for (int i = 0; i < files.size() && i < 20; ++i) {
        QFile f(files[i].filePath());
        if (!f.open(QIODevice::ReadOnly))
            continue;
        // The end is enough: titles are written again as the talk goes on.
        f.seek(qMax<qint64>(0, f.size() - (4 << 20)));
        for (const QByteArray &line : f.readAll().split('\n')) {
            if (!line.contains("\"ai-title\""))
                continue;
            const QString title = QJsonDocument::fromJson(line).object()["aiTitle"].toString();
            if (title.contains(m_config.titleHint, Qt::CaseInsensitive)) {
                if (cwd)
                    *cwd = m_config.cwd;
                return files[i].completeBaseName();
            }
        }
    }
    return {};
}

// ---- resuming -----------------------------------------------------------------

void MasterKeeper::setFreshReady(bool ready) {
    if (ready == m_freshReady)
        return;
    m_freshReady = ready;
    // Waiting only for this: look now.
    if (ready && m_enabled && m_available && !m_tried && !m_busy && (!m_agents.contains(m_config.agent) || !adopted()))
        m_grace.start();
}

void MasterKeeper::fail(const QString &why, const QString &workspace) {
    m_busy = false;
    if (!workspace.isEmpty()) {  // don't leave a half-made workspace behind
        HerdrRun::run(this, m_config.program, {"workspace", "close", workspace}, 15000,
                      [](bool, const QJsonObject &, const QString &, const QByteArray &) {});
        // Gone from herdr's snapshot too, so a Retry right away doesn't look in it.
        auto drop = [&](QJsonArray &list) {
            for (int i = list.size() - 1; i >= 0; --i)
                if (list[i].toObject()["workspace_id"].toString() == workspace)
                    list.removeAt(i);
        };
        drop(m_workspaces);
        drop(m_panes);
    }
    setState(why);
    emit notice(why);
    emit failed(why);
}

void MasterKeeper::retry() {
    if (m_busy)
        return;
    m_tried = false;
    m_listFailures = 0;
    if (!m_available) {
        setState(tr("herdr isn't running; %1 will be resumed when it is.").arg(m_config.agent));
        return;
    }
    setState({});
    check();
}

void MasterKeeper::check() {
    if (!m_enabled || !m_available || m_tried || m_busy || (m_agents.contains(m_config.agent) && adopted()))
        return;
    // Set up by the app: nothing starts or resumes before Claude Code is
    // logged in and trusts master's folder (the app shows that banner); it is
    // looked at again when that's done. Whether "master" is someone else's
    // is looked at anyway, so nothing is ever sent to theirs.
    const bool mayStart = m_freshCwd.isEmpty() || m_freshReady;
    if (!mayStart && !(m_agents.contains(m_config.agent) && !adopted()))
        return;
    m_busy = true;
    if (m_state != "resuming" && m_state != "starting" && !conflict())
        setState({});  // an old failure: this is a new look
    // Ask again rather than trust a snapshot that may predate a late name.
    HerdrRun::run(this, m_config.program, {"agent", "list"}, 10000,
                  [this, mayStart](bool ok, const QJsonObject &result, const QString &error, const QByteArray &) {
        // Unknown is not "no master": look again a few times, then say why.
        if (!ok || !result["agents"].isArray()) {
            m_busy = false;
            const QString why = ok ? tr("herdr's agent list has no agents in it") : error;
            if (++m_listFailures >= 3) {
                m_tried = true;
                return fail(tr("Can't tell whether %1 is running (%2), so it wasn't resumed.").arg(m_config.agent, why));
            }
            m_grace.start();
            return;
        }
        m_listFailures = 0;
        for (const auto &a : result["agents"].toArray())
            if (a.toObject()["name"].toString() == m_config.agent) {
                m_busy = false;
                const QString cwd = a.toObject()["cwd"].toString();
                if (adopted() || (!cwd.isEmpty() && QDir::cleanPath(cwd) == QDir::cleanPath(m_freshCwd))) {
                    if (!adopted())
                        adopt();  // in master's folder: the app's own
                    setConflict({});
                    return;
                }
                // The user's own agent of that name: never touched, and
                // nothing is sent to it; looked at again on every change.
                setConflict(cwd.isEmpty() ? tr("a folder herdr didn't say") : cwd);
                return;
            }
        setConflict({});
        if (!mayStart) {
            m_busy = false;
            return;
        }
        m_tried = true;
        // A master workspace already there: if claude runs in it, master is
        // just not named yet; else its first pane is where master goes. Not
        // before the app has started master once: one of that name then is
        // the user's own.
        QString workspace;
        for (const auto &w : m_workspaces)
            if (adopted() && w.toObject()["label"].toString() == m_config.label)
                workspace = w.toObject()["workspace_id"].toString();
        QStringList panes;
        for (const auto &p : m_panes)
            if (!workspace.isEmpty() && p.toObject()["workspace_id"].toString() == workspace)
                panes << p.toObject()["pane_id"].toString();
        if (panes.isEmpty())
            return resumeIn({}, {});
        auto remaining = std::make_shared<int>(panes.size());
        auto claude = std::make_shared<bool>(false);
        auto unknown = std::make_shared<QString>();
        for (const QString &pane : panes)
            HerdrRun::run(this, m_config.program, {"pane", "process-info", "--pane", pane}, 10000,
                          [=](bool ok, const QJsonObject &info, const QString &error, const QByteArray &) {
                if (ok && Sessions::claudePid(info) > 0)
                    *claude = true;
                if (!ok)
                    *unknown = pane + ": " + error;
                if (--*remaining > 0)
                    return;
                // What runs in a pane unknown: don't start master into it.
                if (!unknown->isEmpty() && !*claude)
                    return fail(tr("Can't tell what runs in “%1” (%2), so %3 wasn't resumed.")
                                    .arg(m_config.label, *unknown, m_config.agent));
                if (*claude) {
                    m_busy = false;
                    setState({});
                    emit notice(tr("Claude is running in “%1” but herdr hasn't named it %2; not starting another.")
                                    .arg(m_config.label, m_config.agent));
                    return;
                }
                resumeIn(panes.first(), {});
            });
    });
}

void MasterKeeper::resumeIn(const QString &pane, const QString &) {
    QString cwd;
    const QString session = lastSession(&cwd);
    if (session.isEmpty() && !m_freshCwd.isEmpty())
        return startFresh(pane);
    if (session.isEmpty())
        return fail(tr("%1 isn't running, and its last Claude session can't be found (no %2, and no conversation "
                       "titled “%3” in %4). Start it in herdr.")
                        .arg(m_config.agent, m_config.stateFile, m_config.titleHint,
                             m_config.projectsDir + "/" + Workspaces::projectSlug(m_config.cwd)));
    if (const qint64 pid = runningSession(session)) {
        // herdr doesn't know it as master, but that conversation is live.
        m_busy = false;
        setState({});
        emit notice(tr("%1's session already runs (claude pid %2) though herdr doesn't call it %1; not starting it twice.")
                        .arg(m_config.agent).arg(pid));
        return;
    }
    if (cwd.isEmpty() || !QFileInfo(cwd).isDir())
        cwd = m_config.cwd;
    setState("resuming");
    emit notice(tr("%1 isn't running: resuming its last session…").arg(m_config.agent));

    auto start = [=](const QString &target, const QString &created) {
        HerdrRun::run(this, m_config.program,
                      {"agent", "start", m_config.agent, "--kind", "claude", "--pane", target, "--timeout", "120000",
                       "--", "--resume", session},
                      130000, [=](bool ok, const QJsonObject &, const QString &error, const QByteArray &) {
            if (!ok)
                return fail(tr("Could not resume %1 (session %2): %3%4")
                                .arg(m_config.agent, session, error,
                                     created.isEmpty() ? QString() : tr(". Its new workspace was closed again.")),
                            created);
            m_busy = false;
            setState({});
            emit notice(tr("Resumed %1").arg(m_config.agent));
            emit resumed();
        });
    };
    if (!pane.isEmpty())
        return start(pane, {});
    HerdrRun::run(this, m_config.program,
                  {"workspace", "create", "--cwd", cwd, "--label", m_config.label, "--no-focus"}, 15000,
                  [=](bool ok, const QJsonObject &result, const QString &error, const QByteArray &) {
        if (!ok)
            return fail(tr("Could not make a workspace for %1: %2").arg(m_config.agent, error));
        const QString workspace = result["workspace"].toObject()["workspace_id"].toString();
        const QString root = result["root_pane"].toObject()["pane_id"].toString();
        const QString tab = result["tab"].toObject()["tab_id"].toString(workspace + ":t1");
        if (root.isEmpty())
            return fail(tr("herdr made a workspace for %1 but didn't say its pane.").arg(m_config.agent), workspace);
        HerdrRun::run(this, m_config.program, {"tab", "rename", tab, m_config.label}, 15000,
                      [=](bool, const QJsonObject &, const QString &, const QByteArray &) { start(root, workspace); });
    });
}

void MasterKeeper::startFresh(const QString &pane) {
    const QString cwd = m_freshCwd;
    QDir().mkpath(cwd);
    setState("starting");
    emit notice(tr("Starting %1 for the first time…").arg(m_config.agent));
    auto start = [=](const QString &target, const QString &created) {
        HerdrRun::run(this, m_config.program,
                      {"agent", "start", m_config.agent, "--kind", "claude", "--pane", target, "--timeout", "120000",
                       "--", m_freshPrompt},
                      130000, [=](bool ok, const QJsonObject &, const QString &error, const QByteArray &) {
            if (!ok)
                return fail(tr("Could not start %1: %2%3. If Claude Code is still asking something (login, "
                               "trusting %4), answer it with “Set up Claude”, then Retry.")
                                .arg(m_config.agent, error,
                                     created.isEmpty() ? QString() : tr(". Its new workspace was closed again."), cwd),
                            created);
            m_busy = false;
            setState({});
            // From now on a conversation in master's folder is master's.
            adopt();
            emit notice(tr("Started %1").arg(m_config.agent));
            emit started();
        });
    };
    if (!pane.isEmpty())
        return start(pane, {});
    HerdrRun::run(this, m_config.program,
                  {"workspace", "create", "--cwd", cwd, "--label", m_config.label, "--no-focus"}, 15000,
                  [=](bool ok, const QJsonObject &result, const QString &error, const QByteArray &) {
        if (!ok)
            return fail(tr("Could not make a workspace for %1: %2").arg(m_config.agent, error));
        const QString workspace = result["workspace"].toObject()["workspace_id"].toString();
        const QString root = result["root_pane"].toObject()["pane_id"].toString();
        const QString tab = result["tab"].toObject()["tab_id"].toString(workspace + ":t1");
        if (root.isEmpty())
            return fail(tr("herdr made a workspace for %1 but didn't say its pane.").arg(m_config.agent), workspace);
        HerdrRun::run(this, m_config.program, {"tab", "rename", tab, m_config.label}, 15000,
                      [=](bool, const QJsonObject &, const QString &, const QByteArray &) { start(root, workspace); });
    });
}
