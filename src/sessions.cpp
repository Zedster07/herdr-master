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
    m_registryBad = false;
    QFile file(m_path);
    if (file.open(QIODevice::ReadOnly)) {
        const QByteArray bytes = file.readAll();
        QJsonParseError parse;
        const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parse);
        if (!bytes.trimmed().isEmpty() && !doc.isArray()) {
            // Not a list we can read: keep it as it is, with a copy, and
            // don't write over it (closing an agent would lose every
            // earlier session and its resume id).
            m_registryBad = true;
            QFile::remove(m_path + ".bad");
            QFile::copy(m_path, m_path + ".bad");
            const QString why = parse.error != QJsonParseError::NoError ? parse.errorString() : tr("not a list");
            QTimer::singleShot(0, this, [this, why] {
                emit notice(tr("%1 couldn't be read (%2), so closed sessions can't be listed and no agent is closed "
                               "until it's fixed or removed (a copy is in closed.json.bad).").arg(m_path, why));
            });
        }
        for (const auto &value : doc.array()) {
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
    QString why;
    if (!readDismissed(&m_dismissed, &why))
        emit notice(tr("Dismissed cards are showing again: %1").arg(why));
    emit changed();
}

QString Sessions::dismissedPath() const {
    return QFileInfo(m_path).absolutePath() + "/dismissed.json";
}

bool Sessions::readDismissed(QList<DismissedCard> *out, QString *why) const {
    out->clear();
    QFile file(dismissedPath());
    if (!file.exists())
        return true;
    if (!file.open(QIODevice::ReadOnly)) {
        *why = tr("%1 can't be read: %2").arg(file.fileName(), file.errorString());
        return false;
    }
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &error);
    if (!doc.isArray()) {
        *why = tr("%1 isn't a list of dismissed cards").arg(file.fileName());
        return false;
    }
    for (const auto &value : doc.array()) {
        const QJsonObject o = value.toObject();
        DismissedCard d{o["agent"].toString(),    o["label"].toString(),        o["topic"].toString(),
                        o["headline"].toString(), o["dismissed_at"].toString(), o["told"].toBool()};
        if (!d.agent.isEmpty() && !m_returned.contains(d.agent))
            *out << d;
    }
    return true;
}

bool Sessions::saveDismissed(const QList<DismissedCard> &entries, QString *why) {
    QJsonArray array;
    for (const auto &d : entries)
        array.append(QJsonObject{{"agent", d.agent}, {"label", d.label}, {"topic", d.topic},
                                 {"headline", d.headline}, {"dismissed_at", d.dismissedAt}, {"told", d.told}});
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile file(dismissedPath());
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(array).toJson()) < 0 || !file.commit()) {
        *why = tr("%1 can't be written: %2").arg(dismissedPath(), file.errorString());
        return false;
    }
    return true;
}

bool Sessions::dismiss(const QString &agent, const QVariantMap &card, bool told, QString *why) {
    if (!m_liveKnown) {
        *why = tr("herdr can't be reached, so %1 may still be running").arg(agent);
        return false;
    }
    if (m_live.contains(agent)) {
        *why = tr("%1 is running again").arg(agent);
        return false;
    }
    // Read again: an unreadable file must not be replaced by this one entry.
    QList<DismissedCard> entries;
    if (!readDismissed(&entries, why))
        return false;
    entries.removeIf([&](const DismissedCard &d) { return d.agent == agent; });
    entries.prepend({agent, card.value("label").toString(), card.value("topic").toString(),
                     card.value("headline").toString(), now(), told});
    if (!saveDismissed(entries, why))
        return false;
    m_returned.remove(agent);
    m_dismissed = entries;
    emit changed();
    return true;
}

bool Sessions::restore(const QString &agent, bool *told, QString *why) {
    QList<DismissedCard> entries;
    if (!readDismissed(&entries, why))
        return false;
    *told = false;
    for (const auto &d : std::as_const(entries))
        if (d.agent == agent)
            *told = d.told;
    if (!entries.removeIf([&](const DismissedCard &d) { return d.agent == agent; })) {
        *why = tr("%1 isn't dismissed any more").arg(agent);
        return false;
    }
    if (!saveDismissed(entries, why))
        return false;
    m_dismissed = entries;
    emit changed();
    return true;
}

// Running again: its card is back for good, also after it stops later.
void Sessions::dropLiveDismissed() {
    if (!m_liveKnown)
        return;
    QStringList told;
    m_dismissed.removeIf([&](const DismissedCard &d) {
        if (!m_live.contains(d.agent))
            return false;
        m_returned.insert(d.agent);
        if (d.told)
            told << d.agent;
        return true;
    });
    for (const QString &agent : std::as_const(told))
        emit dismissedReturned(agent);
    if (m_returned.isEmpty())
        return;
    QString why;
    QList<DismissedCard> entries;  // without the returned ones
    if (readDismissed(&entries, &why) && saveDismissed(entries, &why)) {
        m_returned.clear();
        m_returnedError.clear();
    } else if (why != m_returnedError) {
        m_returnedError = why;
        emit notice(tr("A card that's back couldn't be taken off the dismissed list: %1").arg(why));
    }
}

bool Sessions::save() {
    if (m_registryBad)
        return false;
    QJsonArray array;
    for (const auto &s : m_entries)
        array.append(QJsonObject{{"agent", s.agent},     {"label", s.label}, {"topic", s.topic},
                                 {"headline", s.headline}, {"kind", s.kind},   {"cwd", s.cwd},
                                 {"session_id", s.sessionId}, {"closed_at", s.closedAt}});
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(array).toJson()) < 0)
        return false;
    return file.commit();
}

void Sessions::setLive(const QHash<QString, QString> &live, bool known) {
    if (live == m_live && known == m_liveKnown)
        return;
    m_live = live;
    m_liveKnown = known;
    dropLiveDismissed();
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
    for (const auto &d : m_dismissed)
        if (!m_liveKnown || !m_live.contains(d.agent))
            agents.insert(d.agent);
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
                fail(agent, m_registryBad
                                ? tr("Not closing %1: %2 can't be read, so its resume id couldn't be kept").arg(agent, m_path)
                                : tr("Not closing %1: cannot write %2").arg(agent, m_path));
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
        // Any other failure (a timeout, the server busy) says nothing: ask again.
        const QString code = result["error"].toObject()["code"].toString();
        const bool notFound = !ok && (code == QLatin1String("agent_not_found") || code == QLatin1String("not_found"));
        if (notFound || (ok && result["agent"].toObject()["agent"].toString().isEmpty())) {
            done(Exit::Gone);
            return;
        }
        if (QDateTime::currentMSecsSinceEpoch() >= deadline) {
            done(Exit::TimedOut);
            return;
        }
        if (!ok) {
            QTimer::singleShot(m_pollInterval, this, [=] {
                waitForExit(agent, pane, deadline, stopBackground, answered, done);
            });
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
    if (!save())
        emit notice(tr("%1 is still open, but %2 couldn't be updated: it may still be listed as closed.").arg(agent, m_path));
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
                if (!save())
                    emit notice(tr("%1 is running again, but %2 couldn't be updated: it may still be listed as closed.")
                                    .arg(s.agent, m_path));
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
