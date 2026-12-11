#pragma once

#include <QFutureWatcher>
#include <QHash>
#include <QList>
#include <QObject>
#include <QTimer>
#include <functional>
#include <memory>

// This PC's share of the subscription's weekly limit, today (v0.20).
//
// Claude Code hands a status-line command the account's 7-day utilisation
// (rate_limits.seven_day.used_percentage). With the switch on, the app puts
// itself in as that command (`herdr-master --statusline <state dir>`),
// which writes each new reading to <state>/weekly/readings.jsonl and then
// runs the user's own status line, if there was one, so it keeps showing.
//
// The account figure counts every laptop on the subscription, so it isn't
// used directly. Calibration pairs two readings where the account rose by
// at least kMinRise and compares the rise with this PC's own usage in
// between (its Claude transcripts, weighted at API list prices). Other
// laptops only add to a rise, so each pair's "local usage per 1%" is a
// lower bound; a high percentile of them is the estimate. Today's share is
// then today's local usage (from local midnight) over that.
class Weekly : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled NOTIFY changed)
    // "off", "reading" (transcripts, the first time), "calibrating",
    // "provisional" (fewer than kMinPairs windows), "ready"
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(double todayPercent READ todayPercent NOTIFY changed)
    Q_PROPERTY(QString label READ label NOTIFY changed)
    Q_PROPERTY(QString details READ details NOTIFY changed)
    // The user's own status line, kept running after ours ("" : none).
    Q_PROPERTY(QString chained READ chained NOTIFY changed)
    // Something is wrong (the recorder can't write, the settings changed…).
    Q_PROPERTY(QString problem READ problem NOTIFY changed)
public:
    static constexpr double kMinRise = 2.0;        // percentage points per pair
    static constexpr qint64 kMaxGap = 12 * 3600;    // seconds between a pair's readings
    static constexpr int kMinPairs = 5;
    static constexpr qint64 kWindow = 28 * 86400;  // calibration looks this far back
    static constexpr double kPercentile = 0.8;

    struct Reading {
        qint64 t = 0;       // epoch seconds
        double pct = 0;     // account's 7-day utilisation, 0..100
        qint64 reset = 0;   // resets_at, epoch seconds
    };
    struct Calibration {
        int pairs = 0;           // usable pairs in the window
        double perPercent = 0;   // local usage (API-$ equivalent) per 1% of weekly; 0: none yet
        double low = 0, high = 0; // the pairs' ratios, lowest and highest
        int nearTop = 0;          // pairs within 25% of the estimate
        double provisional = 0;   // before kMinPairs: the highest ratio so far (0: none)
        bool provisionalFromSmallRises = false;  // only 1-point rises so far
    };
    // Pairs `readings` (any order) and estimates local usage per 1%.
    // localBetween(a, b) is this PC's usage in (a, b], epoch seconds.
    // Readings within kBurst seconds count as one, at their highest: when
    // the status line comes on, every session reports at once, old figures
    // and new.
    static constexpr qint64 kBurst = 60;
    // A pair spans at least this: a stale figure reported just before a
    // fresh one would otherwise make a "rise" with almost no use under it.
    static constexpr qint64 kMinSpan = 300;
    static Calibration calibrate(QList<Reading> readings, const std::function<double(qint64, qint64)> &localBetween,
                                 qint64 now, double minRise = kMinRise);

    // --- Claude Code's settings.json, edited as text so nothing else in it
    // changes (order, spacing, comments-free JSON only). ---
    // Puts `value` in as the top-level "statusLine"; the one it replaces
    // (raw JSON text, "" if none) goes to *previous. Empty result + *why on
    // failure (not a JSON object, …).
    static QByteArray installStatusLine(const QByteArray &settings, const QByteArray &value, QByteArray *previous,
                                        QString *why);
    // Undoes it: puts `previous` back, or removes the member when it was
    // "". Refuses (empty result + *why) if "statusLine" is no longer
    // exactly `installed`; *gone is set when there's no statusLine at all.
    static QByteArray uninstallStatusLine(const QByteArray &settings, const QByteArray &installed,
                                          const QByteArray &previous, QString *why, bool *gone);
    // The statusLine value the app installs, keeping the previous one's
    // other fields (padding, refreshInterval).
    static QByteArray statusLineValue(const QString &binary, const QString &stateDir, const QByteArray &previous);

    // `herdr-master --statusline <dir>`: records the reading in `input`
    // (the status-line JSON) and returns what to print (the chained status
    // line's output). Errors go to <dir>/weekly/recorder-error.txt.
    static QByteArray record(const QByteArray &input, const QString &stateDir, qint64 now);

    struct Config {
        QString stateDir;        // ~/.local/state/herdr-master
        QString claudeSettings;  // ~/.claude/settings.json
        QString projectsDir;     // ~/.claude/projects
        QString binary;          // the installed herdr-master the status line runs
    };
    Weekly(const Config &config, QObject *parent = nullptr);
    ~Weekly() override;

    bool enabled() const { return m_enabled; }
    QString state() const { return m_state; }
    double todayPercent() const { return m_todayPercent; }
    QString label() const { return m_label; }
    QString details() const { return m_details; }
    QString chained() const { return m_chained; }
    QString problem() const { return m_problem; }

    // Turns the status line on or off; "" when done, else why not.
    Q_INVOKABLE QString setEnabled(bool on);
    // Looks again now (tests; otherwise every minute while on).
    Q_INVOKABLE void refresh();
    // Tests: wait for a transcript read to finish.
    bool reading() const { return m_reading; }
    // Tests: "now" (epoch seconds; 0: the clock).
    void setNow(qint64 now) { m_now = now; }

    // One API call in a transcript, by time (epoch seconds).
    struct Entry {
        qint64 t = 0;
        double cost = 0;
    };
    // What has been read of the transcripts (owned by the reader thread
    // while it runs).
    struct Store {
        struct File {
            qint64 offset = 0;
            QByteArray partial;
        };
        QHash<QString, File> files;
        QHash<quint64, Entry> entries;   // by message id (a hash), counted once across files
        QHash<QString, qint64> unknownModels;  // model -> tokens left out
        int badLines = 0;     // usage lines that didn't parse (this read)
        int errorCount = 0;   // files that couldn't be read (this read)
        QString firstError;
    };
    // Reads what was added to `path` (tests).
    static void readTranscript(const QString &path, Store *store, qint64 since);

signals:
    void changed();

private:
    QString dir() const;
    void startRead();
    // Copies what the reader found for the GUI thread (after a read only:
    // the store belongs to the reader while it runs).
    void takeStore();
    void snapshot();
    // A copy of settings.json in the app's folder: "" or why not.
    QString backup(const QByteArray &settings);
    // Keeps the readings file small (renames it past 2 MB); "" or why not.
    QString rotate();
    qint64 now() const;
    void setState(const QString &state);

    Config m_config;
    bool m_enabled = false;
    QString m_state = QStringLiteral("off");
    double m_todayPercent = 0;
    QString m_label, m_details, m_chained, m_problem;
    qint64 m_now = 0;
    bool m_reading = false, m_again = false, m_readOnce = false;
    std::shared_ptr<Store> m_store;
    // The GUI thread's copy of the store: calls by time with running
    // totals, and what went wrong reading.
    QList<Entry> m_entries;
    QList<double> m_sums;
    qint64 m_unknownTokens = 0;
    int m_badLines = 0, m_readErrors = 0, m_files = 0;
    QString m_firstReadError, m_rotateError;
    QFutureWatcher<void> m_watcher;
    QTimer m_timer;
};
