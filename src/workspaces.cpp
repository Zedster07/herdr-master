#include "workspaces.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QTimer>
#include <algorithm>
#include <memory>

#include "sessions.h"

Workspaces::Workspaces(const Config &config, QObject *parent) : QObject(parent), m_config(config) {}

// ---- the pure parts --------------------------------------------------------

QString Workspaces::projectSlug(const QString &folder) {
    QString slug = folder;
    for (QChar &c : slug)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            c = '-';
    return slug;
}

QString Workspaces::agentName(const QString &label, const QSet<QString> &taken) {
    QString base;
    const QString trimmed = label.trimmed();
    if (trimmed == "~") {
        base = "home";
    } else {
        for (const QChar c : trimmed.toLower()) {
            const bool keep = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
            if (keep)
                base += c;
            else if (!base.endsWith('-'))
                base += '-';
        }
        while (base.startsWith('-') || base.startsWith('_'))
            base.remove(0, 1);
        while (base.endsWith('-'))
            base.chop(1);
    }
    if (base.isEmpty())
        base = "workspace";
    if (!(base[0] >= 'a' && base[0] <= 'z'))
        base = "w-" + base;
    base = base.left(32);
    if (!taken.contains(base))
        return base;
    for (int n = 2;; ++n) {
        const QString suffix = "-" + QString::number(n);
        QString name = base.left(32 - suffix.size());
        while (name.endsWith('-'))
            name.chop(1);
        name += suffix;
        if (!taken.contains(name))
            return name;
    }
}

static QString aiTitle(const QByteArray &line) {
    const QJsonObject o = QJsonDocument::fromJson(line).object();
    if (o["type"].toString() != "ai-title")
        return {};
    return o["aiTitle"].toString().simplified();
}

// The text of a real user prompt, or "" for tool results, commands and
// other injected lines.
static QString promptText(const QByteArray &line) {
    if (!line.contains("\"type\":\"user\""))
        return {};
    const QJsonObject o = QJsonDocument::fromJson(line).object();
    if (o["type"].toString() != "user" || o["isMeta"].toBool() || o["isSidechain"].toBool())
        return {};
    const QJsonValue content = o["message"].toObject()["content"];
    QString text;
    if (content.isString()) {
        text = content.toString();
    } else {
        for (const auto &part : content.toArray()) {
            const QJsonObject p = part.toObject();
            if (p["type"].toString() == "text") {
                text = p["text"].toString();
                break;
            }
        }
    }
    text = text.simplified();
    if (text.isEmpty() || text.startsWith('<') || text.startsWith("Caveat:"))
        return {};
    return text.size() > 80 ? text.left(79) + "…" : text;
}

QString Workspaces::readTitle(const QString &path, qint64 tailLimit) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    static const QByteArray marker = "\"type\":\"ai-title\"";
    const qint64 chunk = 256 * 1024;

    // Backwards from the end, a chunk at a time. `carry` is the start of the
    // line that the previous (later) chunk began in the middle of.
    qint64 end = file.size();
    qint64 scanned = 0;
    QByteArray carry;
    while (end > 0 && scanned < tailLimit) {
        const qint64 start = std::max<qint64>(0, end - chunk);
        file.seek(start);
        const QByteArray buffer = file.read(end - start) + carry;
        scanned += end - start;
        const qsizetype firstNewline = buffer.indexOf('\n');
        if (start > 0 && firstNewline < 0) {
            carry = buffer;
            end = start;
            continue;
        }
        const qsizetype from = start == 0 ? 0 : firstNewline + 1;
        qsizetype at = buffer.lastIndexOf(marker);
        while (at >= from) {
            const qsizetype lineStart = buffer.lastIndexOf('\n', at) + 1;
            qsizetype lineEnd = buffer.indexOf('\n', at);
            if (lineEnd < 0)
                lineEnd = buffer.size();
            const QString title = aiTitle(buffer.mid(lineStart, lineEnd - lineStart));
            if (!title.isEmpty())
                return title;
            if (lineStart == 0)
                break;
            at = buffer.lastIndexOf(marker, lineStart - 1);
        }
        carry = buffer.left(from);
        end = start;
    }

    // No title near the end: the beginning has the first prompt (and an
    // early title, if the file is longer than what was read).
    file.seek(0);
    QString prompt, title;
    qint64 read = 0;
    while (!file.atEnd() && read < (1 << 20)) {
        const QByteArray line = file.readLine(4 << 20);
        read += line.size();
        if (line.contains(marker)) {
            const QString t = aiTitle(line.trimmed());
            if (!t.isEmpty())
                title = t;
        } else if (prompt.isEmpty()) {
            prompt = promptText(line.trimmed());
        }
    }
    return title.isEmpty() ? prompt : title;
}

