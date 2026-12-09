#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QStringList>
#include <QTimer>
#include <QVariantList>

// A research run (v0.14.1): the Tech view's button asks every agent with a
// team role (or a chosen few) to look for technology worth proposing, now,
// with master's techwatch-daily.py --now. The script does the work: it
// prompts idle agents at once and queues busy ones until they're idle (8 h
// at most), one run at a time, and keeps its progress in run.json, which
// this class reads (PROTOCOL.md section 20). The script runs in its own
// session, so it outlives the app.
class ResearchRun : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)
    // Why a run can't be started from this app ("" when it can).
    Q_PROPERTY(QString whyNot READ whyNot CONSTANT)
    // "" (no run yet), running, done, gave-up, stopped (run.json says
    // running but nothing holds the run's lock: it died, e.g. a reboot), or
    // locked (a run holds the lock but run.json doesn't show it yet).
    Q_PROPERTY(QString state READ state NOTIFY changed)
    // Launched, run.json not yet showing this run.
    Q_PROPERTY(bool starting READ starting NOTIFY changed)
    // run.json as {id, startedAt, endedAt (local HH:mm), requested, queued,
    // sent: [{agent, at (local HH:mm)}], gone, failed (prompted 3 times
    // without success), errors: {agent: {reason, attempts, at}}}.
    Q_PROPERTY(QVariantMap run READ run NOTIFY changed)
    // Why the last start failed ("" when it didn't).
    Q_PROPERTY(QString error READ error NOTIFY changed)
    // How long busy agents are waited for (the script's --max-hours).
    Q_PROPERTY(double maxHours READ maxHours CONSTANT)

public:
    struct Config {
        QString script;    // techwatch-daily.py ("": none)
        QString python = "python3";
        QString folder;    // <state>/techwatch: run.json, daily.log, .run.lock
        // techwatch-daily.py writes ~/.local/state/herdr-master/techwatch
        // whatever the app's state folder is (see TechWatch::Config).
        bool storeMatches = true;
        double maxHours = -1;  // < 0: the script's default (8)
    };

    explicit ResearchRun(const Config &config, QObject *parent = nullptr);
    ~ResearchRun() override;

    bool available() const { return whyNot().isEmpty(); }
    QString whyNot() const;
    QString state() const { return m_state; }
    bool starting() const { return !m_process.isNull() && m_waitingForRun; }
    QVariantMap run() const { return m_run; }
    QString error() const { return m_error; }
    double maxHours() const { return m_config.maxHours < 0 ? 8 : m_config.maxHours; }
    // A run started and not over (the button is off meanwhile).
    bool busy() const { return m_state == "running" || m_state == "locked" || starting(); }

    // Starts `python script --now [--agents a,b] [--max-hours h]`. agents
    // empty: every agent with a role. False (with *why) when it can't start.
    bool start(const QStringList &agents, QString *why);
    Q_INVOKABLE void refresh();

signals:
    void changed();
    void notice(const QString &text);

private:
    bool lockHeld() const;
    QString logSince(qint64 offset) const;
    void rearm();
    void setError(const QString &text);

    Config m_config;
    QString m_state;
    QVariantMap m_run;
    QString m_error;
    QPointer<QProcess> m_process;
    bool m_waitingForRun = false;
    QString m_lastRunId;     // run.json's id before this app's start
    QString m_ourRunId;      // the run this app started
    QStringList m_chosen;    // the agents it was started for
    QString m_errorRunId;    // run.json's id when the error happened
    bool m_inStart = false;
    qint64 m_logOffset = 0;  // daily.log's size at the start
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QTimer m_poll;           // while a run goes on
};
