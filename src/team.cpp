#include "team.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

Team::Team(const QString &file, bool configured, QObject *parent)
    : QObject(parent), m_file(file), m_configured(configured) {
    // Editors save in a few steps (and master writes atomically): one read
    // once they're done.
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(200);
    connect(&m_debounce, &QTimer::timeout, this, [this] {
        reload();
        rearm();
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_debounce, qOverload<>(&QTimer::start));
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_debounce, qOverload<>(&QTimer::start));
    if (!m_file.isEmpty()) {
        reload();
        rearm();
    }
}

QString Team::defaultFile() {
    return QDir::homePath() + "/herdr-master/team/team.json";
}

QString Team::savedFile(const QString &settingsFile, bool *configured) {
    QString file;
    QFile f(settingsFile);
    if (f.open(QIODevice::ReadOnly))
        file = QJsonDocument::fromJson(f.readAll()).object()["teamFile"].toString().trimmed();
    if (configured)
        *configured = !file.isEmpty();
    if (file.isEmpty())
        return defaultFile();
    if (file == "~" || file.startsWith("~/"))
        file = QDir::homePath() + file.mid(1);
    else if (QDir::isRelativePath(file))
        file = QDir::homePath() + "/" + file;  // not wherever the app was started
    return QDir::cleanPath(file);
}

// Said after the current event, so a problem found while Backend is still
// being built (before it connects to notice) isn't lost.
void Team::say(const QString &text) {
    QTimer::singleShot(0, this, [this, text] { emit notice(text); });
}

// The file, its folder and the roles folder, so a team.json that appears
// later (or a role file) is noticed; while the folder doesn't exist yet, the
// nearest folder above it that does.
void Team::rearm() {
    if (!m_watcher.files().isEmpty())
        m_watcher.removePaths(m_watcher.files());
    if (!m_watcher.directories().isEmpty())
        m_watcher.removePaths(m_watcher.directories());
    const QFileInfo info(m_file);
    QStringList paths;
    if (info.exists())
        paths << m_file;
    const QString dir = info.absolutePath();
    if (QFileInfo(dir + "/roles").isDir())
        paths << dir + "/roles";
    // QDir::cdUp() refuses to go to a folder that doesn't exist, so walk
    // the path itself.
    QString up = dir;
    while (!QFileInfo(up).isDir() && up != "/")
        up = QFileInfo(up).absolutePath();
    if (QFileInfo(up).isDir())
        paths << up;
    if (!paths.isEmpty()) {
        const QStringList failed = m_watcher.addPaths(paths);
        if (!failed.isEmpty())
            qWarning("team: can't watch %s; changes to the team show after a restart", qPrintable(failed.join(", ")));
    }
}

