#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QVariantList>
#include <functional>

struct ClosedSession {
    QString agent;
    QString label;
    QString topic;
    QString headline;
    QString kind = "claude";
    QString cwd;
    QString sessionId;
    QString closedAt;
    QString error;  // last resume error, in memory only
};

// A card of an agent that isn't running, put away by the user ($S/dismissed.json).
// There's no session to resume; the card file stays.
struct DismissedCard {
    QString agent;
    QString label;
    QString topic;
    QString headline;
    QString dismissedAt;
    bool told = false;  // master was told its questions won't be answered
};

// Closing agents from the app and resuming them later (PROTOCOL.md section 6).
// The registry, $S/closed.json, lists sessions the user closed, newest first.
// Closing captures the Claude session id from the live pane first and refuses
// without one, because a session that can't be resumed must not be closed.
class Sessions : public QObject {
    Q_OBJECT

public:
    Sessions(const QString &registryPath, const QString &program, const QString &claudeSessionsDir,
             QObject *parent = nullptr);

    void load();
    bool save();
    const QList<ClosedSession> &entries() const { return m_entries; }

    // herdr's live agents (name -> status); while herdr is unknown every
    // registry entry counts as closed.
    void setLive(const QHash<QString, QString> &live, bool known);

    // Entries the panel shows: never one whose agent is live in herdr.
    static QList<ClosedSession> visible(const QList<ClosedSession> &entries, const QHash<QString, QString> &live,
                                        bool known);
    QList<ClosedSession> visible() const { return visible(m_entries, m_live, m_liveKnown); }
    // Agents whose card leaves the grid: closed or dismissed here, and not live.
    QSet<QString> closedAgents() const;

    // Puts away the card of an agent herdr doesn't run (PROTOCOL.md 29).
    // False, with `why`, when it may be running or it can't be saved.
    bool dismiss(const QString &agent, const QVariantMap &card, bool told, QString *why);
    // Shows a dismissed card again. `told` says what was dismissed with it.
    bool restore(const QString &agent, bool *told, QString *why);
    // Newest first. An entry goes for good once its agent is seen running.
    const QList<DismissedCard> &dismissed() const { return m_dismissed; }

    // The pid of the foreground process named claude in `herdr pane
    // process-info` output, or 0.
    static qint64 claudePid(const QJsonObject &processInfo);
    // sessionId and cwd from <dir>/<pid>.json; false if it isn't there.
    static bool readSession(const QString &dir, qint64 pid, QString *sessionId, QString *cwd);

    // Starts closing an agent; `card` gives label, topic and headline.
    // Returns false if it is already busy. Ends with closed(), failed() or
    // closeFailed(). `stopBackground` is true only when the user confirmed
    // closing knowing about its background tasks: then, and only then, the
    // app answers Claude's "Background work is running" exit question with
    // "Exit and stop tasks".
    bool close(const QString &agent, const QVariantMap &card, bool stopBackground = false);
    // Starts resuming a registry entry. Ends with resumed() or failed().
    // `label`, if given, names the new workspace (a title the user set since).
    bool resume(const QString &sessionId, const QString &label = {});
    // The same, without its old conversation (its task is done): a new
    // session in the same folder. The entry stays, so the old one can still
    // be resumed once this agent is closed.
    bool startFresh(const QString &sessionId, const QString &label = {});
    // Where role models come from (PROTOCOL.md 28).
    void setTeamFile(const QString &file) { m_teamFile = file; }
    // "closing", "resuming" or "".
    QString busy(const QString &agent) const { return m_busy.value(agent); }

    void setPollInterval(int ms) { m_pollInterval = ms; }
    void setExitTimeout(int ms) { m_exitTimeout = ms; }
    void setKeyDelay(int ms) { m_keyDelay = ms; }

signals:
    void changed();
    void closed(const QString &agent);
    void resumed(const QString &agent);
    // startFresh() worked: a new conversation, not the old one.
    void startedFresh(const QString &agent);
    void failed(const QString &agent, const QString &message);
    // Claude didn't exit: the registry entry is gone again, the agent is open.
    void closeFailed(const QString &agent, const QString &message);
    // dismissed.json couldn't be read or written.
    void notice(const QString &text);
    // An agent master was told about (its card dismissed) is running again.
    void dismissedReturned(const QString &agent);

private:
    using Done = std::function<void(bool ok, const QJsonObject &result, const QString &error)>;
    void run(const QStringList &args, int timeout, Done done);
    void finishClose(const QString &agent, const QString &workspace, const QString &pane);
    enum class Exit { Gone, TimedOut, Asked };
    void waitForExit(const QString &agent, const QString &pane, qint64 deadline, bool stopBackground, int answered,
                     std::function<void(Exit)> done);
    void undoClose(const QString &agent, const QString &sessionId, const QString &message);
    void fail(const QString &agent, const QString &message);
    bool open(const QString &sessionId, const QString &label, bool fresh);
    QString dismissedPath() const;
    // False when the file is there but can't be read: it is never overwritten.
    bool readDismissed(QList<DismissedCard> *out, QString *why) const;
    bool saveDismissed(const QList<DismissedCard> &entries, QString *why);
    void dropLiveDismissed();
    QList<DismissedCard> m_dismissed;
    // Seen running, but their entry couldn't be taken out of the file yet:
    // ignored when it is read, and tried again.
    QSet<QString> m_returned;
    QString m_returnedError;  // said once, not on every retry
    QString m_teamFile;

    QString m_path;
    bool m_registryBad = false;  // closed.json couldn't be read: never saved over
    QString m_program;
    QString m_claudeSessionsDir;
    QList<ClosedSession> m_entries;
    QHash<QString, QString> m_live;
    bool m_liveKnown = false;
    QHash<QString, QString> m_busy;
    int m_pollInterval = 500;
    int m_exitTimeout = 15000;
    int m_keyDelay = 400;
};
