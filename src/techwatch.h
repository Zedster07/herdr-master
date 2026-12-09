#pragma once

#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

// Tech watch (v0.14): technology changes the agents propose, for the user to
// approve, decline or ask more about (PROTOCOL.md section 20). The requests
// are master's techwatch.py store, one T-NNNN.json per request; the app only
// reads them. A decision is made by running `techwatch.py decide` (an
// argument list, never a shell), which rewrites the file and, on approve,
// adds the technology to the agent's role file. The Backend then tells
// master. Optional: without the script and the store there is no Tech view.
class TechWatch : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY changed)
    // The script is there, so decisions can be made.
    Q_PROPERTY(bool canDecide READ canDecide NOTIFY changed)
    // Why not, when it can't ("" when it can).
    Q_PROPERTY(QString whyNoDecisions READ whyNoDecisions NOTIFY changed)
    Q_PROPERTY(QString folder READ folder CONSTANT)
    Q_PROPERTY(QString script READ script CONSTANT)
    Q_PROPERTY(int proposedCount READ proposedCount NOTIFY changed)
    // Files that couldn't be read, said in the view.
    Q_PROPERTY(QStringList problems READ problems NOTIFY changed)
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    Q_PROPERTY(bool watching READ watching WRITE setWatching NOTIFY watchingChanged)

public:
    struct Config {
        QString folder;  // .../techwatch/requests
        QString script;  // techwatch.py ("": decisions can't be made)
        QString python = "python3";
        // techwatch.py keeps its requests in ~/.local/state/herdr-master/
        // techwatch whatever the app's state folder is: false when this run
        // reads another folder (--state), so a decision can't land on a
        // real request of the same number.
        bool storeMatches = true;
    };
    static const QStringList kStatuses;   // proposed approved declined needs-info
    static const QStringList kDecisions;  // approve decline needs-info
    static constexpr int kTimeoutMs = 20000;

    explicit TechWatch(const Config &config, QObject *parent = nullptr);
    ~TechWatch() override;

    bool available() const;
    bool canDecide() const { return whyNoDecisions().isEmpty(); }
    QString whyNoDecisions() const;
    QString folder() const { return m_config.folder; }
    QString script() const { return m_config.script; }
    int proposedCount() const;
    QStringList problems() const { return m_problems; }
    int revision() const { return m_revision; }
    bool watching() const { return m_poll.isActive(); }
    void setWatching(bool on);

    // The requests with filter "proposed" (proposed and needs-info: not yet
    // decided), "approved", "declined" or "all", grouped by agent:
    // [{agent, emoji, roleTitle, requests: [request + {phase, error,
    // evidenceLinks: [{target, kind}]}]}], agents by name, newest request
    // first. `keep` ids are listed whatever the filter (decided while the
    // view was open, so they don't vanish under the user's pointer).
    Q_INVOKABLE QVariantList groups(const QString &filter, const QStringList &keep = {}) const;
    // phase: "" | "deciding" (the script runs) | "sent" (decided and told
    // master, but the file doesn't show the new status yet).
    Q_INVOKABLE QString phaseOf(const QString &id) const;
    Q_INVOKABLE QString errorOf(const QString &id) const { return m_errors.value(id); }
    Q_INVOKABLE void refresh();

    // Runs `python script decide <id> <decision> --note=<note>`. False (and
    // nothing runs) when it can't start; the result comes as decided().
    // version: the request as the user saw it (groups()' "version"); a
    // request rewritten since is refused, so the user decides what they read.
    bool decide(const QString &id, const QString &decision, const QString &note, const QString &version, QString *why);
    // On quit: lets running decisions finish (up to ms each), so one the
    // script recorded still reaches master.
    void finishRunning(int ms);
    // Requests that are decided (not proposed or needs-info), by id.
    QStringList decidedIds() const;
    // The status a decision leads to.
    static QString statusFor(const QString &decision);
    // A note is one line (section 20): line breaks become spaces.
    static QString oneLine(const QString &text);

signals:
    void changed();
    void watchingChanged();
    void notice(const QString &text);
    // The script finished: ok with nothing else, or the reason it failed.
    void decided(const QString &id, const QString &agent, const QString &decision, const QString &note, bool ok,
                 const QString &error);

private:
    void rearm();
    // stopped: killed or crashed (not a refusal the script explained).
    void finished(const QString &id, bool ok, const QString &error, bool stopped = false);
    QVariantMap withState(const QVariantMap &r) const;

    struct Running {
        QProcess *process = nullptr;
        QString agent;
        QString decision;
        QString note;
        QTimer *timeout = nullptr;
    };

    Config m_config;
    QList<QVariantMap> m_requests;  // valid requests, by id
    QStringList m_problems;
    int m_revision = 0;
    QHash<QString, Running> m_running;
    QHash<QString, QString> m_sent;    // id -> the status the decision leads to
    QHash<QString, QString> m_errors;  // id -> why the last decision failed
    QHash<QString, QString> m_errorStatus;  // id -> the request's status then (pruned when it changes)
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QTimer m_poll;
    QTimer m_fallback;  // when the folder can't be watched: a slow look
};