static QJsonObject processInfoOf(const QJsonObject &json) {
    QJsonObject info = json;
    if (info.contains("result"))
        info = info["result"].toObject();
    if (info.contains("process_info"))
        info = info["process_info"].toObject();
    return info;
}

bool Workspaces::isIdleShell(const QJsonObject &processInfo) {
    const QJsonObject info = processInfoOf(processInfo);
    const QJsonArray fg = info["foreground_processes"].toArray();
    const qint64 shell = info["shell_pid"].toInteger();
    if (fg.isEmpty() || shell <= 0)
        return false;
    for (const auto &p : fg)
        if (p.toObject()["pid"].toInteger() != shell)
            return false;
    return true;
}

static QString shellCwd(const QJsonObject &processInfo) {
    const QJsonObject info = processInfoOf(processInfo);
    for (const auto &p : info["foreground_processes"].toArray())
        if (p.toObject()["pid"].toInteger() == info["shell_pid"].toInteger())
            return p.toObject()["cwd"].toString();
    return {};
}

static bool hasAgent(const QJsonObject &pane, const QHash<QString, QString> &paneNames) {
    return !pane["agent"].toString().isEmpty() || paneNames.contains(pane["pane_id"].toString());
}

QList<IdleWorkspace> Workspaces::idleWorkspaces(const QJsonArray &workspaces, const QJsonArray &panes,
                                                const QHash<QString, QString> &paneNames) {
    QList<IdleWorkspace> list;
    QStringList order;
    QHash<QString, QString> labels;
    for (const auto &w : workspaces) {
        const QJsonObject o = w.toObject();
        order << o["workspace_id"].toString();
        labels.insert(order.last(), o["label"].toString());
    }
    // Without a workspace list, panes still name their workspaces.
    for (const auto &p : panes) {
        const QString id = p.toObject()["workspace_id"].toString();
        if (!order.contains(id))
            order << id;
    }
    for (const QString &id : order) {
        IdleWorkspace w{id, labels.value(id, id), {}};
        bool live = false;
        for (const auto &p : panes) {
            const QJsonObject o = p.toObject();
            if (o["workspace_id"].toString() != id)
                continue;
            w.panes << o;
            live = live || hasAgent(o, paneNames);
        }
        if (!live && !w.panes.isEmpty())
            list << w;
    }
    return list;
}

// ---- state -----------------------------------------------------------------

void Workspaces::setTopology(const QJsonArray &workspaces, const QJsonArray &panes,
                             const QHash<QString, QString> &paneNames, bool known) {
    if (workspaces == m_workspaces && panes == m_panes && paneNames == m_paneNames && known == m_known)
        return;
    m_workspaces = workspaces;
    m_panes = panes;
    m_paneNames = paneNames;
    m_known = known;
    // A workspace we started an agent in is hidden until herdr shows it.
    QSet<QString> idleIds;
    for (const auto &w : idleWorkspaces(m_workspaces, m_panes, m_paneNames))
        idleIds.insert(w.id);
    for (auto it = m_startedHere.begin(); it != m_startedHere.end();)
        it = idleIds.contains(*it) ? std::next(it) : m_startedHere.erase(it);
    emit changed();
    QStringList claudePanes;
    for (const auto &p : m_panes)
        if (p.toObject()["agent"].toString() == "claude")
            claudePanes << p.toObject()["pane_id"].toString();
    if (claudePanes != m_claudePanes) {
        m_claudePanes = claudePanes;
        refreshOpen();
    }
}

