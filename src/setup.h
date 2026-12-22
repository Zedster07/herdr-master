#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QTimer>

class QProcess;

// First-run setup for a new user (v0.12): what pacman can't do in $HOME.
//
// - Master's folder (/usr/share/herdr-master/master/: CLAUDE.md, and
//   .claude/settings.json and .claude/skills/, the herdr-master and
//   agent-naming skills) goes into ~/.local/share/herdr-master/master/. A file is
//   only written where it's missing, or where it is still exactly what the
//   app wrote last time (its SHA-256 is kept in setup.json): the user's own
//   edits, and skills of the same name the user already had, are kept.
// - Claude Code must be logged in, and master's folder trusted, before a
//   new master can start there: both are checked, and "Set up Claude" opens a
//   terminal running claude in that folder to do it once.
//
// Only active where the app set itself up (setup.json exists): an install
// that was already running before v0.12 is left exactly as it is.
class Setup : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active CONSTANT)
    // "checking", "missing" (no claude), "noherdr" (no herdr), "login",
    // "trust", "ok", "error", or "files" (the shipped files couldn't be set
    // up). Only "ok" lets master start.
    Q_PROPERTY(QString claude READ claude NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QString masterDir READ masterDir CONSTANT)
    Q_PROPERTY(bool terminalOpen READ terminalOpen NOTIFY changed)
    // Not blocking: e.g. a herdr older than the one Herdr Master was tested with.
    Q_PROPERTY(QString warning READ warning NOTIFY changed)
    // The omarchy packages that would provide what's missing.
    Q_PROPERTY(QStringList missingPackages READ missingPackages NOTIFY changed)

public:
    struct Config {
        bool active = false;
        QString shareDir;     // /usr/share/herdr-master (skills/, master/)
        QString masterDir;    // ~/.local/share/herdr-master/master
        QString recordFile;   // ~/.local/share/herdr-master/setup.json
        QString claude = "claude";
        QString claudeConfig; // ~/.claude.json (folder trust)
        QString claudeSettings; // ~/.claude/settings.json (read only: bypass mode)
        QStringList terminal; // runs a command in a terminal; the command is appended
        QString version;
        QString recordError;  // setup.json couldn't be written at launch
        QString herdr = "herdr";
        QString herdrMinimum = "0.9.5";  // the herdr it was built and tested with
    };
    explicit Setup(const Config &config, QObject *parent = nullptr);
    ~Setup() override;

    bool active() const { return m_config.active; }
    QString claude() const { return m_claude; }
    QString detail() const { return m_detail; }
    QString masterDir() const { return m_config.masterDir; }
    bool terminalOpen() const { return m_terminalOpen; }
    bool ready() const { return m_claude == "ok"; }
    QString warning() const { return m_warning; }
    QStringList missingPackages() const { return m_missingPackages; }

    // Writes the record that makes this install "set up by the app".
    static bool markActive(const QString &recordFile, QString *why);

    // Copies the shipped files as described above. Says what it kept. False
    // (and the "files" state) when something couldn't be set up.
    bool installFiles();
    // Asks claude whether it's logged in, then reads the folder trust.
    Q_INVOKABLE void check();
    // A terminal running claude in master's folder: log in, trust it, /exit.
    Q_INVOKABLE bool openClaude();
    // A terminal running `sudo pacman -S --needed` for missingPackages.
    Q_INVOKABLE bool installMissing();
    // Past the herdr check: herdr was found and answered.
    bool herdrFound() const {
        return m_claude == "login" || m_claude == "trust" || m_claude == "ok" || m_claude == "error" || m_claude == "missing";
    }

    // Where `name` is for this user: the app's PATH, then the places
    // installers put it for one user (~/.local/bin, ~/.cargo/bin, mise,
    // npm), else "". The user's own copy, not a second one, is what's used.
    static QString findTool(const QString &name, const QString &home);
    // The same, asked of the user's interactive shell (what a herdr pane
    // runs), for tools only its rc files put on PATH. name -> path.
    static QHash<QString, QString> shellLookup(const QStringList &names);
    // "herdr 0.9.5" -> true when at least `minimum`.
    static bool versionAtLeast(const QString &versionOutput, const QString &minimum);

    // For tests and the checks: the trust Claude Code keeps for `folder`.
    static bool trusted(const QString &claudeConfig, const QString &folder);
    // `claude auth status` output -> logged in (or why it can't be told).
    static bool loggedIn(const QByteArray &output, bool *known);

signals:
    void changed();
    void notice(const QString &message);

private:
    void setClaude(const QString &state, const QString &detail = {});
    void checkClaude();  // the second half of check(): login and trust
    void setMissing(const QStringList &packages);
    QJsonObject readRecord(bool *bad = nullptr) const;
    bool writeRecord(const QJsonObject &record);

    Config m_config;
    QString m_claude = "checking";
    QString m_detail;
    QProcess *m_status = nullptr;
    QTimer m_recheck;
    QTimer m_statusLimit;
    bool m_terminalOpen = false;
    QString m_terminalFor;  // "install" or "claude": what the open terminal is for
    QTimer m_terminalGiveUp;  // "in the new terminal…" isn't said forever
    QString m_filesError;
    QString m_warning;
    QStringList m_missingPackages;
    bool runInTerminal(const QString &script, const QStringList &args, const QString &cwd, const QString &instead,
                       const QString &purpose);
};
