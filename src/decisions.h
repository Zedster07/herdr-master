#pragma once

#include <QDateTime>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

// Decisions (v0.18, PROTOCOL.md section 25): everything waiting on the user
// in one inbox: every open card question, every proposed Tech request, and
// Scout opportunities whose deadline is within 14 days. Ordered by priority,
// then by how many agents sit idle because of it, then by age.
//
// The app only reads the cards, the requests and the opportunities. It owns
// <state>/reminders/settings.json and snooze.json (written atomically); the
// reminder script (tools/reminders.py, run by a systemd user timer, so it
// works with the window closed) reads them and writes state.json, which the
// app shows. The script computes the same list the same way; a test keeps
// the two in step.
class Decisions : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList items READ items NOTIFY changed)
    Q_PROPERTY(int count READ count NOTIFY changed)
    Q_PROPERTY(int laterCount READ laterCount NOTIFY changed)
    Q_PROPERTY(int blockerCount READ blockerCount NOTIFY changed)
    Q_PROPERTY(QStringList problems READ problems NOTIFY changed)
    Q_PROPERTY(bool remindersOn READ remindersOn NOTIFY settingsChanged)
    Q_PROPERTY(int intervalMinutes READ intervalMinutes NOTIFY settingsChanged)
    Q_PROPERTY(QString activeFrom READ activeFrom NOTIFY settingsChanged)
    Q_PROPERTY(QString activeTo READ activeTo NOTIFY settingsChanged)
    Q_PROPERTY(QString settingsError READ settingsError NOTIFY settingsChanged)
    Q_PROPERTY(QVariantMap reminderState READ reminderState NOTIFY reminderStateChanged)

