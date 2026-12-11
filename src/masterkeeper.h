#pragma once

#include <QHash>
#include <QJsonArray>
#include <QObject>
#include <QTimer>

// Brings master back after a reboot or a server restart (v0.7.0): when herdr
// is up but has no agent named `agent`, it resumes master's last Claude
// session in a "🎩 master" workspace and says so. Careful not to make a
// second master: it waits out a grace period (herdr names agents a moment
// after they start), asks herdr again, leaves alone a master workspace that
// already runs claude, and tries once per server.
class MasterKeeper : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(bool conflict READ conflict NOTIFY conflictChanged)
    Q_PROPERTY(bool holdsMessages READ holdsMessages NOTIFY conflictChanged)

public:
    struct Config {
        QString program;       // herdr
        QString agent = "master";
        QString label = QStringLiteral("🎩 master");
        QString cwd;           // where master runs (default: home)
        QString sessionsDir;   // ~/.claude/sessions
        QString projectsDir;   // ~/.claude/projects
        QString stateFile;     // <state>/master-session.json
        QString titleHint = "herdr master";  // ai-title of master's conversations
    };
    explicit MasterKeeper(const Config &config, QObject *parent = nullptr);

    void setEnabled(bool on) { m_enabled = on; }
    // Where master's model comes from (PROTOCOL.md 28).
    void setTeamFile(const QString &file) { m_teamFile = file; }
    // First run (v0.12): with no session of master's to resume at all, start
    // a new claude in `cwd` with `prompt` instead. Only set up by the app's
    // first-run setup, never for an existing install.
    void setFresh(const QString &cwd, const QString &prompt) {
        m_freshCwd = cwd;
        m_freshPrompt = prompt;
    }
    // A fresh start waits for this (Claude Code logged in, master's folder
    // trusted); a resume doesn't.
    void setFreshReady(bool ready);
    void setGrace(int ms) { m_grace.setInterval(ms); }
    // "" when there's nothing to say; "resuming" while it works; else why it
    // couldn't.
    QString state() const { return m_state; }
    // After a failure: try again now.
    Q_INVOKABLE void retry();

    // herdr's latest snapshot.
    void setTopology(bool available, const QHash<QString, QString> &agents, const QJsonArray &workspaces,
                     const QJsonArray &panes);
    // Master's session as seen running; kept for the next resume.
    void remember(const QString &sessionId, const QString &cwd);
    // The session to resume: the one remembered, else the newest conversation
    // in master's folder whose title mentions `titleHint`.
    QString lastSession(QString *cwd) const;
    // The pid of a live Claude process running `sessionId` (from
    // <sessions>/<pid>.json), or 0: whatever herdr says, that session is
    // never started twice.
    qint64 runningSession(const QString &sessionId) const;
    // How long herdr must be gone before it counts as a new server (so a
    // brief hiccup doesn't make it try again).
    void setOutage(int ms) { m_outage = ms; }

    // An agent named like master that is the user's own (not started by the
    // app, not in master's folder): nothing may be sent to it.
    bool conflict() const { return !m_conflictCwd.isEmpty(); }
    // Messages for master wait: the app has no master of its own yet (set
    // up by the app, never started one), or the name is someone else's.
    bool holdsMessages() const { return conflict() || !adopted(); }

signals:
    void stateChanged();
    void conflictChanged();  // also when holdsMessages() changes
    // A new master was started (no resume): it was told what to do.
    void started();
    // Resuming master didn't work (not: waiting for herdr).
    void failed(const QString &why);
    void notice(const QString &message);
    // Master is back; tell it (action=master_resumed).
    void resumed();

private:
    void check();
    void resumeIn(const QString &pane, const QString &workspaceToCloseOnFailure);
    void setState(const QString &state);
    void fail(const QString &why, const QString &workspace = {});

    Config m_config;
    bool m_enabled = false;
    bool m_available = false;
    bool m_tried = false;   // for this server (reset when it goes away)
    QString m_conflictCwd;  // where the user's own "master" runs
    bool m_busy = false;
    int m_listFailures = 0;
    qint64 m_downSince = 0;
    int m_outage = 15000;
    QString m_saveError;
    QHash<QString, QString> m_agents;
    QJsonArray m_workspaces, m_panes;
    QTimer m_grace;
    QString m_state;
    QString m_freshCwd, m_freshPrompt;
    QString m_teamFile;
    bool m_freshReady = false;
    void startFresh(const QString &pane);
    // Written when the app first started master in its own folder.
    QString freshMarker() const { return m_config.stateFile + ".started"; }
    // The app has started (or resumed) master here before, so a "master" in
    // herdr is master. Always true for an install not set up by the app.
    bool adopted() const;
    void setConflict(const QString &cwd);
    void adopt();  // the marker: this master is the app's
};
