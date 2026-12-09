#pragma once

#include <QDate>
#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

// Scout (v0.15): opportunities the scout agent finds (events, competitions,
// accelerators, grants, investors, programs, perks, calls for startups), for
// the user to triage (PROTOCOL.md section 21). master's scout.py keeps them,
// one O-NNNN.json each in <state>/scout/opps, plus alerts.jsonl; the app
// reads them and records the user's decision by running `scout.py decide`
// (an argument list, never a shell; the Backend then tells master).
// scout-daily.py --now asks scout for a scan now, queued until it's idle;
// its progress is in scan.json. No network: the app only reads files.
class Scout : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(bool canDecide READ canDecide NOTIFY changed)
    Q_PROPERTY(QString whyNoDecisions READ whyNoDecisions NOTIFY changed)
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    // Opportunities with status new (the badge's fallback, the header).
    Q_PROPERTY(int newCount READ newCount NOTIFY changed)
    // Files that couldn't be read, said in the view.
    Q_PROPERTY(QStringList problems READ problems NOTIFY changed)
    // Alerts since the user last opened the tab.
    Q_PROPERTY(int unreadCount READ unreadCount NOTIFY changed)
    // The alerts shown in the open tab's banner: unread when it opened, and
    // any arriving while it's open ([{at (local), id, title, reason, url}]).
    Q_PROPERTY(QVariantList banner READ banner NOTIFY changed)
    Q_PROPERTY(bool watching READ watching WRITE setWatching NOTIFY changed)
    // Scan now.
    Q_PROPERTY(bool scanAvailable READ scanAvailable CONSTANT)
    Q_PROPERTY(QString scanWhyNot READ scanWhyNot CONSTANT)
    // "" (no manual scan yet) | queued | sent | failed | gave-up | stopped
    // (scan.json says queued but nothing holds its lock: the script died) |
    // locked (a scan holds the lock, scan.json doesn't show it yet).
    Q_PROPERTY(QString scanState READ scanState NOTIFY changed)
    Q_PROPERTY(bool scanStarting READ scanStarting NOTIFY changed)
    // {lastDate, lastSentAt, requestedAt, sentAt (local), error}
    Q_PROPERTY(QVariantMap scan READ scan NOTIFY changed)
    // Why the last "Scan now" failed ("" when it didn't).
    Q_PROPERTY(QString scanError READ scanError NOTIFY changed)