void Workspaces::setExcluded(const QSet<QString> &ids) {
    if (ids == m_excluded)
        return;
    m_excluded = ids;
    emit changed();
}

QList<IdleWorkspace> Workspaces::idle() const {
    if (!m_known)
        return {};
    QList<IdleWorkspace> list;
    for (const auto &w : idleWorkspaces(m_workspaces, m_panes, m_paneNames))
        if (!m_startedHere.contains(w.id))
            list << w;
    return list;
}

QString Workspaces::label(const QString &workspaceId) const {
    for (const auto &w : m_workspaces)
        if (w.toObject()["workspace_id"].toString() == workspaceId)
            return w.toObject()["label"].toString();
    return workspaceId;
}

QString Workspaces::workspaceOfPane(const QString &paneId) const {
    for (const auto &p : m_panes)
        if (p.toObject()["pane_id"].toString() == paneId)
            return p.toObject()["workspace_id"].toString();
    return {};
}

QString Workspaces::paneTitle(const QString &paneId) const {
    for (const auto &p : m_panes)
        if (p.toObject()["pane_id"].toString() == paneId)
            return p.toObject()["terminal_title_stripped"].toString();
    return {};
}

QString Workspaces::identityCwd(const QString &workspaceId) const {
    QFile file(m_config.herdrSessionFile);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    for (const auto &w : QJsonDocument::fromJson(file.readAll()).object()["workspaces"].toArray())
        if (w.toObject()["id"].toString() == workspaceId)
            return w.toObject()["identity_cwd"].toString();
    return {};
}

QString Workspaces::gitRoot(const QString &folder) {
    if (m_gitRoots.contains(folder))
        return m_gitRoots.value(folder);
    QString root;
    if (QFileInfo(folder).isDir()) {
        QProcess git;
        git.start("git", {"-C", folder, "rev-parse", "--show-toplevel"});
        if (git.waitForFinished(2000) && git.exitStatus() == QProcess::NormalExit && git.exitCode() == 0)
            root = QString::fromUtf8(git.readAllStandardOutput()).trimmed();
        else if (git.state() != QProcess::NotRunning)
            git.kill();
    }
    m_gitRoots.insert(folder, root);
    return root;
}

static QString clean(const QString &path) {
    return path.isEmpty() ? path : QDir::cleanPath(path);
}

QStringList Workspaces::candidateFolders(const QString &workspaceId) {
    QStringList folders;
    auto add = [&folders](const QString &f) {
        const QString c = clean(f);
        if (!c.isEmpty() && !folders.contains(c))
            folders << c;
    };
    for (const auto &w : idleWorkspaces(m_workspaces, m_panes, m_paneNames)) {
        if (w.id != workspaceId)
            continue;
        for (const auto &p : w.panes) {
            const QString cwd = p["cwd"].toString();
            add(cwd);
            add(gitRoot(cwd));
        }
    }
    add(identityCwd(workspaceId));
    return folders;
}

QString Workspaces::homeFolder(const QString &workspaceId) const {
    const QString identity = clean(identityCwd(workspaceId));
    if (!identity.isEmpty() && QFileInfo(identity).isDir())
        return identity;
    for (const auto &w : idleWorkspaces(m_workspaces, m_panes, m_paneNames))
        if (w.id == workspaceId && !w.panes.isEmpty())
            return clean(w.panes.first()["cwd"].toString());
    return QDir::homePath();
}

QString Workspaces::cachedTitle(const QString &path, const QDateTime &modified, qint64 size) {
    const auto it = m_titles.constFind(path);
    if (it != m_titles.constEnd() && it->modified == modified && it->size == size)
        return it->title;
    const QString title = readTitle(path);
    m_titles.insert(path, {modified, size, title});
    return title;
}

