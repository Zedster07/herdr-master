#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QPair>
#include <QSet>
#include <QTimer>
#include <QVariantList>

// The projects (PROTOCOL.md 30): one folder per project in
// ~/herdr-master/projects, each with a project.json the user (later the app)
// keeps. Read only. Without any, the app looks as it did before projects.
//
// project.json: {"name", "emoji", "order", "master", "agents": [...], "note",
//   "workflow", "plane": {"key", "url"}, "gitlab": {"group", "url"},
//   "docmost": {"space", "url"}}; all optional but the name ("forgejo": {"org",
//   "url"} is read as before). The folder's name is the project's id. No
// secrets. The project's agents are its master, "agents", and the names of
// the files in its team/ folder (team/forge.md: forge).
class Projects : public QObject {
    Q_OBJECT
    // [{id, name, emoji, master, note, links: [{kind, text, url}]}], by
    // "order", then id.
    Q_PROPERTY(QVariantList list READ list NOTIFY changed)

public:
    explicit Projects(const QString &folder, QObject *parent = nullptr);

    QVariantList list() const { return m_list; }
    void reload();

    // The project an agent belongs to by name ("" if none claims it). A
    // project listed first wins; `except` is left out (the project whose
    // agents are the ones nobody claims).
    QString claimedBy(const QString &agent, const QString &except = {}) const;
    // The project's master, or "".
    QString masterOf(const QString &id) const;
    // Whether any project names this agent as its master.
    bool isMaster(const QString &agent) const;

signals:
    void changed();
    void notice(const QString &text);

private:
    void rearm();
    void say(const QString &text);

    QString m_folder;
    QVariantList m_list;
    QList<QPair<QString, QSet<QString>>> m_members;  // project id -> its agents, in list order
    QStringList m_said;  // problems already reported, once each
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
};
