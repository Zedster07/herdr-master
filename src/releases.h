#pragma once

#include <QNetworkAccessManager>
#include <QObject>
#include <QTimer>
#include <QVariantList>

class QNetworkReply;

// Published releases (v0.21): "Look for updates" asks GitHub for the latest
// release of the public repo (unauthenticated: only the request itself,
// nothing about the user), and "Update" runs that release's own installer in
// a terminal window, where it checks the download and asks for sudo itself.
// A quiet check runs once a day; the result is kept in <state>/update-check.json.
class Releases : public QObject {
    Q_OBJECT
    // "" (never asked), "checking", "current", "ahead" (this build is newer
    // than the release), "available", "error"
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(QString latest READ latest NOTIFY changed)
    Q_PROPERTY(QString notes READ notes NOTIFY changed)
    Q_PROPERTY(QString current READ current CONSTANT)
    Q_PROPERTY(bool available READ available NOTIFY changed)
    // When it last got an answer from GitHub (ms since the epoch; 0: never).
    Q_PROPERTY(qint64 checkedAt READ checkedAt NOTIFY changed)
    // "" , "downloading", "installing" (terminal open), "installed", "failed"
    Q_PROPERTY(QString updateState READ updateState NOTIFY changed)
    Q_PROPERTY(QString updateMessage READ updateMessage NOTIFY changed)
    Q_PROPERTY(bool restarting READ restarting NOTIFY changed)
    Q_PROPERTY(bool enabled READ enabled CONSTANT)
    // "" or why the update won't replace the copy that runs (a user build).
    Q_PROPERTY(QString elsewhere READ elsewhere CONSTANT)
public:
    struct Config {
        QString current;          // this build's version, "0.21.0"
        QString apiUrl;           // .../releases/latest ("": checks are off)
        QString downloadPrefix;   // assets must start with this
        QString stateDir;         // update-check.json
        QString cacheDir;         // downloads go to <cacheDir>/update-<version>-<time>
        QString terminal = "xdg-terminal-exec";  // runs a command in a new window
        QString running;          // this executable
        // Where the package (what install.sh installs) puts the app: what
        // Restart starts. A user build in ~/.local/bin isn't replaced by it.
        QString installed = "/usr/bin/herdr-master";
        qint64 dailyMs = 24LL * 3600 * 1000;
        int firstCheckDelayMs = 30000;  // after start, for the quiet check
    };
    Releases(const Config &config, QObject *parent = nullptr);

    // -1, 0, 1 like strcmp, on dotted numbers ("v" allowed); false in *ok
    // when either isn't X.Y.Z.
    static int compareVersions(const QString &a, const QString &b, bool *ok = nullptr);

    QString state() const { return m_state; }
    QString message() const { return m_message; }
    QString latest() const { return m_latest; }
    QString notes() const { return m_notes; }
    QString current() const { return m_config.current; }
    bool available() const { return m_state == "available"; }
    qint64 checkedAt() const { return m_checkedAt; }
    QString updateState() const { return m_updateState; }
    QString updateMessage() const { return m_updateMessage; }
    bool restarting() const { return m_restarting; }
    bool enabled() const { return !m_config.apiUrl.isEmpty(); }
    QString elsewhere() const;

    // Asks now (the user asked, or the daily check).
    Q_INVOKABLE void check();
    // Downloads the latest release's installer and package, checks the
    // package against its checksum, and opens a terminal running the
    // installer. "" when started, else why not.
    Q_INVOKABLE QString update();
    // After an installed update: checks the new build loads (--self-test),
    // starts it and asks this one to quit.
    Q_INVOKABLE void restart();
    // The daily check: asks when the last answer is a day old; shows
    // nothing until it has one (the timers call it).
    Q_INVOKABLE void quietCheck();
    // Gives up waiting for the installer's window (closed, never opened).
    Q_INVOKABLE void cancelUpdate();

signals:
    void changed();
    void notice(const QString &message);
    void quitRequested();

private:
    void finishCheck(QNetworkReply *reply);
    void save();
    void load();
    void startCheck(bool quiet);
    void confirmInstalled();
    void setUpdate(const QString &state, const QString &message);
    void downloadNext();
    void startInstaller();
    void watchInstaller();

    Config m_config;
    QNetworkAccessManager m_net;
    QString m_state, m_message, m_latest, m_notes;
    qint64 m_checkedAt = 0;
    QVariantList m_assets;  // [{name, url, size}] of the latest release
    QTimer m_daily;
    QNetworkReply *m_checking = nullptr;
    // A quiet (daily) check changes nothing on screen until it has an
    // answer, and if it fails, what the last good one found stays.
    bool m_quiet = false;
    QString m_goodMessage;

    QString m_updateState, m_updateMessage;
    QString m_updateDir;
    QList<QVariantMap> m_queue;  // assets still to download
    QTimer m_installerPoll;
    qint64 m_installerStarted = 0;
    bool m_restarting = false;
};