QList<ClaudeSession> Workspaces::sessions(const QString &workspaceId, int limit, int *total) {
    QList<ClaudeSession> list;
    QSet<QString> seen;
    for (const QString &folder : candidateFolders(workspaceId)) {
        const QDir dir(m_config.projectsDir + "/" + projectSlug(folder));
        for (const QFileInfo &info : dir.entryInfoList({"*.jsonl"}, QDir::Files)) {
            const QString id = info.completeBaseName();
            if (seen.contains(id) || m_open.contains(id) || m_excluded.contains(id))
                continue;
            seen.insert(id);
            list << ClaudeSession{id, folder, info.absoluteFilePath(), {}, info.lastModified(), info.size()};
        }
    }
    std::sort(list.begin(), list.end(), [](const ClaudeSession &a, const ClaudeSession &b) {
        return a.modified != b.modified ? a.modified > b.modified : a.id < b.id;
    });
    if (total)
        *total = list.size();
    if (limit >= 0 && list.size() > limit)
        list = list.mid(0, limit);
    for (auto &s : list)
        s.title = cachedTitle(s.path, s.modified, s.size);
    return list;
}

// Open sessions: every live claude pane's session (PROTOCOL.md section 7),
// plus any running claude's session file, e.g. one outside herdr.
void Workspaces::scanAlive() {
    QSet<QString> alive;
    const QDir dir(m_config.claudeSessionsDir);
    for (const QFileInfo &info : dir.entryInfoList({"*.json"}, QDir::Files)) {
        bool ok = false;
        const qint64 pid = info.completeBaseName().toLongLong(&ok);
        if (!ok || !QFileInfo::exists(QString("/proc/%1").arg(pid)))
            continue;
        QString id;
        if (Sessions::readSession(dir.path(), pid, &id, nullptr))
            alive.insert(id);
    }
    const QSet<QString> open = alive | m_openFromPanes;
    if (open != m_open) {
        m_open = open;
        emit changed();
    }
}

void Workspaces::refreshOpen() {
    const int generation = ++m_openGeneration;
    QStringList panes;
    for (const auto &p : m_panes)
        if (p.toObject()["agent"].toString() == "claude")
            panes << p.toObject()["pane_id"].toString();
    auto found = std::make_shared<QSet<QString>>();
    auto left = std::make_shared<int>(panes.size());
    if (panes.isEmpty()) {
        m_openFromPanes.clear();
        scanAlive();
        return;
    }
    for (const QString &pane : panes) {
        run({"pane", "process-info", "--pane", pane}, 10000,
            [this, generation, found, left](bool ok, const QJsonObject &result, const QString &) {
                QString id;
                if (ok && Sessions::readSession(m_config.claudeSessionsDir, Sessions::claudePid(result), &id, nullptr))
                    found->insert(id);
                if (--*left == 0 && generation == m_openGeneration) {
                    m_openFromPanes = *found;
                    scanAlive();
                }
            });
    }
}

// ---- starting --------------------------------------------------------------

