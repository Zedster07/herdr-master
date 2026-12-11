#include "sessions.h"
#include "models.h"

#include "background.h"
#include "herdrrun.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QTimer>

static QString now() {
    const QDateTime t = QDateTime::currentDateTime();
    return t.toOffsetFromUtc(t.offsetFromUtc()).toString(Qt::ISODate);
}

Sessions::Sessions(const QString &registryPath, const QString &program, const QString &claudeSessionsDir,
                   QObject *parent)
    : QObject(parent), m_path(registryPath), m_program(program), m_claudeSessionsDir(claudeSessionsDir) {}

void Sessions::load() {
    m_entries.clear();
    QFile file(m_path);
    if (file.open(QIODevice::ReadOnly)) {
        for (const auto &value : QJsonDocument::fromJson(file.readAll()).array()) {
            const QJsonObject o = value.toObject();
            ClosedSession s;
            s.agent = o["agent"].toString();
            s.label = o["label"].toString();
            s.topic = o["topic"].toString();
            s.headline = o["headline"].toString();
            s.kind = o["kind"].toString("claude");
            s.cwd = o["cwd"].toString();
            s.sessionId = o["session_id"].toString();
            s.closedAt = o["closed_at"].toString();
            if (!s.agent.isEmpty() && !s.sessionId.isEmpty())
                m_entries << s;
        }
    }
    emit changed();
}

bool Sessions::save() {
    QJsonArray array;
    for (const auto &s : m_entries)
        array.append(QJsonObject{{"agent", s.agent},     {"label", s.label}, {"topic", s.topic},
                                 {"headline", s.headline}, {"kind", s.kind},   {"cwd", s.cwd},
                                 {"session_id", s.sessionId}, {"closed_at", s.closedAt}});
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QJsonDocument(array).toJson());
    return file.commit();
}

void Sessions::setLive(const QHash<QString, QString> &live, bool known) {
    if (live == m_live && known == m_liveKnown)
        return;
    m_live = live;
    m_liveKnown = known;
    emit changed();
}

QList<ClosedSession> Sessions::visible(const QList<ClosedSession> &entries, const QHash<QString, QString> &live,
                                       bool known) {
    QList<ClosedSession> result;
    for (const auto &s : entries)
        if (!known || !live.contains(s.agent))
            result << s;
    return result;
}

QSet<QString> Sessions::closedAgents() const {
    QSet<QString> agents;
    for (const auto &s : visible())
        agents.insert(s.agent);
    return agents;
}

qint64 Sessions::claudePid(const QJsonObject &processInfo) {
    QJsonObject info = processInfo;
    if (info.contains("result"))
        info = info["result"].toObject();
    if (info.contains("process_info"))
        info = info["process_info"].toObject();
    for (const auto &p : info["foreground_processes"].toArray()) {
        const QJsonObject o = p.toObject();
        if (o["name"].toString() == "claude")
            return o["pid"].toInteger();
    }
    return 0;
}

bool Sessions::readSession(const QString &dir, qint64 pid, QString *sessionId, QString *cwd) {
    if (pid <= 0)
        return false;
    QFile file(dir + "/" + QString::number(pid) + ".json");
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QJsonObject o = QJsonDocument::fromJson(file.readAll()).object();
    const QString id = o["sessionId"].toString();
    if (id.isEmpty())
        return false;
    if (sessionId)
        *sessionId = id;
    if (cwd)
        *cwd = o["cwd"].toString();
    return true;
}

void Sessions::run(const QStringList &args, int timeout, Done done) {
    auto *process = new QProcess(this);
    auto *timer = new QTimer(process);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, process, &QProcess::kill);
    auto finished = std::make_shared<bool>(false);
    auto complete = [process, done, finished](bool ok, const QJsonObject &result, const QString &error) {
        if (*finished)
            return;
        *finished = true;
        process->deleteLater();
        done(ok, result, error);
    };
    connect(process, &QProcess::errorOccurred, this, [this, process, complete](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            complete(false, {}, tr("could not run %1: %2").arg(m_program, process->errorString()));
    });
    connect(process, &QProcess::finished, this, [process, complete, args](int code, QProcess::ExitStatus status) {
        const QByteArray out = process->readAllStandardOutput();
        const QJsonObject json = QJsonDocument::fromJson(out).object();
        // herdr reports some failures as {"error": ...} with exit code 0.
        const QString message = json["error"].toObject()["message"].toString();
        if (status != QProcess::NormalExit) {
            complete(false, json, tr("herdr %1 timed out").arg(args.mid(0, 2).join(' ')));
        } else if (code != 0 || json.contains("error")) {
            QString error = message;
            if (error.isEmpty())
                error = QString::fromUtf8(process->readAllStandardError()).trimmed();
            if (error.isEmpty())
                error = tr("herdr %1 failed").arg(args.mid(0, 2).join(' '));
            complete(false, json, error);
        } else {
            complete(true, json["result"].toObject(), {});
        }
    });
    timer->start(timeout);
    process->start(m_program, args);
}

