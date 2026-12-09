#pragma once

#include <QDateTime>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

// The speckit stories of a workspace (v0.11): one S-*.md per story with a
// small YAML front matter (id, title, type, status, repos, created,
// updated), shown in the Stories view. The folder is shared with agents
// working at the same time, so the only write, a status change, re-reads
// the file first, refuses if it changed since the user saw it (or while
// writing), and replaces it atomically. INDEX.md is then rebuilt with the
// folder's own `stories.py reindex`, as its README asks.
class Stories : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString folder READ folder NOTIFY changed)
    // Set in the app (v0.12) rather than by HERDR_MASTER_STORIES.
    Q_PROPERTY(bool folderPicked READ folderPicked CONSTANT)
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QVariantList items READ items NOTIFY changed)
    Q_PROPERTY(QStringList problems READ problems NOTIFY changed)
    Q_PROPERTY(QStringList statuses READ statuses CONSTANT)
    Q_PROPERTY(QStringList priorities READ priorities CONSTANT)
    Q_PROPERTY(QStringList types READ types NOTIFY changed)
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    // While the view is open the folder is also looked at every few
    // seconds (an edit in place doesn't always reach the watcher).
    Q_PROPERTY(bool watching READ watching WRITE setWatching NOTIFY watchingChanged)

public:
    struct Config {
        QString folder;    // the stories folder ("" or missing: not available)
        QString stateDir;  // story-starts.json goes here
        QString python = "python3";
        // Where a folder picked in the app is kept ("": it can't be picked).
        QString settingsFile;
    };
    // The README's status values, and the order its INDEX.md groups them in.
    static const QStringList kStatuses;
    // P0 (urgent) .. P3 (low); a story without one has "none".
    static const QStringList kPriorities;
    // A Start waits this long for master to report an agent for it.
    static constexpr qint64 kStartWaitMs = 30 * 60 * 1000;

    explicit Stories(const Config &config, QObject *parent = nullptr);
    ~Stories() override;

    QString folder() const { return m_config.folder; }
    bool folderPicked() const { return !m_config.settingsFile.isEmpty(); }
    // Uses `path` (~ allowed) as the stories folder from now on and keeps it
    // in settingsFile; "" turns the view off. "" when done, else why not.
    Q_INVOKABLE QString setFolder(const QString &path);
    // The folder kept in a settings file, or "".
    static QString savedFolder(const QString &settingsFile);
    bool available() const { return m_available; }
    QString error() const { return m_error; }
    // [{id, title, type, status, repos, created, updated, file, agent,
    //   startingSince (ms, 0: none)}], newest id first.
    QVariantList items() const;
    QStringList problems() const { return m_problems; }
    QStringList statuses() const { return kStatuses; }
    QStringList priorities() const { return kPriorities; }
    QStringList types() const;
    int revision() const { return m_revision; }
    bool watching() const { return m_poll.isActive(); }
    void setWatching(bool on);

    // Reads the folder again (only files whose size or time changed).
    Q_INVOKABLE void refresh();
    // The story read from disk now: the list's fields plus context,
    // doneWhen, log (Markdown) and version (what setStatus must be given).
    // {error} when it can't be read.
    Q_INVOKABLE QVariantMap detail(const QString &id);
    // Changes the status (front matter status and updated, plus a Log
    // line), if the file is still `version`. "" when written, else why
    // not (then nothing was written). done, blocked and dropped need a note,
    // as the folder's README and stories.py require.
    Q_INVOKABLE QString setStatus(const QString &id, const QString &status, const QString &note,
                                  const QString &version);
    // The same for the priority: only the priority line (added after
    // status: when there is none) and updated, plus a Log line
    // "- <date> — priority <old> → <new>: (from the app)".
    Q_INVOKABLE QString setPriority(const QString &id, const QString &priority, const QString &version);
    // The id of a live agent working on the story, or "".
    Q_INVOKABLE QString agentFor(const QString &id) const { return m_agents.value(id); }
    Q_INVOKABLE qint64 startingSince(const QString &id) const;
    // Why the story can't be started now, or "".
    Q_INVOKABLE QString cantStart(const QString &id) const;

    // A Start was sent to master: remembered (also over restarts) until
    // master reports an agent for the story, or kStartWaitMs passes.
    bool markStarting(const QString &id);
    // story id -> live agent, from the cards master writes ("story" field).
    // A story with a Start waiting gets in-progress here, once.
    void setAgents(const QHash<QString, QString> &agents);

    // The file text with the new status, updated date and the Log line;
    // "" and *why when the front matter can't be changed safely.
    static QString changedText(const QString &text, const QString &status, const QString &date,
                               const QString &logLine, QString *why) {
        return changedText(text, "status", status, date, logLine, why);
    }
    // field is status or priority; a missing priority line goes in after status:.
    static QString changedText(const QString &text, const QString &field, const QString &value, const QString &date,
                               const QString &logLine, QString *why);
    // "- 2026-12-04 — todo → in-progress: (from the app) <note>"
    static QString logLine(const QString &date, const QString &from, const QString &to, const QString &note);
    // "- 2026-12-04 — priority none → P1: (from the app)"
    static QString priorityLogLine(const QString &date, const QString &from, const QString &to);
    static QVariantMap parse(const QString &text, QString *why);
    static QString versionOf(const QByteArray &bytes);
    // "p1" -> "P1"; an unknown value is returned as it is (sorted as none).
    static QString normPriority(const QString &value);

    // True while the Start message for the story still waits in the
    // outbox: its 30 minutes only count once it has been delivered.
    void setUndelivered(std::function<bool(const QString &)> undelivered) { m_undelivered = std::move(undelivered); }
    // For tests.
    void setClock(std::function<qint64()> now) { m_now = std::move(now); }
    void setToday(std::function<QString()> today) { m_today = std::move(today); }
    // Runs after a successful write (reindex); the tests may wait on it.
    bool reindexing() const { return m_reindexing; }

signals:
    void changed();
    void watchingChanged();
    void notice(const QString &message);
    void reindexed(bool ok);

private:
    struct Entry {
        QString file;
        qint64 size = -1;
        QDateTime modified;
        QVariantMap meta;  // parse() without the body sections
    };
    QString write(const QString &id, const QString &status, const QString &note, const QString &version,
                  bool *conflict) {
        return write(id, "status", status, note, version, conflict);
    }
    QString write(const QString &id, const QString &field, const QString &value, const QString &note,
                  const QString &version, bool *conflict);
    QString fileOf(const QString &id, QString *why);
    void reindex();
    void loadStarts();
    bool saveStarts();
    void expireStarts();

    Config m_config;
    bool m_available = false;
    QString m_error;
    QStringList m_problems;
    QHash<QString, Entry> m_files;  // file name -> what was read
    int m_revision = 0;
    QHash<QString, QString> m_agents;
    QHash<QString, qint64> m_starts;  // story id -> when Start was sent
    QHash<QString, QString> m_failed; // story id -> why its in-progress write failed
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QTimer m_poll;
    bool m_reindexing = false;
    class QProcess *m_reindex = nullptr;
    QTimer m_reindexTimeout;
    QTimer m_retry;            // a waiting Start with its agent known: try again
    QString m_startsError;     // story-starts.json couldn't be read
    std::function<bool(const QString &)> m_undelivered;
    bool m_reindexAgain = false;
    std::function<qint64()> m_now;
    std::function<QString()> m_today;
};
