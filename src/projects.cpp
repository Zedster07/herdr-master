#include "projects.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <algorithm>

Projects::Projects(const QString &folder, QObject *parent) : QObject(parent), m_folder(folder) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(200);
    connect(&m_debounce, &QTimer::timeout, this, [this] {
        reload();
        rearm();
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_debounce, qOverload<>(&QTimer::start));
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_debounce, qOverload<>(&QTimer::start));
    if (!m_folder.isEmpty()) {
        reload();
        rearm();
    }
}

// Said after the current event, so a problem found while Backend is still
// being built isn't lost.
void Projects::say(const QString &text) {
    QTimer::singleShot(0, this, [this, text] { emit notice(text); });
}

void Projects::rearm() {
    if (!m_watcher.files().isEmpty())
        m_watcher.removePaths(m_watcher.files());
    if (!m_watcher.directories().isEmpty())
        m_watcher.removePaths(m_watcher.directories());
    QStringList paths;
    // While the folder doesn't exist yet, the nearest one above it that does.
    QString up = m_folder;
    while (!QFileInfo(up).isDir() && up != "/")
        up = QFileInfo(up).absolutePath();
    if (QFileInfo(up).isDir())
        paths << up;
    const QDir root(m_folder);
    for (const QString &id : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        paths << root.filePath(id);
        if (QFileInfo(root.filePath(id + "/team")).isDir())
            paths << root.filePath(id + "/team");
        if (QFileInfo::exists(root.filePath(id + "/project.json")))
            paths << root.filePath(id + "/project.json");
    }
    if (!paths.isEmpty()) {
        const QStringList failed = m_watcher.addPaths(paths);
        if (!failed.isEmpty())
            qWarning("projects: can't watch %s", qPrintable(failed.join(", ")));
    }
}

QString Projects::claimedBy(const QString &agent, const QString &except) const {
    for (const auto &m : m_members)
        if (m.first != except && m.second.contains(agent))
            return m.first;
    return {};
}

QString Projects::masterOf(const QString &id) const {
    for (const auto &p : m_list)
        if (p.toMap().value("id").toString() == id)
            return p.toMap().value("master").toString();
    return {};
}

bool Projects::isMaster(const QString &agent) const {
    for (const auto &p : m_list)
        if (p.toMap().value("master").toString() == agent)
            return true;
    return false;
}

void Projects::reload() {
    QList<QVariantMap> projects;
    QStringList problems;
    const QDir root(m_folder);
    if (root.exists() && !QFileInfo(m_folder).isReadable())
        problems << tr("The projects folder %1 can't be read.").arg(m_folder);
    const QStringList ids = root.exists() ? root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name) : QStringList();
    for (const QString &id : ids) {
        QFile file(root.filePath(id + "/project.json"));
        if (!file.exists())
            continue;  // being set up, or not a project
        QJsonParseError error;
        QJsonDocument doc;
        if (file.open(QIODevice::ReadOnly))
            doc = QJsonDocument::fromJson(file.readAll(), &error);
        const QJsonObject o = doc.object();
        const QString name = o["name"].toString().trimmed();
        if (!file.isOpen() || !doc.isObject() || name.isEmpty()) {
            const QString why = !file.isOpen() ? file.errorString()
                                : !doc.isObject() ? error.errorString() : tr("no \"name\"");
            problems << tr("The project in %1 couldn't be read (%2).").arg(file.fileName(), why);
            continue;
        }
        QVariantList links;
        const auto link = [&](const QString &kind, const QString &text, const QString &url) {
            const QString scheme = QUrl(url).scheme();
            if (scheme == "http" || scheme == "https")
                links << QVariantMap{{"kind", kind}, {"text", text}, {"url", url}};
            else if (!url.isEmpty())
                problems << tr("%1: the %2 link is left out, it isn't an http or https address (%3).")
                                .arg(file.fileName(), kind, url);
        };
        const QJsonObject plane = o["plane"].toObject(), gitlab = o["gitlab"].toObject(), forgejo = o["forgejo"].toObject(),
                          docmost = o["docmost"].toObject();
        link("plane", tr("Plane: %1").arg(plane["key"].toString()), plane["url"].toString());
        link("gitlab", tr("GitLab: %1").arg(gitlab["group"].toString()), gitlab["url"].toString());
        link("forgejo", tr("Forgejo: %1").arg(forgejo["org"].toString()), forgejo["url"].toString());
        link("docmost", tr("Docmost: %1").arg(docmost["space"].toString()), docmost["url"].toString());
        link("workflow", tr("Delivery workflow"), o["workflow"].toString());
        if (o.contains("order") && !o["order"].isDouble())
            problems << tr("%1: \"order\" isn't a number; taken as 0.").arg(file.fileName());
        const QString master = (o["master"].toString().isEmpty() ? QStringLiteral("master") : o["master"].toString());
        QStringList agents{master};
        for (const auto &a : o["agents"].toArray())
            agents << a.toString();
        for (const QString &f : QDir(root.filePath(id + "/team")).entryList({"*.md"}, QDir::Files))
            agents << QFileInfo(f).completeBaseName();
        agents.removeAll(QString());
        agents.removeDuplicates();
        projects << QVariantMap{{"id", id},
                                {"agents", agents},
                                {"name", name},
                                {"emoji", o["emoji"].toString()},
                                {"master", master},
                                {"note", o["note"].toString()},
                                {"order", o["order"].toInt()},
                                {"links", links}};
    }
    std::stable_sort(projects.begin(), projects.end(), [](const QVariantMap &a, const QVariantMap &b) {
        return a.value("order").toInt() < b.value("order").toInt();
    });
    for (const QString &problem : std::as_const(problems))
        if (!m_said.contains(problem))
            say(problem);
    m_said = problems;
    QVariantList list;
    QList<QPair<QString, QSet<QString>>> members;
    for (const auto &p : std::as_const(projects)) {
        list << p;
        const QStringList agents = p.value("agents").toStringList();
        members << qMakePair(p.value("id").toString(), QSet<QString>(agents.begin(), agents.end()));
    }
    m_members = members;
    if (list != m_list) {
        m_list = list;
        emit changed();
    }
}