void Sessions::fail(const QString &agent, const QString &message) {
    m_busy.remove(agent);
    emit changed();
    emit failed(agent, message);
}

bool Sessions::close(const QString &agent, const QVariantMap &card, bool stopBackground) {
    if (agent.isEmpty() || m_busy.contains(agent))
        return false;
    m_busy.insert(agent, "closing");
    emit changed();

    // 1. Where the agent lives, and its status, straight from herdr.
    run({"agent", "get", agent}, 15000, [=](bool ok, const QJsonObject &result, const QString &error) {
        if (!ok) {
            fail(agent, tr("%1 is not running in herdr (%2); nothing to close").arg(agent, error));
            return;
        }
        const QJsonObject info = result["agent"].toObject();
        const QString pane = info["pane_id"].toString();
        const QString workspace = info["workspace_id"].toString();
        const QString status = info["agent_status"].toString();

        // 2. The Claude session id, captured right before closing.
        run({"pane", "process-info", "--pane", pane}, 15000, [=](bool ok, const QJsonObject &result, const QString &error) {
            QString sessionId, cwd;
            const qint64 pid = ok ? claudePid(result) : 0;
            if (!ok || !readSession(m_claudeSessionsDir, pid, &sessionId, &cwd)) {
                const QString why = !ok ? error
                                  : pid == 0 ? tr("no claude process in pane %1").arg(pane)
                                             : tr("no session file for claude pid %1 in %2").arg(pid).arg(m_claudeSessionsDir);
                fail(agent, tr("Not closing %1: its Claude session id can't be found (%2), so it could not be resumed.")
                                .arg(agent, why));
                return;
            }

            // 3. The registry entry, before anything is shut down.
            ClosedSession s;
            s.agent = agent;
            s.label = card.value("label").toString().isEmpty() ? agent : card.value("label").toString();
            s.topic = card.value("topic").toString();
            s.headline = card.value("headline").toString();
            s.cwd = cwd.isEmpty() ? info["cwd"].toString() : cwd;
            s.sessionId = sessionId;
            s.closedAt = now();
            const QList<ClosedSession> before = m_entries;
            for (int i = m_entries.size() - 1; i >= 0; --i)
                if (m_entries[i].sessionId == sessionId)
                    m_entries.removeAt(i);
            m_entries.prepend(s);
            if (!save()) {
                m_entries = before;
                fail(agent, tr("Not closing %1: cannot write %2").arg(agent, m_path));
                return;
            }
            emit changed();

            // 4. Exit Claude: interrupt a running turn first, then /exit.
            auto sendExit = [=] {
                run({"agent", "prompt", agent, "/exit"}, 15000, [=](bool, const QJsonObject &, const QString &) {
                    // A failure here usually means it already exited; the wait
                    // below decides.
                    waitForExit(agent, pane, QDateTime::currentMSecsSinceEpoch() + m_exitTimeout, stopBackground, 0,
                                [=](Exit exit) {
                        if (exit == Exit::TimedOut) {
                            undoClose(agent, sessionId, tr("%1 did not exit within %2 s, so it was left open.")
                                                             .arg(agent).arg(m_exitTimeout / 1000));
                            return;
                        }
                        if (exit == Exit::Asked) {
                            undoClose(agent, sessionId,
                                      tr("%1 has background work running and Claude asks whether to stop it. "
                                         "The app doesn't answer that for you: answer it in herdr.").arg(agent));
                            return;
                        }
                        finishClose(agent, workspace, pane);
                    });
                });
            };
            if (status == "working" || status == "blocked") {
                run({"agent", "send-keys", agent, "ctrl+c"}, 15000, [=](bool, const QJsonObject &, const QString &) {
                    QTimer::singleShot(m_keyDelay, this, [=] {
                        run({"agent", "send-keys", agent, "ctrl+c"}, 15000, [=](bool, const QJsonObject &, const QString &) {
                            QTimer::singleShot(m_keyDelay, this, sendExit);
                        });
                    });
                });
            } else {
                sendExit();
            }
        });
    });
    return true;
}