bool Workspaces::start(const QString &workspaceId, const QString &sessionId, const QSet<QString> &takenNames) {
    if (m_busy.contains(workspaceId))
        return false;
    IdleWorkspace ws;
    bool found = false;
    for (const auto &w : idle())
        if (w.id == workspaceId) {
            ws = w;
            found = true;
        }
    if (!found)
        return false;

    Start s;
    s.workspace = workspaceId;
    s.session = sessionId;
    s.label = ws.label;
    if (sessionId.isEmpty()) {
        s.folder = homeFolder(workspaceId);
    } else {
        for (const QString &folder : candidateFolders(workspaceId)) {
            const QFileInfo info(m_config.projectsDir + "/" + projectSlug(folder) + "/" + sessionId + ".jsonl");
            if (info.exists()) {
                s.folder = folder;
                s.title = cachedTitle(info.absoluteFilePath(), info.lastModified(), info.size());
                break;
            }
        }
        if (s.folder.isEmpty())
            return false;
    }
    QSet<QString> taken = takenNames;
    for (const QString &name : m_paneNames)
        taken.insert(name);
    s.agent = agentName(ws.label, taken);
    // Agentless panes already in the session's folder first.
    for (const auto &p : ws.panes)
        if (clean(p["cwd"].toString()) == s.folder)
            s.candidates << p["pane_id"].toString();
    for (const auto &p : ws.panes)
        if (!s.candidates.contains(p["pane_id"].toString()))
            s.candidates << p["pane_id"].toString();

    m_busy.insert(workspaceId, sessionId.isEmpty() ? "new" : sessionId);
    m_errors.remove(workspaceId + "/" + sessionId);
    emit changed();
    tryNextPane(s);
    return true;
}

void Workspaces::tryNextPane(Start s) {
    if (s.candidates.isEmpty()) {
        // No idle shell: a new pane beside the first one, in the folder.
        QString beside;
        for (const auto &p : m_panes)
            if (p.toObject()["workspace_id"].toString() == s.workspace) {
                beside = p.toObject()["pane_id"].toString();
                break;
            }
        run({"pane", "split", beside, "--direction", "right", "--cwd", s.folder}, 15000,
            [this, s](bool ok, const QJsonObject &result, const QString &error) mutable {
                const QString pane = result["pane"].toObject()["pane_id"].toString().isEmpty()
                                         ? result["pane_id"].toString()
                                         : result["pane"].toObject()["pane_id"].toString();
                if (!ok || pane.isEmpty()) {
                    abort(s, tr("No idle shell in this workspace, and splitting one failed: %1").arg(error));
                    return;
                }
                s.pane = pane;
                s.split = true;
                waitFor(pane, &Workspaces::isIdleShell, QDateTime::currentMSecsSinceEpoch() + 10000,
                        [this, s](bool ready, const QJsonObject &info) {
                            if (!ready)
                                abort(s, tr("The new pane's shell didn't become ready"));
                            else
                                prepare(s, shellCwd(info));
                        });
            });
        return;
    }
    const QString pane = s.candidates.takeFirst();
    run({"pane", "process-info", "--pane", pane}, 10000,
        [this, s, pane](bool ok, const QJsonObject &result, const QString &) mutable {
            if (!ok || !isIdleShell(result)) {
                tryNextPane(s);
                return;
            }
            s.pane = pane;
            prepare(s, shellCwd(result));
        });
}

static QString shellQuote(const QString &path) {
    QString quoted = path;
    quoted.replace("'", "'\\''");
    return "'" + quoted + "'";
}

void Workspaces::prepare(Start s, const QString &cwd) {
    if (clean(cwd) == s.folder || cwd.isEmpty()) {
        launch(s);
        return;
    }
    s.oldCwd = cwd;
    run({"pane", "run", s.pane, "cd " + shellQuote(s.folder)}, 10000,
        [this, s](bool ok, const QJsonObject &, const QString &error) {
            if (!ok) {
                abort(s, tr("Could not change to %1: %2").arg(s.folder, error));
                return;
            }
            const QString folder = s.folder;
            waitFor(s.pane,
                    [folder](const QJsonObject &info) { return isIdleShell(info) && clean(shellCwd(info)) == folder; },
                    QDateTime::currentMSecsSinceEpoch() + 5000, [this, s](bool ready, const QJsonObject &) {
                        if (!ready)
                            abort(s, tr("The shell didn't change to %1").arg(s.folder));
                        else
                            launch(s);
                    });
        });
}