public:
    struct Config {
        QString folder;       // <state>/scout: opps/, alerts.jsonl, scan.json
        QString script;       // scout.py ("": decisions can't be made)
        QString dailyScript;  // scout-daily.py ("": no Scan now)
        QString python = "python3";
        QString seenFile;     // where the app keeps which alerts were seen
        // scout-daily.py writes ~/.local/state/herdr-master/scout whatever
        // the app's state folder is: false when this run reads another.
        // (scout.py is told the folder with SCOUT_STATE, so decisions always
        // land in the store shown.)
        bool scanStoreMatches = true;
        double maxHours = -1;  // < 0: the script's default (8)
    };
    static const QStringList kStatuses;   // new interested applied dismissed done expired
    static const QStringList kDecisions;  // interested applied dismiss done
    static const QStringList kKinds;
    static constexpr int kTimeoutMs = 20000;

    explicit Scout(const Config &config, QObject *parent = nullptr);
    ~Scout() override;

    bool available() const;
    bool canDecide() const { return whyNoDecisions().isEmpty(); }
    QString whyNoDecisions() const;
    int revision() const { return m_revision; }
    int newCount() const;
    QStringList problems() const { return m_problems; }
    int unreadCount() const { return unread().size(); }
    QVariantList banner() const { return m_banner; }
    bool watching() const { return m_watching; }
    // On: the tab is open; its unread alerts go to the banner and count as seen.
    void setWatching(bool on);

    // Opportunities, soonest deadline first (none last), then best fit.
    // status: "open" (new and interested), a status, or "all"; kind: "" for
    // any. `keep` ids are listed whatever the filter (decided while the tab
    // is open, so they don't vanish under the pointer). Each has
    // daysLeft (null without a deadline), phase ("" | deciding | sent) and error.
    // countries: listed when one of theirs is picked ("Unknown" for none);
    // empty for all. Each opportunity has countries (names) and flags.
    Q_INVOKABLE QVariantList list(const QString &status, const QString &kind, const QStringList &keep = {},
                                  const QStringList &countries = {}) const;
    // Every country in any opportunity, Algeria first, A to Z, Online, then
    // Unknown (none given): {name, flag, count}, the count within status and kind.
    Q_INVOKABLE QVariantList countries(const QString &status, const QString &kind, const QStringList &keep = {}) const;
    // {name, flag, count} over these opportunities, in the same order.
    static QVariantList countryCounts(const QVariantList &opps);
    static bool inCountries(const QVariantMap &opp, const QStringList &countries);
    static inline const QString kUnknownCountry = QStringLiteral("Unknown");
    // The kinds present, in scout.py's order.
    Q_INVOKABLE QStringList kinds() const;
    Q_INVOKABLE void dismissBanner();
    Q_INVOKABLE void refresh();

    // Runs `python scout.py decide <id> <decision> --note=<note>` with
    // SCOUT_STATE set to the folder shown. False (and nothing runs) when it
    // can't start; the result comes as decided(). version: as the user saw it.
    bool decide(const QString &id, const QString &decision, const QString &note, const QString &version, QString *why);
    void finishRunning(int ms);
    static QString statusFor(const QString &decision);
    static QString oneLine(const QString &text);

    bool scanAvailable() const { return scanWhyNot().isEmpty(); }
    QString scanWhyNot() const;
    QString scanState() const { return m_scanState; }
    bool scanStarting() const { return !m_scanProcess.isNull() && m_waitingForScan; }
    QVariantMap scan() const { return m_scan; }
    QString scanError() const { return m_scanError; }
    bool scanBusy() const { return m_scanState == "queued" || m_scanState == "locked" || scanStarting(); }
    // Starts `python scout-daily.py --now` in its own session (it outlives
    // the app). False (with *why) when it can't start.
    bool startScan(QString *why);

signals:
    void changed();
    void notice(const QString &text);
    void decided(const QString &id, const QString &decision, const QString &note, bool ok, const QString &error);

private:
    struct Running {
        QProcess *process = nullptr;
        QString decision;
        QString note;
        QTimer *timeout = nullptr;
    };
    struct Alert {
        QString at;  // as in the file (UTC ISO), compared as text
        QVariantMap shown;
    };

    void rearm();
    void readOpps(QList<QVariantMap> *opps, QStringList *problems, bool *retry) const;
    void readAlerts(bool *retry, QStringList *problems);
    void readScan(bool *retry, QStringList *problems);
    QString lastLogError(const QString &requestedAt) const;
    QList<Alert> unread() const;
    void markSeen();
    void loadSeen();
    bool scanLockHeld() const;
    QString scanLogSince(qint64 offset) const;
    void finished(const QString &id, bool ok, const QString &error);

    Config m_config;
    QList<QVariantMap> m_opps;
    QStringList m_problems;
    QList<Alert> m_alerts;
    QString m_seenAt;      // the newest alert seen
    int m_seenCount = 0;   // how many lines of alerts.jsonl were seen then
    QVariantList m_banner;
    QStringList m_bannerIds;  // "at|id": not listed twice
    bool m_watching = false;
    int m_retries = 0;       // re-reads in a row for a broken file
    QString m_seenError;     // the seen file can't be read or written
    int m_revision = 0;
    QDate m_today;
    QHash<QString, Running> m_running;
    struct Sent {
        QString status;  // the one the decision leads to
        QElapsedTimer at;
    };
    QHash<QString, Sent> m_sent;
    QHash<QString, QString> m_errors;  // id -> why the last decision failed
    QHash<QString, QString> m_errorStatus;

    QString m_scanState;
    QVariantMap m_scan;
    QString m_scanError;
    QString m_scanErrorAt;         // requested_at when the error happened
    QPointer<QProcess> m_scanProcess;
    bool m_waitingForScan = false;
    bool m_scanInStart = false;
    QString m_lastRequestedAt;     // scan.json's before this app's start
    qint64 m_logOffset = 0;

    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QTimer m_poll;      // while the tab is open or a scan goes on
    QTimer m_fallback;  // when the folder can't be watched
    QTimer m_day;       // days left change at midnight
};