public:
    static constexpr int kScoutDays = 14;
    static constexpr int kScoutHighDays = 3;  // a deadline this close is high
    static constexpr int kTop = 5;            // "Top decisions", one per agent; the rest is "Later"
    static constexpr int kStallMinutes = 30;
    static const QStringList kPriorities;  // blocker high normal low

    // What the list is made from, as plain data (the tests fill it by hand).
    struct Inputs {
        QList<QVariantMap> cards;           // each card's JSON, as CardModel::card gives it
        QHash<QString, QString> live;       // herdr agent -> idle|working|blocked|done|unknown
        bool liveKnown = false;             // false: herdr can't be read, nobody counts as idle
        std::function<bool(const QString &card, const QString &question)> answered;
        QHash<QString, QString> labels;     // agent -> the title shown on its card
        QSet<QString> closed;               // closed sessions not running again: never listed
        QHash<QString, QString> emoji;      // agent -> team emoji
        QVariantList tech;                  // TechWatch requests (any status; only proposed count)
        QVariantList scout;                 // Scout opportunities (only new/interested with a deadline count)
        QDateTime now;
    };

    // The list, sorted, without snoozes. Items:
    // {key, kind: question|tech|scout, agent, label, emoji, text, askedAt,
    //  ageSeconds, priority, blocks, idleAgents [names], idle (count),
    //  recommended (label), fingerprint, plus per kind: question {card,
    //  questionId, questionKind, allowText, options [{id,label,recommended}]};
    //  tech {id, technology, version}; scout {id, deadline, daysLeft, version}}.
    // problems gets what was read as a default (a bad priority or time).
    static QVariantList collect(const Inputs &in, QStringList *problems = nullptr);
    // blocker < high < normal, then more idle agents, then older, then key.
    static bool before(const QVariantMap &a, const QVariantMap &b);
    // The same text the script hashes: sha1(text \n option labels...)[:16].
    static QString questionFingerprint(const QVariantMap &question);
    // The agents named in `blocks` as whole words (from `known`).
    static QStringList namedAgents(const QString &blocks, const QStringList &known);
    // Questions of one card sharing a "group": {kind: group, text: the group,
    // questions: [the question items], key group:<agent>/<group>, ...}.
    // Who an item counts under for "one per agent in the top".
    static QString agentOf(const QVariantMap &item);
    static QVariantMap groupItem(const QString &agent, const QString &group, const QVariantList &members);

    // reminders: <state>/reminders ("": no settings and no snoozes).
    explicit Decisions(const QString &remindersDir, QObject *parent = nullptr);

    // A new list from the backend (it calls this when anything changed).
    void setInputs(const Inputs &in);
    // Every decision: the top ones first (top: true), then Later.
    QVariantList items() const { return m_items; }
    // In the top 5: what the badge, the title and the reminders count.
    int count() const { return m_count; }
    int laterCount() const { return int(m_items.size()) - m_count; }
    int blockerCount() const;
    QStringList problems() const { return m_problems; }

    // Reminder settings (the script reads them).
    bool remindersOn() const { return m_settings.value("enabled", true).toBool(); }
    int intervalMinutes() const { return m_settings.value("interval_minutes", 60).toInt(); }
    QString activeFrom() const { return m_settings.value("active_from", "09:00").toString(); }
    QString activeTo() const { return m_settings.value("active_to", "22:00").toString(); }
    QString settingsError() const;
    // Each saves at once; false (with settingsError) if it couldn't.
    Q_INVOKABLE bool setRemindersOn(bool on);
    Q_INVOKABLE bool setIntervalMinutes(int minutes);
    // "HH:MM" each; from == to means all day.
    Q_INVOKABLE bool setActiveHours(const QString &from, const QString &to);

    // Snoozes one decision's reminders: "hour", "today" (until midnight) or
    // "change" (until the question, request or opportunity changes). The
    // inbox still lists it, last, marked snoozed.
    Q_INVOKABLE bool snooze(const QString &key, const QString &mode);
    Q_INVOKABLE bool unsnooze(const QString &key);
    // {mode, until} while the snooze holds, else {}.
    Q_INVOKABLE QVariantMap snoozeOf(const QString &key) const;
    bool snoozed(const QVariantMap &item, const QDateTime &now) const;
    // <dir>/app.json for the script: Tech/Scout keys being decided, and
    // "card/question" answers the user reopened (both only known here).
    void writeAppState(const QStringList &deciding, const QStringList &reopened);

    // What the reminder script last wrote: {lastRun, lastNotice {at, title,
    // body, keys, id}, stalled, herdrOk, error, stale (no run for 10 min)}.
    QVariantMap reminderState() const { return m_reminderState; }
    void reloadState();

    QString folder() const { return m_dir; }
    void setClock(std::function<QDateTime()> clock) { m_clock = std::move(clock); }
    // Applies the snoozes again now (the tests' clock moved).
    void resortNow() { resort(); }

signals:
    void changed();
    void settingsChanged();
    void reminderStateChanged();
    // Once a minute: ages grow and deadlines come closer; the backend
    // rebuilds the list.
    void refreshWanted();

private:
    void loadSettings();
    bool saveSettings();
    bool changeSettings(const QVariantMap &change);
    void loadSnoozes();
    bool saveSnoozes();
    void resort();
    QDateTime now() const { return m_clock ? m_clock() : QDateTime::currentDateTime(); }

    QString m_dir;
    QVariantList m_raw;    // collect()'s list
    QVariantList m_items;  // with snoozes applied: the top 5, then later, low, snoozed
    int m_count = 0;
    QStringList m_problems;
    QVariantMap m_settings;
    QString m_saveError;          // until a save works
    QString m_settingsReadError;  // while settings.json can't be read
    QString m_snoozeReadError;    // while snooze.json can't be read
    QVariantMap m_appState;
    QDateTime m_appStateAt;
    QVariantMap m_snoozes;  // key -> {mode, until, fingerprint}
    QVariantMap m_reminderState;
    QFileSystemWatcher m_watcher;
    QTimer m_tick;  // snoozes end and ages grow
    std::function<QDateTime()> m_clock;
};