void Workspaces::launch(Start s) {
    QStringList args{"agent", "start", s.agent, "--kind", "claude", "--pane", s.pane, "--timeout", "120000"};
    if (!s.session.isEmpty())
        args << "--" << "--resume" << s.session;
    run(args, 130000, [this, s](bool ok, const QJsonObject &, const QString &error) {
        if (!ok) {
            abort(s, error);
            return;
        }
        m_busy.remove(s.workspace);
        m_startedHere.insert(s.workspace);
        emit changed();
        emit started(s.agent, s.workspace, s.session, s.title, s.label);
    });
}

void Workspaces::waitFor(const QString &pane, std::function<bool(const QJsonObject &)> test, qint64 deadline,
                         std::function<void(bool, const QJsonObject &)> done) {
    run({"pane", "process-info", "--pane", pane}, 5000,
        [this, pane, test, deadline, done](bool ok, const QJsonObject &result, const QString &) {
            if (ok && test(result)) {
                done(true, result);
            } else if (QDateTime::currentMSecsSinceEpoch() > deadline) {
                done(false, result);
            } else {
                QTimer::singleShot(m_pollInterval, this, [this, pane, test, deadline, done] {
                    waitFor(pane, test, deadline, done);
                });
            }
        });
}

// Puts the pane back as it was: whatever was started there (e.g. claude
// stuck at its trust prompt) is stopped, then the shell goes back to its
// folder, or a pane made for this is closed again.
void Workspaces::abort(const Start &s, const QString &message) {
    auto finish = [this, s, message] {
        m_busy.remove(s.workspace);
        m_errors.insert(s.workspace + "/" + s.session, message);
        emit changed();
        emit failed(s.workspace, s.session, message);
    };
    auto restore = [this, s, finish] {
        if (s.split) {
            run({"pane", "close", s.pane}, 10000, [finish](bool, const QJsonObject &, const QString &) { finish(); });
        } else if (!s.oldCwd.isEmpty()) {
            run({"pane", "run", s.pane, "cd " + shellQuote(s.oldCwd)}, 10000,
                [finish](bool, const QJsonObject &, const QString &) { finish(); });
        } else {
            finish();
        }
    };
    if (s.pane.isEmpty()) {
        finish();
        return;
    }
    run({"pane", "process-info", "--pane", s.pane}, 5000,
        [this, s, restore](bool ok, const QJsonObject &result, const QString &) {
            if (!ok || isIdleShell(result)) {
                restore();
                return;
            }
            // esc, then ctrl+c twice: leaves claude's dialogs and claude.
            run({"pane", "send-keys", s.pane, "esc"}, 5000, [this, s, restore](bool, const QJsonObject &, const QString &) {
                QTimer::singleShot(m_pollInterval, this, [this, s, restore] {
                    run({"pane", "send-keys", s.pane, "ctrl+c"}, 5000, [this, s, restore](bool, const QJsonObject &, const QString &) {
                        QTimer::singleShot(m_pollInterval, this, [this, s, restore] {
                            run({"pane", "send-keys", s.pane, "ctrl+c"}, 5000,
                                [this, s, restore](bool, const QJsonObject &, const QString &) {
                                    waitFor(s.pane, &Workspaces::isIdleShell,
                                            QDateTime::currentMSecsSinceEpoch() + 5000,
                                            [restore](bool, const QJsonObject &) { restore(); });
                                });
                        });
                    });
                });
            });
        });
}

void Workspaces::run(const QStringList &args, int timeout, Done done) {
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
            complete(false, {}, tr("could not run %1: %2").arg(m_config.program, process->errorString()));
    });
    connect(process, &QProcess::finished, this, [process, complete, args](int code, QProcess::ExitStatus status) {
        const QJsonObject json = QJsonDocument::fromJson(process->readAllStandardOutput()).object();
        // herdr reports some failures as {"error": ...} with exit code 0.
        QString error = json["error"].toObject()["message"].toString();
        if (status != QProcess::NormalExit) {
            complete(false, json, tr("herdr %1 timed out").arg(args.mid(0, 2).join(' ')));
        } else if (code != 0 || json.contains("error")) {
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
    process->start(m_config.program, args);
}
