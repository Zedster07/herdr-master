#pragma once

#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

// The team (v0.13): who does what, from a team.json the user keeps
// (PROTOCOL.md section 19). Optional: without the file there is no Team view
// and no titles on the cards, which is how a friend's install starts.
//
// team.json: {"v": 1, "roles": [{"id", "emoji", "title", "dept", "agent"}]},
// agent being a herdr agent name or null (an open position). Each role's
// file is roles/<id>.md beside team.json.
class Team : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(QString file READ file CONSTANT)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    // [{dept, roles: [{id, emoji, title, dept, agent, status, roleFile}]}],
    // departments in the order the file first names them.
    Q_PROPERTY(QVariantList departments READ departments NOTIFY changed)
    Q_PROPERTY(int staffed READ staffed NOTIFY changed)
    Q_PROPERTY(int total READ total NOTIFY changed)
    // Bumped when a staffed agent's herdr status changes: the view reads
    // statusOf() again in place instead of rebuilding every tile.
    Q_PROPERTY(int liveRevision READ liveRevision NOTIFY liveChanged)

public:
    // configured: the file was named (settings or environment), so its
    // absence is said rather than taken as "no team".
    explicit Team(const QString &file, bool configured = false, QObject *parent = nullptr);

    // The file named in settings.json ("teamFile"), else the default
    // ~/herdr-master/team/team.json. "~/" is the home folder.
    // configured is set when settings.json names one. A relative path is
    // taken from the home folder.
    static QString savedFile(const QString &settingsFile, bool *configured = nullptr);
    static QString defaultFile();

    bool available() const { return !m_roles.isEmpty(); }
    QString file() const { return m_file; }
    QString error() const { return m_error; }
    QVariantList departments() const;
    int staffed() const;
    int total() const { return int(m_roles.size()); }

    // The role an agent holds ({emoji, title, dept}), or an empty map.
    int liveRevision() const { return m_liveRevision; }
    // open (no agent), unknown (herdr not known), stopped (no such agent in
    // herdr), or the agent's herdr status.
    Q_INVOKABLE QString statusOf(const QString &agent) const;
    Q_INVOKABLE QVariantMap roleOf(const QString &agent) const { return m_byAgent.value(agent); }
    QHash<QString, QVariantMap> byAgent() const { return m_byAgent; }

    // Live agent status from herdr, as the cards get it.
    void setLive(const QHash<QString, QString> &status, bool known);

    void reload();

signals:
    void changed();
    // The roles agents hold changed (the cards show them).
    void rolesChanged();
    void liveChanged();
    void notice(const QString &text);

private:
    void rearm();
    void say(const QString &text);

    QString m_file;
    bool m_configured = false;
    QString m_error;
    QList<QVariantMap> m_roles;
    QHash<QString, QVariantMap> m_byAgent;
    QHash<QString, QString> m_live;
    bool m_liveKnown = false;
    int m_liveRevision = 0;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
};