void Sessions::waitForExit(const QString &agent, const QString &pane, qint64 deadline, bool stopBackground,
                           int answered, std::function<void(Exit)> done) {
    run({"agent", "get", agent}, 15000, [=](bool ok, const QJsonObject &result, const QString &) {
        // Gone when herdr no longer knows the name, or the pane has no agent.
        if (!ok || result["agent"].toObject()["agent"].toString().isEmpty()) {
            done(Exit::Gone);
            return;
        }
        if (QDateTime::currentMSecsSinceEpoch() >= deadline) {
            done(Exit::TimedOut);
            return;
        }
        // Claude asks before exiting with background work running.
        HerdrRun::run(this, m_program, {"pane", "read", pane, "--source", "visible"}, 10000,
            [=](bool ok, const QJsonObject &, const QString &, const QByteArray &output) {
                auto again = [=](int answeredNow) {
                    QTimer::singleShot(m_pollInterval, this, [=] {
                        waitForExit(agent, pane, deadline, stopBackground, answeredNow, done);
                    });
                };
                if (!ok || !Background::exitDialogShown(QString::fromUtf8(output))) {
                    again(answered);
                    return;
                }
                if (!stopBackground) {
                    done(Exit::Asked);
                    return;
                }
                // The user confirmed stopping them: "1. Exit and stop tasks",
                // then Enter if the choice still waits for it.
                const QString key = answered == 0 ? "1" : answered == 1 ? "enter" : QString();
                if (key.isEmpty()) {
                    again(answered);
                    return;
                }
                run({"pane", "send-keys", pane, key}, 15000,
                    [=](bool, const QJsonObject &, const QString &) { again(answered + 1); });
            });
    });
}

// The agent is still open: its registry entry goes again (PROTOCOL.md 8).
void Sessions::undoClose(const QString &agent, const QString &sessionId, const QString &message) {
    for (int i = m_entries.size() - 1; i >= 0; --i)
        if (m_entries[i].sessionId == sessionId)
            m_entries.removeAt(i);
    save();
    m_busy.remove(agent);
    emit changed();
    emit closeFailed(agent, message);
}

// 5. Close the pane, or its whole workspace when it is the only pane there.
void Sessions::finishClose(const QString &agent, const QString &workspace, const QString &pane) {
    run({"pane", "list"}, 15000, [=](bool ok, const QJsonObject &result, const QString &error) {
        int panes = 0;
        for (const auto &p : result["panes"].toArray())
            panes += p.toObject()["workspace_id"].toString() == workspace ? 1 : 0;
        const QStringList args = ok && panes <= 1 ? QStringList{"workspace", "close", workspace}
                                                  : QStringList{"pane", "close", pane};
        if (!ok)
            qWarning("herdr pane list failed (%s); closing only the pane", qPrintable(error));
        run(args, 15000, [=](bool ok, const QJsonObject &, const QString &error) {
            m_busy.remove(agent);
            emit changed();
            // Claude has exited and the session is saved either way, so the
            // close stands; a pane left behind is only reported.
            emit closed(agent);
            if (!ok)
                emit failed(agent, tr("%1 exited, but its pane could not be closed: %2").arg(agent, error));
        });
    });
}

bool Sessions::resume(const QString &sessionId, const QString &label) {
    return open(sessionId, label, false);
}

bool Sessions::startFresh(const QString &sessionId, const QString &label) {
    return open(sessionId, label, true);
}

bool Sessions::open(const QString &sessionId, const QString &label, bool fresh) {
    int index = -1;
    for (int i = 0; i < m_entries.size(); ++i)
        if (m_entries[i].sessionId == sessionId)
            index = i;
    if (index < 0)
        return false;
    if (m_busy.contains(m_entries[index].agent))
        return false;
    if (!label.isEmpty())
        m_entries[index].label = label;
    const ClosedSession s = m_entries[index];
    if (m_liveKnown && m_live.contains(s.agent)) {
        fail(s.agent, tr("%1 is already open in herdr").arg(s.agent));
        return false;
    }
    m_entries[index].error.clear();
    m_busy.insert(s.agent, "resuming");
    emit changed();

    auto setError = [=](const QString &message) {
        for (auto &e : m_entries)
            if (e.sessionId == sessionId)
                e.error = message;
        fail(s.agent, (fresh ? tr("Could not start %1: %2") : tr("Could not resume %1: %2")).arg(s.agent, message));
    };

    run({"workspace", "create", "--cwd", s.cwd, "--label", s.label, "--no-focus"}, 15000,
        [=](bool ok, const QJsonObject &result, const QString &error) {
        if (!ok) {
            setError(error);
            return;
        }
        const QString workspace = result["workspace"].toObject()["workspace_id"].toString();
        const QString pane = result["root_pane"].toObject()["pane_id"].toString();
        const QString tab = result["tab"].toObject()["tab_id"].toString(workspace + ":t1");
        run({"tab", "rename", tab, s.label}, 15000, [=](bool, const QJsonObject &, const QString &) {
            run(Models::startArgs(m_teamFile, s.agent, s.kind, pane, fresh ? QString() : s.sessionId),
                130000, [=](bool ok, const QJsonObject &, const QString &error) {
                if (!ok) {
                    // Don't leave a half-made workspace behind.
                    run({"workspace", "close", workspace}, 15000, [](bool, const QJsonObject &, const QString &) {});
                    setError(error);
                    return;
                }
                for (int i = m_entries.size() - 1; i >= 0; --i)
                    if (!fresh && m_entries[i].sessionId == sessionId)
                        m_entries.removeAt(i);
                save();
                m_busy.remove(s.agent);
                emit changed();
                if (fresh)
                    emit startedFresh(s.agent);
                else
                    emit resumed(s.agent);
            });
        });
    });
    return true;
}
