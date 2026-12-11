#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <functional>

// A herdr workspace with no live agent in any of its panes.
struct IdleWorkspace {
    QString id;
    QString label;
    QList<QJsonObject> panes;  // `pane list` entries, in herdr's order
};

// A Claude conversation on disk: ~/.claude/projects/<slug>/<id>.jsonl.
struct ClaudeSession {
    QString id;
    QString folder;
    QString path;
    QString title;
    QDateTime modified;
    qint64 size = 0;
};

// Idle herdr workspaces and the Claude sessions that can be resumed in them
// (PROTOCOL.md section 7). Starting one picks an idle shell pane of the
// workspace (or splits one), moves it to the session's folder if needed and
// runs `herdr agent start … -- --resume <id>`.
class Workspaces : public QObject {
    Q_OBJECT

public:
    struct Config {
        QString program = "herdr";
        QString projectsDir;        // ~/.claude/projects
        QString claudeSessionsDir;  // ~/.claude/sessions
        QString herdrSessionFile;   // ~/.config/herdr/session.json (read only)
        QString teamFile;           // team.json, for role models ("": all opus)
    };
    explicit Workspaces(const Config &config, QObject *parent = nullptr);

    // A new herdr snapshot. `known` is false while herdr can't be reached.
    void setTopology(const QJsonArray &workspaces, const QJsonArray &panes,
                     const QHash<QString, QString> &paneNames, bool known);
    // Session ids that have their own place already (closed.json).
    void setExcluded(const QSet<QString> &ids);
    QList<IdleWorkspace> idle() const;
    QString label(const QString &workspaceId) const;
    QString workspaceOfPane(const QString &paneId) const;
    QString paneTitle(const QString &paneId) const;

    // Folders whose sessions belong to the workspace: pane cwds, their git
    // roots and herdr's identity_cwd, without duplicates.
    QStringList candidateFolders(const QString &workspaceId);
    // Where "New session here" starts.
    QString homeFolder(const QString &workspaceId) const;
    // Sessions in those folders, newest first, without open or excluded ones;
    // titles are read for the first `limit` only. `total` gets the full count.
    QList<ClaudeSession> sessions(const QString &workspaceId, int limit, int *total = nullptr);
    // Session ids of Claude processes running right now.
    QSet<QString> openSessions() const { return m_open; }
    // Looks again which sessions are open; changed() follows.
    void refreshOpen();

    // Starts claude in the workspace: resumes `sessionId`, or a new session
    // when it is empty. Ends with started() or failed(); false if busy or
    // the workspace isn't idle.
    bool start(const QString &workspaceId, const QString &sessionId, const QSet<QString> &takenNames);
    QString busy(const QString &workspaceId) const { return m_busy.value(workspaceId); }
    // The last start error for "<workspace>/<session id>" ("" for new).
    QString error(const QString &workspaceId, const QString &sessionId) const {
        return m_errors.value(workspaceId + "/" + sessionId);
    }

    // The pure parts, public for the tests.
    static QString projectSlug(const QString &folder);
    static QString agentName(const QString &label, const QSet<QString> &taken);
    // The last ai-title of a transcript, read from the end (files can be
    // hundreds of MB); else the first prompt, shortened; else "".
    static QString readTitle(const QString &path, qint64 tailLimit = 8 << 20);
    // A pane whose only foreground process is its shell.
    static bool isIdleShell(const QJsonObject &processInfo);
    static QList<IdleWorkspace> idleWorkspaces(const QJsonArray &workspaces, const QJsonArray &panes,
                                               const QHash<QString, QString> &paneNames);

    void setPollInterval(int ms) { m_pollInterval = ms; }

signals:
    void changed();
    void started(const QString &agent, const QString &workspaceId, const QString &sessionId,
                 const QString &title, const QString &label);
    void failed(const QString &workspaceId, const QString &sessionId, const QString &message);

private:
    using Done = std::function<void(bool ok, const QJsonObject &result, const QString &error)>;
    void run(const QStringList &args, int timeout, Done done);
    QString gitRoot(const QString &folder);
    QString identityCwd(const QString &workspaceId) const;
    QString cachedTitle(const QString &path, const QDateTime &modified, qint64 size);
    void scanAlive();

    struct Start {
        QString workspace, session, folder, agent, title, label;
        QStringList candidates;  // agentless panes still to try
        QString pane;
        bool split = false;
        QString oldCwd;
    };
    void tryNextPane(Start s);
    void prepare(Start s, const QString &cwd);
    void launch(Start s);
    void waitFor(const QString &pane, std::function<bool(const QJsonObject &)> test, qint64 deadline,
                 std::function<void(bool, const QJsonObject &)> done);
    void abort(const Start &s, const QString &message);

    Config m_config;
    QJsonArray m_workspaces;
    QJsonArray m_panes;
    QHash<QString, QString> m_paneNames;
    bool m_known = false;
    QSet<QString> m_excluded;
    QSet<QString> m_open;
    QSet<QString> m_openFromPanes;
    QSet<QString> m_startedHere;  // workspaces that just got an agent
    QHash<QString, QString> m_busy;
    QHash<QString, QString> m_errors;
    QHash<QString, QString> m_gitRoots;
    struct TitleEntry { QDateTime modified; qint64 size; QString title; };
    QHash<QString, TitleEntry> m_titles;
    int m_openGeneration = 0;
    QStringList m_claudePanes;
    int m_pollInterval = 300;
};