void Team::reload() {
    QFile f(m_file);
    QString why;
    QJsonObject root;
    if (!f.exists()) {
        // No team: normal at the default place (a friend's install). A file
        // named in the settings that isn't there is said once. A team.json
        // taken away takes the team with it (PROTOCOL.md section 19).
        const QString error = m_configured ? tr("There's no team file at %1 (named in settings.json as \"teamFile\").").arg(m_file)
                                           : QString();
        if (error != m_error && !error.isEmpty())
            say(error);
        const bool had = !m_roles.isEmpty(), hadAgents = !m_byAgent.isEmpty();
        if (!had && error == m_error)
            return;
        m_roles.clear();
        m_byAgent.clear();
        m_error = error;
        emit changed();
        if (hadAgents)
            emit rolesChanged();
        return;
    } else if (!f.open(QIODevice::ReadOnly)) {
        why = f.errorString();
    } else {
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &error);
        if (error.error != QJsonParseError::NoError)
            why = error.errorString();
        else if (!doc.isObject() || !doc.object()["roles"].isArray())
            why = tr("no \"roles\" list");
        root = doc.object();
    }
    if (!why.isEmpty()) {
        // The last good team stays shown; said once per problem.
        const QString text = m_roles.isEmpty() ? tr("The team in %1 couldn't be read (%2).").arg(m_file, why)
                                               : tr("The team in %1 couldn't be read (%2): showing it as it was.").arg(m_file, why);
        if (text != m_error) {
            m_error = text;
            say(text);
            emit changed();
        }
        return;
    }

    static const QRegularExpression safeId("^[a-z0-9][a-z0-9_-]{0,63}$");
    const QString rolesDir = QFileInfo(m_file).absolutePath() + "/roles/";
    QList<QVariantMap> roles;
    QHash<QString, QVariantMap> byAgent;
    QSet<QString> ids;
    QStringList skipped;  // "3", or "3 (dev)": which entries, counted from 1
    const QJsonArray entries = root["roles"].toArray();
    for (int i = 0; i < entries.size(); ++i) {
        const QJsonObject r = entries[i].toObject();
        const QString id = r["id"].toString();
        const QString title = r["title"].toString().trimmed();
        // An id becomes a file name: nothing that could leave roles/. An
        // agent is a name or null; anything else isn't taken as "open".
        const bool agentOk = r["agent"].isString() || r["agent"].isNull() || r["agent"].isUndefined();
        if (!safeId.match(id).hasMatch() || title.isEmpty() || ids.contains(id) || !agentOk) {
            skipped << (id.isEmpty() ? QString::number(i + 1) : QString("%1 (%2)").arg(i + 1).arg(id.left(40)));
            continue;
        }
        ids.insert(id);
        QString dept = r["dept"].toString().trimmed();
        if (dept.isEmpty())
            dept = tr("Other");
        const QString agent = r["agent"].isString() ? r["agent"].toString().trimmed() : QString();
        const QString roleFile = rolesDir + id + ".md";
        QVariantMap role{{"id", id},
                         {"emoji", r["emoji"].toString().left(16)},
                         {"title", title.left(120)},
                         {"dept", dept.left(60)},
                         {"agent", agent},
                         {"roleFile", QFileInfo(roleFile).isFile() ? roleFile : QString()}};
        roles << role;
        // An agent in two roles: the first one names it on its card.
        if (!agent.isEmpty() && !byAgent.contains(agent))
            byAgent.insert(agent, QVariantMap{{"emoji", role["emoji"]}, {"title", role["title"]}, {"dept", role["dept"]}});
    }
    const QString error = skipped.isEmpty() ? QString()
        : tr("%n roles in %1 were left out (no title, a repeated id, an id that isn't a plain name, or an agent that isn't a name or null): entry %2.", "", int(skipped.size()))
              .arg(m_file, skipped.mid(0, 5).join(", ") + (skipped.size() > 5 ? ", …" : ""));
    if (!error.isEmpty() && error != m_error)
        say(error);
    const bool rolesDiffer = byAgent != m_byAgent;
    if (roles == m_roles && error == m_error)
        return;
    m_roles = roles;
    m_byAgent = byAgent;
    m_error = error;
    emit changed();
    if (rolesDiffer)
        emit rolesChanged();
}

QString Team::statusOf(const QString &agent) const {
    if (agent.isEmpty())
        return "open";
    if (!m_liveKnown)
        return "unknown";
    return m_live.value(agent, "stopped");
}

void Team::setLive(const QHash<QString, QString> &status, bool known) {
    // Only a change to a staffed agent redraws the team.
    bool differs = known != m_liveKnown;
    for (const auto &r : m_roles) {
        const QString agent = r.value("agent").toString();
        if (!differs && !agent.isEmpty() && status.value(agent) != m_live.value(agent))
            differs = true;
    }
    m_live = status;
    m_liveKnown = known;
    if (differs) {
        ++m_liveRevision;
        emit liveChanged();
    }
}

QVariantList Team::departments() const {
    QStringList order;
    QHash<QString, QVariantList> roles;
    for (const auto &r : m_roles) {
        const QString dept = r.value("dept").toString();
        if (!roles.contains(dept))
            order << dept;
        QVariantMap role = r;
        role["status"] = statusOf(r.value("agent").toString());
        roles[dept] << role;
    }
    QVariantList list;
    for (const QString &dept : order)
        list << QVariantMap{{"dept", dept}, {"roles", roles.value(dept)}};
    return list;
}

int Team::staffed() const {
    int n = 0;
    for (const auto &r : m_roles)
        n += !r.value("agent").toString().isEmpty();
    return n;
}
